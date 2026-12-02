// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/encodedaudiosource.h"
#include "owt/base/encodedaudiostreamprovider.h"

#include <vector>

#include "api/make_ref_counted.h"
#include "audio/channel_send_frame_transformer_delegate.h"
#include "rtc_base/thread.h"
#include "test/gtest.h"

namespace owt {
namespace base {
namespace {

class TestAudioSink : public webrtc::AudioTrackSinkInterface {
 public:
  bool OnEncodedAudio(const webrtc::SdpAudioFormat& format,
                      std::span<const uint8_t> payload,
                      uint32_t timestamp, uint32_t duration) override {
    EXPECT_EQ("opus", format.name);
    EXPECT_EQ(48000, format.clockrate_hz);
    EXPECT_EQ(2u, format.num_channels);
    if (!accept)
      return false;
    bytes.assign(payload.begin(), payload.end());
    timestamps.push_back(timestamp);
    last_duration = duration;
    return true;
  }
  bool accept = true;
  std::vector<uint8_t> bytes;
  std::vector<uint32_t> timestamps;
  uint32_t last_duration = 0;
};

class HoldingAudioTransformer : public webrtc::FrameTransformerInterface {
 public:
  void RegisterTransformedFrameCallback(
      webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback) override {
    callback_ = std::move(callback);
  }
  void UnregisterTransformedFrameCallback() override { callback_ = nullptr; }
  void Transform(std::unique_ptr<webrtc::TransformableFrameInterface> frame) override {
    held_ = std::move(frame);
  }
  void ReturnClone() {
    auto* audio = static_cast<webrtc::TransformableAudioFrameInterface*>(held_.get());
    callback_->OnTransformedFrame(webrtc::CloneSenderAudioFrame(audio));
  }

 private:
  webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback_;
  std::unique_ptr<webrtc::TransformableFrameInterface> held_;
};

TEST(EncodedAudioSourceTest, DelayedTransformerChecksOriginalAndCloneBeforeSend) {
  auto worker = webrtc::Thread::Create();
  ASSERT_TRUE(worker->Start());
  auto transformer = webrtc::make_ref_counted<HoldingAudioTransformer>();
  int delivered = 0;
  bool current = true;
  auto delegate = webrtc::make_ref_counted<webrtc::ChannelSendFrameTransformerDelegate>(
      [&](auto...) { return ++delivered; }, transformer, worker.get(),
      [] { return true; });
  delegate->Init();
  const uint8_t payload[] = {42};
  auto submit = [&](std::function<bool(const void*, uint8_t)> check) {
    delegate->Transform(webrtc::AudioFrameType::kAudioFrameSpeech, 111, 960,
                        payload, sizeof(payload), 0, 42, "audio/opus",
                        std::nullopt, {}, std::move(check));
    transformer->ReturnClone();
    worker->BlockingCall([] {});
  };
  auto valid = [&](const void* target, uint8_t pt) {
    return target == delegate.get() && current && pt == 111;
  };
  submit(valid);
  EXPECT_EQ(1, delivered);
  // The same transformed data is still held when the sender is muted or reconfigured.
  current = false;
  transformer->ReturnClone();
  worker->BlockingCall([] {});
  EXPECT_EQ(1, delivered);
  submit({});  // An untagged substitute cannot bypass an external sender's policy.
  EXPECT_EQ(1, delivered);
  delegate->Reset();
}

TEST(EncodedAudioSourceTest, ProviderAcceptsExplicit40MsWithoutCodecPlugin) {
  AudioCodecSettings settings;
  settings.format = {"PCMU", 8000, 1, {}};
  settings.packet_time_ms = 40;
  settings.max_payload_bytes = 320;
  auto provider = EncodedAudioStreamProvider::CreateWithSettings(settings);
  ASSERT_NE(nullptr, provider);
  EXPECT_EQ("PCMU", provider->Format().name);
  EXPECT_FALSE(provider->SendOneFrame(std::vector<uint8_t>(320), 0, 320));
  settings.packet_time_ms = 0;
  EXPECT_FALSE(EncodedAudioStreamProvider::CreateWithSettings(settings));
  settings.packet_time_ms = 40;
  settings.format.parameters["ptime"] = "20";
  EXPECT_FALSE(EncodedAudioStreamProvider::CreateWithSettings(settings));
}

TEST(EncodedAudioSourceTest, SharesPayloadWithinOneSourceAndHonorsDetach) {
  AudioCodecFormat format{"opus", 48000, 2, {}};
  auto source = webrtc::make_ref_counted<EncodedAudioSource>(format, 20, 1200);
  auto separate = webrtc::make_ref_counted<EncodedAudioSource>(format, 20, 1200);
  TestAudioSink first, second, unrelated;
  const std::vector<uint8_t> payload{1, 7, 25};
  EXPECT_FALSE(source->Send(payload, 0, 960));
  source->AddSink(&first);
  source->AddSink(&second);
  separate->AddSink(&unrelated);
  EXPECT_TRUE(source->Send(payload, 100, 960));
  EXPECT_EQ(first.bytes, payload);
  EXPECT_EQ(first.timestamps, (std::vector<uint32_t>{100}));
  EXPECT_EQ(960u, first.last_duration);
  EXPECT_EQ(first.timestamps, second.timestamps);
  EXPECT_TRUE(unrelated.timestamps.empty());
  source->RemoveSink(&second);
  EXPECT_TRUE(source->Send(payload, 1060, 960));
  EXPECT_EQ(1u, second.timestamps.size());
  source->RemoveSink(&first);
  separate->RemoveSink(&unrelated);
}

TEST(EncodedAudioSourceTest, ValidatesDurationAndTimestampAcrossWrapAndRetry) {
  AudioCodecFormat format{"opus", 48000, 2, {}};
  auto source = webrtc::make_ref_counted<EncodedAudioSource>(format, 20, 1200);
  TestAudioSink sink;
  source->AddSink(&sink);
  const std::vector<uint8_t> payload{42};
  const uint32_t start = 0u - 960u;
  EXPECT_FALSE(source->Send({}, start, 960));
  EXPECT_FALSE(source->Send(std::vector<uint8_t>(1201), start, 960));
  EXPECT_FALSE(source->Send(payload, start, 480));
  EXPECT_TRUE(source->Send(payload, start, 960));
  EXPECT_FALSE(source->Send(payload, start + 1, 960));
  sink.accept = false;
  EXPECT_FALSE(source->Send(payload, 0, 960));
  sink.accept = true;
  EXPECT_TRUE(source->Send(payload, 0, 960));
  EXPECT_TRUE(source->Send(payload, 1920, 960));
  EXPECT_FALSE(source->Send(payload, 1920, 960));
  source->RemoveSink(&sink);
}

TEST(EncodedAudioSourceTest, VariablePacketTimeIsBoundedBy120Milliseconds) {
  AudioCodecFormat format{"opus", 48000, 2, {}};
  auto source = webrtc::make_ref_counted<EncodedAudioSource>(format, 0, 1200);
  TestAudioSink sink;
  source->AddSink(&sink);
  EXPECT_FALSE(source->Send({1}, 0, 0));
  EXPECT_FALSE(source->Send({1}, 0, 5761));
  EXPECT_TRUE(source->Send({1}, 0, 120));
  EXPECT_TRUE(source->Send({1}, 120, 5760));
  source->RemoveSink(&sink);
}
}  // namespace
}  // namespace base
}  // namespace owt
