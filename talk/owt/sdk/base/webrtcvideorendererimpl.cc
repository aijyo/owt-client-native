// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/webrtcvideorendererimpl.h"

#include <vector>
#include "talk/owt/sdk/base/nativehandlebuffer.h"
#include "webrtc/common_video/libyuv/include/webrtc_libyuv.h"

namespace owt {
namespace base {
#if defined(WEBRTC_WIN)
std::shared_ptr<D3D11VAHandle> WebrtcVideoRendererImpl::Upload(
    const webrtc::VideoFrame& frame) {
  if (!upload_device_) {
    CComPtr<ID3D11DeviceContext> context;
    const UINT flags =
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 flags, nullptr, 0, D3D11_SDK_VERSION,
                                 &upload_device_, nullptr, &context)))
      return nullptr;
    upload_video_device_ = upload_device_;
    upload_context_ = context;
  }
  if (!upload_video_device_ || !upload_context_)
    return nullptr;
  std::vector<uint8_t> pixels(webrtc::CalcBufferSize(
      webrtc::VideoType::kARGB, frame.width(), frame.height()));
  if (webrtc::ConvertFromI420(frame, webrtc::VideoType::kARGB, 0,
                              pixels.data()) < 0)
    return nullptr;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = frame.width();
  desc.Height = frame.height();
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
  D3D11_SUBRESOURCE_DATA initial{pixels.data(), desc.Width * 4, 0};
  CComPtr<ID3D11Texture2D> texture;
  if (FAILED(upload_device_->CreateTexture2D(&desc, &initial, &texture)))
    return nullptr;
  // A renderer can retain VideoBuffer beyond RenderFrame. Keep all COM
  // pointers in its public handle valid for that lifetime.
  auto handle = std::shared_ptr<D3D11VAHandle>(
      new D3D11VAHandle(),
      [texture, device = upload_device_, video = upload_video_device_,
       context = upload_context_](D3D11VAHandle* p) { delete p; });
  handle->texture = texture;
  handle->array_index = 0;
  handle->d3d11_device = upload_device_;
  handle->d3d11_video_device = upload_video_device_;
  handle->context = upload_context_;
  handle->side_data_size = 0;
  handle->cursor_data_size = 0;
  handle->decode_start = handle->decode_end = 0;
  handle->start_duration = handle->last_duration = 0;
  handle->packet_loss = 0;
  handle->frame_size = 0;
  return handle;
}
#endif

void WebrtcVideoRendererImpl::OnFrame(const webrtc::VideoFrame& frame) {
  const auto renderer_type = renderer_.Type();
  const Resolution resolution(frame.width(), frame.height());
  const auto source = frame.video_frame_buffer();
#if defined(WEBRTC_WIN)
  if (renderer_type == VideoRendererType::kD3D11 &&
      source->type() == webrtc::VideoFrameBuffer::Type::kNative) {
    if (auto handle = NativeHandleBuffer::Find(
            source.get(), NativeHandleBuffer::Layout::kD3D11VA)) {
      std::shared_ptr<void> owner(handle, [source](void*) {});
      renderer_.RenderFrame(std::unique_ptr<VideoBuffer>(
          new VideoBuffer{static_cast<uint8_t*>(handle), resolution,
                          VideoBufferType::kD3D11, std::move(owner)}));
      return;
    }
  }
#endif
  auto i420 = source->ToI420();
  if (!i420)
    return;
  auto cpu_frame = frame;
  cpu_frame.set_video_frame_buffer(i420);
#if defined(WEBRTC_WIN)
  if (renderer_type == VideoRendererType::kD3D11) {
    if (auto gpu = Upload(cpu_frame)) {
      renderer_.RenderFrame(std::unique_ptr<VideoBuffer>(
          new VideoBuffer{reinterpret_cast<uint8_t*>(gpu.get()), resolution,
                          VideoBufferType::kD3D11, std::move(gpu)}));
    }
    return;
  }
#endif
  const bool argb = renderer_type == VideoRendererType::kARGB;
  if (!argb && renderer_type != VideoRendererType::kI420)
    return;
  const auto format =
      argb ? webrtc::VideoType::kARGB : webrtc::VideoType::kI420;
  auto bytes = std::make_unique<uint8_t[]>(
      webrtc::CalcBufferSize(format, frame.width(), frame.height()));
  if (webrtc::ConvertFromI420(cpu_frame, format, 0, bytes.get()) < 0)
    return;
  renderer_.RenderFrame(std::unique_ptr<VideoBuffer>(
      new VideoBuffer{bytes.release(), resolution,
                      argb ? VideoBufferType::kARGB : VideoBufferType::kI420}));
}
}  // namespace base
}  // namespace owt
