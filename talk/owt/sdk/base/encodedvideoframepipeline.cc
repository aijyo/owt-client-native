// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/encodedvideoframepipeline.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <utility>

#include "webrtc/api/make_ref_counted.h"

namespace owt {
namespace base {
using ProcessingStates = std::vector<std::shared_ptr<EncodedVideoProcessing>>;

class EncodedVideoEndpoint
    : public std::enable_shared_from_this<EncodedVideoEndpoint> {
 public:
  template <typename Host>
  EncodedVideoEndpoint(webrtc::scoped_refptr<Host> host,
                       webrtc::Thread* signaling)
      : signaling_(signaling),
        install_([host = std::move(host)](auto transformer) {
          host->SetFrameTransformer(std::move(transformer));
        }),
        transformer_(webrtc::make_ref_counted<EncodedVideoFrameTransformer>()) {
  }

  ~EncodedVideoEndpoint() { transformer_->SetStreams({}, {}); }

  void SetStreams(const std::string& track_id, const ProcessingStates& states) {
    transformer_->SetStreams(track_id, states);
  }

  void Enable(const EncodedVideoProcessing* stream) {
    if (enabled_.load() || !transformer_->Contains(stream) ||
        enabled_.exchange(true))
      return;
    // Installing a sender transform can recreate its running video stream.
    // Never call into a synchronous signaling proxy from inside a media frame.
    if (signaling_->IsCurrent()) {
      install_(transformer_);
    } else {
      signaling_->PostTask([weak = weak_from_this()] {
        if (auto self = weak.lock())
          self->install_(self->transformer_);
      });
    }
  }

 private:
  webrtc::Thread* const signaling_;
  const std::function<void(
      webrtc::scoped_refptr<webrtc::FrameTransformerInterface>)>
      install_;
  const webrtc::scoped_refptr<EncodedVideoFrameTransformer> transformer_;
  std::atomic<bool> enabled_{false};
};

void EncodedVideoProcessing::Attach(
    std::shared_ptr<EncodedVideoFrameProcessor> processor) {
  std::vector<std::shared_ptr<EncodedVideoEndpoint>> endpoints;
  {
    std::lock_guard lock(mutex_);
    processor_.swap(processor);
    if (processor_) {
      for (const auto& weak : endpoints_) {
        if (auto endpoint = weak.lock())
          endpoints.push_back(std::move(endpoint));
      }
    }
  }
  for (const auto& endpoint : endpoints)
    endpoint->Enable(this);
}

std::shared_ptr<EncodedVideoFrameProcessor> EncodedVideoProcessing::Processor()
    const {
  std::lock_guard lock(mutex_);
  return processor_;
}

void EncodedVideoProcessing::Bind(
    const std::shared_ptr<EncodedVideoEndpoint>& endpoint) {
  bool enable;
  {
    std::lock_guard lock(mutex_);
    std::erase_if(endpoints_, [](const auto& weak) { return weak.expired(); });
    if (std::none_of(endpoints_.begin(), endpoints_.end(),
                     [&](const auto& weak) { return weak.lock() == endpoint; }))
      endpoints_.push_back(endpoint);
    enable = static_cast<bool>(processor_);
  }
  if (enable)
    endpoint->Enable(this);
}

void EncodedVideoFrameTransformer::SetStreams(const std::string& track_id,
                                              const ProcessingStates& streams) {
  std::lock_guard lock(mutex_);
  track_id_ = track_id;
  streams_.assign(streams.begin(), streams.end());
}

bool EncodedVideoFrameTransformer::Contains(
    const EncodedVideoProcessing* stream) {
  std::lock_guard lock(mutex_);
  return std::any_of(
      streams_.begin(), streams_.end(),
      [stream](const auto& weak) { return weak.lock().get() == stream; });
}

void EncodedVideoFrameTransformer::RegisterTransformedFrameSinkCallback(
    webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback,
    uint32_t ssrc) {
  std::lock_guard lock(mutex_);
  sinks_[ssrc] = std::move(callback);
}

void EncodedVideoFrameTransformer::UnregisterTransformedFrameSinkCallback(
    uint32_t ssrc) {
  std::lock_guard lock(mutex_);
  sinks_.erase(ssrc);
}

void EncodedVideoFrameTransformer::Transform(
    std::unique_ptr<webrtc::TransformableFrameInterface> frame) {
  const auto ssrc = frame->GetSsrc();
  webrtc::scoped_refptr<webrtc::TransformedFrameCallback> sink;
  std::vector<std::shared_ptr<EncodedVideoFrameProcessor>> processors;
  std::string track_id;
  {
    std::lock_guard lock(mutex_);
    auto it = sinks_.find(ssrc);
    if (it == sinks_.end())
      return;
    sink = it->second;
    for (const auto& weak : streams_) {
      if (auto state = weak.lock()) {
        if (auto processor = state->Processor())
          processors.push_back(std::move(processor));
      }
    }
    if (!processors.empty())
      track_id = track_id_;
  }
  if (!processors.empty()) {
    auto& video =
        static_cast<webrtc::TransformableVideoFrameInterface&>(*frame);
    const auto direction =
        video.GetDirection() ==
                webrtc::TransformableFrameInterface::Direction::kSender
            ? EncodedVideoFrameDirection::kSend
            : EncodedVideoFrameDirection::kReceive;
    EncodedVideoFrameView view{nullptr,
                               0,
                               video.GetTimestamp(),
                               ssrc,
                               video.GetPayloadType(),
                               video.IsKeyFrame(),
                               direction,
                               std::move(track_id),
                               video.GetMimeType(),
                               video.Rid().value_or("")};
    for (const auto& processor : processors) {
      const auto bytes = video.GetData();
      view.data = bytes.data();
      view.size = bytes.size();
      std::vector<uint8_t> replacement;
      switch (processor->OnEncodedVideoFrame(view, replacement)) {
        case EncodedVideoFrameAction::kForward:
          break;
        case EncodedVideoFrameAction::kReplace:
          if (replacement.empty())
            return;
          video.SetData(replacement);
          break;
        case EncodedVideoFrameAction::kDrop:
          return;
      }
    }
  }
  // The snapshot routes to the original SSRC delegate even if the stream is
  // replaced while the application is processing. M151 safely ignores frames
  // delivered to a reset delegate.
  sink->OnTransformedFrame(std::move(frame));
}

void EncodedVideoRoutes::SetSender(
    webrtc::scoped_refptr<webrtc::RtpSenderInterface> sender,
    const std::string& stream_id,
    const std::shared_ptr<EncodedVideoProcessing>& stream,
    webrtc::Thread* signaling) {
  const auto track = sender->track();
  if (!track || sender->media_type() != webrtc::MediaType::VIDEO)
    return;
  std::shared_ptr<EncodedVideoEndpoint> endpoint;
  const auto track_id = track->id();
  {
    std::lock_guard lock(sender_mutex_);
    auto& route = senders_[sender.get()];
    if (!route.endpoint)
      route.endpoint =
          std::make_shared<EncodedVideoEndpoint>(sender, signaling);
    route.stream_ids = {stream_id};
    endpoint = route.endpoint;
    endpoint->SetStreams(track_id, {stream});
  }
  stream->Bind(endpoint);
}

void EncodedVideoRoutes::RemoveSenderStream(const std::string& stream_id) {
  std::lock_guard lock(sender_mutex_);
  for (auto& [key, route] : senders_) {
    if (!route.stream_ids.empty() && route.stream_ids.front() == stream_id) {
      route.stream_ids.clear();
      route.endpoint->SetStreams({}, {});
    }
  }
}

void EncodedVideoRoutes::AddReceiverStream(
    const std::string& id,
    const std::shared_ptr<EncodedVideoProcessing>& stream) {
  remote_streams_[id] = stream;
  for (auto& [key, route] : receivers_)
    BindReceiver(route);
}

void EncodedVideoRoutes::RemoveReceiverStream(const std::string& id) {
  remote_streams_.erase(id);
  for (auto& [key, route] : receivers_)
    BindReceiver(route);
}

void EncodedVideoRoutes::UpdateReceiver(
    webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver,
    const std::vector<std::string>& stream_ids,
    webrtc::Thread* signaling) {
  if (receiver->media_type() != webrtc::MediaType::VIDEO)
    return;
  auto& route = receivers_[receiver.get()];
  if (!route.endpoint)
    route.endpoint =
        std::make_shared<EncodedVideoEndpoint>(receiver, signaling);
  route.track_id = receiver->track()->id();
  route.stream_ids = stream_ids;
  BindReceiver(route);
}

void EncodedVideoRoutes::BindReceiver(Route& route) {
  ProcessingStates streams;
  for (const auto& id : route.stream_ids) {
    auto it = remote_streams_.find(id);
    if (it != remote_streams_.end()) {
      if (auto stream = it->second.lock())
        streams.push_back(std::move(stream));
    }
  }
  route.endpoint->SetStreams(route.track_id, streams);
  for (const auto& stream : streams)
    stream->Bind(route.endpoint);
}
}  // namespace base
}  // namespace owt
