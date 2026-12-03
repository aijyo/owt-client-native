// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_PEERCONNECTIONDEPENDENCYFACTORY_H_
#define OWT_BASE_PEERCONNECTIONDEPENDENCYFACTORY_H_
#include <mutex>
#include "webrtc/api/peer_connection_interface.h"
#include "webrtc/api/media_stream_interface.h"
#if defined(WEBRTC_WIN)
#include "webrtc/api/task_queue/task_queue_factory.h"
#include "webrtc/modules/audio_device/win/audio_device_core_win.h"
#endif
#include "webrtc/sdk/media_constraints.h"
#include "webrtc/rtc_base/network.h"
#include "webrtc/p2p/base/basic_packet_socket_factory.h"
#include <optional>
#include "api/environment/environment.h"
namespace owt {
namespace base {
using webrtc::MediaStreamInterface;
using webrtc::AudioDeviceModule;
using webrtc::AudioTrackInterface;
using webrtc::AudioSourceInterface;
using webrtc::VideoTrackInterface;
using webrtc::VideoTrackSourceInterface;
using webrtc::PeerConnectionFactoryInterface;
using webrtc::MediaConstraints;
using webrtc::scoped_refptr;
using webrtc::Thread;
// PeerConnectionThread allows blocking calls so other thread can invoke
// synchronized methods on this thread.
class PeerConnectionThread : public webrtc::Thread {
 public:
  void Run() override;
  ~PeerConnectionThread() override;
};
// Object factory for WebRTC PeerConnections.
class PeerConnectionDependencyFactory : public webrtc::RefCountInterface {
 public:
  // Get a PeerConnectionDependencyFactory instance. It doesn't create a new
  // instance. It always return the same instance.
  static PeerConnectionDependencyFactory* Get();
  webrtc::scoped_refptr<webrtc::PeerConnectionInterface> CreatePeerConnection(
      const webrtc::PeerConnectionInterface::RTCConfiguration& config,
      webrtc::PeerConnectionObserver* observer);
  webrtc::scoped_refptr<MediaStreamInterface> CreateLocalMediaStream(
      const std::string& label);
  webrtc::scoped_refptr<AudioTrackInterface> CreateLocalAudioTrack(
      const std::string& id);
  // Make it public to allow passing in user-defined AudioSource.
  webrtc::scoped_refptr<AudioTrackInterface> CreateLocalAudioTrack(
      const std::string& id,
      webrtc::AudioSourceInterface* audio_source);
  webrtc::scoped_refptr<VideoTrackInterface> CreateLocalVideoTrack(
      const std::string& id,
      webrtc::VideoTrackSourceInterface* video_source);
  webrtc::scoped_refptr<AudioSourceInterface> CreateAudioSource(
      const webrtc::AudioOptions& options);
  // Returns current |pc_factory_|.
  webrtc::scoped_refptr<PeerConnectionFactoryInterface> PeerConnectionFactory()
      const;
  webrtc::Thread* WorkerThread() const { return worker_thread.get(); }
  webrtc::Thread* SignalingThread() const { return signaling_thread.get(); }
  const webrtc::Environment& GetEnvironment() const { return *env_; }
  // Kept for existing test code.
  webrtc::Thread* SignalingThreadForTesting();
  ~PeerConnectionDependencyFactory() override;
  webrtc::RtpCapabilities GetAudioSenderCapabilities() {
    return GetPeerConnectionFactory()->GetRtpSenderCapabilities(webrtc::MediaType::AUDIO);
  }
 protected:
  explicit PeerConnectionDependencyFactory();
  virtual const webrtc::scoped_refptr<PeerConnectionFactoryInterface>&
  GetPeerConnectionFactory();
 private:
  // Create a PeerConnectionDependencyFactory instance.
  // static webrtc::scoped_refptr<PeerConnectionDependencyFactory> Create();
  void CreatePeerConnectionFactory();
  void CreatePeerConnectionFactoryOnCurrentThread();
  webrtc::scoped_refptr<webrtc::PeerConnectionInterface>
  CreatePeerConnectionOnCurrentThread(
      const webrtc::PeerConnectionInterface::RTCConfiguration& config,
      webrtc::PeerConnectionObserver* observer);
  webrtc::scoped_refptr<webrtc::AudioDeviceModule>
  CreateCustomizedAudioDeviceModuleOnCurrentThread();

  scoped_refptr<PeerConnectionFactoryInterface> pc_factory_;
  static scoped_refptr<PeerConnectionDependencyFactory>
      dependency_factory_;  // Get() always return this instance.
  // This thread performs all operations on pcfactory and pc.
  std::unique_ptr<Thread> pc_thread_;
  // This thread performs all callbacks.
  std::unique_ptr<Thread> callback_thread_;
  std::unique_ptr<webrtc::Thread> worker_thread;
  std::unique_ptr<webrtc::Thread> signaling_thread;
  std::unique_ptr<webrtc::Thread> network_thread;
#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
  bool render_hardware_acceleration_enabled_;  // Enabling HW acceleration for
                                               // VP8, H.264 & HEVC enc/dec
#endif
  bool encoded_frame_;
  std::string field_trial_;
  // M151: several WebRTC constructors now take a const Environment& --
  // BasicPortAllocator, CreateWindowsCoreAudioAudioDeviceModule,
  // AudioDeviceBuffer. Build one here, carrying the field trials, and reuse
  // it so every component sees the same clock/task queue/trials.
  std::optional<webrtc::Environment> env_;
#if defined(WEBRTC_WIN)
  std::unique_ptr<webrtc::ScopedCOMInitializer> com_initializer_;
  std::unique_ptr<webrtc::TaskQueueFactory> task_queue_factory_;
#endif
  std::unique_ptr<webrtc::SocketFactory> socket_factory_;
  std::shared_ptr<webrtc::BasicNetworkManager> network_manager_;
  std::shared_ptr<webrtc::BasicPacketSocketFactory> packet_socket_factory_;
};
}
}  // namespace owt
#endif  // OWT_BASE_PEERCONNECTIONDEPENDENCYFACTORY_H_
