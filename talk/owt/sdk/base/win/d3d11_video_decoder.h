// Copyright (C) <2020> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#ifndef OWT_BASE_WIN_D3D11VA_DECODER_H_
#define OWT_BASE_WIN_D3D11VA_DECODER_H_

#include <map>
#include <memory>
#include "modules/video_coding/codecs/h264/include/h264.h"
// SdpVideoFormat used to arrive transitively; M151 requires it explicitly.
#include "api/video_codecs/sdp_video_format.h"
#include <atomic>
#include <unordered_map>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/error.h>
}  // extern "C"

#include <atlbase.h>
#include <d3d11.h>
#include <dxgi1_2.h>

// For dxva only.
#include <libavcodec/d3d11va.h>
#include <libavutil/hwcontext_d3d11va.h>

#include "talk/owt/sdk/base/win/d3d11device.h"
#include "talk/owt/sdk/base/win/d3dnativeframe.h"
#include "talk/owt/sdk/include/cpp/owt/base/videorendererinterface.h"

namespace webrtc {
class Clock;
}

namespace owt {
namespace base {

class D3D11VideoDecoder : public webrtc::VideoDecoder {
 public:
  // M151 removed cricket::VideoCodec (namespace cricket is gone, and the type
  // collapsed into webrtc::Codec). The parameter was never read -- Create()
  // ignores it entirely -- and its only caller built a cricket::VideoCodec from
  // an SdpVideoFormat purely to satisfy this signature. So take the
  // SdpVideoFormat the caller already has instead of reintroducing a conversion
  // to a type nobody looks at.
  static std::unique_ptr<D3D11VideoDecoder> Create(
      const webrtc::SdpVideoFormat& format);
  D3D11VideoDecoder(ID3D11Device* external_device);
  ~D3D11VideoDecoder() override;

  bool Configure(const Settings& settings) override;
  int32_t Release() override;

  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* callback) override;

  int32_t Decode(const webrtc::EncodedImage& input_image,
                 bool /*missing_frames*/,
                 int64_t render_time_ms = -1) override;

  const char* ImplementationName() const override;

 private:
  bool IsInitialized() const;
  int InitHwContext(AVCodecContext* ctx, const enum AVHWDeviceType type);
  int PrepareHwDecoder(webrtc::VideoCodecType codec_type);
  // Reports statistics with histograms.
  void ReportInit();
  void ReportError();
  int64_t GetSideData(const uint8_t* frame_data,
                      size_t frame_length,
                      std::vector<uint8_t>& side_data,
                      std::vector<uint8_t>& cursor_data);
  webrtc::DecodedImageCallback* decoded_image_callback_;

  bool has_reported_init_;
  bool has_reported_error_;

  CComPtr<ID3D11Device> external_device_;
  CComPtr<ID3D11Device> d3d11_device_;
  CComPtr<ID3D11VideoDevice> d3d11_video_device_;
  CComPtr<ID3D11VideoContext> d3d11_video_context_;
  Settings settings_;
  AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
  std::atomic<bool> hw_format_rejected_{false};
  std::unique_ptr<D3D11VAHandle> surface_handle_;
  std::vector<uint8_t> current_side_data_;
  std::unordered_map<uint32_t, std::vector<uint8_t>> side_data_list_;
  // cursor data is allowed to be overriden, so not keeping record per-frame.
  std::vector<uint8_t> current_cursor_data_;
  AVBufferRef* hw_device_ctx = nullptr;
  AVCodecContext* decoder_ctx = nullptr;
  const AVCodec* decoder = nullptr;
  webrtc::Clock* clock_ = nullptr;
};

}  // namespace base
}  // namespace owt

#endif  // OWT_BASE_WIN_D3D11VA_DECODER_H_
