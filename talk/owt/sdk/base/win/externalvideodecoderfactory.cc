// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/win/externalvideodecoderfactory.h"
#include "api/environment/environment.h"
#include <vector>
#include "absl/strings/match.h"
#include "talk/owt/sdk/include/cpp/owt/base/globalconfiguration.h"
#include "media/base/codec.h"
#include "modules/video_coding/codecs/av1/dav1d_decoder.h"
#include "modules/video_coding/codecs/h264/include/h264.h"
#include "modules/video_coding/codecs/vp8/include/vp8.h"
#include "modules/video_coding/codecs/vp9/include/vp9.h"
#include "talk/owt/sdk/base/codecutils.h"
#ifdef OWT_USE_FFMPEG
#include "api/video_codecs/video_decoder_software_fallback_wrapper.h"
#include "talk/owt/sdk/base/win/d3d11_video_decoder.h"
#include "talk/owt/sdk/base/win/ffmpeg_decoder_impl.h"
#endif
#ifdef OWT_USE_MSDK
#include "talk/owt/sdk/base/win/msdkvideodecoder.h"
#endif
#include "webrtc/rtc_base/checks.h"
#include "webrtc/rtc_base/logging.h"

namespace owt {
namespace base {

ExternalVideoDecoderFactory::ExternalVideoDecoderFactory(ID3D11Device* d3d11_device_external) {
  external_device_ = d3d11_device_external;
  // M151: read GlobalConfiguration directly instead of going through a WebRTC
  // field trial. The value originates in GlobalConfiguration and was only
  // formatted into the "OWT-RangeExtension" trial string so it could be read
  // back here; no WebRTC code ever consumed it. M151 removed the global
  // webrtc::field_trial:: API, so the round trip is gone.
  range_extension_enabled_ = GlobalConfiguration::GetRangeExtensionEnabled();
  supported_codec_types_.clear();

  bool is_vp8_hw_supported = false, is_vp9_hw_supported = false;
  bool is_h264_hw_supported = false, is_av1_hw_supported = false;
#ifdef WEBRTC_USE_H265
  // TODO: Add logic to detect plugin by MSDK.
  bool is_h265_hw_supported = true;
#endif

  MediaCapabilities* media_capability = MediaCapabilities::Get();
  std::vector<owt::base::VideoCodec> codecs_to_check;
  codecs_to_check.push_back(owt::base::VideoCodec::kH264);
  codecs_to_check.push_back(owt::base::VideoCodec::kVp9);
#ifdef WEBRTC_USE_H265
  codecs_to_check.push_back(owt::base::VideoCodec::kH265);
#endif
  codecs_to_check.push_back(owt::base::VideoCodec::kAv1);
  codecs_to_check.push_back(owt::base::VideoCodec::kVp8);
  std::vector<VideoDecoderCapability> capabilities =
      media_capability->SupportedCapabilitiesForVideoDecoder(codecs_to_check);

  for (auto& capability : capabilities) {
    if (capability.codec_type == owt::base::VideoCodec::kH264 && !is_h264_hw_supported) {
      is_h264_hw_supported = true;
      supported_codec_types_.push_back(webrtc::kVideoCodecH264);
    } else if (capability.codec_type == owt::base::VideoCodec::kVp9 && !is_vp9_hw_supported) {
      is_vp9_hw_supported = true;
      supported_codec_types_.push_back(webrtc::kVideoCodecVP9);
    } else if (capability.codec_type == owt::base::VideoCodec::kVp8 && !is_vp8_hw_supported) {
      is_vp8_hw_supported = true;
      supported_codec_types_.push_back(webrtc::kVideoCodecVP8);
    } else if (capability.codec_type == owt::base::VideoCodec::kAv1 && !is_av1_hw_supported) {
      is_av1_hw_supported = true;
      supported_codec_types_.push_back(webrtc::kVideoCodecAV1);
    }
#ifdef WEBRTC_USE_H265
    else if (capability.codec_type == owt::base::VideoCodec::kH265 && !is_h265_hw_supported) {
      is_h265_hw_supported = true;
      supported_codec_types_.push_back(webrtc::kVideoCodecH265);
    }
#endif
  }
}

ExternalVideoDecoderFactory::~ExternalVideoDecoderFactory() {}

std::unique_ptr<webrtc::VideoDecoder> ExternalVideoDecoderFactory::Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) {
  bool vp9_hw = false, vp8_hw = false, av1_hw = false, h264_hw = false;
  // h265_hw is declared unconditionally: it is read further down in the
  // `if (vp8_hw || ... || h265_hw || ...)` test, which is NOT inside an
  // #ifdef WEBRTC_USE_H265. Guarding only the declaration made the file fail to
  // compile whenever H265 was disabled. Left permanently false in that case,
  // which is the correct answer.
  bool h265_hw = false;
  for (auto& codec : supported_codec_types_) {
    if (codec == webrtc::kVideoCodecAV1)
      av1_hw = true;
    else if (codec == webrtc::kVideoCodecH264)
      h264_hw = true;
    else if (codec == webrtc::kVideoCodecVP8)
      vp8_hw = true;
    else if (codec == webrtc::kVideoCodecVP9)
      vp9_hw = true;
#ifdef WEBRTC_USE_H265
    else if (codec == webrtc::kVideoCodecH265) {
      h265_hw = true;
    }
#endif
  }
#if defined(OWT_USE_FFMPEG) && defined(WEBRTC_USE_H265)
  if (absl::EqualsIgnoreCase(format.name, webrtc::kH265CodecName)) {
    auto software = std::make_unique<FFMpegDecoderImpl>();
    if (range_extension_enabled_ || !h265_hw)
      return software;
    return webrtc::CreateVideoDecoderSoftwareFallbackWrapper(
        env, std::move(software),
        std::make_unique<D3D11VideoDecoder>(external_device_));
  }
#endif
  if (absl::EqualsIgnoreCase(format.name, webrtc::kVp9CodecName) && !vp9_hw) {
    return webrtc::VP9Decoder::Create();
  } else if (absl::EqualsIgnoreCase(format.name, webrtc::kVp8CodecName) &&
             !vp8_hw) {
    RTC_LOG(LS_INFO)
        << "Not supporting HW VP8 decoder. Requesting SW decoding.";
    // M151 replaced the VP8Decoder class with a free function taking the
    // Environment. (VP9Decoder::Create() and H264Decoder::Create() still exist,
    // so those call sites are unchanged.)
    return webrtc::CreateVp8Decoder(env);
  }  else if (absl::EqualsIgnoreCase(format.name, webrtc::kH264CodecName) &&
           !h264_hw) {
    return webrtc::H264Decoder::Create();
  } else if (absl::EqualsIgnoreCase(format.name, webrtc::kAv1CodecName) &&
           !av1_hw) {
    return webrtc::CreateDav1dDecoder();
  }
  if (vp8_hw || vp9_hw || h264_hw || h265_hw || av1_hw) {
#if defined(OWT_USE_FFMPEG)
    return std::make_unique<D3D11VideoDecoder>(external_device_);
#endif
#if defined(OWT_USE_MSDK)
    // NOTE: not compiled -- owt_msdk_header_root is unset (MediaSDK is deferred,
    // pending an oneVPL migration). If it is ever enabled, MSDKVideoDecoder::Create
    // needs the same cricket::VideoCodec -> SdpVideoFormat change applied.
    return owt::base::MSDKVideoDecoder::Create(cricket::VideoCodec(format));
#endif
  }

  RTC_CHECK_NOTREACHED();
}

 std::vector<webrtc::SdpVideoFormat> ExternalVideoDecoderFactory::GetSupportedFormats()
    const {
  std::vector<webrtc::SdpVideoFormat> supported_codecs;
  supported_codecs.push_back(webrtc::SdpVideoFormat(webrtc::kVp8CodecName));
  supported_codecs.push_back(webrtc::SdpVideoFormat(webrtc::kAv1CodecName));
  for (const webrtc::SdpVideoFormat& format : webrtc::SupportedVP9Codecs())
    supported_codecs.push_back(format);
  for (const webrtc::SdpVideoFormat& format : owt::base::CodecUtils::SupportedH264Codecs())
    supported_codecs.push_back(format);
#ifdef WEBRTC_USE_H265
  for (const webrtc::SdpVideoFormat& format : CodecUtils::GetSupportedH265Codecs()) {
    supported_codecs.push_back(format);
  }
#endif
  return supported_codecs;
}

}  // namespace base
}  // namespace owt
