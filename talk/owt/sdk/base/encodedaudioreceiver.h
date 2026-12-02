// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_ENCODEDAUDIORECEIVER_H_
#define OWT_BASE_ENCODEDAUDIORECEIVER_H_

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "owt/base/encodedaudioframeobserver.h"
#include "webrtc/api/rtp_receiver_interface.h"

namespace owt::base {
class EncodedAudioReceiver;

// One application observation per RemoteStream. A stream can be announced
// before subscription, and more than one stream may share the same receiver.
class EncodedAudioObservation {
 public:
  void Attach(std::shared_ptr<EncodedAudioFrameObserver> observer);
  void Bind(const std::shared_ptr<EncodedAudioReceiver>& receiver);
  std::shared_ptr<EncodedAudioFrameObserver> Observer() const;

 private:
  mutable std::mutex mutex_;
  std::shared_ptr<EncodedAudioFrameObserver> observer_;
  std::vector<std::weak_ptr<EncodedAudioReceiver>> receivers_;
};

class EncodedAudioReceiverRoutes {
 public:
  void AddStream(const std::string& id,
                 const std::shared_ptr<EncodedAudioObservation>& stream);
  void RemoveStream(const std::string& id);
  void Update(
      const webrtc::scoped_refptr<webrtc::RtpReceiverInterface>& receiver,
      const std::vector<std::string>& stream_ids);

 private:
  struct Route {
    std::shared_ptr<EncodedAudioReceiver> receiver;
    std::vector<std::string> stream_ids;
  };
  void Bind(Route& route);
  // Accessed only by PeerConnectionObserver callbacks on the signaling thread.
  std::map<std::string, std::weak_ptr<EncodedAudioObservation>> streams_;
  std::map<webrtc::RtpReceiverInterface*, Route> routes_;
};

}  // namespace owt::base
#endif  // OWT_BASE_ENCODEDAUDIORECEIVER_H_
