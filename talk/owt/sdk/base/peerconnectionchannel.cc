// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/peerconnectionchannel.h"
#include <algorithm>
#include <vector>
#include "absl/strings/match.h"
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"
#include "talk/owt/sdk/base/mediautils.h"
#include "talk/owt/sdk/base/sdputils.h"
#include "webrtc/pc/session_description.h"
#include "webrtc/api/peer_connection_interface.h"
#include "webrtc/rtc_base/logging.h"
#include "webrtc/rtc_base/thread.h"

using namespace webrtc;
namespace owt {
namespace base {
namespace {
AudioCodecFormat AudioFormat(const webrtc::RtpCodecCapability& capability) {
  return {capability.name, capability.clock_rate.value_or(0),
          capability.num_channels.value_or(1),
          {capability.parameters.begin(), capability.parameters.end()}};
}
}  // namespace
PeerConnectionChannel::PeerConnectionChannel(
    PeerConnectionChannelConfiguration configuration)
    : configuration_(configuration),
      peer_connection_(nullptr),
      factory_(nullptr) {}

PeerConnectionChannel::~PeerConnectionChannel() {
  if (peer_connection_ != nullptr) {
    peer_connection_->Close();
    peer_connection_ = nullptr;
  }
}
bool PeerConnectionChannel::InitializePeerConnection() {
  RTC_LOG(LS_INFO) << "Initialize PeerConnection.";
  if (factory_.get() == nullptr)
    factory_ = PeerConnectionDependencyFactory::Get();
  audio_transceiver_direction_ = webrtc::RtpTransceiverDirection::kSendRecv;
  video_transceiver_direction_ = webrtc::RtpTransceiverDirection::kSendRecv;
  configuration_.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;
  // M151: RTCConfiguration::crypto_options went from
  // absl::optional<CryptoOptions> to a plain CryptoOptions, so it can no
  // longer be tested for "was it supplied". OWT never sets it, so this guard
  // was always false and enable_dscp was never turned on -- preserving that
  // rather than enabling DSCP unconditionally, which would be a behaviour
  // change.
  peer_connection_ =
      (factory_->CreatePeerConnection(configuration_, this)).get();
  if (!peer_connection_.get()) {
    RTC_LOG(LS_ERROR) << "Failed to initialize PeerConnection.";
    RTC_DCHECK(false);
    return false;
  }
  RTC_CHECK(peer_connection_);
  return true;
}

void PeerConnectionChannel::BindVideoSender(
    webrtc::scoped_refptr<webrtc::RtpSenderInterface> sender,
    const std::string& stream_id,
    const std::shared_ptr<EncodedVideoProcessing>& stream) {
  encoded_video_routes_.SetSender(std::move(sender), stream_id, stream,
                                  factory_->SignalingThread());
}

bool PeerConnectionChannel::AddEncodedAudioTransceiver(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> track,
    const std::string& stream_id, const AudioCodecFormat& format) {
  std::vector<webrtc::RtpCodecCapability> codecs;
  for (const auto& capability : factory_->GetAudioSenderCapabilities().codecs) {
    if (SdpUtils::MatchesAudioFormat(format, AudioFormat(capability)))
      codecs.push_back(capability);
  }
  if (codecs.empty())
    return false;
  webrtc::RtpTransceiverInit init;
  init.direction = webrtc::RtpTransceiverDirection::kSendOnly;
  init.stream_ids.push_back(stream_id);
  auto result = peer_connection_->AddTransceiver(track, init);
  if (!result.ok())
    return false;
  if (!result.value()->SetCodecPreferences(codecs).ok()) {
    result.value()->StopStandard();
    return false;
  }
  std::lock_guard<std::mutex> lock(encoded_audio_mutex_);
  encoded_audio_tracks_[track->id()] = format;
  return true;
}

bool PeerConnectionChannel::CanPublishPcmAudio() const {
  if (std::none_of(configuration_.audio.begin(), configuration_.audio.end(),
                   [](const auto& p) { return !p.codec.format.name.empty(); }))
    return true;
  const auto codecs = factory_->GetAudioSenderCapabilities().codecs;
  for (const auto& option : configuration_.audio) {
    if (!option.codec.format.name.empty() && !CanEncodeAudioPcm(option.codec.format))
      continue;
    for (const auto& capability : codecs) {
      const auto available = AudioFormat(capability);
      const auto& desired = option.codec;
      bool matches = desired.format.name.empty()
          ? desired.name != AudioCodec::kUnknown &&
                desired.name == MediaUtils::GetAudioCodecFromString(available.name)
          : SdpUtils::MatchesAudioFormat(desired.format, available);
      if (matches && CanEncodeAudioPcm(available))
        return true;
    }
  }
  return false;
}

bool PeerConnectionChannel::AddPcmAudioTrack(
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> track,
    const std::string& stream_id) {
  auto added = peer_connection_->AddTrack(track, {stream_id});
  if (!added.ok())
    return false;
  if (GetCustomizedAudioCodecFormats(true).empty())
    return true;
  for (const auto& transceiver : peer_connection_->GetTransceivers()) {
    if (transceiver->sender() == added.value() &&
        ConfigurePcmAudioTransceiver(*transceiver))
      return true;
  }
  peer_connection_->RemoveTrackOrError(added.value());
  return false;
}

bool PeerConnectionChannel::ConfigurePcmAudioTransceiver(
    webrtc::RtpTransceiverInterface& transceiver) {
  const auto registered = GetCustomizedAudioCodecFormats(true);
  if (registered.empty())
    return true;
  auto codecs = factory_->GetAudioSenderCapabilities().codecs;
  const auto removed = std::erase_if(codecs, [&](const auto& capability) {
    if (std::none_of(registered.begin(), registered.end(), [&](const auto& format) {
          return absl::EqualsIgnoreCase(format.name, capability.name);
        }))
      return false;
    return !CanEncodeAudioPcm(AudioFormat(capability));
  });
  return removed == 0 || (!codecs.empty() && transceiver.SetCodecPreferences(codecs).ok());
}

bool PeerConnectionChannel::SelectAudioFormats(
    webrtc::SessionDescriptionInterface& description, bool remote,
    std::vector<std::string>* rejected_streams) {
  std::map<std::string, AudioCodecFormat> by_track;
  {
    std::lock_guard<std::mutex> lock(encoded_audio_mutex_);
    by_track = encoded_audio_tracks_;
  }
  std::map<std::string, AudioCodecFormat> by_mid;
  std::map<std::string, std::string> stream_by_mid;
  if (!by_track.empty()) {
    for (const auto& transceiver : peer_connection_->GetTransceivers()) {
      auto track = transceiver->sender()->track();
      auto mid = transceiver->mid();
      if (track && mid) {
        auto it = by_track.find(track->id());
        if (it != by_track.end()) {
          by_mid.emplace(*mid, it->second);
          const auto ids = transceiver->sender()->stream_ids();
          if (!ids.empty())
            stream_by_mid.emplace(*mid, ids.front());
        }
      }
    }
  }
  for (auto& content : description.description()->contents()) {
    auto* audio = content.media_description()->as_audio();
    if (!audio)
      continue;
    const AudioCodecFormat* required = nullptr;
    auto bound = by_mid.find(content.mid());
    if (bound != by_mid.end()) {
      required = &bound->second;
    } else if (!remote) {
      // The initial local offer contains the track MSID before the transceiver
      // has a MID. Later descriptions and remote answers can use the MID.
      for (const auto& stream : audio->streams()) {
        auto it = by_track.find(stream.id);
        if (it != by_track.end())
          required = &it->second;
      }
    }
    const bool inactive = content.rejected ||
        audio->direction() == webrtc::RtpTransceiverDirection::kInactive;
    if (inactive && !(required && remote))
      continue;
    if (!inactive && SdpUtils::SelectAudioFormats(*audio, configuration_.audio, required, remote,
                                                 GetCustomizedAudioCodecRegistry()))
      continue;
    auto stream = stream_by_mid.find(content.mid());
    if (!remote || !rejected_streams || (!required && description.GetType() != webrtc::SdpType::kOffer))
      return false;
    // A rejected remote audio section must not terminate other publications
    // on the same P2P connection. The answer to an offer rejects this MID.
    content.rejected = true;
    audio->set_direction(webrtc::RtpTransceiverDirection::kInactive);
    if (stream != stream_by_mid.end())
      rejected_streams->push_back(stream->second);
  }
  return true;
}

void PeerConnectionChannel::RemoveEncodedAudioSender(const std::string& stream_id) {
  for (const auto& transceiver : peer_connection_->GetTransceivers()) {
    auto sender = transceiver->sender();
    auto track = sender->track();
    auto streams = sender->stream_ids();
    if (!track || std::find(streams.begin(), streams.end(), stream_id) == streams.end())
      continue;
    {
      std::lock_guard<std::mutex> lock(encoded_audio_mutex_);
      encoded_audio_tracks_.erase(track->id());
    }
    peer_connection_->RemoveTrackOrError(sender);
    transceiver->StopStandard();
  }
}

void PeerConnectionChannel::ApplyBitrateSettings() {
  RTC_CHECK(peer_connection_);
  std::vector<webrtc::scoped_refptr<webrtc::RtpSenderInterface>> senders =
      peer_connection_->GetSenders();
  if (senders.size() == 0) {
    RTC_LOG(LS_WARNING) << "Cannot set max bitrate without stream added.";
    return;
  }
  for (auto sender : senders) {
    auto sender_track = sender->track();
    if (sender_track != nullptr) {
      webrtc::RtpParameters rtp_parameters = sender->GetParameters();
      for (size_t idx = 0; idx < rtp_parameters.encodings.size(); idx++) {
        // TODO(jianlin): It may not be appropriate to set the same settings
        // on all encodings. Update the logic when upstream implement the
        // the per codec settings, and many other encoding specific setttings
        // should move here instead of modifying SDP.
        if (sender_track->kind() ==
            webrtc::MediaStreamTrackInterface::kAudioKind) {
          if (configuration_.audio.size() > 0 &&
              configuration_.audio[0].max_bitrate > 0) {
            rtp_parameters.encodings[idx].max_bitrate_bps =
                std::optional<int>(configuration_.audio[0].max_bitrate * 1024);
            sender->SetParameters(rtp_parameters);
          }
        } else if (sender_track->kind() ==
                   webrtc::MediaStreamTrackInterface::kVideoKind) {
          if (configuration_.video.size() > 0 &&
              configuration_.video[0].max_bitrate > 0) {
            rtp_parameters.encodings[idx].max_bitrate_bps =
                std::optional<int>(configuration_.video[0].max_bitrate * 1024);
            sender->SetParameters(rtp_parameters);
          }
        }
      }
    }
  }
  return;
}

void PeerConnectionChannel::AddTransceiver(
    webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface> track,
    const webrtc::RtpTransceiverInit& init) {
  peer_connection_->AddTransceiver(track, init);
}

void PeerConnectionChannel::AddTransceiver(
    webrtc::MediaType media_type,
    const webrtc::RtpTransceiverInit& init) {
  peer_connection_->AddTransceiver(media_type, init);
}

const webrtc::SessionDescriptionInterface*
PeerConnectionChannel::LocalDescription() {
  RTC_CHECK(peer_connection_);
  return peer_connection_->local_description();
}

webrtc::PeerConnectionInterface::SignalingState
PeerConnectionChannel::SignalingState() const {
  RTC_CHECK(peer_connection_);
  return peer_connection_->signaling_state();
}

void PeerConnectionChannel::OnSetRemoteSessionDescriptionSuccess() {
  RTC_LOG(LS_INFO) << "Set remote sdp success.";
  if (peer_connection_->remote_description() &&
      peer_connection_->remote_description()->type() == "offer") {
    CreateAnswer();
  }
}

void PeerConnectionChannel::OnSetRemoteSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Set remote sdp failed.";
}

void PeerConnectionChannel::OnSetRemoteDescriptionComplete(
    webrtc::RTCError error) {
  if (error.ok()) {
    OnSetRemoteSessionDescriptionSuccess();
  } else {
    OnSetRemoteSessionDescriptionFailure(error.message());
  }
}

void PeerConnectionChannel::OnCreateSessionDescriptionSuccess(
    webrtc::SessionDescriptionInterface* desc) {
  RTC_LOG(LS_INFO) << "Create sdp success.";
}
void PeerConnectionChannel::OnCreateSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Create sdp failed.";
}
void PeerConnectionChannel::OnSetLocalSessionDescriptionSuccess() {
  RTC_LOG(LS_INFO) << "Set local sdp success.";
}
void PeerConnectionChannel::OnSetLocalSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Set local sdp failed.";
}
void PeerConnectionChannel::OnIceCandidate(
    const webrtc::IceCandidateInterface* candidate) {}
// M151: OnIceCandidatesRemoved was removed from PeerConnectionObserver.
void PeerConnectionChannel::OnSignalingChange(
    webrtc::PeerConnectionInterface::SignalingState new_state) {}
void PeerConnectionChannel::OnAddTrack(
    webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver,
    const std::vector<webrtc::scoped_refptr<MediaStreamInterface>>& streams) {
  std::vector<std::string> ids;
  for (const auto& stream : streams)
    ids.push_back(stream->id());
  encoded_audio_receivers_.Update(receiver, ids);
  encoded_video_routes_.UpdateReceiver(receiver, ids,
                                       factory_->SignalingThread());
}

void PeerConnectionChannel::OnRemoveTrack(
    webrtc::scoped_refptr<webrtc::RtpReceiverInterface> receiver) {
  encoded_audio_receivers_.Update(receiver, {});
  encoded_video_routes_.UpdateReceiver(receiver, {},
                                       factory_->SignalingThread());
}

void PeerConnectionChannel::OnAddStream(
    webrtc::scoped_refptr<MediaStreamInterface> stream) {}
void PeerConnectionChannel::OnRemoveStream(
    webrtc::scoped_refptr<MediaStreamInterface> stream) {}
void PeerConnectionChannel::OnDataChannel(
    webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel) {}
void PeerConnectionChannel::OnRenegotiationNeeded() {}
void PeerConnectionChannel::OnIceConnectionChange(
    webrtc::PeerConnectionInterface::IceConnectionState new_state) {}
void PeerConnectionChannel::OnIceGatheringChange(
    webrtc::PeerConnectionInterface::IceGatheringState new_state) {}
void PeerConnectionChannel::OnNetworksChanged() {
  RTC_LOG(LS_INFO) << "PeerConnectionChannel::OnNetworksChanged.";
}
PeerConnectionChannelConfiguration::PeerConnectionChannelConfiguration()
    : RTCConfiguration() {}
}  // namespace base
}  // namespace owt
