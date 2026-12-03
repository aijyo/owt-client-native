// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_AUDIOCAPTUREBRANCH_H_
#define OWT_BASE_AUDIOCAPTUREBRANCH_H_

#include <memory>

#include "owt/base/audioframeprocessorinterface.h"
#include "webrtc/api/audio/track_audio_processing.h"
#include "webrtc/api/environment/environment.h"

namespace owt {
namespace base {
// Creates one independent APM for a local microphone source at attachment.
// All publications of that source share the same capture and render history.
std::shared_ptr<webrtc::TrackCaptureBranch> CreateAudioCaptureBranch(
    const webrtc::Environment& env,
    std::shared_ptr<AudioFrameProcessorInterface> processor);
}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_AUDIOCAPTUREBRANCH_H_
