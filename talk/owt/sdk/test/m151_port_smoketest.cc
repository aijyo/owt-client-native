// Copyright (C) <2026>
//
// SPDX-License-Identifier: Apache-2.0
//
#include <cstdint>
#include <string>
#include <vector>

#include "talk/owt/sdk/base/h264/prefix_parser.h"
#include "talk/owt/sdk/base/mediautils.h"
#include "talk/owt/sdk/base/stringutils.h"
#include "talk/owt/sdk/base/sysinfo.h"
#include "talk/owt/sdk/include/cpp/owt/base/globalconfiguration.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace owt {
namespace base {

TEST(M151PortTest, ReportsWebRtcRuntimeVersion) {
  const auto info = SysInfo::GetInstance();
  EXPECT_EQ("WebRTC", info.runtime.name);
  EXPECT_EQ("151", info.runtime.version);
}

TEST(M151PortTest, H264TemporalLayersReadsGlobalConfiguration) {
  // Before the port this value was written into an "OWT-H264TemporalLayers"
  // field trial string and parsed back out. The global field trial API is gone
  // in M151, so the setter must now be observable directly.
  GlobalConfiguration::SetH264EncoderTemporalLayers(3);
  std::optional<unsigned int> layers = MediaUtils::GetH264TemporalLayers();
  ASSERT_TRUE(layers.has_value());
  EXPECT_EQ(3u, *layers);

  // GlobalConfiguration is process-global static state; restore the default so
  // this test cannot influence others.
  GlobalConfiguration::SetH264EncoderTemporalLayers(1);
}

TEST(M151PortTest, H264TemporalLayersOutOfRangeIsIgnoredBySetter) {
  GlobalConfiguration::SetH264EncoderTemporalLayers(2);
  ASSERT_EQ(2u, MediaUtils::GetH264TemporalLayers().value_or(0));

  GlobalConfiguration::SetH264EncoderTemporalLayers(99);
  EXPECT_EQ(2u, MediaUtils::GetH264TemporalLayers().value_or(0))
      << "setter must ignore >4 and leave the previous value";

  GlobalConfiguration::SetH264EncoderTemporalLayers(0);
  EXPECT_EQ(2u, MediaUtils::GetH264TemporalLayers().value_or(0))
      << "setter must ignore <1 and leave the previous value";

  // Both ends of the valid range are accepted.
  GlobalConfiguration::SetH264EncoderTemporalLayers(1);
  EXPECT_EQ(1u, MediaUtils::GetH264TemporalLayers().value_or(0));
  GlobalConfiguration::SetH264EncoderTemporalLayers(4);
  EXPECT_EQ(4u, MediaUtils::GetH264TemporalLayers().value_or(0));

  // Restore the default; GlobalConfiguration is process-global static state, so
  // leaving it modified would make test order significant.
  GlobalConfiguration::SetH264EncoderTemporalLayers(1);
}

TEST(M151PortTest, PrefixParserReadsSvcFields) {
  const uint8_t prefix[] = {0xc5, 0x80, 0x60};
  const auto state = PrefixParser::ParsePrefix(prefix, sizeof(prefix));
  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(1u, state->idr_flag);
  EXPECT_EQ(5u, state->priority_id);
  EXPECT_EQ(3u, state->temporal_id);
}

TEST(M151PortTest, PrefixParserRequiresCompleteSvcExtension) {
  const uint8_t without_extension[] = {0};
  EXPECT_FALSE(PrefixParser::ParsePrefix(without_extension,
                                         sizeof(without_extension)));
  const uint8_t truncated[] = {0xc5};
  EXPECT_FALSE(PrefixParser::ParsePrefix(truncated, sizeof(truncated)));
}

TEST(M151PortTest, GetH264TemporalInfoHandlesBufferWithoutPrefixNal) {
  // An Annex-B IDR slice with no prefix NAL: no frame marking information, so
  // GetH264TemporalInfo must report false and leave the outputs alone.
  std::vector<uint8_t> annexb = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84};
  int temporal_id = -1;
  int priority_id = -1;
  bool is_idr = false;
  bool found = MediaUtils::GetH264TemporalInfo(
      annexb.data(), annexb.size(), temporal_id, priority_id, is_idr);
  EXPECT_FALSE(found);
}

// --- StringUtils base64, now on M151's free functions.

TEST(M151PortTest, Base64RoundTrip) {
  // "OWT" -> "T1dU". Decode must recover it through the optional-returning
  // webrtc::Base64Decode that StringUtils now wraps.
  std::string decoded;
  ASSERT_TRUE(StringUtils::Base64Decode("T1dU", &decoded));
  EXPECT_EQ("OWT", decoded);
}

TEST(M151PortTest, Base64DecodeRejectsMalformedInput) {
  // The old rtc::Base64::Decode(DO_STRICT) returned false here; the optional
  // wrapper must preserve that rather than yielding a partial string.
  std::string decoded = "untouched";
  EXPECT_FALSE(StringUtils::Base64Decode("!!!not base64!!!", &decoded));
  EXPECT_EQ("untouched", decoded);
}

TEST(M151PortTest, Base64DecodeRejectsNullOutput) {
  EXPECT_FALSE(StringUtils::Base64Decode("T1dU", nullptr));
}

TEST(M151PortTest, IsBase64EncodedStringMatchesRfc4648Alphabet) {
  // IsBase64Char is gone from WebRTC; the replacement is a local alphabet test.
  // It is intentionally only a character check -- callers use it as a cheap
  // guard before the real decode, so it must NOT also validate padding/length.
  EXPECT_TRUE(StringUtils::IsBase64EncodedString("T1dU"));
  EXPECT_TRUE(StringUtils::IsBase64EncodedString("abcXYZ0189+/="));
  EXPECT_TRUE(StringUtils::IsBase64EncodedString(""));
  // A single stray character is enough to reject.
  EXPECT_FALSE(StringUtils::IsBase64EncodedString("T1dU!"));
  EXPECT_FALSE(StringUtils::IsBase64EncodedString("has space"));
  // Deliberately accepted even though strict decoding would fail on the length:
  // the guard is weaker than the decode, by design.
  EXPECT_TRUE(StringUtils::IsBase64EncodedString("T1d"));
}

}  // namespace base
}  // namespace owt
