// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include <regex>
#include <sstream>
#include <vector>
#include <unordered_map>
#include "absl/strings/match.h"
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"
#include "talk/owt/sdk/base/sdputils.h"
#include "webrtc/pc/session_description.h"
#include "webrtc/rtc_base/logging.h"
using namespace webrtc;
namespace owt {
namespace base {
static const std::unordered_map<AudioCodec, const std::string, EnumClassHash>
    audio_codec_names = {{AudioCodec::kOpus, "OPUS"},
                         {AudioCodec::kIsac, "ISAC"},
                         {AudioCodec::kG722, "G722"},
                         {AudioCodec::kPcmu, "PCMU"},
                         {AudioCodec::kIlbc, "ILBC"},
                         {AudioCodec::kPcma, "PCMA"}};
static const std::unordered_map<VideoCodec, const std::string, EnumClassHash>
    video_codec_names = {{VideoCodec::kVp8, "VP8"},
                         {VideoCodec::kVp9, "VP9"},
                         {VideoCodec::kH264, "H264"},
                         {VideoCodec::kH265, "H265"},
                         {VideoCodec::kAv1, "AV1"}};

namespace {
AudioCodecFormat AudioFormat(const webrtc::Codec& codec) {
  return {codec.name, codec.clockrate, static_cast<int>(codec.channels ? codec.channels : 1),
          {codec.params.begin(), codec.params.end()}};
}

bool IsBuiltinAudioPayload(const std::string& name) {
  // Public OWT enum values also include legacy formats absent from M151.
  for (const char* builtin : {"opus", "multiopus", "PCMU", "PCMA", "G722", "L16"}) {
    if (absl::EqualsIgnoreCase(name, builtin))
      return true;
  }
  return false;
}
}  // namespace

bool SdpUtils::MatchesAudioFormat(const AudioCodecFormat& requested,
                                  const AudioCodecFormat& offered) {
  if (!IsBuiltinAudioPayload(requested.name))
    return AudioCodecFormatsMatch(requested, offered);
  // Standard codecs negotiate optional parameters (e.g. Opus FEC). An
  // external source can constrain the particular parameters it produces.
  if (!absl::EqualsIgnoreCase(requested.name, offered.name) ||
      requested.clock_rate != offered.clock_rate ||
      requested.channels != offered.channels)
    return false;
  return std::all_of(requested.parameters.begin(), requested.parameters.end(),
                     [&](const auto& required) {
    return std::any_of(offered.parameters.begin(), offered.parameters.end(),
                       [&](const auto& parameter) {
      return absl::EqualsIgnoreCase(parameter.first, required.first) &&
             parameter.second == required.second;
    });
  });
}

bool SdpUtils::SelectAudioFormats(webrtc::AudioContentDescription& audio,
                                  const std::vector<AudioEncodingParameters>& preferences,
                                  const AudioCodecFormat* required,
                                  bool remote,
                                  const CustomizedAudioCodecRegistry& registry) {
  const auto send_formats = registry.Formats(true);
  const auto receive_formats = registry.Formats(false);
  auto is_registered_name = [](const auto& formats, const std::string& name) {
    return std::any_of(formats.begin(), formats.end(), [&](const auto& format) {
      return absl::EqualsIgnoreCase(format.name, name);
    });
  };
  const bool has_named_preference = std::any_of(preferences.begin(), preferences.end(),
      [](const auto& p) { return !p.codec.format.name.empty(); });
  const bool filter_preferences = !preferences.empty() && (!remote || has_named_preference);
  if (!required && !filter_preferences && send_formats.empty() && receive_formats.empty())
    return true;

  std::vector<webrtc::Codec> eligible;
  for (const auto& codec : audio.codecs()) {
    const auto offered = AudioFormat(codec);
    if (required && !MatchesAudioFormat(*required, offered))
      continue;
    using Direction = webrtc::RtpTransceiverDirection;
    const bool local_sends = remote ? audio.direction() == Direction::kRecvOnly
                                    : audio.direction() == Direction::kSendOnly ||
                                          audio.direction() == Direction::kSendRecv;
    if (!required && local_sends && is_registered_name(send_formats, codec.name) &&
        !registry.CanEncodePcm(offered))
      continue;
    if (remote && !IsBuiltinAudioPayload(codec.name) &&
        (is_registered_name(send_formats, codec.name) ||
                   is_registered_name(receive_formats, codec.name))) {
      const bool can_send = audio.direction() != Direction::kSendOnly &&
                            registry.Supports(offered, true);
      const bool can_receive = audio.direction() != Direction::kRecvOnly &&
                               registry.Supports(offered, false);
      if (required ? !can_send : !(can_send || can_receive))
        continue;
    }
    eligible.push_back(codec);
  }
  if (!required && filter_preferences) {
    std::vector<webrtc::Codec> ordered;
    for (const auto& option : preferences) {
      for (const auto& codec : eligible) {
        const auto& wanted = option.codec;
        if (wanted.format.name.empty()) {
          auto legacy = audio_codec_names.find(wanted.name);
          if (legacy == audio_codec_names.end() ||
              !absl::EqualsIgnoreCase(legacy->second, codec.name))
            continue;
        } else if (!MatchesAudioFormat(wanted.format, AudioFormat(codec))) {
          continue;
        }
        if (std::none_of(ordered.begin(), ordered.end(), [&](const auto& other) {
              return other.id == codec.id;
            }))
          ordered.push_back(codec);
      }
    }
    eligible = std::move(ordered);
  }
  if (std::none_of(eligible.begin(), eligible.end(), [](const auto& codec) {
        return codec.IsMediaCodec() && !absl::EqualsIgnoreCase(codec.name, "telephone-event");
      }))
    return false;
  audio.set_codecs(eligible);
  return true;
}

std::string SdpUtils::SetPreferAudioCodecs(const std::string& original_sdp,
                                          std::vector<AudioCodec>& codec) {
  std::string cur_sdp(original_sdp);
  if (codec.size() == 0)
    return cur_sdp;
  std::vector<AudioCodec> rcodecs(codec.rbegin(), codec.rend());
  std::vector<std::string> codec_names;
  for (auto codec_current : rcodecs) {
    auto codec_it = audio_codec_names.find(codec_current);
    if (codec_it == audio_codec_names.end()) {
      RTC_LOG(LS_WARNING) << "Preferred audio codec is not available.";
      continue;
    }
    codec_names.push_back(codec_it->second);
  }
  cur_sdp = SdpUtils::SetPreferCodecs(cur_sdp, codec_names, true);
  return cur_sdp;
}
std::string SdpUtils::SetPreferVideoCodecs(const std::string& original_sdp,
                                          std::vector<VideoCodec>& codec, bool qos_mode) {
  std::string cur_sdp(original_sdp);
  if (codec.size() == 0 && !qos_mode)
    return cur_sdp;
  std::vector<VideoCodec> rcodecs(codec.rbegin(), codec.rend());
  std::vector<std::string> codec_names;
  for (auto codec_current : rcodecs) {
    auto codec_it = video_codec_names.find(codec_current);
    if (codec_it == video_codec_names.end()) {
      RTC_LOG(LS_WARNING) << "Preferred video codec is not available.";
      continue;
    }
    codec_names.push_back(codec_it->second);
  }
  // Payload types are scoped to a media section. A video preference must not
  // remove a custom audio rtpmap/fmtp that happens to use the same number.
  size_t pos = 0;
  while ((pos = cur_sdp.find("m=video ", pos)) != std::string::npos) {
    if (pos != 0 && cur_sdp[pos - 1] != '\n') {
      ++pos;
      continue;
    }
    size_t next = cur_sdp.find("\nm=", pos);
    size_t length = next == std::string::npos ? cur_sdp.size() - pos : next + 1 - pos;
    auto section = SetPreferCodecs(cur_sdp.substr(pos, length), codec_names, false, qos_mode);
    cur_sdp.replace(pos, length, section);
    pos += section.size();
  }
  return cur_sdp;
}

std::string SdpUtils::SetStartVideoBandwidth(const std::string& sdp,
                                             int bandwidth) {
  std::regex reg_red_codec("a=rtpmap:(\\d+) red\\/\\d+[\r]?[\n]?",
                           std::regex_constants::icase);
  std::smatch fmtp_map_match;
  std::string red_codec;
  auto search_result = std::regex_search(sdp, fmtp_map_match, reg_red_codec);
  if (search_result && fmtp_map_match.size() > 0) {
    red_codec = fmtp_map_match[1];
  }

  std::regex reg_video("m=video .*? ([0-9 ]+)[\r]?[\n]?",
                       std::regex_constants::icase);
  search_result = std::regex_search(sdp, fmtp_map_match, reg_video);
  if (!search_result && fmtp_map_match.size() == 0) {
    return sdp;
  }
  std::string str = fmtp_map_match[1];
  int start = 0;
  std::string delim = " ";
  size_t idx = str.find(delim, start);
  std::string ret_str = sdp;
  std::string reg_start_replace = "(a=fmtp:";
  std::string reg_end_replace = ")";
  std::string to_replace =
      "$1 x-google-start-bitrate=" + std::to_string(bandwidth);
  std::string reg_start_insert = "(a=rtpmap:(";
  std::string reg_end_insert = ") .*[\r]?[\n]?)";
  std::string to_insert =
      "$1a=fmtp:$2 x-google-start-bitrate=" + std::to_string(bandwidth) + "\n";
  std::regex reg_fmtp_video;
  std::string sub_str = "";
  while (idx != std::string::npos) {
    sub_str = str.substr(start, idx - start);
    start = idx + delim.size();
    idx = str.find(delim, start);
    if (sub_str.compare(red_codec) == 0) {
      continue;
    }
    reg_fmtp_video.assign(reg_start_replace + sub_str + reg_end_replace,
                          std::regex_constants::icase);
    search_result = std::regex_search(ret_str, fmtp_map_match, reg_fmtp_video);
    if (!search_result && fmtp_map_match.size() == 0) {
      reg_fmtp_video.assign(reg_start_insert + sub_str + reg_end_insert,
                            std::regex_constants::icase);
      ret_str = std::regex_replace(ret_str, reg_fmtp_video, to_insert);
    } else {
      ret_str = std::regex_replace(ret_str, reg_fmtp_video, to_replace);
    }
  }
  sub_str = str.substr(start);
  if (sub_str.compare(red_codec) == 0) {
    return ret_str;
  }
  reg_fmtp_video.assign(reg_start_replace + sub_str + reg_end_replace,
                        std::regex_constants::icase);
  search_result = std::regex_search(ret_str, fmtp_map_match, reg_fmtp_video);
  if (!search_result && fmtp_map_match.size() == 0) {
    reg_fmtp_video.assign(reg_start_insert + sub_str + reg_end_insert,
                          std::regex_constants::icase);
    ret_str = std::regex_replace(ret_str, reg_fmtp_video, to_insert);
  } else {
    ret_str = std::regex_replace(ret_str, reg_fmtp_video, to_replace);
  }
  return ret_str;
}

std::vector<std::string> SdpUtils::GetCodecValues(const std::string& sdp,
    std::string& codec_name,
    bool is_audio) {
  std::vector<std::string> codec_values;
  std::string sdp_current(sdp);
  std::regex reg_rtp_map(
      "a=rtpmap:(\\d+) " + codec_name + "\\/\\d+(?=[\r]?[\n]?)",
      std::regex_constants::icase);
  std::smatch rtp_map_match;
  while (std::regex_search(sdp_current, rtp_map_match, reg_rtp_map)) {
    codec_values.push_back(rtp_map_match[1]);
    sdp_current = rtp_map_match.suffix();
  }
  return codec_values;
}
// Remove non-prefer codecs out of the list. Keeping red and ulpfec,
// assuming the binding to original codec is out-of-bound.
// Keeping corresponding rtx payloads. Reorder m-line according to
// the reverse order of input codec names.
// TODO: unify to std::regex impl for Linux builds.
std::string SdpUtils::SetPreferCodecs(const std::string& sdp,
    std::vector<std::string>& codec_names,
    bool is_audio, bool qos_mode) {
  // Search all rtx maps in the sdp.
  std::regex reg_fmtp_apt(
      "a=fmtp:(\\d+) apt=(\\d+)(?=[\r]?[\n]?)",
      std::regex_constants::icase);
  std::smatch rtx_map_match;
  // Key is the rtx payload type, value is the original payload type.
  std::unordered_map<std::string, std::string> rtx_maps;
  std::string current_sdp = sdp;
  while (std::regex_search(current_sdp, rtx_map_match, reg_fmtp_apt)) {
    rtx_maps.insert({ rtx_map_match.str(1), rtx_map_match.str(2) });
    current_sdp = rtx_map_match.suffix();
  }
  std::vector<std::string> kept_codec_values;
  if (!is_audio && codec_names.size() > 0) {
    // Get red and ulpfec payload type if any.
    bool has_red = false, has_ulpfec = false, has_flexfec = false;
    std::regex reg_red_map(
        "a=rtpmap:(\\d+) red\\/\\d+(?=[\r]?[\n]?)",
        std::regex_constants::icase);
    std::smatch red_map_match;
    std::string red_codec_value;
    auto search_result = std::regex_search(sdp, red_map_match, reg_red_map);
    if (search_result && red_map_match.size() != 0) {
      red_codec_value = red_map_match[1];
      has_red = true;
    }
    std::regex reg_ulpfec_map(
        "a=rtpmap:(\\d+) ulpfec\\/\\d+(?=[\r]?[\n]?)",
        std::regex_constants::icase);
    std::smatch ulpfec_map_match;
    std::string ulpfec_codec_value;
    search_result = std::regex_search(sdp, ulpfec_map_match, reg_ulpfec_map);
    if (search_result && ulpfec_map_match.size() != 0) {
      ulpfec_codec_value = ulpfec_map_match[1];
      has_ulpfec = true;
    }
    std::regex reg_flexfec_map(
        "a=rtpmap:(\\d+) flexfec-03\\/\\d+(?=[\r]?[\n]?)",
        std::regex_constants::icase);
    std::smatch flexfec_map_match;
    std::string flexfec_codec_value;
    search_result = std::regex_search(sdp, flexfec_map_match, reg_flexfec_map);
    if (search_result && flexfec_map_match.size() != 0) {
      flexfec_codec_value = flexfec_map_match[1];
      has_flexfec = true;
    }
    if (has_red) {
      kept_codec_values.push_back(red_codec_value);
      for (auto& rtx_value : rtx_maps) {
        if (rtx_value.second == red_codec_value) {
            kept_codec_values.push_back(rtx_value.first);
        }
      }
    }
    if (has_ulpfec) {
      kept_codec_values.push_back(ulpfec_codec_value);
      for (auto& rtx_value : rtx_maps) {
        if (rtx_value.second == ulpfec_codec_value) {
            kept_codec_values.push_back(rtx_value.first);
        }
      }
    }
    if (has_flexfec) {
      // flex-fec does not involve rtx so we don't search its rtx association.
      kept_codec_values.push_back(flexfec_codec_value);
    }
  }
  for (auto& codec_name : codec_names) {
    std::vector<std::string> codec_values = GetCodecValues(sdp, codec_name, is_audio);
    for (auto& value : codec_values) {
      // Input codec names are in reverse order, so the highest priortiy will be
      // placed at the beginning.
      kept_codec_values.insert(kept_codec_values.begin(), value);
      for (auto& rtx_value : rtx_maps) {
        if (rtx_value.second == value) {
          kept_codec_values.push_back(rtx_value.first);
        }
      }
    }
  }
  std::string media_type;
  media_type = is_audio ? "audio" : "video";
  std::regex reg_m_line("m=" + media_type + ".*(?=[\r]?[\n]?)");
  std::smatch m_line_match;
  auto search_result = std::regex_search(sdp, m_line_match, reg_m_line);
  if (!search_result || m_line_match.size() == 0) {
    RTC_LOG(LS_WARNING) << "M-line is not found. SDP: " << sdp;
    return sdp;
  }
  // Split m_line into vector and put preferred codec in the first place.
  std::vector<std::string> m_line_vector;
  std::string before_strip;
  // Handle each m_line separately because some of them may be inactive with
  // port 0.
  for (size_t m_line_index = 0; m_line_index < m_line_match.size();
       m_line_index += 1) {
    std::string m_line(m_line_match[m_line_index]);
    std::stringstream original_m_line_stream(m_line);
    std::string item;
    while (std::getline(original_m_line_stream, item, ' ')) {
      m_line_vector.push_back(item);
    }
    if (m_line_vector.size() < 3) {
      RTC_LOG(LS_WARNING) << "Wrong SDP format description: " << m_line;
      return sdp;
    }
    if (m_line_vector[1] == "0") {
      RTC_LOG(LS_WARNING) << "Ignore rejected section: " << m_line;
      return sdp;
    }
    std::stringstream m_line_stream;
    for (int i = 0; i < 3; i++) {
      if (i < 2)
        m_line_stream << m_line_vector[i] << " ";
      else
        m_line_stream << m_line_vector[i];
    }
    for (auto& codec_value : kept_codec_values) {
      m_line_stream << " " << codec_value;
    }
    RTC_LOG(LS_INFO) << "New m-line: " << m_line_stream.str();
    std::regex reg_m_line_with_port("m=" + media_type + " " + m_line_vector[1] +
                                    ".*(?=[\r]?[\n]?)");
    before_strip =
        std::regex_replace(sdp, reg_m_line_with_port, m_line_stream.str());
  }
  std::string after_strip = before_strip;
  // Remove all a=fmtp:xx, a=rtpmap:xx and a=rtcp-fb:xx where xx is not in m-line,
  // this includes the a=fmtp:xx apt:yy lines for rtx.
  for (size_t i = 3, m_line_vector_size = m_line_vector.size(); i < m_line_vector_size; i++) {
    if (std::find(kept_codec_values.begin(), kept_codec_values.end(),
      m_line_vector[i]) == kept_codec_values.end()) {
      std::string codec_value = m_line_vector[i];
      std::regex reg_rtp_xx_map(
          "a=rtpmap:" + codec_value + " .*\\r\\n",
          std::regex_constants::icase);
      after_strip = std::regex_replace(before_strip, reg_rtp_xx_map, "");
      before_strip = after_strip;
      std::regex reg_fmtp_xx_map(
          "a=fmtp:" + codec_value + " .*\\r\\n",
          std::regex_constants::icase);
      after_strip = std::regex_replace(before_strip, reg_fmtp_xx_map, "");
      before_strip = after_strip;
      std::regex reg_rtcp_map(
          "a=rtcp-fb:" + codec_value + " .*\\r\\n",
          std::regex_constants::icase);
      after_strip = std::regex_replace(before_strip, reg_rtcp_map, "");
      before_strip = after_strip;
    }
  }
  return after_strip;
}
}
}
