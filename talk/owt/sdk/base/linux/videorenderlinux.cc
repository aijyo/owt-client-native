// Copyright (C) <2020> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/linux/videorenderlinux.h"
#if defined(OWT_USE_MSDK)
#include "talk/owt/sdk/base/linux/xwindownativeframe.h"
#endif
#include "talk/owt/sdk/base/nativehandlebuffer.h"
#include "talk/owt/sdk/base/webrtcvideorendererimpl.h"
#include "webrtc/common_video/libyuv/include/webrtc_libyuv.h"

namespace owt {
namespace base {

#if defined(OWT_USE_MSDK)
namespace {
using SurfaceLease = webrtc::scoped_refptr<webrtc::VideoFrameBuffer>;
void ReturnRenderLease(void* data, uint32_t) {
  delete static_cast<SurfaceLease*>(data);
}
}  // namespace

void WebrtcVideoRendererVaImpl::OnFrame(const webrtc::VideoFrame& frame) {
  if (frame.video_frame_buffer()->type() !=
      webrtc::VideoFrameBuffer::Type::kNative)
    return;
  auto* native_handle = static_cast<NativeXWindowSurfaceHandle*>(
      NativeHandleBuffer::Find(frame.video_frame_buffer().get(),
                               NativeHandleBuffer::Layout::kVaSurface));
  if (!native_handle)
    return;

  std::unique_ptr<VaSurface> va_surface(new VaSurface{
      native_handle->display_, native_handle->surface_, native_handle->width_,
      native_handle->height_, native_handle->frameno,
      static_cast<int>(native_handle->bufferid),
      new SurfaceLease(frame.video_frame_buffer()),
      reinterpret_cast<void*>(ReturnRenderLease)});
  renderer_.RenderFrame(std::move(va_surface));
}
#else
void WebrtcVideoRendererVaImpl::OnFrame(const webrtc::VideoFrame& frame) {
  // Do nothing
}
#endif

}  // namespace base
}  // namespace owt
