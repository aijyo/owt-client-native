// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDAUDIOFRAMEOBSERVER_H_
#define OWT_BASE_ENCODEDAUDIOFRAMEOBSERVER_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "owt/base/export.h"

namespace owt::base {

/// A decrypted audio RTP payload before jitter buffering. A payload can contain
/// several codec frames. Packets arrive in network order and may be duplicated.
struct OWT_EXPORT ReceivedEncodedAudioFrame {
  const uint8_t* data;
  size_t size;
  uint32_t rtp_timestamp;
  uint32_t ssrc;
  uint16_t sequence_number;
  uint8_t payload_type;
  std::string mime_type;
  std::string track_id;
};

class OWT_EXPORT EncodedAudioFrameObserver {
 public:
  virtual ~EncodedAudioFrameObserver() = default;
  /// The buffer is valid during this call. Copy it to retain it. This callback
  /// runs on the media thread; enqueue expensive work on an application thread.
  virtual void OnEncodedFrame(const ReceivedEncodedAudioFrame& frame) = 0;
};

}  // namespace owt::base
#endif  // OWT_BASE_ENCODEDAUDIOFRAMEOBSERVER_H_
