// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"

#include <algorithm>
#include <array>
#include <limits>

#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/environment/environment_factory.h"

namespace owt {
namespace base {
namespace {

AudioCodecSettings Settings() {
  AudioCodecSettings s;
  s.format = {"test-audio", 24000, 1, {{"profile", "one"}}};
  s.encoder_sample_rate_hz = 24000;
  s.decoder_sample_rate_hz = 48000;
  s.bitrate_bps = 6000;
  s.max_payload_bytes = 8;
  return s;
}

class TestEncoder final : public AudioEncoderInterface {
 public:
  std::unique_ptr<AudioEncoderInterface> Copy() const override {
    return std::make_unique<TestEncoder>();
  }
  bool InitEncoderContext(const AudioCodecSettings&) override {
    pending_ = false;
    return true;
  }
  AudioEncodeStatus EncodeOneFrame(const int16_t* pcm,
                                   size_t size,
                                   uint32_t,
                                   uint8_t* payload,
                                   size_t capacity,
                                   size_t& bytes) override {
    if (size != 240 || capacity == 0)
      return AudioEncodeStatus::kError;
    pending_ = !pending_;
    if (pending_)
      return AudioEncodeStatus::kNeedMoreInput;
    payload[0] = static_cast<uint8_t>(pcm[0]);
    // Exercise a plugin reporting more bytes than it was given.
    bytes = pcm[0] == -1 ? capacity + 1 : 1;
    return AudioEncodeStatus::kPacket;
  }
  bool SetTargetBitrate(int bitrate) override { return bitrate > 0; }
  void Release() override {}

 private:
  bool pending_ = false;
};

class TestDecoder final : public AudioDecoderInterface {
 public:
  std::unique_ptr<AudioDecoderInterface> Copy() const override {
    return std::make_unique<TestDecoder>();
  }
  bool InitDecodeContext(const AudioCodecSettings&) override { return true; }
  bool OnEncodedFrame(const uint8_t* payload,
                      size_t bytes,
                      int16_t* out,
                      size_t capacity,
                      size_t& samples) override {
    if (bytes != 1)
      return false;
    std::fill_n(out, capacity, payload[0]);
    samples = capacity;
    return true;
  }
  void Release() override {}
};

TEST(CustomizedAudioCodecFactoryTest, CapabilitiesAreDirectionalAndFrozen) {
  CustomizedAudioCodecRegistry registry;
  auto s = Settings();
  EXPECT_TRUE(registry.RegisterEncodedFormat(s));
  EXPECT_TRUE(registry.SetEncoder(s, std::make_unique<TestEncoder>()));
  EXPECT_FALSE(registry.Supports(s.format, false));
  EXPECT_TRUE(registry.SetDecoder(s, std::make_unique<TestDecoder>()));
  EXPECT_FALSE(registry.SetDecoder(s, std::make_unique<TestDecoder>()));
  auto alias = s.format;
  alias.name = "TEST-AUDIO";
  alias.parameters = {{"PROFILE", "one"}, {"minptime", "10"}};
  EXPECT_TRUE(registry.Supports(alias, false));
  alias.parameters["ptime"] = "10";
  EXPECT_FALSE(registry.Supports(alias, false));
  alias.parameters = {{"profile", "two"}};
  EXPECT_FALSE(registry.Supports(alias, true));
  auto factories = registry.CreateFactories();
  EXPECT_TRUE(factories.encoder->QueryAudioEncoder({"opus", 48000, 2}));
  EXPECT_TRUE(factories.decoder->IsSupportedDecoder({"opus", 48000, 2}));
  EXPECT_TRUE(registry.RegisterEncodedFormat(s));
  s.format.name = "late";
  EXPECT_FALSE(registry.RegisterEncodedFormat(s));
  EXPECT_FALSE(registry.SetEncoder(s, std::make_unique<TestEncoder>()));
}

TEST(CustomizedAudioCodecFactoryTest,
     BuiltinOpusRoundTripsWithCustomFormatRegistered) {
  auto builtin = CustomizedAudioCodecRegistry().CreateFactories();
  CustomizedAudioCodecRegistry registry;
  auto settings = Settings();
  ASSERT_TRUE(registry.SetEncoder(settings, std::make_unique<TestEncoder>()));
  ASSERT_TRUE(registry.SetDecoder(settings, std::make_unique<TestDecoder>()));
  auto factories = registry.CreateFactories();
  auto check_order = [&](const auto& original, const auto& combined) {
    ASSERT_EQ(combined.size(), original.size() + 1);
    EXPECT_TRUE(std::equal(original.begin(), original.end(), combined.begin()));
    EXPECT_EQ(combined.back().format.name, settings.format.name);
  };
  check_order(builtin.encoder->GetSupportedEncoders(),
              factories.encoder->GetSupportedEncoders());
  check_order(builtin.decoder->GetSupportedDecoders(),
              factories.decoder->GetSupportedDecoders());

  auto env = webrtc::CreateEnvironment();
  webrtc::SdpAudioFormat opus("opus", 48000, 2,
                              {{"stereo", "0"}, {"ptime", "20"}});
  auto encoder = factories.encoder->Create(env, opus, {.payload_type = 111});
  auto decoder = factories.decoder->Create(env, opus);
  ASSERT_TRUE(encoder);
  ASSERT_TRUE(decoder);
  ASSERT_EQ(encoder->SampleRateHz(), 48000);
  ASSERT_EQ(encoder->NumChannels(), 1u);
  ASSERT_EQ(decoder->SampleRateHz(), 48000);
  ASSERT_EQ(decoder->Channels(), 1u);
  std::array<int16_t, 480> block;
  for (size_t i = 0; i < block.size(); ++i)
    block[i] = (i % 120 < 60) ? 4000 : -4000;
  webrtc::Buffer payload;
  EXPECT_EQ(encoder->Encode(1000, block, &payload).encoded_bytes, 0u);
  const auto info = encoder->Encode(1480, block, &payload);
  EXPECT_EQ(info.encoder_type, webrtc::AudioEncoder::CodecType::kOpus);
  EXPECT_EQ(info.encoded_timestamp, 1000u);
  EXPECT_EQ(info.payload_type, 111);
  ASSERT_GT(payload.size(), 0u);
  EXPECT_EQ(info.encoded_bytes, payload.size());
  std::array<int16_t, 960> decoded{};
  auto speech = webrtc::AudioDecoder::kComfortNoise;
  ASSERT_EQ(decoder->Decode(payload.data(), payload.size(), 48000,
                            sizeof(decoded), decoded.data(), &speech),
            960);
  EXPECT_EQ(speech, webrtc::AudioDecoder::kSpeech);
  EXPECT_TRUE(std::any_of(decoded.begin(), decoded.end(),
                          [](int16_t x) { return x != 0; }));
}

TEST(CustomizedAudioCodecFactoryTest,
     AggregatesTimestampsAndResetsEachInstance) {
  CustomizedAudioCodecRegistry registry;
  auto s = Settings();
  s.min_bitrate_bps = 4000;
  s.max_bitrate_bps = 8000;
  ASSERT_TRUE(registry.SetEncoder(s, std::make_unique<TestEncoder>()));
  auto factory = registry.CreateFactories().encoder;
  auto env = webrtc::CreateEnvironment();
  webrtc::SdpAudioFormat format("TEST-AUDIO", 24000, 1, {{"profile", "one"}});
  auto info = factory->QueryAudioEncoder(format);
  ASSERT_TRUE(info);
  EXPECT_TRUE(info->supports_network_adaption);
  auto first = factory->Create(env, format, {.payload_type = 102});
  auto second = factory->Create(env, format, {.payload_type = 103});
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  std::array<int16_t, 240> pcm{};
  pcm[0] = 77;
  webrtc::Buffer out;
  const uint32_t start = std::numeric_limits<uint32_t>::max() - 119;
  EXPECT_EQ(first->Encode(start, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(second->Encode(0, pcm, &out).encoded_bytes, 0u);
  first->OnReceivedTargetAudioBitrate(12000);
  EXPECT_EQ(first->GetTargetBitrate(), 8000);
  const auto result = first->Encode(start + 240, pcm, &out);
  ASSERT_EQ(result.encoded_bytes, 1u);
  EXPECT_EQ(result.encoded_timestamp, start);
  EXPECT_EQ(result.payload_type, 102);
  EXPECT_EQ(out[0], 77);
  second->Reset();
  EXPECT_EQ(second->Encode(480, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(second->Encode(960, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(second->Encode(1200, pcm, &out).encoded_timestamp, 960u);
  pcm[0] = -1;
  const size_t before = out.size();
  EXPECT_EQ(second->Encode(1440, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(second->Encode(1680, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(out.size(), before);
  pcm[0] = 1;
  EXPECT_EQ(second->Encode(1920, pcm, &out).encoded_bytes, 0u);
  EXPECT_EQ(second->Encode(2160, pcm, &out).encoded_timestamp, 1920u);
  EXPECT_EQ(first->GetTargetBitrate(), 8000);
}

TEST(CustomizedAudioCodecFactoryTest,
     EncodedSourceCanReuseDifferentPacketTimes) {
  CustomizedAudioCodecRegistry registry;
  auto s = Settings();
  s.packet_time_ms = 40;
  ASSERT_TRUE(registry.SetEncoder(s, std::make_unique<TestEncoder>()));
  AudioCodecSettings source;
  source.format = s.format;
  int duration = -1;
  EXPECT_TRUE(registry.RegisterEncodedFormat(source, &duration));
  EXPECT_EQ(duration, 40);
  EXPECT_FALSE(registry.RegisterEncodedFormat(source, &duration, true));
  EXPECT_TRUE(registry.CanEncodePcm(source.format));
  source.format = {"opus", 48000, 2, {}};
  EXPECT_TRUE(registry.RegisterEncodedFormat(source, &duration));
  EXPECT_EQ(duration, 0);
  EXPECT_TRUE(registry.CanEncodePcm(source.format));
  source.format = {"passive", 8000, 1, {{"ptime", "10"}}};
  EXPECT_FALSE(registry.RegisterEncodedFormat(source, &duration, true));
  EXPECT_FALSE(registry.Supports(source.format, true));
  EXPECT_TRUE(registry.RegisterEncodedFormat(source, &duration));
  EXPECT_EQ(duration, 10);
  EXPECT_FALSE(registry.CanEncodePcm(source.format));
  auto factories = registry.CreateFactories();
  EXPECT_TRUE(factories.encoder->QueryAudioEncoder(
      {"passive", 8000, 1, {{"ptime", "10"}}}));
  EXPECT_FALSE(factories.decoder->IsSupportedDecoder({"passive", 8000, 1}));
  source.format.parameters["ptime"] = "20";
  EXPECT_FALSE(registry.RegisterEncodedFormat(source, &duration));
}

TEST(CustomizedAudioCodecFactoryTest, DecodesAtNetEqRateWithinOutputCapacity) {
  CustomizedAudioCodecRegistry registry;
  auto s = Settings();
  s.decoder_sample_rate_hz = 24000;
  EXPECT_FALSE(registry.SetDecoder(s, std::make_unique<TestDecoder>()));
  s.decoder_sample_rate_hz = 48000;
  ASSERT_TRUE(registry.SetDecoder(s, std::make_unique<TestDecoder>()));
  auto factory = registry.CreateFactories().decoder;
  auto decoder =
      factory->Create(webrtc::CreateEnvironment(),
                      {"test-audio", 24000, 1, {{"profile", "one"}}});
  ASSERT_TRUE(decoder);
  std::array<int16_t, 960> pcm{};
  const uint8_t payload[] = {42};
  auto speech = webrtc::AudioDecoder::kSpeech;
  EXPECT_EQ(decoder->PacketDuration(payload, 1), 960);
  EXPECT_EQ(
      decoder->Decode(payload, 1, 48000, sizeof(pcm) - 2, pcm.data(), &speech),
      -1);
  EXPECT_EQ(decoder->DecodeRedundant(payload, 1, 48000, sizeof(pcm) - 2,
                                     pcm.data(), &speech),
            -1);
  EXPECT_EQ(
      decoder->Decode(payload, 1, 48000, sizeof(pcm), pcm.data(), &speech),
      960);
  EXPECT_EQ(pcm.back(), 42);
  EXPECT_EQ(decoder->PacketDuration(payload, s.max_payload_bytes + 1), -1);
}

}  // namespace
}  // namespace base
}  // namespace owt
