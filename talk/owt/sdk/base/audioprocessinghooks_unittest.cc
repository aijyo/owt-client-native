// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/audioprocessinghooks.h"

#include <algorithm>
#include <array>
#include <functional>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/audio/audio_frame.h"
#include "webrtc/api/audio/track_audio_processing.h"
#include "webrtc/api/environment/environment_factory.h"
#include "webrtc/api/make_ref_counted.h"
#include "webrtc/audio/audio_transport_impl.h"
#include "webrtc/call/audio_sender.h"

namespace owt {
namespace base {
namespace {

class Processor final : public AudioFrameProcessorInterface {
 public:
  using Callback = std::function<void(int16_t*, int, size_t, size_t)>;
  explicit Processor(Callback callback) : callback_(std::move(callback)) {}
  void Process(int16_t* data,
               int rate,
               size_t channels,
               size_t frames) override {
    callback_(data, rate, channels, frames);
  }

 private:
  Callback callback_;
};

class Echo final : public EchoCancellerInterface {
 public:
  void AnalyzeRender(const int16_t* data,
                     int rate,
                     size_t channels,
                     size_t frames) override {
    EXPECT_EQ(48000, rate);
    EXPECT_EQ(2u, channels);
    EXPECT_EQ(480u, frames);
    reference.assign(data, data + channels * frames);
  }

  void ProcessCapture(int16_t* data,
                      int rate,
                      size_t channels,
                      size_t frames,
                      int delay_ms) override {
    EXPECT_EQ(29, delay_ms);
    EXPECT_EQ(16000, rate);
    EXPECT_EQ(1u, channels);
    EXPECT_EQ(160u, frames);
    EXPECT_EQ(110, data[0]);  // capture_pre_apm has already run.
    std::fill_n(data, frames * channels, 200);
  }
  std::vector<int16_t> reference;
};

class Mixer : public webrtc::AudioMixer {
 public:
  bool AddSource(Source*) override { return true; }
  void RemoveSource(Source*) override {}
  void Mix(size_t channels, webrtc::AudioFrame* frame) override {
    frame->SetSampleRateAndChannelSize(16000);
    frame->num_channels_ = channels;
    std::fill_n(frame->mutable_data(), channels * frame->samples_per_channel(),
                10);
  }
};

class Sender final : public webrtc::AudioSender {
 public:
  void SendAudioData(std::unique_ptr<webrtc::AudioFrame> audio) override {
    last = std::move(audio);
  }
  std::unique_ptr<webrtc::AudioFrame> last;
};

TEST(AudioProcessingHooksTest, EmptyConfigurationKeepsTheNativeFactoryDefault) {
  AudioProcessingHookRegistry registry;
  AudioProcessingHooks hooks;
  hooks.echo_canceller = std::make_shared<Echo>();
  EXPECT_TRUE(registry.Set(hooks));
  EXPECT_FALSE(registry.SupportsCaptureBranch());
  EXPECT_TRUE(registry.Set({}));
  EXPECT_TRUE(registry.SupportsCaptureBranch());
  EXPECT_FALSE(registry.CreateAudioProcessing(webrtc::CreateEnvironment()));
  EXPECT_FALSE(registry.Set(hooks));
}

TEST(AudioProcessingHooksTest,
     DeviceTransportWritesBackCaptureAndReferencesTheEditedMix) {
  AudioProcessingHookRegistry registry;
  AudioProcessingHooks hooks;
  auto echo = std::make_shared<Echo>();
  hooks.echo_canceller = echo;
  hooks.capture_pre_apm = std::make_shared<Processor>(
      [](int16_t* data, int rate, size_t channels, size_t frames) {
        EXPECT_EQ(16000, rate);
        EXPECT_EQ(10, data[0]);
        std::fill_n(data, channels * frames, 110);
      });
  int16_t after_apm = 0;
  hooks.capture_post_apm = std::make_shared<Processor>(
      [&](int16_t* data, int, size_t channels, size_t frames) {
        after_apm = data[frames - 1];
        std::fill_n(data, channels * frames, 999);
      });
  hooks.mixed_playout = std::make_shared<Processor>(
      [](int16_t* data, int rate, size_t channels, size_t frames) {
        EXPECT_EQ(16000, rate);
        EXPECT_EQ(2u, channels);
        EXPECT_EQ(10, data[0]);
        for (size_t i = 0; i < frames; ++i) {
          data[2 * i] = 1000;
          data[2 * i + 1] = -1000;
        }
      });
  ASSERT_TRUE(registry.Set(hooks));
  auto apm = registry.CreateAudioProcessing(webrtc::CreateEnvironment());
  ASSERT_TRUE(apm);
  EXPECT_TRUE(apm->native_audio_hooks()->ReplacesEchoCanceller());
  auto config = apm->GetConfig();
  config.capture_level_adjustment.enabled = true;
  config.capture_level_adjustment.post_gain_factor = 2.0f;
  apm->ApplyConfig(config);
  auto mixer = webrtc::make_ref_counted<Mixer>();
  webrtc::AudioTransportImpl transport(mixer.get(), apm.get(), nullptr);
  Sender sender;
  transport.UpdateAudioSenders({&sender}, 16000, 1);

  std::array<int16_t, 960> device{};
  size_t written = 0;
  int64_t elapsed = 0, ntp = 0;
  ASSERT_EQ(0, transport.NeedMorePlayData(480, 4, 2, 48000, device.data(),
                                          written, &elapsed, &ntp));
  EXPECT_EQ(std::vector<int16_t>(device.begin(), device.end()),
            echo->reference);
  EXPECT_NEAR(1000, device[800], 2);
  EXPECT_NEAR(-1000, device[801], 2);

  std::array<int16_t, 160> input;
  input.fill(10);
  uint32_t level = 0;
  ASSERT_EQ(0, transport.RecordedDataIsAvailable(input.data(), 160, 2, 1, 16000,
                                                 29, 0, 0, false, level));
  ASSERT_TRUE(sender.last);
  EXPECT_EQ(999, sender.last->data()[0]);
  EXPECT_NEAR(400, after_apm, 2);  // custom AEC wrote 200, real APM doubled it.
  EXPECT_EQ(10, input[0]);         // The borrowed ADM input remains read-only.
}

class TrackProcessor final : public webrtc::TrackAudioProcessor {
 public:
  explicit TrackProcessor(std::function<void(webrtc::AudioFrame&)> callback)
      : callback_(std::move(callback)) {}
  void Process(webrtc::AudioFrame& frame) override { callback_(frame); }

 private:
  std::function<void(webrtc::AudioFrame&)> callback_;
};

class CaptureBranch final : public webrtc::TrackCaptureBranch {
 public:
  void ProcessCapture(
      webrtc::AudioFrame& frame,
      uint32_t delay,
      bool key,
      const std::shared_ptr<const webrtc::AudioProcessing::Config>& config)
      override {
    ++captures;
    EXPECT_EQ(12, frame.data()[0]);  // Shared capture pre-processing writes 60.
    EXPECT_EQ(16000, frame.sample_rate_hz());
    EXPECT_EQ(41u, delay);
    EXPECT_TRUE(key);
    EXPECT_EQ(1234, frame.absolute_capture_timestamp_ms());
    ASSERT_TRUE(config);
    EXPECT_TRUE(config->noise_suppression.enabled);
    std::fill_n(frame.mutable_data(),
                frame.samples_per_channel() * frame.num_channels(), 80);
  }
  void AnalyzeRender(const int16_t* data,
                     int rate,
                     size_t channels,
                     size_t frames) override {
    ++renders;
    EXPECT_EQ(48000, rate);
    reference.assign(data, data + channels * frames);
  }
  int captures = 0;
  int renders = 0;
  std::vector<int16_t> reference;
};

TEST(AudioProcessingHooksTest,
     EachSourceProcessesItsOwnCopyOnceAcrossPublications) {
  auto branch = std::make_shared<CaptureBranch>();
  int post_calls = 0;
  auto post = std::make_shared<TrackProcessor>([&](webrtc::AudioFrame& frame) {
    ++post_calls;
    EXPECT_EQ(80, frame.data()[0]);
    frame.mutable_data()[0] = 90;
  });
  auto slot = std::make_shared<webrtc::TrackAudioProcessing>();
  slot->SetCaptureBranch(branch);
  slot->Set(post);
  int shared_calls = 0;
  AudioProcessingHookRegistry registry;
  AudioProcessingHooks hooks;
  hooks.capture_pre_apm =
      std::make_shared<Processor>([&](int16_t* data, int, size_t, size_t) {
        ++shared_calls;
        EXPECT_EQ(12, data[0]);
        data[0] = 60;
      });
  ASSERT_TRUE(registry.Set(hooks));
  auto apm = registry.CreateAudioProcessing(webrtc::CreateEnvironment());
  auto mixer = webrtc::make_ref_counted<Mixer>();
  webrtc::AudioTransportImpl transport(mixer.get(), apm.get(), nullptr);
  auto updated = apm->GetConfig();
  updated.noise_suppression.enabled = true;
  transport.SetTrackProcessingConfig(updated);
  Sender one, two, ordinary;
  one.SetTrackAudioProcessing(slot);
  two.SetTrackAudioProcessing(slot);
  ordinary.SetTrackAudioProcessing(
      std::make_shared<webrtc::TrackAudioProcessing>());
  transport.UpdateAudioSenders({&one, &two, &ordinary}, 16000, 1);
  std::array<int16_t, 960> device{};
  size_t written = 0;
  int64_t elapsed = 0, ntp = 0;
  ASSERT_EQ(0, transport.NeedMorePlayData(480, 4, 2, 48000, device.data(),
                                          written, &elapsed, &ntp));
  EXPECT_EQ(1, branch->renders);
  EXPECT_EQ(std::vector<int16_t>(device.begin(), device.end()),
            branch->reference);
  std::array<int16_t, 160> input;
  input.fill(12);
  uint32_t level = 0;
  auto capture = [&] {
    return transport.RecordedDataIsAvailable(input.data(), 160, 2, 1, 16000, 41,
                                             0, 0, true, level, 1234000000);
  };
  ASSERT_EQ(0, capture());
  ASSERT_TRUE(one.last && two.last && ordinary.last);
  EXPECT_EQ(90, one.last->data()[0]);
  EXPECT_EQ(90, two.last->data()[0]);
  EXPECT_EQ(60, ordinary.last->data()[0]);
  EXPECT_EQ(1, branch->captures);
  EXPECT_EQ(1, post_calls);
  EXPECT_EQ(1, shared_calls);

  transport.UpdateAudioSenders({&one, &two}, 16000, 1);
  ASSERT_EQ(0, capture());
  EXPECT_EQ(2, branch->captures);
  EXPECT_EQ(1, shared_calls);  // No ordinary source requires the shared APM.

  auto replacement =
      std::make_shared<TrackProcessor>([&](webrtc::AudioFrame& frame) {
        // Simulate replacement while an application callback owns the old
        // frame.
        frame.mutable_data()[0] = 123;
        one.SetTrackAudioProcessing(nullptr);
        transport.UpdateAudioSenders({&one, &two}, 16000, 1);
      });
  slot->Set(replacement);
  slot->ClearIf(post.get());
  EXPECT_EQ(slot->Get(), replacement);
  one.last.reset();
  two.last.reset();
  ASSERT_EQ(0, capture());
  EXPECT_FALSE(one.last);
  ASSERT_TRUE(two.last);
  EXPECT_EQ(123, two.last->data()[0]);
  slot->ClearCaptureBranchIf(branch.get());
  EXPECT_FALSE(slot->GetCaptureBranch());
  slot->ClearIf(replacement.get());
  EXPECT_FALSE(slot->Get());
}

}  // namespace
}  // namespace base
}  // namespace owt
