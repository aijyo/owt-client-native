// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <span>
#include <map>
#include <string>
#include <optional>
#include "absl/strings/match.h"
#include "talk/owt/sdk/include/cpp/owt/base/globalconfiguration.h"
#include "webrtc/common_video/h264/h264_common.h"
// M151: PrefixParser is vendored into OWT -- it was an
// owt-deps-webrtc fork addition and never existed upstream.
#include "talk/owt/sdk/base/h264/prefix_parser.h"
#include "webrtc/rtc_base/checks.h"
#include "webrtc/rtc_base/bit_buffer.h"
#include "webrtc/rtc_base/string_to_number.h"
#include "talk/owt/sdk/base/mediautils.h"

namespace owt {
namespace base {

static const std::map<const std::string, const Resolution> resolution_name_map = {
    {"cif", Resolution(352, 288)},
    {"vga", Resolution(640, 480)},
    {"hd720p", Resolution(1280, 720)},
    {"hd1080p", Resolution(1920, 1080)},
    {"4k", Resolution(3840, 2160)},
    {"8k", Resolution(7680, 4320)}};

static const std::map<const std::string, const AudioCodec>
    audio_codec_names = {
        {"opus", AudioCodec::kOpus}, {"isac", AudioCodec::kIsac},
        {"g722", AudioCodec::kG722}, {"pcmu", AudioCodec::kPcmu},
        {"pcma", AudioCodec::kPcma}, {"ilbc", AudioCodec::kIlbc},
        {"aac", AudioCodec::kAac},   {"ac3", AudioCodec::kAc3},
        {"asao", AudioCodec::kAsao}, {"unknown", AudioCodec::kUnknown}};

static const std::map<const std::string, const VideoCodec>
    video_codec_names = {{"vp8", VideoCodec::kVp8},
                         {"vp9", VideoCodec::kVp9},
                         {"h264", VideoCodec::kH264},
                         {"h265", VideoCodec::kH265}};

#ifdef OWT_USE_FFMPEG
static const std::map<const owt::base::VideoCodec, AVCodecID>
    video_codec_id_map = {{owt::base::VideoCodec::kVp8, AV_CODEC_ID_VP8},
                          {owt::base::VideoCodec::kVp9, AV_CODEC_ID_VP9},
                          {owt::base::VideoCodec::kH264, AV_CODEC_ID_H264},
                          {owt::base::VideoCodec::kH265, AV_CODEC_ID_HEVC},
                          {owt::base::VideoCodec::kAv1, AV_CODEC_ID_AV1}};
static const std::map<const webrtc::VideoCodecType, AVCodecID>
    webrtc_video_codec_id_map = {
        {webrtc::VideoCodecType::kVideoCodecVP8, AV_CODEC_ID_VP8},
        {webrtc::VideoCodecType::kVideoCodecVP9, AV_CODEC_ID_VP9},
        {webrtc::VideoCodecType::kVideoCodecH264, AV_CODEC_ID_H264},
        {webrtc::VideoCodecType::kVideoCodecH265, AV_CODEC_ID_HEVC},
        {webrtc::VideoCodecType::kVideoCodecAV1, AV_CODEC_ID_AV1}};
#endif

std::string MediaUtils::GetResolutionName(const Resolution& resolution) {
  for (auto it = resolution_name_map.begin(); it != resolution_name_map.end();
       ++it) {
    if (it->second == resolution) {
      return it->first;
    }
  }
  return "";
}

AudioCodec MediaUtils::GetAudioCodecFromString(const std::string& codec_name) {
  auto it = std::find_if(audio_codec_names.begin(), audio_codec_names.end(),
                         [&](const auto& entry) {
                           return absl::EqualsIgnoreCase(entry.first, codec_name);
                         });
  if (it != audio_codec_names.end()) {
    return it->second;
  }
  return AudioCodec::kUnknown;
}
VideoCodec MediaUtils::GetVideoCodecFromString(const std::string& codec_name) {
  auto it = video_codec_names.find(codec_name);
  if (it != video_codec_names.end()) {
    return it->second;
  }
  RTC_DCHECK_NOTREACHED();
  return VideoCodec::kUnknown;
}
std::string MediaUtils::AudioCodecToString(const AudioCodec& audio_codec) {
  auto it = std::find_if(audio_codec_names.begin(), audio_codec_names.end(),
                         [&audio_codec](const auto& codec) {
                           return codec.second == audio_codec;
                         });
  if (it != audio_codec_names.end()) {
    return it->first;
  } else {
    RTC_DCHECK_NOTREACHED();
    return "unknown";
  }
}
std::string MediaUtils::VideoCodecToString(const VideoCodec& video_codec) {
  auto it = std::find_if(video_codec_names.begin(), video_codec_names.end(),
                         [&video_codec](const auto& codec) {
                           return codec.second == video_codec;
                         });
  if (it != video_codec_names.end()) {
    return it->first;
  } else {
    RTC_DCHECK_NOTREACHED();
    return "unknown";
  }
}
std::optional<unsigned int> MediaUtils::GetH264TemporalLayers() {
  // M151: read GlobalConfiguration directly instead of going through a WebRTC
  // field trial.
  //
  // This value has always originated in GlobalConfiguration --
  // PeerConnectionDependencyFactory formatted it into the "OWT-H264TemporalLayers"
  // trial string purely so this function could parse it back out. Nothing in
  // WebRTC ever read it. M151 removed the global webrtc::field_trial:: API
  // (trials are scoped to an Environment now), so the round trip is both
  // impossible and pointless.
  //
  // Behaviour is unchanged: GlobalConfiguration defaults h264_temporal_layers_
  // to 1, and the sole caller used .value_or(1) for the previously-unparseable
  // case.
  unsigned int layers =
      static_cast<unsigned int>(GlobalConfiguration::GetH264TemporalLayers());
  layers = std::min(layers, 4u);
  layers = std::max(layers, 1u);
  return layers;
}
bool ParseSlice(const uint8_t* slice, size_t length, int& temporal_id, int& priority_id, bool& is_idr) {
  using namespace webrtc;
  webrtc::H264::NaluType nalu_type = webrtc::H264::ParseNaluType(slice[0]);
  std::optional<PrefixParser::PrefixState> prefix_state;
  switch (nalu_type) {
    case H264::NaluType::kPrefix: {
      prefix_state = PrefixParser::ParsePrefix(
          slice + webrtc::H264::kNaluTypeSize,
                                 length - webrtc::H264::kNaluTypeSize);
      break;
    }
    case H264::NaluType::kIdr: {
      is_idr = true;
      break;
    }
    // Ignore all other cases as we only care about prefix NAL.
    default:
      break;
  }
  if (prefix_state.has_value()) {
    temporal_id = prefix_state.value().temporal_id;
    is_idr = prefix_state.value().idr_flag == 1 ? true : false;
    priority_id = prefix_state.value().priority_id;
    return true;
  }

  return false;
}
bool MediaUtils::GetH264TemporalInfo(uint8_t* buffer, size_t buffer_length,
  int& temporal_id, int& priority_id, bool& is_idr) {
  bool prefix_nal_found = false;
  bool idr_nal_found = false;
  std::vector<webrtc::H264::NaluIndex> nalu_indices =
      webrtc::H264::FindNaluIndices(
          std::span<const uint8_t>(buffer, buffer_length));  // M151: takes a span
  for (const webrtc::H264::NaluIndex& index : nalu_indices) {
    prefix_nal_found |= ParseSlice(&buffer[index.payload_start_offset],
      index.payload_size, temporal_id, priority_id, idr_nal_found);
    is_idr |= idr_nal_found;
  }
  return prefix_nal_found;
}

std::optional<AV1Profile> StringToAV1Profile(const std::string& str) {
  const std::optional<int> i = webrtc::StringToNumber<int>(str);
  if (!i.has_value())
    return std::nullopt;

  switch (i.value()) {
    case 0:
      return AV1Profile::kMain;
    case 1:
      return AV1Profile::kHigh;
    case 2:
      return AV1Profile::kProfessional;
    default:
      return std::nullopt;
  }
}

std::optional<H265ProfileId> StringToH265Profile(const std::string& str) {
#ifdef OWT_USE_MSDK
  const std::optional<int> i = webrtc::StringToNumber<int>(str);
  if (!i.has_value())
    return std::nullopt;
  // See ISO/IEC-23008-2 section A.3.5. we use the general_profile_idc
  // as the profile-id per RFC 7798.
  switch (i.value()) {
    case 1:
      return H265ProfileId::kMain;
    case 2:
      return H265ProfileId::kMain10;
    case 3:
      return H265ProfileId::kMainStillPicture;
    case 4:
      return H265ProfileId::kMainRExt;
#if (MFX_VERSION >= MFX_VERSION_NEXT)
    case 5:
      return H265ProfileId::kScc;
#endif
    default:
      return std::nullopt;
  }
#endif
  return std::nullopt;
}

std::optional<AV1Profile> MediaUtils::ParseSdpForAV1Profile(
    const webrtc::SdpVideoFormat::Parameters& params) {
  const char kAV1FmtpProfileId[] = "profile";
  const auto profile_it = params.find(kAV1FmtpProfileId);
  if (profile_it == params.end())
    return AV1Profile::kMain;
  const std::string& profile_str = profile_it->second;
  return StringToAV1Profile(profile_str);
}

std::optional<H265ProfileId> MediaUtils::ParseSdpForH265Profile(
    const webrtc::SdpVideoFormat::Parameters& params) {
  const char kHEVCFmtpProfileId[] = "profile-id";
  const auto profile_it = params.find(kHEVCFmtpProfileId);
  if (profile_it == params.end())
    return H265ProfileId::kMain;
  const std::string& profile_str = profile_it->second;
  return StringToH265Profile(profile_str);
}

#ifdef OWT_USE_FFMPEG
std::optional<AVCodecID> MediaUtils::GetFfmpegCodecId(
    const owt::base::VideoCodec& video_codec) {
  auto it = video_codec_id_map.find(video_codec);
  if (it == video_codec_id_map.end()) {
    return std::nullopt;
  }
  return std::make_optional(it->second);
}

std::optional<AVCodecID> MediaUtils::GetFfmpegCodecId(
    const webrtc::VideoCodecType& video_codec) {
  auto it = webrtc_video_codec_id_map.find(video_codec);
  if (it == webrtc_video_codec_id_map.end()) {
    return std::nullopt;
  }
  return std::make_optional(it->second);
}
#endif

}  // namespace base
}  // namespace owt
