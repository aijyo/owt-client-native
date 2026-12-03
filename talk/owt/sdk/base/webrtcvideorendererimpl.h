// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_WEBRTCVIDEORENDERERIMPL_H_
#define OWT_BASE_WEBRTCVIDEORENDERERIMPL_H_
#if defined(WEBRTC_WIN)
#include <atlbase.h>
#endif
#include "webrtc/api/media_stream_interface.h"
#include "webrtc/api/video/video_sink_interface.h"
#include "webrtc/api/video/video_frame.h"
#include "talk/owt/sdk/include/cpp/owt/base/videorendererinterface.h"
namespace owt {
namespace base {
class WebrtcVideoRendererImpl
    : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
 public:
  WebrtcVideoRendererImpl(VideoRendererInterface& renderer)
      : renderer_(renderer) {}
  virtual void OnFrame(const webrtc::VideoFrame& frame) override;
  virtual ~WebrtcVideoRendererImpl() {}
 private:
#if defined(WEBRTC_WIN)
  std::shared_ptr<D3D11VAHandle> Upload(const webrtc::VideoFrame& frame);
  CComPtr<ID3D11Device> upload_device_;
  CComQIPtr<ID3D11VideoDevice> upload_video_device_;
  CComQIPtr<ID3D11VideoContext> upload_context_;
#endif
  VideoRendererInterface& renderer_;
};
}
}
#endif  // OWT_BASE_VIDEORENDERERIMPL_H_
