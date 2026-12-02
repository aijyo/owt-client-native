// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_AUDIOCODECINTERFACE_H_
#define OWT_BASE_AUDIOCODECINTERFACE_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "owt/base/commontypes.h"

namespace owt {
namespace base {

/// Parameters for one fixed-duration RTP payload format. PCM is signed,
/// interleaved 16-bit audio with format.channels channels.
struct OWT_EXPORT AudioCodecSettings {
  AudioCodecFormat format;
  int encoder_sample_rate_hz = 48000;
  /// NetEq accepts 8000, 16000, 32000 or 48000 Hz.
  int decoder_sample_rate_hz = 48000;
  /// A whole number of 10 ms blocks, between 10 and 120 ms.
  int packet_time_ms = 20;
  int bitrate_bps = 0;
  /// Maximum encoded bytes per packet. Choose a value that fits the transport.
  size_t max_payload_bytes = 1200;
  /// Zero selects bitrate_bps. Fixed-rate implementations can leave both zero.
  int min_bitrate_bps = 0;
  int max_bitrate_bps = 0;
};

enum class AudioEncodeStatus { kNeedMoreInput, kPacket, kError };

/// The SDK copies the registered prototype for each encoder instance. A copy's
/// Release is called after every initialization attempt, including on reset.
/// All input and output buffers are borrowed for the duration of the call.
class OWT_EXPORT AudioEncoderInterface {
 public:
  virtual ~AudioEncoderInterface() = default;
  virtual std::unique_ptr<AudioEncoderInterface> Copy() const = 0;
  virtual bool InitEncoderContext(const AudioCodecSettings& settings) = 0;
  /// Receives exactly 10 ms. Timestamps use the negotiated RTP clock.
  /// Set bytes_written to zero while buffering, then return kPacket with a
  /// complete payload on the last block of the configured packet duration.
  virtual AudioEncodeStatus EncodeOneFrame(const int16_t* pcm,
                                           size_t sample_count,
                                           uint32_t rtp_timestamp,
                                           uint8_t* payload,
                                           size_t capacity,
                                           size_t& bytes_written) = 0;
  /// Return true when the new target has been accepted.
  virtual bool SetTargetBitrate(int bitrate_bps);
  virtual void Release() = 0;
};

/// Each decoder copy has independent state. Release follows the same lifecycle
/// as for AudioEncoderInterface. All lengths for PCM count interleaved samples.
class OWT_EXPORT AudioDecoderInterface {
 public:
  virtual ~AudioDecoderInterface() = default;
  virtual std::unique_ptr<AudioDecoderInterface> Copy() const = 0;
  virtual bool InitDecodeContext(const AudioCodecSettings& settings) = 0;
  /// Write one packet of PCM at decoder_sample_rate_hz. Set samples_written
  /// to the number of interleaved samples. Return false for an invalid packet.
  virtual bool OnEncodedFrame(const uint8_t* payload,
                              size_t size,
                              int16_t* pcm,
                              size_t capacity,
                              size_t& samples_written) = 0;
  virtual void Release() = 0;
};

}  // namespace base
}  // namespace owt

#endif  // OWT_BASE_AUDIOCODECINTERFACE_H_
