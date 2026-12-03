// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
//
#include "talk/owt/sdk/base/customizedaudiodevicemodule.h"
#include "talk/owt/sdk/base/audioprocessinghooks.h"
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"
#include "talk/owt/sdk/base/encodedvideoencoderfactory.h"
#include "talk/owt/sdk/base/peerconnectiondependencyfactory.h"
#include "webrtc/api/create_peerconnection_factory.h"
#include "webrtc/api/video_codecs/builtin_video_decoder_factory.h"
#include "webrtc/api/video_codecs/builtin_video_encoder_factory.h"
#include "webrtc/media/base/media_channel.h"
#if defined(WEBRTC_WIN)
#include "webrtc/modules/audio_device/include/audio_device_factory.h"
#endif
#include "webrtc/modules/audio_processing/include/audio_processing.h"
#include "webrtc/p2p/client/basic_port_allocator.h"
#include "webrtc/rtc_base/ssl_adapter.h"
#include "webrtc/rtc_base/thread.h"
// M151: system_wrappers/include/field_trial.h is gone. Field trials are now a
// FieldTrialsView handed to the factory rather than a process-wide global.
#include "webrtc/api/field_trials.h"
#include "webrtc/api/environment/environment_factory.h"
#include "webrtc/rtc_base/physical_socket_server.h"
#if defined(WEBRTC_WIN)
#include <d3d11.h>
#include "talk/owt/sdk/base/win/externalvideodecoderfactory.h"
#include "talk/owt/sdk/base/win/externalvideoencoderfactory.h"
#elif defined(WEBRTC_LINUX)
#include "talk/owt/sdk/base/linux/msdkvideodecoderfactory.h"
#elif defined(WEBRTC_IOS)
#include "talk/owt/sdk/base/objc/ObjcVideoCodecFactory.h"
#endif
#if defined(WEBRTC_LINUX) || defined(WEBRTC_WIN)
#include "talk/owt/sdk/base/customizedvideodecoderfactory.h"
#endif
#include "owt/base/clientconfiguration.h"
#include "owt/base/globalconfiguration.h"

#if defined(WEBRTC_WIN) && defined(_MSC_VER)
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "dmoguids.lib")
#pragma comment(lib, "msdmo.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "amstrmid.lib")
#pragma comment(lib, "strmiids.lib")
#ifdef OWT_USE_MSDK
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxva2.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "libmfx_vs2015.lib")
#endif
#ifdef OWT_USE_OPENSSL
#pragma comment(lib, "libssl.lib")
#pragma comment(lib, "libcrypto.lib")
#endif
#ifdef OWT_ENABLE_QUIC
#pragma comment(lib, "owt_web_transport.dll.lib")
#endif
#endif

using namespace webrtc;
namespace owt {
namespace base {
void PeerConnectionThread::Run() {
  ProcessMessages(kForever);
}
PeerConnectionThread::~PeerConnectionThread() {
  RTC_LOG(LS_INFO) << "Quit a PeerConnectionThread.";
  Stop();
}
webrtc::scoped_refptr<PeerConnectionDependencyFactory>
    PeerConnectionDependencyFactory::dependency_factory_;
std::once_flag get_pcdf_once;
PeerConnectionDependencyFactory::PeerConnectionDependencyFactory()
    : pc_thread_(webrtc::Thread::CreateWithSocketServer()),
      callback_thread_(webrtc::Thread::CreateWithSocketServer()) {
  // M151: field_trial_ starts empty. It used to be seeded with
  // "WebRTC-H264HighProfile/Enabled/", but upstream deleted that trial -- the
  // only trace left in M151 is an Objective-C key constant
  // (sdk/objc/api/peerconnection/RTCFieldTrials.h). Nothing in the C++ stack
  // reads it, so setting it had no effect.
#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
  if (GlobalConfiguration::GetVideoHardwareAccelerationEnabled()) {
    render_hardware_acceleration_enabled_ = true;
  } else {
    render_hardware_acceleration_enabled_ = false;
  }
#endif
  encoded_frame_ = GlobalConfiguration::GetEncodedVideoFrameEnabled();
  pc_thread_->SetName("peerconnection_dependency_factory_thread", nullptr);
  pc_thread_->Start();
}
PeerConnectionDependencyFactory::~PeerConnectionDependencyFactory() {}
webrtc::scoped_refptr<webrtc::PeerConnectionInterface>
PeerConnectionDependencyFactory::CreatePeerConnection(
    const webrtc::PeerConnectionInterface::RTCConfiguration& config,
    webrtc::PeerConnectionObserver* observer) {
  return pc_thread_->BlockingCall([this, &config, &observer] {
    return CreatePeerConnectionOnCurrentThread(config, observer);
  });
}
PeerConnectionDependencyFactory* PeerConnectionDependencyFactory::Get() {
  std::call_once(get_pcdf_once, []() {
    dependency_factory_ =
        webrtc::make_ref_counted<PeerConnectionDependencyFactory>();
    dependency_factory_->CreatePeerConnectionFactory();
  });
  return dependency_factory_.get();
}
const scoped_refptr<PeerConnectionFactoryInterface>&
PeerConnectionDependencyFactory::GetPeerConnectionFactory() {
  if (!pc_factory_.get())
    CreatePeerConnectionFactory();
  RTC_CHECK(pc_factory_.get());
  return pc_factory_;
}
void PeerConnectionDependencyFactory::
    CreatePeerConnectionFactoryOnCurrentThread() {
  RTC_LOG(LS_INFO) << "CreatePeerConnectionOnCurrentThread";
  // M151 field trials.
  //
  // The global webrtc::field_trial:: API (InitFieldTrialsFromString) is gone.
  // Trials are now scoped to an Environment and handed to the factory, so this
  // string is passed to CreatePeerConnectionFactory below instead of being
  // installed globally.
  //
  // Only trials that something actually reads are still set here. Of the eleven
  // OWT used to set, nine were verified to have no reader at all in M151:
  //
  //   OWT-LowLatencyMode    read only by the owt-deps-webrtc fork (call/,
  //                         media/engine/); that work was not carried forward
  //   OWT-LinkMTU           same, fork only
  //   OWT-Bwe-RateLimits    same, fork only (GPRA)
  //   OWT-DelayBweWeight    no reader even in the fork (GPRA)
  //   OWT-EchoCanceller3    no reader even in the fork; AEC3 is the upstream
  //                         default now
  //   OWT-FlexFEC           no reader anywhere
  //   WebRTC-H264HighProfile  upstream deleted the C++ trial; only an
  //                         Objective-C key constant survives
  //   OWT-H264TemporalLayers  read by OWT itself (MediaUtils), now sourced
  //                         straight from GlobalConfiguration
  //   OWT-RangeExtension    read by OWT itself (ExternalVideoDecoderFactory),
  //                         now sourced straight from GlobalConfiguration
  //
  // If the GPRA / low-latency work is ever re-integrated, the corresponding
  // trial strings come back here together with their readers.
  if (GlobalConfiguration::GetPreDecodeDumpEnabled()) {
    field_trial_ += "WebRTC-DecoderDataDumpDirectory/./";
  }
  if (GlobalConfiguration::GetPostEncodeDumpEnabled()) {
    field_trial_ += "WebRTC-EncoderDataDumpDirectory/./";
  }
  // M151: build the Environment once, carrying the field trials, so the
  // components that now require one (BasicPortAllocator, the Windows core
  // audio ADM) all observe the same configuration.
  {
    webrtc::EnvironmentFactory env_factory;
    if (!field_trial_.empty()) {
      if (auto trials = webrtc::FieldTrials::Create(field_trial_)) {
        env_factory.Set(std::move(trials));
      } else {
        RTC_LOG(LS_ERROR) << "Ignoring malformed field trial string: "
                          << field_trial_;
      }
    }
    env_ = env_factory.Create();
  }
  if (!webrtc::InitializeSSL()) {
    RTC_LOG(LS_ERROR) << "Failed to initialize SSL.";
    RTC_DCHECK_NOTREACHED();
    return;
  }
  worker_thread = webrtc::Thread::CreateWithSocketServer();
  worker_thread->SetName("worker_thread", nullptr);
  signaling_thread = webrtc::Thread::CreateWithSocketServer();
  signaling_thread->SetName("signaling_thread", nullptr);
  network_thread = webrtc::Thread::CreateWithSocketServer();
  network_thread->SetName("network_thread", nullptr);
  RTC_CHECK(worker_thread->Start() && signaling_thread->Start() &&
            network_thread->Start())
      << "Failed to start threads";
  packet_socket_factory_ = std::make_shared<webrtc::BasicPacketSocketFactory>(
      network_thread->socketserver());
  // M151: BasicNetworkManager takes the Environment first, like
  // BasicPortAllocator.
  network_manager_ = std::make_shared<webrtc::BasicNetworkManager>(
      *env_, network_thread->socketserver());
  std::unique_ptr<webrtc::VideoEncoderFactory> encoder_factory;
  std::unique_ptr<webrtc::VideoDecoderFactory> decoder_factory;
#if defined(WEBRTC_IOS)
  encoder_factory = ObjcVideoCodecFactory::CreateObjcVideoEncoderFactory();
  decoder_factory = ObjcVideoCodecFactory::CreateObjcVideoDecoderFactory();
#elif defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
  // Configure codec factories. MSDK factory will internally use built-in codecs
  // if hardware acceleration is not in place. For H.265/H.264, if hardware
  // acceleration is turned off at application level, negotiation will fail.
  if (encoded_frame_) {
    encoder_factory.reset(new EncodedVideoEncoderFactory());
  } else if (render_hardware_acceleration_enabled_) {
#if defined(OWT_CG_CLIENT)
    // CG client app takes care of external encoder. If it's expected to receive
    // video streams, an encoder must be provided.
    encoder_factory.reset(new ExternalVideoEncoderFactory());
#elif defined(WEBRTC_WIN) && defined(OWT_USE_MSDK)
    encoder_factory.reset(new ExternalVideoEncoderFactory());
#else
    // For Linux HW encoder pending verification.
    encoder_factory = webrtc::CreateBuiltinVideoEncoderFactory();
#endif
  } else {
    encoder_factory = webrtc::CreateBuiltinVideoEncoderFactory();
  }

  if (GlobalConfiguration::GetCustomizedVideoDecoderEnabled()) {
    decoder_factory.reset(new CustomizedVideoDecoderFactory(
        GlobalConfiguration::GetCustomizedVideoDecoder()));
  } else if (render_hardware_acceleration_enabled_) {
#if defined(OWT_USE_MSDK) || defined(OWT_USE_FFMPEG) || defined(OWT_CG_SERVER)
#if defined(WEBRTC_WIN)
    decoder_factory.reset(new ExternalVideoDecoderFactory(nullptr));
#elif !defined(OWT_CG_SERVER)
    // Linux CG server is supposed to have external decoder so it can receives
    // video streams from client.
    decoder_factory.reset(new ExternalVideoDecoderFactory());
#endif
#else
    decoder_factory = webrtc::CreateBuiltinVideoDecoderFactory();
#endif
  } else {
    decoder_factory = webrtc::CreateBuiltinVideoDecoderFactory();
  }
#endif
  // If still video factory is not in place, use internal factory.
  if (!encoder_factory.get()) {
    encoder_factory = webrtc::CreateBuiltinVideoEncoderFactory();
  }
  if (!decoder_factory.get()) {
    decoder_factory = webrtc::CreateBuiltinVideoDecoderFactory();
  }

  // Raw audio frame
  // if adm is nullptr, voe_base will initilize it with the default internal
  // adm.
  webrtc::scoped_refptr<AudioDeviceModule> adm;
  if (GlobalConfiguration::GetCustomizedAudioInputEnabled()) {
    // Create ADM on worker thred as RegisterAudioCallback is invoked there.
    adm = worker_thread->BlockingCall(
        [this] { return CreateCustomizedAudioDeviceModuleOnCurrentThread(); });
  } else {
#if defined(WEBRTC_WIN)
    // For Windows we create the audio device with non audio_device_impl
    // dependent factory to facilitate switching of playback devices.
    task_queue_factory_ = CreateDefaultTaskQueueFactory();
    com_initializer_ = std::make_unique<webrtc::ScopedCOMInitializer>(
        webrtc::ScopedCOMInitializer::kMTA);
    if (com_initializer_->Succeeded()) {
      adm = worker_thread->BlockingCall([this] {
        // M151: takes the Environment instead of a TaskQueueFactory*.
        return CreateWindowsCoreAudioAudioDeviceModule(*env_, true);
      });
    }
#endif
  }
  // M151: field trials are injected here rather than installed globally.
  // FieldTrials::Create returns null if the string is malformed; a null
  // FieldTrialsView is valid and simply means "no trials".
  std::unique_ptr<webrtc::FieldTrialsView> field_trials;
  if (!field_trial_.empty()) {
    field_trials = webrtc::FieldTrials::Create(field_trial_);
    if (field_trials == nullptr) {
      RTC_LOG(LS_ERROR) << "Ignoring malformed field trial string: "
                        << field_trial_;
    }
  }
  auto audio_codecs = GetCustomizedAudioCodecRegistry().CreateFactories();
  auto apm = GetAudioProcessingHookRegistry().CreateAudioProcessing(*env_);
#if defined(WEBRTC_IOS)
  pc_factory_ = webrtc::CreatePeerConnectionFactory(
      network_thread.get(), worker_thread.get(), signaling_thread.get(), adm,
      std::move(audio_codecs.encoder),
      std::move(audio_codecs.decoder), std::move(encoder_factory),
      std::move(decoder_factory), /*audio_mixer=*/nullptr,
      std::move(apm), /*audio_frame_processor=*/nullptr,
      std::move(field_trials));
#elif defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
  pc_factory_ = webrtc::CreatePeerConnectionFactory(
      network_thread.get(), worker_thread.get(), signaling_thread.get(), adm,
      std::move(audio_codecs.encoder),
      std::move(audio_codecs.decoder),
      std::move(encoder_factory), std::move(decoder_factory),
      /*audio_mixer=*/nullptr, std::move(apm),
      /*audio_frame_processor=*/nullptr, std::move(field_trials));
#else
#error "Unsupported platform."
#endif
  pc_factory_->AddRef();
  RTC_LOG(LS_INFO) << "CreatePeerConnectionOnCurrentThread finished.";
}

scoped_refptr<webrtc::PeerConnectionInterface>
PeerConnectionDependencyFactory::CreatePeerConnectionOnCurrentThread(
    const webrtc::PeerConnectionInterface::RTCConfiguration& config,
    webrtc::PeerConnectionObserver* observer) {
  std::unique_ptr<webrtc::PortAllocator> port_allocator;
  // M151: BasicPortAllocator takes the Environment first.
  port_allocator.reset(new webrtc::BasicPortAllocator(
      *env_, network_manager_.get(), packet_socket_factory_.get()));
  int min_port = 0;
  int max_port = 0;
  GlobalConfiguration::GetIcePortAllocationRanges(min_port, max_port);
  if (min_port > 0 && max_port > 0 && max_port >= min_port) {
    port_allocator->SetPortRange(min_port, max_port);
  }
  // M151: the port-allocator overload is gone; everything goes through
  // PeerConnectionDependencies, and creation returns an RTCErrorOr.
  webrtc::PeerConnectionDependencies deps(observer);
  deps.allocator = std::move(port_allocator);
  auto result = pc_factory_->CreatePeerConnectionOrError(config, std::move(deps));
  if (!result.ok()) {
    RTC_LOG(LS_ERROR) << "CreatePeerConnection failed: "
                      << result.error().message();
    return nullptr;
  }
  return result.MoveValue();
}
void PeerConnectionDependencyFactory::CreatePeerConnectionFactory() {
  RTC_CHECK(!pc_factory_.get());
  RTC_LOG(LS_INFO)
      << "PeerConnectionDependencyFactory::CreatePeerConnectionFactory()";
  RTC_CHECK(pc_thread_);
  pc_thread_->BlockingCall(
      [this]() { CreatePeerConnectionFactoryOnCurrentThread(); });
  RTC_CHECK(pc_factory_.get());
}

scoped_refptr<webrtc::MediaStreamInterface>
PeerConnectionDependencyFactory::CreateLocalMediaStream(
    const std::string& label) {
  RTC_CHECK(pc_thread_);
  return pc_thread_->BlockingCall(
      [this, &label]() { return pc_factory_->CreateLocalMediaStream(label); });
}

scoped_refptr<VideoTrackInterface>
PeerConnectionDependencyFactory::CreateLocalVideoTrack(
    const std::string& id,
    webrtc::VideoTrackSourceInterface* video_source) {
  return pc_thread_->BlockingCall([this, &id, &video_source] {
    // M151: CreateVideoTrack(source, label) -- arguments are the other way round.
    return pc_factory_->CreateVideoTrack(
        webrtc::scoped_refptr<webrtc::VideoTrackSourceInterface>(video_source), id);
  });
}

scoped_refptr<AudioTrackInterface>
PeerConnectionDependencyFactory::CreateLocalAudioTrack(const std::string& id) {
  bool aec_enabled, agc_enabled, ns_enabled;
  aec_enabled = GlobalConfiguration::GetAECEnabled();
  agc_enabled = GlobalConfiguration::GetAGCEnabled();
  ns_enabled = GlobalConfiguration::GetNSEnabled();
  if (!aec_enabled || !agc_enabled || !ns_enabled) {
    webrtc::AudioOptions options;
    options.echo_cancellation =
        std::optional<bool>(aec_enabled ? true : false);
    options.auto_gain_control =
        std::optional<bool>(agc_enabled ? true : false);
    options.noise_suppression = std::optional<bool>(ns_enabled ? true : false);
#ifdef OWT_LOW_LATENCY
    options.highpass_filter = std::optional<bool>(false);
    options.typing_detection = std::optional<bool>(false);
    options.experimental_agc = std::optional<bool>(false);
    options.experimental_ns = std::optional<bool>(false);
#endif
    scoped_refptr<webrtc::AudioSourceInterface> audio_source =
        CreateAudioSource(options);
    return pc_thread_->BlockingCall([this, &id, &audio_source] {
      return pc_factory_->CreateAudioTrack(id, audio_source.get());
    });
  } else {
    // Keep the default device and audio options. Each track needs its own
    // source so its PCM processor can be changed after publication.
    return pc_thread_->BlockingCall([this, &id] {
      auto source = pc_factory_->CreateAudioSource(webrtc::AudioOptions());
      return pc_factory_->CreateAudioTrack(id, source.get());
    });
  }
}

scoped_refptr<AudioTrackInterface>
PeerConnectionDependencyFactory::CreateLocalAudioTrack(
    const std::string& id,
    webrtc::AudioSourceInterface* audio_source) {
  return pc_thread_->BlockingCall([this, &id, &audio_source] {
    return pc_factory_->CreateAudioTrack(id, audio_source);
  });
}

webrtc::scoped_refptr<AudioSourceInterface>
PeerConnectionDependencyFactory::CreateAudioSource(
    const webrtc::AudioOptions& options) {
  return pc_thread_->BlockingCall(
      [this, &options] { return pc_factory_->CreateAudioSource(options); });
}

webrtc::scoped_refptr<PeerConnectionFactoryInterface>
PeerConnectionDependencyFactory::PeerConnectionFactory() const {
  return pc_factory_;
}

webrtc::Thread* PeerConnectionDependencyFactory::SignalingThreadForTesting() {
  return signaling_thread.get();
}

scoped_refptr<webrtc::AudioDeviceModule> PeerConnectionDependencyFactory::
    CreateCustomizedAudioDeviceModuleOnCurrentThread() {
  return CustomizedAudioDeviceModule::Create(
      GlobalConfiguration::GetAudioFrameGenerator());
}

}  // namespace base
}  // namespace owt
