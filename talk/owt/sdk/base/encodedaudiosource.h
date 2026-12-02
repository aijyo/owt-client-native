// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDAUDIOSOURCE_H_
#define OWT_BASE_ENCODEDAUDIOSOURCE_H_

#include <mutex>
#include <optional>
#include <vector>

#include "api/audio_codecs/audio_format.h"
#include "api/media_stream_interface.h"
#include "api/notifier.h"
#include "owt/base/commontypes.h"

namespace owt {
namespace base {
class EncodedAudioSource : public webrtc::Notifier<webrtc::AudioSourceInterface> {
 public:
  EncodedAudioSource(const AudioCodecFormat& format, int fixed_packet_time_ms,
                     size_t max_payload_bytes);
  ~EncodedAudioSource() override;
  SourceState state() const override;
  bool remote() const override;
  bool ProvidesEncodedAudio() const override;
  void AddSink(webrtc::AudioTrackSinkInterface* sink) override;
  void RemoveSink(webrtc::AudioTrackSinkInterface* sink) override;
  bool Send(const std::vector<uint8_t>& payload, uint32_t timestamp,
            uint32_t duration);

 private:
  webrtc::SdpAudioFormat format_;
  const uint32_t fixed_duration_;
  const uint32_t max_duration_;
  const size_t max_payload_bytes_;
  std::mutex mutex_;
  std::vector<webrtc::AudioTrackSinkInterface*> sinks_;
  std::optional<uint32_t> next_timestamp_;
};
}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_ENCODEDAUDIOSOURCE_H_
