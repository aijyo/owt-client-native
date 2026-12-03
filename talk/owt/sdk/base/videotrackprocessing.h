// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_VIDEOTRACKPROCESSING_H_
#define OWT_BASE_VIDEOTRACKPROCESSING_H_

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include "api/media_stream_interface.h"
#include "api/video/video_broadcaster.h"
#include "owt/base/videoframeprocessorinterface.h"
#include "rtc_base/thread.h"

namespace owt {
namespace base {

class VideoProcessorSlot {
 public:
  std::shared_ptr<VideoFrameProcessorInterface> Set(
      std::shared_ptr<VideoFrameProcessorInterface> processor);
  std::optional<webrtc::VideoFrame> Process(const webrtc::VideoFrame& input);

 private:
  std::mutex mutex_;
  std::shared_ptr<VideoFrameProcessorInterface> processor_;
  bool refresh_after_detach_ = false;
};

webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface>
MakeProcessingVideoSource(webrtc::VideoTrackSourceInterface* source,
                          std::shared_ptr<VideoProcessorSlot> slot);

// Track-bound sink for decoded output or the existing local preview. Keeping
// the exact track alive also allows safe renderer replacement after Close().
class VideoRenderBindings {
 public:
  using Sink = webrtc::VideoSinkInterface<webrtc::VideoFrame>;
  using Track = webrtc::scoped_refptr<webrtc::VideoTrackInterface>;
  enum class Renderer { kApplication, kWindow, kVa };
  explicit VideoRenderBindings(webrtc::Thread* worker);
  ~VideoRenderBindings();
  void SetProcessor(Track track,
                    std::shared_ptr<VideoFrameProcessorInterface> processor);
  void SetRenderer(Track track, Renderer kind, std::unique_ptr<Sink> renderer);
  void DetachRenderers();

 private:
  struct Entry;
  Entry& Get(Track track);
  void RemoveRenderer(Renderer kind);
  webrtc::Thread* const worker_;
  std::map<Renderer, std::unique_ptr<Sink>> renderers_;
  std::map<webrtc::VideoTrackInterface*, std::unique_ptr<Entry>> entries_;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_VIDEOTRACKPROCESSING_H_
