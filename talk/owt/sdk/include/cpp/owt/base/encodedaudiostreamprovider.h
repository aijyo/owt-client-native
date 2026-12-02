// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDAUDIOSTREAMPROVIDER_H_
#define OWT_BASE_ENCODEDAUDIOSTREAMPROVIDER_H_

#include <cstdint>
#include <memory>
#include <vector>

#include "owt/base/audiocodecinterface.h"
#include "owt/base/export.h"

namespace webrtc {
class AudioSourceInterface;
}

namespace owt {
namespace base {

/// Supplies complete codec payloads to local audio tracks in the format
/// negotiated for each sender. All tracks sharing a provider share its clock.
class OWT_EXPORT EncodedAudioStreamProvider final {
 public:
  /// Register new codec formats before the first PeerConnection factory is
  /// created. Returns null if the requested format is unavailable.
  static std::shared_ptr<EncodedAudioStreamProvider> Create(
      AudioCodecFormat format);
  /// Describe a fixed packet time, maximum payload size and nominal bitrate
  /// for externally encoded audio, including formats with no PCM encoder.
  static std::shared_ptr<EncodedAudioStreamProvider> CreateWithSettings(
      const AudioCodecSettings& settings);
  ~EncodedAudioStreamProvider();
  const AudioCodecFormat& Format() const;

  /// Send one RTP audio payload, without the RTP header. Timestamp and duration
  /// are in the format's RTP clock ticks. Gaps and 32-bit wrap are supported.
  /// Accepts up to max_payload_bytes (default 1200) and 120 ms. A fixed codec
  /// packet time, when declared, must match its duration.
  /// Returns true if at least one active sender accepted the payload. Rejected
  /// payloads do not advance the provider clock.
  bool SendOneFrame(const std::vector<uint8_t>& payload,
                    uint32_t rtp_timestamp,
                    uint32_t duration);

 private:
  struct Impl;
  static std::shared_ptr<EncodedAudioStreamProvider> CreateInternal(
      const AudioCodecSettings& settings, bool fixed_duration);
  explicit EncodedAudioStreamProvider(std::unique_ptr<Impl> impl);
  webrtc::AudioSourceInterface* Source() const;
  friend class LocalStream;
  std::unique_ptr<Impl> impl_;
};
}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_ENCODEDAUDIOSTREAMPROVIDER_H_
