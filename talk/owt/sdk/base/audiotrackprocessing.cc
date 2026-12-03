// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/audiotrackprocessing.h"

#include <utility>

#include "webrtc/api/audio/audio_frame.h"

namespace owt {
namespace base {
namespace {
class AudioTrackProcessorAdapter final : public webrtc::TrackAudioProcessor {
 public:
  explicit AudioTrackProcessorAdapter(
      std::shared_ptr<AudioFrameProcessorInterface> processor)
      : processor_(std::move(processor)) {}

  void Process(webrtc::AudioFrame& frame) override {
    if (!frame.muted() && frame.samples_per_channel_ && frame.num_channels_) {
      processor_->Process(frame.mutable_data(), frame.sample_rate_hz_,
                          frame.num_channels_, frame.samples_per_channel_);
    }
  }

 private:
  const std::shared_ptr<AudioFrameProcessorInterface> processor_;
};
}  // namespace

AudioTrackProcessing::~AudioTrackProcessing() {
  for (const auto& binding : capture_branches_)
    binding.first->ClearCaptureBranchIf(binding.second.get());
  for (const auto& binding : bindings_)
    binding.first->ClearIf(binding.second.get());
}

std::shared_ptr<webrtc::TrackCaptureBranch>
AudioTrackProcessing::SetCaptureBranch(
    const std::shared_ptr<webrtc::TrackAudioProcessing>& slot,
    std::shared_ptr<webrtc::TrackCaptureBranch> branch) {
  std::shared_ptr<webrtc::TrackCaptureBranch> previous;
  auto it = capture_branches_.find(slot);
  if (it != capture_branches_.end()) {
    previous = std::move(it->second);
    capture_branches_.erase(it);
  }
  if (branch) {
    capture_branches_.emplace(slot, branch);
    slot->SetCaptureBranch(branch);
  } else if (previous) {
    slot->ClearCaptureBranchIf(previous.get());
  }
  return previous;
}

std::shared_ptr<webrtc::TrackAudioProcessor> AudioTrackProcessing::Set(
    const std::shared_ptr<webrtc::TrackAudioProcessing>& slot,
    std::shared_ptr<AudioFrameProcessorInterface> processor) {
  std::shared_ptr<webrtc::TrackAudioProcessor> previous;
  auto it = bindings_.find(slot);
  if (it != bindings_.end()) {
    previous = std::move(it->second);
    bindings_.erase(it);
  }
  if (processor) {
    auto adapter =
        std::make_shared<AudioTrackProcessorAdapter>(std::move(processor));
    bindings_.emplace(slot, adapter);
    slot->Set(adapter);
  } else if (previous) {
    slot->ClearIf(previous.get());
  }
  return previous;
}

}  // namespace base
}  // namespace owt
