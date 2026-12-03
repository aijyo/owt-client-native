// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_AUDIOPROCESSINGHOOKS_H_
#define OWT_BASE_AUDIOPROCESSINGHOOKS_H_

#include <mutex>
#include "owt/base/audioframeprocessorinterface.h"
#include "webrtc/api/audio/audio_processing.h"
#include "webrtc/api/environment/environment.h"

namespace owt {
namespace base {

// Each registry belongs to a factory configuration. The process-wide OWT
// factory snapshots its registry once, before device callbacks can start.
class AudioProcessingHookRegistry {
 public:
  bool Set(const AudioProcessingHooks& hooks);
  bool SupportsCaptureBranch() const;
  webrtc::scoped_refptr<webrtc::AudioProcessing> CreateAudioProcessing(
      const webrtc::Environment& env);

 private:
  mutable std::mutex mutex_;
  AudioProcessingHooks hooks_;
  bool frozen_ = false;
};

AudioProcessingHookRegistry& GetAudioProcessingHookRegistry();

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_AUDIOPROCESSINGHOOKS_H_
