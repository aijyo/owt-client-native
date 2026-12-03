// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDVIDEOFRAMEPROCESSOR_H_
#define OWT_BASE_ENCODEDVIDEOFRAMEPROCESSOR_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "owt/base/export.h"

namespace owt {
namespace base {

enum class EncodedVideoFrameDirection { kSend, kReceive };
enum class EncodedVideoFrameAction { kForward, kReplace, kDrop };

/// A complete encoded frame, before RTP packetization or after depacketization.
/// The payload and view are borrowed until OnEncodedVideoFrame returns.
struct OWT_EXPORT EncodedVideoFrameView {
  const uint8_t* data;
  size_t size;
  uint32_t rtp_timestamp;  ///< 90 kHz RTP clock, wraps at 32 bits.
  uint32_t ssrc;
  uint8_t payload_type;
  bool is_key_frame;
  EncodedVideoFrameDirection direction;
  std::string track_id;
  std::string mime_type;
  std::string rid;  ///< Empty when no RTP stream identifier is available.
};

class OWT_EXPORT EncodedVideoFrameProcessor {
 public:
  virtual ~EncodedVideoFrameProcessor() = default;
  /// Runs synchronously on a WebRTC media thread. Return promptly. A shared
  /// processor can receive concurrent calls from different tracks or peers.
  /// kForward keeps the current payload. kReplace uses the nonempty bytes in
  /// replacement and retains the negotiated codec, frame dependencies, and
  /// RTP metadata. An empty replacement or kDrop discards this frame.
  virtual EncodedVideoFrameAction OnEncodedVideoFrame(
      const EncodedVideoFrameView& frame,
      std::vector<uint8_t>& replacement) = 0;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_ENCODEDVIDEOFRAMEPROCESSOR_H_
