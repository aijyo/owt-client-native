// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/audiocapturebranch.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

#include "webrtc/api/audio/audio_frame.h"
#include "webrtc/api/audio/audio_processing.h"
#include "webrtc/api/audio/builtin_audio_processing_builder.h"
#include "webrtc/modules/audio_processing/include/audio_frame_proxies.h"

namespace owt {
namespace base {
namespace {

class AudioCaptureBranch final : public webrtc::TrackCaptureBranch {
 public:
  AudioCaptureBranch(webrtc::scoped_refptr<webrtc::AudioProcessing> apm,
                     std::shared_ptr<AudioFrameProcessorInterface> processor)
      : apm_(std::move(apm)), processor_(std::move(processor)) {}

  void ProcessCapture(
      webrtc::AudioFrame& frame,
      uint32_t delay_ms,
      bool key_pressed,
      const std::shared_ptr<const webrtc::AudioProcessing::Config>&
          active_config) override {
    if (frame.muted())
      return;

    // The transport supplies a private copy of the pre-APM capture frame.
    processor_->Process(frame.mutable_data(), frame.sample_rate_hz(),
                        frame.num_channels(), frame.samples_per_channel());
    if (!active_config) {
      applied_config_.reset();
      return;
    }
    // The shared voice engine publishes a new immutable snapshot after device
    // or AudioOptions changes, including ADM hardware EC/AGC/NS selection.
    if (applied_config_ != active_config) {
      apm_->ApplyConfig(*active_config);
      applied_config_ = active_config;
    }
    const auto delay =
        std::min<uint32_t>(delay_ms, std::numeric_limits<int>::max());
    apm_->set_stream_delay_ms(static_cast<int>(delay));
    apm_->set_stream_key_pressed(key_pressed);
    if (webrtc::ProcessAudioFrame(apm_.get(), &frame) !=
        webrtc::AudioProcessing::kNoError)
      frame.Mute();
  }

  void AnalyzeRender(const int16_t* data,
                     int sample_rate_hz,
                     size_t channels,
                     size_t frames) override {
    if (!data || sample_rate_hz <= 0 || channels == 0 || channels > 2 ||
        frames != static_cast<size_t>(
                      webrtc::AudioProcessing::GetFrameSize(sample_rate_hz)) ||
        frames > render_output_.size() / channels)
      return;
    // This is the exact interleaved PCM sent to the device. The reverse APM
    // may produce output. Keep it private so each branch only observes playout.
    const webrtc::StreamConfig format(sample_rate_hz, channels);
    apm_->ProcessReverseStream(data, format, format, render_output_.data());
  }

 private:
  const webrtc::scoped_refptr<webrtc::AudioProcessing> apm_;
  const std::shared_ptr<AudioFrameProcessorInterface> processor_;
  // Capture and render run concurrently; only the APM is shared between
  // these threads. APM synchronizes config updates with reverse processing.
  std::shared_ptr<const webrtc::AudioProcessing::Config> applied_config_;
  std::array<int16_t, webrtc::AudioFrame::kMaxDataSizeSamples> render_output_;
};

}  // namespace

std::shared_ptr<webrtc::TrackCaptureBranch> CreateAudioCaptureBranch(
    const webrtc::Environment& env,
    std::shared_ptr<AudioFrameProcessorInterface> processor) {
  if (!processor)
    return nullptr;
  auto apm = webrtc::BuiltinAudioProcessingBuilder().Build(env);
  if (!apm)
    return nullptr;
  return std::make_shared<AudioCaptureBranch>(std::move(apm),
                                              std::move(processor));
}

}  // namespace base
}  // namespace owt
