// SPDX-License-Identifier: Apache-2.0
#include "owt/base/encodedaudiostreamprovider.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "api/make_ref_counted.h"
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"
#include "talk/owt/sdk/base/encodedaudiosource.h"

namespace owt {
namespace base {

EncodedAudioSource::EncodedAudioSource(const AudioCodecFormat& format,
                                       int fixed_packet_time_ms,
                                       size_t max_payload_bytes)
    : format_(format.name, format.clock_rate, format.channels),
      fixed_duration_(format.clock_rate * fixed_packet_time_ms / 1000),
      max_duration_(format.clock_rate * 120 / 1000),
      max_payload_bytes_(max_payload_bytes) {
  format_.parameters.insert(format.parameters.begin(), format.parameters.end());
}

EncodedAudioSource::~EncodedAudioSource() = default;

webrtc::MediaSourceInterface::SourceState EncodedAudioSource::state() const {
  return kLive;
}

bool EncodedAudioSource::remote() const {
  return false;
}

bool EncodedAudioSource::ProvidesEncodedAudio() const {
  return true;
}

void EncodedAudioSource::AddSink(webrtc::AudioTrackSinkInterface* sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (std::find(sinks_.begin(), sinks_.end(), sink) == sinks_.end())
    sinks_.push_back(sink);
}

void EncodedAudioSource::RemoveSink(webrtc::AudioTrackSinkInterface* sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::erase(sinks_, sink);
}

bool EncodedAudioSource::Send(const std::vector<uint8_t>& payload,
                              uint32_t timestamp, uint32_t duration) {
  if (payload.empty() || payload.size() > max_payload_bytes_ ||
      duration == 0 || duration > max_duration_ ||
      (fixed_duration_ && duration != fixed_duration_))
    return false;
  std::lock_guard<std::mutex> lock(mutex_);
  if (next_timestamp_ &&
      timestamp - *next_timestamp_ > std::numeric_limits<int32_t>::max())
    return false;
  bool accepted = false;
  for (auto* sink : sinks_) {
    if (sink->OnEncodedAudio(format_, payload, timestamp, duration))
      accepted = true;
  }
  if (accepted)
    next_timestamp_ = timestamp + duration;
  return accepted;
}

struct EncodedAudioStreamProvider::Impl {
  Impl(AudioCodecFormat value, int packet_time_ms, size_t max_payload_bytes)
      : format(std::move(value)),
        source(webrtc::make_ref_counted<EncodedAudioSource>(
            format, packet_time_ms, max_payload_bytes)) {}
  const AudioCodecFormat format;
  const webrtc::scoped_refptr<EncodedAudioSource> source;
};

EncodedAudioStreamProvider::EncodedAudioStreamProvider(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

EncodedAudioStreamProvider::~EncodedAudioStreamProvider() = default;

std::shared_ptr<EncodedAudioStreamProvider> EncodedAudioStreamProvider::Create(
    AudioCodecFormat format) {
  AudioCodecSettings settings;
  settings.format = std::move(format);
  return CreateInternal(settings, false);
}

std::shared_ptr<EncodedAudioStreamProvider>
EncodedAudioStreamProvider::CreateWithSettings(const AudioCodecSettings& settings) {
  return CreateInternal(settings, true);
}

std::shared_ptr<EncodedAudioStreamProvider> EncodedAudioStreamProvider::CreateInternal(
    const AudioCodecSettings& settings, bool fixed_duration) {
  if (settings.max_payload_bytes == 0 ||
      (fixed_duration && (settings.packet_time_ms < 10 ||
                          settings.packet_time_ms > 120 ||
                          settings.packet_time_ms % 10 != 0)))
    return nullptr;

  int packet_time_ms = 0;
  if (!RegisterEncodedAudioFormat(settings, &packet_time_ms, fixed_duration))
    return nullptr;
  if (fixed_duration)
    packet_time_ms = settings.packet_time_ms;
  return std::shared_ptr<EncodedAudioStreamProvider>(
      new EncodedAudioStreamProvider(std::make_unique<Impl>(
          settings.format, packet_time_ms, settings.max_payload_bytes)));
}

const AudioCodecFormat& EncodedAudioStreamProvider::Format() const {
  return impl_->format;
}

webrtc::AudioSourceInterface* EncodedAudioStreamProvider::Source() const {
  return impl_->source.get();
}

bool EncodedAudioStreamProvider::SendOneFrame(
    const std::vector<uint8_t>& payload, uint32_t rtp_timestamp,
    uint32_t duration) {
  return impl_->source->Send(payload, rtp_timestamp, duration);
}
}  // namespace base
}  // namespace owt
