// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_WIN_FFMPEGFRAMEBUFFER_H_
#define OWT_BASE_WIN_FFMPEGFRAMEBUFFER_H_

#include <memory>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}
#include "api/video/i010_buffer.h"
#include "api/video/i420_buffer.h"
#include "third_party/libyuv/include/libyuv/convert.h"

namespace owt {
namespace base {

inline std::shared_ptr<AVFrame> RetainDecodedFrame(AVFrame* frame) {
  return {av_frame_clone(frame), [](AVFrame* owned) { av_frame_free(&owned); }};
}

// FFmpeg performs hardware transfers on the frame's originating device and
// texture-array slice. Retaining AVFrame keeps that slice out of its free list.
inline webrtc::scoped_refptr<webrtc::I420BufferInterface> MapDecodedFrame(
    const std::shared_ptr<AVFrame>& frame) {
  if (!frame)
    return nullptr;
  std::unique_ptr<AVFrame, void (*)(AVFrame*)> mapped(
      nullptr, [](AVFrame* owned) { av_frame_free(&owned); });
  const AVFrame* image = frame.get();
  if (image->hw_frames_ctx) {
    mapped.reset(av_frame_alloc());
    if (!mapped || av_hwframe_transfer_data(mapped.get(), image, 0) < 0)
      return nullptr;
    image = mapped.get();
  }
  const int w = frame->width;
  const int h = frame->height;
  if (image->format == AV_PIX_FMT_P010LE) {
    auto i010 = webrtc::I010Buffer::Create(w, h);
    if (libyuv::P010ToI010(reinterpret_cast<const uint16_t*>(image->data[0]),
                           image->linesize[0] / 2,
                           reinterpret_cast<const uint16_t*>(image->data[1]),
                           image->linesize[1] / 2, i010->MutableDataY(),
                           i010->StrideY(), i010->MutableDataU(),
                           i010->StrideU(), i010->MutableDataV(),
                           i010->StrideV(), w, h) != 0)
      return nullptr;
    return i010->ToI420();
  }
  auto i420 = webrtc::I420Buffer::Create(w, h);
  int result;
  if (image->format == AV_PIX_FMT_NV12) {
    result = libyuv::NV12ToI420(
        image->data[0], image->linesize[0], image->data[1], image->linesize[1],
        i420->MutableDataY(), i420->StrideY(), i420->MutableDataU(),
        i420->StrideU(), i420->MutableDataV(), i420->StrideV(), w, h);
  } else if (image->format == AV_PIX_FMT_YUV420P ||
             image->format == AV_PIX_FMT_YUVJ420P) {
    result = libyuv::I420Copy(
        image->data[0], image->linesize[0], image->data[1], image->linesize[1],
        image->data[2], image->linesize[2], i420->MutableDataY(),
        i420->StrideY(), i420->MutableDataU(), i420->StrideU(),
        i420->MutableDataV(), i420->StrideV(), w, h);
  } else if (image->format == AV_PIX_FMT_YUV444P ||
             image->format == AV_PIX_FMT_YUVJ444P) {
    result = libyuv::I444ToI420(
        image->data[0], image->linesize[0], image->data[1], image->linesize[1],
        image->data[2], image->linesize[2], i420->MutableDataY(),
        i420->StrideY(), i420->MutableDataU(), i420->StrideU(),
        i420->MutableDataV(), i420->StrideV(), w, h);
  } else {
    return nullptr;
  }
  return result == 0 ? i420 : nullptr;
}
}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_WIN_FFMPEGFRAMEBUFFER_H_
