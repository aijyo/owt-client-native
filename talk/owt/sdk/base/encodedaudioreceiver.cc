// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/encodedaudioreceiver.h"

#include <algorithm>
#include <atomic>
#include <utility>

#include "webrtc/api/make_ref_counted.h"

namespace owt::base {
namespace {
class AudioPacketTap : public webrtc::FrameTransformerInterface {
 public:
  explicit AudioPacketTap(std::string track_id)
      : track_id_(std::move(track_id)) {}

  void SetStreams(
      const std::vector<std::shared_ptr<EncodedAudioObservation>>& streams) {
    std::lock_guard lock(mutex_);
    streams_.assign(streams.begin(), streams.end());
  }
  void RegisterTransformedFrameCallback(
      webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback)
      override {
    std::lock_guard lock(mutex_);
    callback_ = std::move(callback);
  }
  void UnregisterTransformedFrameCallback() override {
    RegisterTransformedFrameCallback(nullptr);
  }
  void Transform(
      std::unique_ptr<webrtc::TransformableFrameInterface> frame) override {
    webrtc::scoped_refptr<webrtc::TransformedFrameCallback> playback;
    std::vector<std::shared_ptr<EncodedAudioFrameObserver>> observers;
    {
      std::lock_guard lock(mutex_);
      playback = callback_;
      for (const auto& weak_stream : streams_) {
        if (auto stream = weak_stream.lock()) {
          if (auto observer = stream->Observer())
            observers.push_back(std::move(observer));
        }
      }
    }
    if (!observers.empty()) {
      const auto& audio =
          static_cast<const webrtc::TransformableAudioFrameInterface&>(*frame);
      const auto bytes = audio.GetData();
      if (const auto sequence = audio.SequenceNumber()) {
        const ReceivedEncodedAudioFrame received{
            bytes.data(),        bytes.size(), audio.GetTimestamp(),
            audio.GetSsrc(),     *sequence,    audio.GetPayloadType(),
            audio.GetMimeType(), track_id_};
        for (const auto& observer : observers)
          observer->OnEncodedFrame(received);
      }
    }
    if (playback)
      playback->OnTransformedFrame(std::move(frame));
  }

 private:
  const std::string track_id_;
  std::mutex mutex_;
  webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback_;
  std::vector<std::weak_ptr<EncodedAudioObservation>> streams_;
};
}  // namespace

class EncodedAudioReceiver {
 public:
  explicit EncodedAudioReceiver(
      webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver)
      : receiver_(std::move(receiver)),
        tap_(webrtc::make_ref_counted<AudioPacketTap>(
            receiver_->track()->id())) {}

  void Enable() {
    // M151 supports installing the transformer once per receiver. Detach only
    // removes the observer, so playback and subsequent attachments remain
    // valid.
    if (!enabled_.exchange(true))
      receiver_->SetFrameTransformer(tap_);
  }
  void SetStreams(
      const std::vector<std::shared_ptr<EncodedAudioObservation>>& streams) {
    tap_->SetStreams(streams);
  }

 private:
  std::atomic<bool> enabled_{false};
  webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver_;
  webrtc::scoped_refptr<AudioPacketTap> tap_;
};

void EncodedAudioObservation::Attach(
    std::shared_ptr<EncodedAudioFrameObserver> observer) {
  std::vector<std::shared_ptr<EncodedAudioReceiver>> receivers;
  {
    std::lock_guard lock(mutex_);
    observer_.swap(observer);
    if (observer_) {
      for (const auto& weak : receivers_) {
        if (auto receiver = weak.lock())
          receivers.push_back(std::move(receiver));
      }
    }
  }
  for (const auto& receiver : receivers)
    receiver->Enable();
}

void EncodedAudioObservation::Bind(
    const std::shared_ptr<EncodedAudioReceiver>& receiver) {
  bool enable;
  {
    std::lock_guard lock(mutex_);
    std::erase_if(receivers_, [](const auto& weak) { return weak.expired(); });
    if (std::none_of(receivers_.begin(), receivers_.end(),
                     [&](const auto& weak) { return weak.lock() == receiver; }))
      receivers_.push_back(receiver);
    enable = static_cast<bool>(observer_);
  }
  if (enable)
    receiver->Enable();
}

std::shared_ptr<EncodedAudioFrameObserver> EncodedAudioObservation::Observer()
    const {
  std::lock_guard lock(mutex_);
  return observer_;
}

void EncodedAudioReceiverRoutes::AddStream(
    const std::string& id,
    const std::shared_ptr<EncodedAudioObservation>& stream) {
  streams_[id] = stream;
  for (auto& [key, route] : routes_)
    Bind(route);
}
void EncodedAudioReceiverRoutes::RemoveStream(const std::string& id) {
  streams_.erase(id);
  for (auto& [key, route] : routes_)
    Bind(route);
}
void EncodedAudioReceiverRoutes::Update(
    const webrtc::scoped_refptr<webrtc::RtpReceiverInterface>& receiver,
    const std::vector<std::string>& stream_ids) {
  if (receiver->media_type() != webrtc::MediaType::AUDIO)
    return;
  auto& route = routes_[receiver.get()];
  if (!route.receiver)
    route.receiver = std::make_shared<EncodedAudioReceiver>(receiver);
  route.stream_ids = stream_ids;
  Bind(route);
}
void EncodedAudioReceiverRoutes::Bind(Route& route) {
  std::vector<std::shared_ptr<EncodedAudioObservation>> streams;
  for (const auto& id : route.stream_ids) {
    auto it = streams_.find(id);
    if (it != streams_.end()) {
      if (auto stream = it->second.lock())
        streams.push_back(std::move(stream));
    }
  }
  route.receiver->SetStreams(streams);
  for (const auto& stream : streams)
    stream->Bind(route.receiver);
}

}  // namespace owt::base
