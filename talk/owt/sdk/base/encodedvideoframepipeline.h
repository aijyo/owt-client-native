// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDVIDEOFRAMEPIPELINE_H_
#define OWT_BASE_ENCODEDVIDEOFRAMEPIPELINE_H_

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "owt/base/encodedvideoframeprocessor.h"
#include "webrtc/api/frame_transformer_interface.h"
#include "webrtc/api/rtp_receiver_interface.h"
#include "webrtc/api/rtp_sender_interface.h"
#include "webrtc/rtc_base/thread.h"

namespace owt {
namespace base {
class EncodedVideoEndpoint;

// Owned by a LocalStream or RemoteStream. Bound endpoints share this state as
// long as that stream belongs to their publication/subscription.
class EncodedVideoProcessing {
 public:
  void Attach(std::shared_ptr<EncodedVideoFrameProcessor> processor);
  std::shared_ptr<EncodedVideoFrameProcessor> Processor() const;
  void Bind(const std::shared_ptr<EncodedVideoEndpoint>& endpoint);

 private:
  mutable std::mutex mutex_;
  std::shared_ptr<EncodedVideoFrameProcessor> processor_;
  std::vector<std::weak_ptr<EncodedVideoEndpoint>> endpoints_;
};

class EncodedVideoFrameTransformer : public webrtc::FrameTransformerInterface {
 public:
  void SetStreams(
      const std::string& track_id,
      const std::vector<std::shared_ptr<EncodedVideoProcessing>>& streams);
  void RegisterTransformedFrameSinkCallback(
      webrtc::scoped_refptr<webrtc::TransformedFrameCallback> callback,
      uint32_t ssrc) override;
  void UnregisterTransformedFrameSinkCallback(uint32_t ssrc) override;
  void Transform(
      std::unique_ptr<webrtc::TransformableFrameInterface> frame) override;

 private:
  friend class EncodedVideoEndpoint;
  bool Contains(const EncodedVideoProcessing* stream);
  std::mutex mutex_;
  std::string track_id_;
  std::vector<std::weak_ptr<EncodedVideoProcessing>> streams_;
  std::map<uint32_t, webrtc::scoped_refptr<webrtc::TransformedFrameCallback>>
      sinks_;
};

// Sender reuse and receiver MSID changes must retain the native transformer.
// M151 may have multiple simulcast sinks for one transformer.
class EncodedVideoRoutes {
 public:
  void SetSender(webrtc::scoped_refptr<webrtc::RtpSenderInterface> sender,
                 const std::string& stream_id,
                 const std::shared_ptr<EncodedVideoProcessing>& stream,
                 webrtc::Thread* signaling);
  void RemoveSenderStream(const std::string& stream_id);
  void AddReceiverStream(const std::string& id,
                         const std::shared_ptr<EncodedVideoProcessing>& stream);
  void RemoveReceiverStream(const std::string& id);
  void UpdateReceiver(
      webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver,
      const std::vector<std::string>& stream_ids,
      webrtc::Thread* signaling);

 private:
  struct Route {
    std::shared_ptr<EncodedVideoEndpoint> endpoint;
    std::string track_id;
    std::vector<std::string> stream_ids;
  };
  void BindReceiver(Route& route);
  std::mutex sender_mutex_;
  std::map<webrtc::RtpSenderInterface*, Route> senders_;
  // Receive routes are accessed on the WebRTC signaling thread.
  std::map<std::string, std::weak_ptr<EncodedVideoProcessing>> remote_streams_;
  std::map<webrtc::RtpReceiverInterface*, Route> receivers_;
};
}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_ENCODEDVIDEOFRAMEPIPELINE_H_
