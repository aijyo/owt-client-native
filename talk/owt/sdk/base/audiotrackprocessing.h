// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_AUDIOTRACKPROCESSING_H_
#define OWT_BASE_AUDIOTRACKPROCESSING_H_

#include <map>
#include <memory>

#include "owt/base/audioframeprocessorinterface.h"
#include "webrtc/api/audio/track_audio_processing.h"

namespace owt {
namespace base {

// Owned by a Stream. The WebRTC source holds a weak callback so a receiver
// or publication that outlives its OWT wrapper cannot retain user objects.
class AudioTrackProcessing {
 public:
  ~AudioTrackProcessing();
  std::shared_ptr<webrtc::TrackCaptureBranch> SetCaptureBranch(
      const std::shared_ptr<webrtc::TrackAudioProcessing>& slot,
      std::shared_ptr<webrtc::TrackCaptureBranch> branch);
  std::shared_ptr<webrtc::TrackAudioProcessor> Set(
      const std::shared_ptr<webrtc::TrackAudioProcessing>& slot,
      std::shared_ptr<AudioFrameProcessorInterface> processor);

 private:
  std::map<std::shared_ptr<webrtc::TrackAudioProcessing>,
           std::shared_ptr<webrtc::TrackAudioProcessor>>
      bindings_;
  std::map<std::shared_ptr<webrtc::TrackAudioProcessing>,
           std::shared_ptr<webrtc::TrackCaptureBranch>>
      capture_branches_;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_AUDIOTRACKPROCESSING_H_
