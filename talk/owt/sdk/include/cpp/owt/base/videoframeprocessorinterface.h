// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_VIDEOFRAMEPROCESSORINTERFACE_H_
#define OWT_BASE_VIDEOFRAMEPROCESSORINTERFACE_H_

#include <cstdint>
#include "owt/base/export.h"

namespace owt {
namespace base {

/// Writable 8-bit I420 planes in capture orientation. Chroma width and height
/// are rounded up. Each plane and its stride are valid only during
/// ProcessFrame.
struct MutableI420VideoFrame {
  uint8_t* y;
  uint8_t* u;
  uint8_t* v;
  int stride_y;
  int stride_u;
  int stride_v;
  int width;
  int height;
  int rotation;
  int64_t timestamp_us;
  uint32_t rtp_timestamp;
};

class OWT_EXPORT VideoFrameProcessorInterface {
 public:
  virtual ~VideoFrameProcessorInterface() = default;
  /// Runs synchronously on the media delivery thread. Return true to deliver
  /// the edited pixels or false to drop the frame. Keep this callback short
  /// and invoke stream control and renderer management from another thread.
  virtual bool ProcessFrame(const MutableI420VideoFrame& frame) = 0;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_VIDEOFRAMEPROCESSORINTERFACE_H_
