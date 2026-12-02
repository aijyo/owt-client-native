// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/sdputils.h"

#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"
#include "talk/owt/sdk/base/mediautils.h"
#include "webrtc/call/payload_type_picker.h"
#include "webrtc/media/base/codec_comparators.h"
#include "webrtc/pc/session_description.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace owt {
namespace base {
namespace {

const CustomizedAudioCodecRegistry kBuiltinOnly;

webrtc::AudioContentDescription AudioSection() {
  webrtc::AudioContentDescription audio;
  auto opus = webrtc::CreateAudioCodec(111, "opus", 48000, 2);
  opus.params["useinbandfec"] = "1";
  auto neural = webrtc::CreateAudioCodec(99, "OWT-Test-Audio", 48000, 1);
  neural.params["model"] = "v1";
  auto alternate = neural;
  alternate.id = 100;
  alternate.params["model"] = "v2";
  audio.set_codecs({opus, neural, alternate});
  return audio;
}

TEST(AudioFormatSignaling, UsesNegotiatedPtAndCustomFmtpOnOneAudioTrack) {
  auto external = AudioSection();
  auto microphone = AudioSection();
  AudioCodecFormat source{"owt-test-audio", 48000, 1, {{"MODEL", "v2"}}};
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(external, {}, &source, false, kBuiltinOnly));
  ASSERT_EQ(external.codecs().size(), 1u);
  EXPECT_EQ(external.codecs().front().id, 100);
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(microphone, {}, nullptr, false, kBuiltinOnly));
  EXPECT_EQ(microphone.codecs().front().name, "opus");
}

TEST(AudioFormatSignaling, RejectsIncompatibleEncodedSourceWithoutSubstitution) {
  auto remote = AudioSection();
  AudioCodecFormat source{"OWT-Test-Audio", 48000, 1, {{"model", "v3"}}};
  EXPECT_FALSE(SdpUtils::SelectAudioFormats(remote, {}, &source, true, kBuiltinOnly));
  source = {"OWT-Test-Audio", 24000, 1, {{"model", "v1"}}};
  EXPECT_FALSE(SdpUtils::SelectAudioFormats(remote, {}, &source, false, kBuiltinOnly));
}

TEST(AudioFormatSignaling, CanOrderNamedFormatsAndLegacyFallbacks) {
  auto audio = AudioSection();
  std::vector<AudioEncodingParameters> preferences{
      {AudioCodecParameters(AudioCodecFormat{"OWT-Test-Audio", 48000, 1, {{"model", "v2"}}}), 0},
      {AudioCodecParameters(AudioCodec::kOpus, 2, 48000), 0}};
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(audio, preferences, nullptr, false, kBuiltinOnly));
  ASSERT_EQ(audio.codecs().size(), 2u);
  EXPECT_EQ(audio.codecs()[0].id, 100);
  EXPECT_EQ(audio.codecs()[1].id, 111);
}

TEST(AudioFormatSignaling, NativeNegotiationAssignsDifferentPayloadTypesToWireProfiles) {
  webrtc::PayloadTypePicker picker;
  auto first = webrtc::CreateAudioCodec(webrtc::PayloadType::NotSet(), "SNAC", 48000, 1);
  first.params["model"] = "v1";
  auto other = first;
  other.params["model"] = "v2";
  auto equivalent = first;
  equivalent.params.clear();
  equivalent.params["MODEL"] = "v1";
  equivalent.params["minptime"] = "10";
  auto pt1 = picker.SuggestMapping(first, nullptr);
  auto pt2 = picker.SuggestMapping(other, nullptr);
  auto pt3 = picker.SuggestMapping(equivalent, nullptr);
  ASSERT_TRUE(pt1.ok() && pt2.ok() && pt3.ok());
  EXPECT_NE(pt1.value(), pt2.value());
  EXPECT_EQ(pt1.value(), pt3.value());
  EXPECT_FALSE(webrtc::MatchesWithCodecRules(first, other));
  EXPECT_TRUE(webrtc::MatchesWithCodecRules(first, equivalent));
  auto opus = webrtc::CreateAudioCodec(111, "opus", 48000, 2);
  auto opus_with_fec = opus;
  opus_with_fec.params["useinbandfec"] = "1";
  EXPECT_TRUE(webrtc::MatchesWithCodecRules(opus, opus_with_fec));
}

TEST(AudioFormatSignaling, AcceptsOptionalBuiltinParametersAndUnknownRoomName) {
  auto audio = AudioSection();
  AudioCodecFormat opus{"Opus", 48000, 2, {}};
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(audio, {}, &opus, false, kBuiltinOnly));
  ASSERT_EQ(audio.codecs().size(), 1u);
  EXPECT_EQ(audio.codecs().front().id, 111);
  EXPECT_EQ(MediaUtils::GetAudioCodecFromString("SNAC"), AudioCodec::kUnknown);
  EXPECT_EQ(MediaUtils::GetAudioCodecFromString("OPUS"), AudioCodec::kOpus);
}

TEST(AudioFormatSignaling, VideoPreferencesPreserveAudioWithIdenticalPt) {
  const std::string sdp =
      "m=audio 9 UDP/TLS/RTP/SAVPF 99\r\n"
      "a=rtpmap:99 SNAC/48000\r\na=fmtp:99 model=v1\r\n"
      "m=video 9 UDP/TLS/RTP/SAVPF 98 99\r\n"
      "a=rtpmap:98 VP8/90000\r\na=rtpmap:99 VP9/90000\r\n";
  std::vector<VideoCodec> video{VideoCodec::kVp8};
  auto result = SdpUtils::SetPreferVideoCodecs(sdp, video);
  EXPECT_NE(result.find("a=rtpmap:99 SNAC/48000\r\na=fmtp:99 model=v1"), std::string::npos);
  EXPECT_EQ(result.find("VP9/90000"), std::string::npos);
}

TEST(AudioFormatSignaling, PassiveProfilesAreAvailableOnlyToAnEncodedSender) {
  CustomizedAudioCodecRegistry registry;
  AudioCodecSettings settings;
  settings.format = {"OWT-Test-Audio", 48000, 1, {{"model", "v2"}}};
  settings.bitrate_bps = 24000;
  ASSERT_TRUE(registry.RegisterEncodedFormat(settings));
  auto audio = AudioSection();
  audio.set_direction(webrtc::RtpTransceiverDirection::kSendOnly);
  auto microphone = audio;
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(microphone, {}, nullptr, false, registry));
  ASSERT_EQ(microphone.codecs().size(), 1u);
  EXPECT_EQ(microphone.codecs().front().name, "opus");
  auto forced = audio;
  const std::vector<AudioEncodingParameters> preferences{
      {AudioCodecParameters(settings.format), 0}};
  EXPECT_FALSE(SdpUtils::SelectAudioFormats(forced, preferences, nullptr, false, registry));
  ASSERT_TRUE(SdpUtils::SelectAudioFormats(audio, {}, &settings.format, false, registry));
  ASSERT_EQ(audio.codecs().size(), 1u);
  EXPECT_EQ(audio.codecs().front().id, 100);
}

}  // namespace
}  // namespace base
}  // namespace owt
