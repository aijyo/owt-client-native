// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_AUDIOFRAMEPROCESSORINTERFACE_H_
#define OWT_BASE_AUDIOFRAMEPROCESSORINTERFACE_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "owt/base/export.h"

namespace owt {
namespace base {

/// Edits a borrowed block of interleaved, signed 16-bit PCM in place.
/// frames is the number of samples per channel. The format can change between
/// calls. Processing runs synchronously on a media thread. Avoid blocking or
/// reentering SDK calls. Do not retain the buffer or throw from a callback.
class OWT_EXPORT AudioFrameProcessorInterface {
 public:
  virtual ~AudioFrameProcessorInterface() = default;
  virtual void Process(int16_t* data,
                       int sample_rate_hz,
                       size_t channels,
                       size_t frames) = 0;
};

/// A replacement for the SDK's echo cancellation on the native device path.
/// Capture and render may run concurrently on different audio threads. Each
/// callback receives a borrowed block of interleaved PCM16, normally 10 ms.
/// Render and capture may have different rates and channel counts. Adapt state
/// to format changes and synchronize shared state without blocking either
/// thread.
class OWT_EXPORT EchoCancellerInterface {
 public:
  virtual ~EchoCancellerInterface() = default;
  /// Exact PCM submitted to the ADM, after mixing, edits and rate conversion.
  /// Hardware volume, OS effects and the physical acoustic path are external.
  virtual void AnalyzeRender(const int16_t* data,
                             int sample_rate_hz,
                             size_t channels,
                             size_t frames) = 0;
  /// Edits capture in place. delay_ms is the ADM's estimated total I/O delay.
  virtual void ProcessCapture(int16_t* data,
                              int sample_rate_hz,
                              size_t channels,
                              size_t frames,
                              int delay_ms) = 0;
};

/// Optional process-wide hooks for the native audio device pipeline. Capture
/// runs after WebRTC has remixed/resampled device input to the send format.
/// The order is capture_pre_apm, custom echo cancellation (if supplied), WebRTC
/// processing, then capture_post_apm. mixed_playout runs on the complete mix
/// before the WebRTC reverse stream and before device-rate conversion.
/// A registered echo_canceller supersedes SetAECEnabled and takes sole
/// responsibility for SDK echo cancellation. Other APM features keep their
/// settings. The same object used on multiple stages may receive concurrent
/// calls.
struct OWT_EXPORT AudioProcessingHooks {
  std::shared_ptr<AudioFrameProcessorInterface> capture_pre_apm;
  std::shared_ptr<AudioFrameProcessorInterface> capture_post_apm;
  std::shared_ptr<AudioFrameProcessorInterface> mixed_playout;
  std::shared_ptr<EchoCancellerInterface> echo_canceller;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_AUDIOFRAMEPROCESSORINTERFACE_H_
