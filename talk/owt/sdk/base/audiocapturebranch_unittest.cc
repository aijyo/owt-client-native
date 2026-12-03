// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/audiocapturebranch.h"

#include <algorithm>
#include <array>
#include <random>

#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/audio/audio_frame.h"
#include "webrtc/api/audio/audio_processing.h"
#include "webrtc/api/environment/environment_factory.h"

namespace owt {
namespace base {
namespace {
using Config = webrtc::AudioProcessing::Config;
constexpr int kRate = 16000;
constexpr size_t kFrames = kRate / 100;

class AddSampleValue final : public AudioFrameProcessorInterface {
 public:
  explicit AddSampleValue(int value) : value_(value) {}
  void Process(int16_t* data, int, size_t channels, size_t frames) override {
    input = data[0];
    ++calls;
    for (size_t i = 0; i < channels * frames; ++i)
      data[i] += value_;
  }
  int16_t input = 0;
  size_t calls = 0;

 private:
  const int value_;
};

void Fill(webrtc::AudioFrame& frame, int16_t value) {
  frame.SetSampleRateAndChannelSize(kRate);
  frame.num_channels_ = 1;
  std::fill_n(frame.mutable_data(), kFrames, value);
}

TEST(AudioCaptureBranch, EditsOnlyItsSourceBeforeTheEffectiveApmGain) {
  auto env = webrtc::CreateEnvironment();
  auto add = std::make_shared<AddSampleValue>(100);
  auto branch = CreateAudioCaptureBranch(env, add);
  ASSERT_TRUE(branch);
  webrtc::AudioFrame device;
  Fill(device, 200);
  webrtc::AudioFrame copy;
  copy.CopyFrom(device);
  auto config = std::make_shared<Config>();
  config->capture_level_adjustment.enabled = true;
  config->capture_level_adjustment.post_gain_factor = 2.f;
  branch->ProcessCapture(copy, 27, true, config);
  EXPECT_EQ(200, add->input);
  EXPECT_EQ(1u, add->calls);
  EXPECT_EQ(200, device.data()[0]);
  EXPECT_NEAR(600, copy.data()[kFrames - 1], 2);

  // A device change publishes a new effective config, here disabling gain.
  auto updated = std::make_shared<const Config>();
  for (int i = 0; i < 3; ++i) {
    copy.CopyFrom(device);
    branch->ProcessCapture(copy, 12, false, updated);
  }
  EXPECT_NEAR(300, copy.data()[kFrames - 1], 2);
  copy.Mute();
  branch->ProcessCapture(copy, 12, false, updated);
  EXPECT_EQ(4u, add->calls);
  EXPECT_TRUE(copy.muted());
}

TEST(AudioCaptureBranch, ItsEchoCancellerUsesTheDevicePlayoutReference) {
  auto env = webrtc::CreateEnvironment();
  auto with_reference =
      CreateAudioCaptureBranch(env, std::make_shared<AddSampleValue>(0));
  auto without_reference =
      CreateAudioCaptureBranch(env, std::make_shared<AddSampleValue>(0));
  ASSERT_TRUE(with_reference);
  ASSERT_TRUE(without_reference);
  auto config = std::make_shared<Config>();
  config->echo_canceller.enabled = true;
  constexpr size_t kDelayFrames = 4;
  constexpr int kDelayMs = 10 * kDelayFrames;
  std::array<std::array<int16_t, kFrames>, kDelayFrames> echo_history{};
  std::array<int16_t, kFrames> playout{};
  const std::array<int16_t, kFrames> silence{};
  std::mt19937 noise(37);
  webrtc::AudioFrame a, b;
  double echo_with_reference = 0, echo_without_reference = 0;
  for (int block = 0; block < 650; ++block) {
    for (auto& sample : playout)
      sample = static_cast<int16_t>(static_cast<int>(noise() % 24001) - 12000);
    const auto original_playout = playout;
    with_reference->AnalyzeRender(playout.data(), kRate, 1, kFrames);
    without_reference->AnalyzeRender(silence.data(), kRate, 1, kFrames);
    EXPECT_EQ(original_playout, playout);
    auto& delayed = echo_history[block % kDelayFrames];
    Fill(a, 0);
    for (size_t i = 0; i < kFrames; ++i)
      a.mutable_data()[i] = delayed[i] / 2;
    delayed = playout;
    b.CopyFrom(a);
    with_reference->ProcessCapture(a, kDelayMs, false, config);
    without_reference->ProcessCapture(b, kDelayMs, false, config);
    // Compare the converged filters on the same four-frame acoustic delay.
    if (block >= 500) {
      for (size_t i = 0; i < kFrames; ++i) {
        echo_with_reference += static_cast<double>(a.data()[i]) * a.data()[i];
        echo_without_reference +=
            static_cast<double>(b.data()[i]) * b.data()[i];
      }
    }
  }
  ASSERT_GT(echo_without_reference, 0.0);
  EXPECT_LT(echo_with_reference, echo_without_reference / 4.0);
}

}  // namespace
}  // namespace base
}  // namespace owt
