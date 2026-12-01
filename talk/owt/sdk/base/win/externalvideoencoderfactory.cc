// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/win/externalvideoencoderfactory.h"
#include <optional>
#include <string>
#include "absl/strings/match.h"
// kVp8CodecName / kVp9CodecName / kAv1CodecName. These used to arrive
// transitively; in M151 they must be included explicitly (and they moved from
// namespace cricket to namespace webrtc).
#include "media/base/media_constants.h"
#include "modules/video_coding/codecs/av1/libaom_av1_encoder.h"
#include "modules/video_coding/codecs/h264/include/h264.h"
#include "modules/video_coding/codecs/vp8/include/vp8.h"
#include "modules/video_coding/codecs/vp9/include/vp9.h"
#include "talk/owt/sdk/base/codecutils.h"
#ifdef OWT_USE_MSDK
#include "talk/owt/sdk/base/win/msdkvideoencoder.h"
#endif
#include "webrtc/api/video_codecs/vp9_profile.h"
#include "api/environment/environment.h"

namespace owt {
namespace base {

ExternalVideoEncoderFactory::ExternalVideoEncoderFactory() {
  supported_codec_types_.clear();
  MediaCapabilities* media_capability = MediaCapabilities::Get();
  std::vector<owt::base::VideoCodec> codecs_to_check;
  codecs_to_check.push_back(owt::base::VideoCodec::kH264);
  codecs_to_check.push_back(owt::base::VideoCodec::kVp9);
#ifdef WEBRTC_USE_H265
  codecs_to_check.push_back(owt::base::VideoCodec::kH265);
#endif
  codecs_to_check.push_back(owt::base::VideoCodec::kAv1);
  codecs_to_check.push_back(owt::base::VideoCodec::kVp8);
  std::vector<VideoEncoderCapability> capabilities =
      media_capability->SupportedCapabilitiesForVideoEncoder(codecs_to_check);
  // TODO(jianlin): use the check result from MSDK.
  supported_codec_types_.push_back(webrtc::kVideoCodecH264);
  supported_codec_types_.push_back(webrtc::kVideoCodecVP9);
  supported_codec_types_.push_back(webrtc::kVideoCodecVP8);
#ifdef WEBRTC_USE_H265
  supported_codec_types_.push_back(webrtc::kVideoCodecH265);
#endif
  supported_codec_types_.push_back(webrtc::kVideoCodecAV1);
}

std::unique_ptr<webrtc::VideoEncoder> ExternalVideoEncoderFactory::Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) {
  bool vp9_hw = false, vp8_hw = false, av1_hw = false, h264_hw = false;
#ifdef WEBRTC_USE_H265
  bool h265_hw = false;
#endif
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
    else if (codec == webrtc::kVideoCodecH265)
      h265_hw = true;
#endif
  }
  // M151: the per-codec encoders are free functions taking the Environment
  // (which this method now receives) rather than static Create() members.
  // VP8 encoding will always use SW impl.
  if (absl::EqualsIgnoreCase(format.name, webrtc::kVp8CodecName) && !vp8_hw)
    return webrtc::CreateVp8Encoder(env);
  // VP9 encoding will only be enabled on ICL+;
  else if (absl::EqualsIgnoreCase(format.name, webrtc::kVp9CodecName)) {
    // The old call passed cricket::VideoCodec(format) only so the encoder could
    // pull the VP9 profile out of the SDP parameters; that type is gone. Parse
    // the profile directly instead. An absent or malformed profile leaves
    // Vp9EncoderSettings at its Profile0 default, matching the old behaviour.
    webrtc::Vp9EncoderSettings settings;
    if (std::optional<webrtc::VP9Profile> profile =
            webrtc::ParseSdpForVP9Profile(format.parameters)) {
      settings.profile = *profile;
    }
    return webrtc::CreateVp9Encoder(env, settings);
  }
  // TODO: Replace with AV1 HW encoder post ADL.
  else if (absl::EqualsIgnoreCase(format.name, webrtc::kAv1CodecName))
    return webrtc::CreateLibaomAv1Encoder(env);
#ifdef WEBRTC_USE_H265
  else if (absl::EqualsIgnoreCase(format.name, webrtc::kH265CodecName) &&
           !h265_hw) {
  }
#endif
  RTC_CHECK_NOTREACHED();
}

std::vector<webrtc::SdpVideoFormat>
ExternalVideoEncoderFactory::GetSupportedFormats() const {
  std::vector<webrtc::SdpVideoFormat> supported_codecs;
  supported_codecs.push_back(webrtc::SdpVideoFormat(webrtc::kVp8CodecName));
  supported_codecs.push_back(webrtc::SdpVideoFormat(webrtc::kAv1CodecName));
  for (const webrtc::SdpVideoFormat& format : webrtc::SupportedVP9Codecs())
    supported_codecs.push_back(format);
  // TODO: We should combine the codec profiles that hardware H.264 encoder
  // supports with those provided by built-in H.264 encoder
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
