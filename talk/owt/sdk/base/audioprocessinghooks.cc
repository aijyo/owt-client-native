// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/audioprocessinghooks.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "webrtc/api/audio/audio_frame.h"
#include "webrtc/api/audio/builtin_audio_processing_builder.h"

namespace owt {
namespace base {
namespace {

void Process(const std::shared_ptr<AudioFrameProcessorInterface>& processor,
             webrtc::AudioFrame& frame) {
  if (processor) {
    processor->Process(frame.mutable_data(), frame.sample_rate_hz(),
                       frame.num_channels(), frame.samples_per_channel());
  }
}

class NativeAudioHooks final
    : public webrtc::AudioProcessing::NativeAudioHooks {
 public:
  explicit NativeAudioHooks(AudioProcessingHooks hooks)
      : hooks_(std::move(hooks)) {}

  bool ReplacesEchoCanceller() const override {
    return hooks_.echo_canceller != nullptr;
  }

  void BeforeCaptureProcessing(webrtc::AudioFrame& frame,
                               uint32_t delay_ms) override {
    Process(hooks_.capture_pre_apm, frame);
    if (hooks_.echo_canceller) {
      const auto delay =
          std::min<uint32_t>(delay_ms, std::numeric_limits<int>::max());
      hooks_.echo_canceller->ProcessCapture(
          frame.mutable_data(), frame.sample_rate_hz(), frame.num_channels(),
          frame.samples_per_channel(), static_cast<int>(delay));
    }
  }

  void AfterCaptureProcessing(webrtc::AudioFrame& frame) override {
    Process(hooks_.capture_post_apm, frame);
  }

  void ProcessMixedPlayout(webrtc::AudioFrame& frame) override {
    Process(hooks_.mixed_playout, frame);
  }

  void AnalyzePlayout(const int16_t* data,
                      int rate,
                      size_t channels,
                      size_t frames) override {
    if (hooks_.echo_canceller)
      hooks_.echo_canceller->AnalyzeRender(data, rate, channels, frames);
  }

 private:
  const AudioProcessingHooks hooks_;
};

}  // namespace

bool AudioProcessingHookRegistry::Set(const AudioProcessingHooks& hooks) {
  AudioProcessingHooks replacement = hooks;
  {
    std::lock_guard lock(mutex_);
    if (frozen_)
      return false;
    // Release user objects after unlocking; their destructors may call the SDK.
    std::swap(hooks_, replacement);
  }
  return true;
}

webrtc::scoped_refptr<webrtc::AudioProcessing>
AudioProcessingHookRegistry::CreateAudioProcessing(
    const webrtc::Environment& env) {
  AudioProcessingHooks hooks;
  {
    std::lock_guard lock(mutex_);
    frozen_ = true;
    hooks = hooks_;
  }
  if (!hooks.capture_pre_apm && !hooks.capture_post_apm &&
      !hooks.mixed_playout && !hooks.echo_canceller)
    return nullptr;  // CreatePeerConnectionFactory selects its native default.
  auto apm = webrtc::BuiltinAudioProcessingBuilder().Build(env);
  apm->SetNativeAudioHooks(
      std::make_unique<NativeAudioHooks>(std::move(hooks)));
  return apm;
}

bool AudioProcessingHookRegistry::SupportsCaptureBranch() const {
  std::lock_guard lock(mutex_);
  return !hooks_.echo_canceller;
}

AudioProcessingHookRegistry& GetAudioProcessingHookRegistry() {
  static AudioProcessingHookRegistry registry;
  return registry;
}

}  // namespace base
}  // namespace owt
