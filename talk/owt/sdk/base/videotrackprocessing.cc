// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/videotrackprocessing.h"

#include <set>
#include <utility>
#include "api/make_ref_counted.h"
#include "api/video/i420_buffer.h"

namespace owt {
namespace base {

std::shared_ptr<VideoFrameProcessorInterface> VideoProcessorSlot::Set(
    std::shared_ptr<VideoFrameProcessorInterface> processor) {
  // The replaced processor may have an application-defined destructor.
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (processor_ && !processor)
      refresh_after_detach_ = true;
    processor_.swap(processor);
  }
  return processor;
}

std::optional<webrtc::VideoFrame> VideoProcessorSlot::Process(
    const webrtc::VideoFrame& input) {
  std::shared_ptr<VideoFrameProcessorInterface> processor;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    processor = processor_;
    if (!processor) {
      if (!refresh_after_detach_)
        return input;
      refresh_after_detach_ = false;
      // First unedited frame must also refresh pixels outside the source's
      // current dirty region, where the previous effect might still be visible.
      webrtc::VideoFrame output(input);
      output.clear_update_rect();
      output.set_is_repeat_frame(false);
      return output;
    }
  }
  auto i420 = input.video_frame_buffer()->ToI420();
  if (!i420)
    return std::nullopt;
  auto pixels = webrtc::I420Buffer::Copy(*i420);
  const MutableI420VideoFrame view{pixels->MutableDataY(),
                                   pixels->MutableDataU(),
                                   pixels->MutableDataV(),
                                   pixels->StrideY(),
                                   pixels->StrideU(),
                                   pixels->StrideV(),
                                   pixels->width(),
                                   pixels->height(),
                                   static_cast<int>(input.rotation()),
                                   input.timestamp_us(),
                                   input.rtp_timestamp()};
  if (!processor->ProcessFrame(view))
    return std::nullopt;
  webrtc::VideoFrame output(input);
  output.set_video_frame_buffer(pixels);
  output.set_is_repeat_frame(false);
  // An effect can change pixels outside the source's dirty rectangle.
  output.set_update_rect({0, 0, pixels->width(), pixels->height()});
  return output;
}

namespace {
using Frame = webrtc::VideoFrame;
using Sink = webrtc::VideoSinkInterface<Frame>;
using EncodedSink = webrtc::VideoSinkInterface<webrtc::RecordableEncodedFrame>;

class ProcessingVideoSource : public webrtc::VideoTrackSourceInterface,
                              private Sink {
 public:
  ProcessingVideoSource(webrtc::VideoTrackSourceInterface* source,
                        std::shared_ptr<VideoProcessorSlot> slot)
      : source_(source), slot_(std::move(slot)) {}
  SourceState state() const override { return source_->state(); }
  bool remote() const override { return source_->remote(); }
  void RegisterObserver(webrtc::ObserverInterface* observer) override {
    source_->RegisterObserver(observer);
  }
  void UnregisterObserver(webrtc::ObserverInterface* observer) override {
    source_->UnregisterObserver(observer);
  }
  bool is_screencast() const override { return source_->is_screencast(); }
  std::optional<bool> needs_denoising() const override {
    return source_->needs_denoising();
  }
  bool GetStats(Stats* stats) override { return source_->GetStats(stats); }
  bool allow_zero_hertz_video() const override {
    return source_->allow_zero_hertz_video();
  }
  void RequestRefreshFrame() override { source_->RequestRefreshFrame(); }
  void ProcessConstraints(
      const webrtc::VideoTrackSourceConstraints& constraints) override {
    source_->ProcessConstraints(constraints);
  }
  bool SupportsEncodedOutput() const override {
    return source_->SupportsEncodedOutput();
  }
  void GenerateKeyFrame() override { source_->GenerateKeyFrame(); }
  void AddEncodedSink(EncodedSink* sink) override {
    source_->AddEncodedSink(sink);
  }
  void RemoveEncodedSink(EncodedSink* sink) override {
    source_->RemoveEncodedSink(sink);
  }
  void AddOrUpdateSink(Sink* sink,
                       const webrtc::VideoSinkWants& wants) override {
    output_.AddOrUpdateSink(sink, wants);
    source_->AddOrUpdateSink(this, output_.wants());
  }
  void RemoveSink(Sink* sink) override {
    output_.RemoveSink(sink);
    if (output_.frame_wanted())
      source_->AddOrUpdateSink(this, output_.wants());
    else
      source_->RemoveSink(this);
  }

 private:
  void OnFrame(const Frame& frame) override {
    auto output = slot_->Process(frame);
    if (output)
      output_.OnFrame(*output);
    else
      output_.OnDiscardedFrame();
  }
  void OnDiscardedFrame() override { output_.OnDiscardedFrame(); }
  void OnConstraintsChanged(
      const webrtc::VideoTrackSourceConstraints& constraints) override {
    output_.ProcessConstraints(constraints);
  }
  webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface> source_;
  std::shared_ptr<VideoProcessorSlot> slot_;
  webrtc::VideoBroadcaster output_;
};
}  // namespace

webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface>
MakeProcessingVideoSource(webrtc::VideoTrackSourceInterface* source,
                          std::shared_ptr<VideoProcessorSlot> slot) {
  return webrtc::make_ref_counted<ProcessingVideoSource>(source,
                                                         std::move(slot));
}

struct VideoRenderBindings::Entry : public Sink {
  explicit Entry(Track input) : track(std::move(input)) {}
  void OnFrame(const webrtc::VideoFrame& frame) override {
    auto processed = slot.Process(frame);
    if (processed)
      output.OnFrame(*processed);
  }
  Track track;
  VideoProcessorSlot slot;
  webrtc::VideoBroadcaster output;
  std::set<Sink*> renderers;
  bool has_processor = false;
};

VideoRenderBindings::VideoRenderBindings(webrtc::Thread* worker)
    : worker_(worker) {}

VideoRenderBindings::~VideoRenderBindings() {
  // Release application-owned processors on the caller after unregistering
  // all sinks on their worker. No stream control mutex is held here.
  worker_->BlockingCall([&] {
    for (auto& [track, entry] : entries_)
      entry->track->RemoveSink(entry.get());
  });
}

VideoRenderBindings::Entry& VideoRenderBindings::Get(Track track) {
  auto& entry = entries_[track.get()];
  if (!entry) {
    entry = std::make_unique<Entry>(track);
    track->AddOrUpdateSink(entry.get(), webrtc::VideoSinkWants());
  }
  return *entry;
}

void VideoRenderBindings::SetProcessor(
    Track track,
    std::shared_ptr<VideoFrameProcessorInterface> processor) {
  std::shared_ptr<VideoFrameProcessorInterface> retired;
  worker_->BlockingCall([&] {
    if (!processor && entries_.find(track.get()) == entries_.end())
      return;
    auto& entry = Get(track);
    entry.has_processor = !!processor;
    retired = entry.slot.Set(std::move(processor));
    if (!entry.has_processor && entry.renderers.empty()) {
      track->RemoveSink(&entry);
      entries_.erase(track.get());
    }
  });
}

void VideoRenderBindings::SetRenderer(Track track,
                                      Renderer kind,
                                      std::unique_ptr<Sink> renderer) {
  worker_->BlockingCall([&] {
    RemoveRenderer(kind);
    auto& entry = Get(track);
    entry.output.AddOrUpdateSink(renderer.get(), webrtc::VideoSinkWants());
    entry.renderers.insert(renderer.get());
    renderers_.emplace(kind, std::move(renderer));
  });
}

void VideoRenderBindings::RemoveRenderer(Renderer kind) {
  auto found = renderers_.find(kind);
  if (found == renderers_.end())
    return;
  auto* sink = found->second.get();
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    auto& entry = *it->second;
    if (entry.renderers.erase(sink)) {
      entry.output.RemoveSink(sink);
      if (!entry.has_processor && entry.renderers.empty()) {
        entry.track->RemoveSink(&entry);
        entries_.erase(it);
      }
      break;
    }
  }
  renderers_.erase(found);
}

void VideoRenderBindings::DetachRenderers() {
  worker_->BlockingCall([&] {
    while (!renderers_.empty())
      RemoveRenderer(renderers_.begin()->first);
  });
}

}  // namespace base
}  // namespace owt
