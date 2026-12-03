// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
//
#include "modules/video_capture/video_capture.h"
#include "pc/video_track_source.h"
#include "talk/owt/sdk/base/vcmcapturer.h"
#include "talk/owt/sdk/base/videotrackprocessing.h"
#include "webrtc/api/video/video_source_interface.h"
#include "webrtc/modules/video_capture/video_capture_factory.h"
#include "rtc_base/crypto_random.h"
#include "webrtc/sdk/media_constraints.h"

#include "talk/owt/sdk/base/customizedframescapturer.h"
#include "talk/owt/sdk/base/webrtcaudiorendererimpl.h"
#include "talk/owt/sdk/base/encodedaudioreceiver.h"
#include "talk/owt/sdk/base/audiotrackprocessing.h"
#include "talk/owt/sdk/base/audiocapturebranch.h"
#include "talk/owt/sdk/base/audioprocessinghooks.h"
#include "talk/owt/sdk/base/encodedvideoframepipeline.h"
#include "talk/owt/sdk/base/webrtcvideorendererimpl.h"
#include "talk/owt/sdk/include/cpp/owt/base/framegeneratorinterface.h"

#if defined(WEBRTC_WIN)
#include "talk/owt/sdk/base/desktopcapturer.h"
#include "talk/owt/sdk/base/win/videorendererd3d11.h"
#include "webrtc/modules/desktop_capture/desktop_capture_options.h"
#endif
#if defined(WEBRTC_IOS)
#include "talk/owt/sdk/base/objc/ObjcVideoCapturerInterface.h"
#endif
#include "talk/owt/sdk/base/customizedvideosource.h"
#include "talk/owt/sdk/base/peerconnectiondependencyfactory.h"
#include "talk/owt/sdk/base/webrtcvideorendererimpl.h"
#if defined(WEBRTC_WIN)
#include "talk/owt/sdk/base/win/videorendererwin.h"
#endif
#if defined(WEBRTC_LINUX)
#include "talk/owt/sdk/base/linux/videorenderlinux.h"
#endif
#include "talk/owt/sdk/include/cpp/owt/base/deviceutils.h"
#include "talk/owt/sdk/include/cpp/owt/base/stream.h"

using namespace webrtc;
namespace owt {
namespace base {

// Remove the sink from the same track even after a subscription is replaced.
class AttachedAudioPlayer {
 public:
  AttachedAudioPlayer(webrtc::scoped_refptr<webrtc::AudioTrackInterface> track,
                      AudioPlayerInterface& player)
      : track_(std::move(track)), sink_(player) {
    track_->AddSink(&sink_);
  }
  ~AttachedAudioPlayer() { track_->RemoveSink(&sink_); }

 private:
  webrtc::scoped_refptr<webrtc::AudioTrackInterface> track_;
  WebrtcAudioRendererImpl sink_;
};

class CapturerTrackSource : public webrtc::VideoTrackSource {
 public:
  static webrtc::scoped_refptr<CapturerTrackSource> Create(
      const size_t width,
      const size_t height,
      const size_t fps,
      int capture_device_idx) {
    std::unique_ptr<owt::base::VcmCapturer> capturer;
    std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> info(
        webrtc::VideoCaptureFactory::CreateDeviceInfo());
    if (!info) {
      return nullptr;
    }
    int num_devices = info->NumberOfDevices();
    for (int i = 0; i < num_devices; ++i) {
      capturer = absl::WrapUnique(owt::base::VcmCapturer::Create(
          width, height, fps, capture_device_idx));
      if (capturer) {
        return webrtc::make_ref_counted<CapturerTrackSource>(std::move(capturer));
      }
    }

    return nullptr;
  }

 protected:
  explicit CapturerTrackSource(std::unique_ptr<owt::base::VcmCapturer> capturer)
      : VideoTrackSource(/*remote=*/false), capturer_(std::move(capturer)) {}

 private:
  webrtc::VideoSourceInterface<webrtc::VideoFrame>* source() override {
    return capturer_.get();
  }
  std::unique_ptr<owt::base::VcmCapturer> capturer_;
};

Stream::Stream() : Stream("") {}

Stream::Stream(const std::string& id)
    : media_stream_(nullptr),
#if defined(WEBRTC_WIN)
#ifdef OWT_ENABLE_QUIC
      source_(AudioSourceInfo::kUnknown,
              VideoSourceInfo::kUnknown,
              DataSourceInfo::kUnknown),
#else
      source_(AudioSourceInfo::kUnknown, VideoSourceInfo::kUnknown),
#endif
#endif
      ended_(false),
      id_(id),
      encoded_video_processing_(std::make_shared<EncodedVideoProcessing>()) {
}

Stream::Stream(MediaStreamInterface* media_stream, StreamSourceInfo source)
    : Stream() {
  source_ = source;
  MediaStream(media_stream);
}

void Stream::AttachEncodedVideoFrameProcessor(
    std::shared_ptr<EncodedVideoFrameProcessor> processor) {
  encoded_video_processing_->Attach(std::move(processor));
}

void Stream::DetachEncodedVideoFrameProcessor() {
  encoded_video_processing_->Attach(nullptr);
}

MediaStreamInterface* Stream::MediaStream() const {
  return media_stream_;
}
Stream::~Stream() {
  RTC_LOG(LS_ERROR)<<"~Stream.";
  video_render_bindings_.reset();
  DetachAudioPlayer();
  if (media_stream_)
    media_stream_->Release();
}
void Stream::MediaStream(MediaStreamInterface* media_stream) {
  if (media_stream == nullptr) {
    RTC_DCHECK(false);
    return;
  }
  webrtc::scoped_refptr<MediaStreamInterface> previous;
  std::unique_ptr<AudioTrackProcessing> old_processing;
  std::unique_ptr<AttachedAudioPlayer> old_player;
  std::shared_ptr<VideoRenderBindings> old_video;
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    if (media_stream_ == media_stream)
      return;
    previous.swap(&media_stream_);
    old_processing = std::move(audio_track_processing_);
    old_player = std::move(audio_player_);
    old_video = std::move(video_render_bindings_);
    media_stream->AddRef();
    media_stream_ = media_stream;
  }
}

std::vector<std::string> Stream::AudioTrackIds() const {
  auto media = MediaStreamSnapshot();
  std::vector<std::string> ids;
  if (media) {
    for (const auto& track : media->GetAudioTracks())
      ids.push_back(track->id());
  }
  return ids;
}

bool Stream::SetAudioFrameProcessor(
    const std::string& track_id,
    std::shared_ptr<AudioFrameProcessorInterface> processor) {
  return SetAudioProcessor(track_id, std::move(processor),
                           AudioProcessorStage::kTrack);
}

void Stream::ClearAudioTrackProcessing() {
  std::unique_ptr<AudioTrackProcessing> previous;
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    previous = std::move(audio_track_processing_);
  }
}

bool LocalStream::SetAudioCaptureFrameProcessor(
    const std::string& track_id,
    std::shared_ptr<AudioFrameProcessorInterface> processor) {
  return SetAudioProcessor(track_id, std::move(processor),
                           AudioProcessorStage::kBeforeCaptureProcessing);
}

bool Stream::SetAudioProcessor(
    const std::string& track_id,
    std::shared_ptr<AudioFrameProcessorInterface> processor,
    AudioProcessorStage stage) {
  auto media = MediaStreamSnapshot();
  if (!media)
    return false;
  auto tracks = media->GetAudioTracks();
  auto found =
      std::find_if(tracks.begin(), tracks.end(), [&](const auto& track) {
        return track_id.empty() ? tracks.size() == 1 : track->id() == track_id;
      });
  if (found == tracks.end())
    return false;
  auto* source = (*found)->GetSource();
  if (!source || source->ProvidesEncodedAudio())
    return false;
  auto slot = source->track_audio_processing();
  std::shared_ptr<webrtc::TrackCaptureBranch> branch;
  if (stage == AudioProcessorStage::kBeforeCaptureProcessing && processor) {
    if (!GetAudioProcessingHookRegistry().SupportsCaptureBranch())
      return false;
    branch = CreateAudioCaptureBranch(
        PeerConnectionDependencyFactory::Get()->GetEnvironment(),
        std::move(processor));
    if (!branch)
      return false;
  }
  std::shared_ptr<webrtc::TrackAudioProcessor> previous;
  std::shared_ptr<webrtc::TrackCaptureBranch> previous_branch;
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    if (media.get() != media_stream_)
      return false;
    if (!audio_track_processing_)
      audio_track_processing_ = std::make_unique<AudioTrackProcessing>();
    if (stage == AudioProcessorStage::kTrack)
      previous = audio_track_processing_->Set(slot, std::move(processor));
    else
      previous_branch =
          audio_track_processing_->SetCaptureBranch(slot, std::move(branch));
  }
  return true;
}
std::string Stream::Id() const {
  return id_;
}
void Stream::Id(const std::string& id) {
  id_ = id;
}
void Stream::DisableVideo() {
  SetVideoTracksEnabled(false);
}
void Stream::EnableVideo() {
  SetVideoTracksEnabled(true);
}
void Stream::DisableAudio() {
  SetAudioTracksEnabled(false);
}
void Stream::EnableAudio() {
  SetAudioTracksEnabled(true);
}
std::vector<std::string> Stream::VideoTrackIds() const {
  std::vector<std::string> ids;
  auto media = MediaStreamSnapshot();
  if (media) {
    for (const auto& track : media->GetVideoTracks())
      ids.push_back(track->id());
  }
  return ids;
}

namespace {
webrtc::scoped_refptr<webrtc::VideoTrackInterface> SelectVideoTrack(
    MediaStreamInterface* stream,
    const std::string& id) {
  if (!stream)
    return nullptr;
  const auto tracks = stream->GetVideoTracks();
  if (id.empty())
    return tracks.size() == 1 ? tracks.front() : nullptr;
  for (const auto& track : tracks) {
    if (track->id() == id)
      return track;
  }
  return nullptr;
}
}  // namespace

webrtc::scoped_refptr<MediaStreamInterface> Stream::MediaStreamSnapshot()
    const {
  std::lock_guard<std::mutex> lock(media_stream_mutex_);
  return webrtc::scoped_refptr<MediaStreamInterface>(media_stream_);
}

std::shared_ptr<VideoRenderBindings> Stream::VideoBindingsFor(
    MediaStreamInterface* media) {
  auto* worker = PeerConnectionDependencyFactory::Get()->WorkerThread();
  std::lock_guard<std::mutex> lock(media_stream_mutex_);
  if (media != media_stream_)
    return nullptr;
  if (!video_render_bindings_)
    video_render_bindings_ = std::make_shared<VideoRenderBindings>(worker);
  return video_render_bindings_;
}

bool LocalStream::AddProcessedVideoTrack(
    MediaStreamInterface* stream,
    const std::string& id,
    webrtc::VideoTrackSourceInterface* source) {
  auto slot = std::make_shared<VideoProcessorSlot>();
  auto wrapped = MakeProcessingVideoSource(source, slot);
  auto track = PeerConnectionDependencyFactory::Get()->CreateLocalVideoTrack(
      id, wrapped.get());
  if (!track || !stream->AddTrack(track))
    return false;
  video_processors_.emplace(id, std::move(slot));
  return true;
}

bool LocalStream::SetVideoFrameProcessor(
    const std::string& id,
    std::shared_ptr<VideoFrameProcessorInterface> processor) {
  auto media = MediaStreamSnapshot();
  const auto track = SelectVideoTrack(media.get(), id);
  if (!track)
    return false;
  const auto track_id = track->id();
  std::shared_ptr<VideoFrameProcessorInterface> retired;
  {
    std::lock_guard<std::mutex> lock(video_processor_mutex_);
    auto it = video_processors_.find(track_id);
    if (it == video_processors_.end())
      return false;
    retired = it->second->Set(std::move(processor));
  }
  return true;
}

void LocalStream::ClearVideoProcessors() {
  decltype(video_processors_) slots;
  {
    std::lock_guard<std::mutex> lock(video_processor_mutex_);
    video_processors_.swap(slots);
  }
  for (const auto& [track_id, slot] : slots)
    slot->Set(nullptr);
}

bool RemoteStream::SetVideoFrameProcessor(
    const std::string& id,
    std::shared_ptr<VideoFrameProcessorInterface> processor) {
  auto media = MediaStreamSnapshot();
  auto track = SelectVideoTrack(media.get(), id);
  if (!track)
    return false;
  auto bindings = VideoBindingsFor(media.get());
  if (!bindings)
    return false;
  bindings->SetProcessor(std::move(track), std::move(processor));
  return true;
}

void Stream::SetVideoTracksEnabled(bool enabled) {
  if (media_stream_ == nullptr)
    return;
  auto video_tracks = media_stream_->GetVideoTracks();
  for (auto it = video_tracks.begin(); it != video_tracks.end(); ++it) {
    (*it)->set_enabled(enabled);
  }
}
void Stream::SetAudioTracksEnabled(bool enabled) {
  if (media_stream_ == nullptr)
    return;
  auto audio_tracks = media_stream_->GetAudioTracks();
  for (auto it = audio_tracks.begin(); it != audio_tracks.end(); ++it) {
    (*it)->set_enabled(enabled);
  }
}

void Stream::AttachAudioPlayer(AudioPlayerInterface& player) {
  auto media = MediaStreamSnapshot();
  if (!media) {
    RTC_LOG(LS_ERROR) << "Cannot attach to empty stream.";
    return;
  }
  auto audio_tracks = media->GetAudioTracks();
  if (audio_tracks.empty()) {
    RTC_LOG(LS_ERROR) << "Attach failed because of no audio tracks.";
    return;
  } else if (audio_tracks.size() > 1) {
    RTC_LOG(LS_WARNING)
        << "Attaching the audio player to the first audio track.";
  }
  auto binding =
      std::make_unique<AttachedAudioPlayer>(audio_tracks.front(), player);
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    if (media.get() == media_stream_)
      audio_player_.swap(binding);
  }
}

#if defined(WEBRTC_LINUX)
void Stream::AttachVideoRenderer(VideoRendererVaInterface& renderer) {
  auto media = MediaStreamSnapshot();
  if (!media) {
    RTC_LOG(LS_ERROR) << "Cannot attach an audio only stream to a renderer.";
    return;
  }
  auto video_tracks = media->GetVideoTracks();
  if (video_tracks.size() == 0) {
    RTC_LOG(LS_ERROR) << "Attach failed because of no video tracks.";
    return;
  } else if (video_tracks.size() > 1) {
    RTC_LOG(LS_WARNING)
        << "There are more than one video tracks, the first one "
           "will be attachecd to renderer.";
  }

  auto bindings = VideoBindingsFor(media.get());
  if (bindings)
    bindings->SetRenderer(
        video_tracks.front(), VideoRenderBindings::Renderer::kVa,
        std::make_unique<WebrtcVideoRendererVaImpl>(renderer));
}

#endif

#if defined(OWT_USE_MSDK) && defined(WEBRTC_WIN)
void Stream::AttachVideoRenderer(VideoRenderWindow& render_window) {
  auto media = MediaStreamSnapshot();
  if (!media) {
    RTC_LOG(LS_ERROR) << "Cannot attach an audio only stream to a renderer.";
    return;
  }
  auto video_tracks = media->GetVideoTracks();
  if (video_tracks.size() == 0) {
    RTC_LOG(LS_ERROR) << "Attach failed because of no video tracks.";
    return;
  } else if (video_tracks.size() > 1) {
    RTC_LOG(LS_WARNING)
        << "There are more than one video tracks, the first one "
           "will be attachecd to renderer.";
  }
  auto bindings = VideoBindingsFor(media.get());
  if (bindings)
    bindings->SetRenderer(video_tracks.front(),
                          VideoRenderBindings::Renderer::kWindow,
                          std::make_unique<WebrtcVideoRendererD3D11Impl>(
                              render_window.GetWindowHandle()));
}
#endif

#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
void Stream::AttachVideoRenderer(VideoRendererInterface& renderer) {
  auto media = MediaStreamSnapshot();
  if (!media) {
    RTC_LOG(LS_ERROR) << "Cannot attach an audio only stream to a renderer.";
    return;
  }
  auto video_tracks = media->GetVideoTracks();
  if (video_tracks.size() == 0) {
    RTC_LOG(LS_ERROR) << "Attach failed because of no video tracks.";
    return;
  } else if (video_tracks.size() > 1) {
    RTC_LOG(LS_WARNING)
        << "There are more than one video tracks, the first one "
           "will be attachecd to renderer.";
  }
  auto bindings = VideoBindingsFor(media.get());
  if (bindings)
    bindings->SetRenderer(video_tracks.front(),
                          VideoRenderBindings::Renderer::kApplication,
                          std::make_unique<WebrtcVideoRendererImpl>(renderer));
}
#endif

void Stream::DetachAudioPlayer() {
  std::unique_ptr<AttachedAudioPlayer> previous;
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    previous = std::move(audio_player_);
  }
}

void Stream::DetachVideoRenderer() {
  std::shared_ptr<VideoRenderBindings> bindings;
  {
    std::lock_guard<std::mutex> lock(media_stream_mutex_);
    bindings = video_render_bindings_;
  }
  if (bindings)
    bindings->DetachRenderers();
}

StreamSourceInfo Stream::Source() const {
  return source_;
}
void Stream::AddObserver(StreamObserver& observer) {
  const std::lock_guard<std::mutex> lock(observer_mutex_);
  std::vector<std::reference_wrapper<StreamObserver>>::iterator it =
      std::find_if(observers_.begin(), observers_.end(),
                   [&](std::reference_wrapper<StreamObserver> o) -> bool {
                     return &observer == &(o.get());
                   });
  if (it != observers_.end()) {
    RTC_LOG(LS_INFO) << "Adding duplicate observer.";
    return;
  }
  observers_.push_back(observer);
}
void Stream::RemoveObserver(StreamObserver& observer) {
  const std::lock_guard<std::mutex> lock(observer_mutex_);
  auto it = std::find_if(observers_.begin(), observers_.end(),
                         [&](std::reference_wrapper<StreamObserver> o) -> bool {
                           return &observer == &(o.get());
                         });
  if (it != observers_.end())
    observers_.erase(it);
}
void Stream::TriggerOnStreamEnded() {
  ended_ = true;
  for (auto its = observers_.begin(); its != observers_.end(); ++its) {
    (*its).get().OnEnded();
  }
}
void Stream::TriggerOnStreamUpdated() {
  for (auto its = observers_.begin(); its != observers_.end(); ++its) {
    (*its).get().OnUpdated();
  }
}
void Stream::TriggerOnStreamMute(TrackKind track_kind) {
  ended_ = true;
  for (auto its = observers_.begin(); its != observers_.end(); ++its) {
    (*its).get().OnMute(track_kind);
  }
}
void Stream::TriggerOnStreamUnmute(TrackKind track_kind) {
  ended_ = true;
  for (auto its = observers_.begin(); its != observers_.end(); ++its) {
    (*its).get().OnUnmute(track_kind);
  }
}
#if !defined(WEBRTC_WIN)
LocalStream::LocalStream() {}
#endif

LocalStream::LocalStream(MediaStreamInterface* media_stream,
                         StreamSourceInfo source)
    : Stream(media_stream, source) {}

LocalStream::~LocalStream() {
  ClearVideoProcessors();
  RTC_LOG(LS_INFO) << "Destroy LocalCameraStream.";
  if (media_stream_ != nullptr) {
    // Remove all tracks before dispose stream.
    auto audio_tracks = media_stream_->GetAudioTracks();
    for (auto it = audio_tracks.begin(); it != audio_tracks.end(); ++it) {
      media_stream_->RemoveTrack(*it);
    }
    auto video_tracks = media_stream_->GetVideoTracks();
    for (auto it = video_tracks.begin(); it != video_tracks.end(); ++it) {
      media_stream_->RemoveTrack(*it);
    }
  }
}

std::shared_ptr<LocalStream> LocalStream::Create(
    const LocalCameraStreamParameters& parameters,
    int& error_code) {
  error_code = 0;
  std::shared_ptr<LocalStream> stream(new LocalStream(parameters, error_code));
  if (error_code != 0)
    return nullptr;
  else
    return stream;
}
std::shared_ptr<LocalStream> LocalStream::Create(
    const bool is_audio_enabled,
    webrtc::VideoTrackSourceInterface* video_source,
    int& error_code) {
  error_code = 0;
  std::shared_ptr<LocalStream> stream(
      new LocalStream(is_audio_enabled, video_source, error_code));
  if (error_code != 0)
    return nullptr;
  else
    return stream;
}
#if defined(WEBRTC_WIN)
std::shared_ptr<LocalStream> LocalStream::Create(
    std::shared_ptr<LocalDesktopStreamParameters> parameters,
    std::unique_ptr<LocalScreenStreamObserver> observer) {
  std::shared_ptr<LocalStream> stream(
      new LocalStream(parameters, std::move(observer)));
  return stream;
}
#endif
#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
std::shared_ptr<LocalStream> LocalStream::Create(
    std::shared_ptr<LocalCustomizedStreamParameters> parameters,
    std::unique_ptr<VideoFrameGeneratorInterface> framer) {
  std::shared_ptr<LocalStream> stream(
      new LocalStream(parameters, std::move(framer)));
  return stream;
}
std::shared_ptr<LocalStream> LocalStream::Create(
    std::shared_ptr<LocalCustomizedStreamParameters> parameters,
    std::shared_ptr<EncodedStreamProvider> encoder) {
    std::shared_ptr<LocalStream> stream(
        new LocalStream(parameters, encoder));
    return stream;
}
#endif

#ifdef OWT_ENABLE_QUIC
LocalStream::LocalStream(std::shared_ptr<QuicStream> quic_stream) {
  quic_stream_ = quic_stream;
  has_data_ = true;
}

std::shared_ptr<LocalStream> LocalStream::Create(
    std::shared_ptr<QuicStream> writable_stream,
    int& error_code) {
  std::shared_ptr<LocalStream> stream(new LocalStream(writable_stream));
  error_code = 0;
  return stream;
}
#endif

LocalStream::LocalStream(const LocalCameraStreamParameters& parameters,
                         int& error_code) {
  if (!parameters.AudioEnabled() && !parameters.VideoEnabled()) {
    RTC_LOG(LS_ERROR)
        << "Cannot create a LocalCameraStream without audio and video.";
    error_code = static_cast<int>(ExceptionType::kLocalInvalidOption);
    return;
  }
  PeerConnectionDependencyFactory* pcd_factory =
      PeerConnectionDependencyFactory::Get();
  std::string media_stream_id("MediaStream-" + webrtc::CreateRandomUuid());
  Id(media_stream_id);
  scoped_refptr<MediaStreamInterface> stream =
      pcd_factory->CreateLocalMediaStream(media_stream_id);
  // Create audio track
  if (parameters.AudioEnabled()) {
    std::string audio_track_id(webrtc::CreateRandomUuid());
    scoped_refptr<AudioTrackInterface> audio_track =
        pcd_factory->CreateLocalAudioTrack("AudioTrack-" + audio_track_id);
    stream->AddTrack(audio_track);
  }
  // Create video track.
  if (parameters.VideoEnabled()) {
#if !defined(WEBRTC_IOS)
    webrtc::scoped_refptr<webrtc::VideoCaptureModule> capturer(nullptr);

    // Check supported resolution
    auto supported_resolution =
        DeviceUtils::VideoCapturerSupportedResolutions(parameters.CameraId());
    auto resolution_iterator =
        std::find(supported_resolution.begin(), supported_resolution.end(),
                  Resolution(parameters.ResolutionWidth(),
                             parameters.ResolutionHeight()));
    if (resolution_iterator == supported_resolution.end()) {
      RTC_LOG(LS_ERROR) << "Resolution " << parameters.ResolutionWidth() << "x"
                        << parameters.ResolutionHeight()
                        << " is not supported by video capturer "
                        << parameters.CameraId();
      error_code = static_cast<int>(ExceptionType::kLocalNotSupported);
      return;
    }
    webrtc::scoped_refptr<CapturerTrackSource> source =
        CapturerTrackSource::Create(
            parameters.ResolutionWidth(), parameters.ResolutionHeight(),
            parameters.Fps(),
            DeviceUtils::GetVideoCaptureDeviceIndex(parameters.CameraId()));
#else
    capturer_ = ObjcVideoCapturerFactory::Create(parameters);
    if (!capturer_) {
      RTC_LOG(LS_ERROR)
          << "Failed to create capturer. Please check parameters.";
      error_code = static_cast<int>(ExceptionType::kLocalNotSupported);
      return;
    }
    scoped_refptr<VideoTrackSourceInterface> source = capturer_->source();
#endif
    if (!source) {
      RTC_LOG(LS_ERROR)
          << "Failed to create video source. Please check device availability.";
      error_code = static_cast<int>(ExceptionType::kLocalNotSupported);
      return;
    }
    std::string video_track_id("VideoTrack-" + webrtc::CreateRandomUuid());
    if (!AddProcessedVideoTrack(stream.get(), video_track_id, source.get())) {
      RTC_LOG(LS_ERROR)
          << "Failed to create video track. Please check device availability.";
      error_code = static_cast<int>(ExceptionType::kLocalNotSupported);
      return;
    }
  }
  source_.video = VideoSourceInfo::kCamera;
  source_.audio = AudioSourceInfo::kMic;
  media_stream_ = stream.get();
  media_stream_->AddRef();
}

LocalStream::LocalStream(const bool is_audio_enabled,
                         webrtc::VideoTrackSourceInterface* video_source,
                         int& error_code) {
  RTC_CHECK(video_source);
  PeerConnectionDependencyFactory* pcd_factory =
      PeerConnectionDependencyFactory::Get();
  std::string media_stream_id("MediaStream-" + webrtc::CreateRandomUuid());
  Id(media_stream_id);
  scoped_refptr<MediaStreamInterface> stream =
      pcd_factory->CreateLocalMediaStream(media_stream_id);
  // Create audio track
  if (is_audio_enabled) {
    std::string audio_track_id(webrtc::CreateRandomUuid());
    scoped_refptr<AudioTrackInterface> audio_track =
        pcd_factory->CreateLocalAudioTrack("AudioTrack-" + audio_track_id);
    stream->AddTrack(audio_track);
  }
  std::string video_track_id("VideoTrack-" + webrtc::CreateRandomUuid());
  if (!AddProcessedVideoTrack(stream.get(), video_track_id, video_source)) {
    error_code = static_cast<int>(ExceptionType::kLocalNotSupported);
    return;
  }
  media_stream_ = stream.get();
  media_stream_->AddRef();
}
void LocalStream::Close() {
  ClearVideoProcessors();
  ClearAudioTrackProcessing();
  DetachAudioPlayer();
  RTC_CHECK(media_stream_);
  DetachVideoRenderer();
  for (auto const& audio_track : media_stream_->GetAudioTracks())
    media_stream_->RemoveTrack(audio_track);
  for (auto const& video_track : media_stream_->GetVideoTracks())
    media_stream_->RemoveTrack(video_track);
}
#if defined(WEBRTC_WIN)
LocalStream::LocalStream(
    std::shared_ptr<LocalDesktopStreamParameters> parameters,
    std::unique_ptr<LocalScreenStreamObserver> observer) {
  if (!parameters->VideoEnabled() && !parameters->AudioEnabled()) {
    RTC_LOG(LS_WARNING) << "Create LocalScreenStream without video and audio.";
  }
  PeerConnectionDependencyFactory* factory =
      PeerConnectionDependencyFactory::Get();
  std::string media_stream_id("MediaStream-" + webrtc::CreateRandomUuid());
  Id(media_stream_id);
  scoped_refptr<MediaStreamInterface> stream =
      factory->CreateLocalMediaStream(media_stream_id);
  std::unique_ptr<BasicDesktopCapturer> capturer(nullptr);
  if (parameters->VideoEnabled()) {
    webrtc::scoped_refptr<LocalDesktopCaptureTrackSource> video_device =
        LocalDesktopCaptureTrackSource::Create(parameters, std::move(observer));
    if (video_device) {
      std::string video_track_id("VideoTrack-" + webrtc::CreateRandomUuid());
      AddProcessedVideoTrack(stream.get(), video_track_id, video_device.get());
    }
  }
  if (parameters->AudioEnabled()) {
    std::string audio_track_id("AudioTrack-" + webrtc::CreateRandomUuid());
    scoped_refptr<AudioTrackInterface> audio_track =
        factory->CreateLocalAudioTrack(audio_track_id);
    stream->AddTrack(audio_track);
  }
  media_stream_ = stream.get();
  media_stream_->AddRef();
  source_.video = VideoSourceInfo::kScreenCast;
}
#endif

#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
LocalStream::LocalStream(
    std::shared_ptr<LocalCustomizedStreamParameters> parameters,
    std::unique_ptr<VideoFrameGeneratorInterface> framer) {
  if (!parameters->VideoEnabled() && !parameters->AudioEnabled()) {
    RTC_LOG(LS_WARNING)
        << "Create Local Camera Stream without video and audio.";
  }
  PeerConnectionDependencyFactory* pcd_factory =
      PeerConnectionDependencyFactory::Get();
  std::string media_stream_id("MediaStream-" + webrtc::CreateRandomUuid());
  Id(media_stream_id);
  scoped_refptr<MediaStreamInterface> stream =
      pcd_factory->CreateLocalMediaStream(media_stream_id);
  std::unique_ptr<CustomizedFramesCapturer> capturer(nullptr);
  if (parameters->VideoEnabled()) {
    webrtc::scoped_refptr<LocalRawCaptureTrackSource> video_device =
        LocalRawCaptureTrackSource::Create(parameters, std::move(framer));
    if (video_device) {
      std::string video_track_id("VideoTrack-" + webrtc::CreateRandomUuid());
      AddProcessedVideoTrack(stream.get(), video_track_id, video_device.get());
    }
  }
  if (parameters->AudioEnabled()) {
    std::string audio_track_id("AudioTrack-" + webrtc::CreateRandomUuid());
    scoped_refptr<AudioTrackInterface> audio_track =
        pcd_factory->CreateLocalAudioTrack(audio_track_id);
    stream->AddTrack(audio_track);
  }
  media_stream_ = stream.get();
  media_stream_->AddRef();
}
LocalStream::LocalStream(
    std::shared_ptr<LocalCustomizedStreamParameters> parameters,
    std::shared_ptr<EncodedStreamProvider> encoder) {
  if (!parameters->VideoEnabled() && !parameters->AudioEnabled()) {
    RTC_LOG(LS_WARNING) << "Create LocalStream without video and audio.";
  }
  PeerConnectionDependencyFactory* pcd_factory =
      PeerConnectionDependencyFactory::Get();
  std::string media_stream_id("MediaStream-" + webrtc::CreateRandomUuid());
  Id(media_stream_id);
  scoped_refptr<MediaStreamInterface> stream =
      pcd_factory->CreateLocalMediaStream(media_stream_id);
  std::unique_ptr<CustomizedFramesCapturer> capturer(nullptr);
  if (parameters->VideoEnabled()) {
    encoded_ = true;
    webrtc::scoped_refptr<LocalEncodedCaptureTrackSource> video_device =
        LocalEncodedCaptureTrackSource::Create(parameters, encoder);
    if (video_device) {
      std::string video_track_id("VideoTrack-" + webrtc::CreateRandomUuid());
      webrtc::scoped_refptr<webrtc::VideoTrackInterface> video_track =
          pcd_factory->CreateLocalVideoTrack(video_track_id,
                                             video_device.get());
      stream->AddTrack(video_track);
    }
  }
  if (parameters->AudioEnabled()) {
    std::string audio_track_id("AudioTrack-" + webrtc::CreateRandomUuid());
    scoped_refptr<AudioTrackInterface> audio_track =
        pcd_factory->CreateLocalAudioTrack(audio_track_id);
    stream->AddTrack(audio_track);
  }
  media_stream_ = stream.get();
  media_stream_->AddRef();
}
#endif

LocalStream::LocalStream(std::shared_ptr<EncodedAudioStreamProvider> provider,
                         webrtc::VideoTrackSourceInterface* video_source)
    : encoded_audio_provider_(std::move(provider)) {
  auto* factory = PeerConnectionDependencyFactory::Get();
  auto stream = factory->CreateLocalMediaStream(
      "MediaStream-" + webrtc::CreateRandomUuid());
  auto track = factory->CreateLocalAudioTrack(
      "AudioTrack-" + webrtc::CreateRandomUuid(),
      encoded_audio_provider_->Source());
  if (!stream || !track || !stream->AddTrack(track))
    return;
  if (video_source) {
    if (!AddProcessedVideoTrack(stream.get(),
                                "VideoTrack-" + webrtc::CreateRandomUuid(),
                                video_source))
      return;
    has_video_ = true;
  }
  Id(stream->id());
  has_audio_ = true;
  MediaStream(stream.get());
}

std::shared_ptr<LocalStream> LocalStream::Create(
    std::shared_ptr<EncodedAudioStreamProvider> provider,
    webrtc::VideoTrackSourceInterface* video_source) {
  if (!provider)
    return nullptr;
  std::shared_ptr<LocalStream> stream(
      new LocalStream(std::move(provider), video_source));
  return stream->AudioEnabled() ? stream : nullptr;
}

RemoteStream::RemoteStream(MediaStreamInterface* media_stream,
                           const std::string& from)
    : origin_(from), encoded_audio_observation_(std::make_shared<EncodedAudioObservation>()) {
  RTC_CHECK(media_stream);
  Id(media_stream->id());
  media_stream_ = media_stream;
  media_stream_->AddRef();
}

RemoteStream::RemoteStream(
    const std::string& id,
    const std::string& from,
    const owt::base::SubscriptionCapabilities& subscription_capabilities,
    const owt::base::PublicationSettings& publication_settings)
    : Stream(id),
      origin_(from),
      encoded_audio_observation_(std::make_shared<EncodedAudioObservation>()),
      subscription_capabilities_(subscription_capabilities),
      publication_settings_(publication_settings) {}

std::string RemoteStream::Origin() {
  return origin_;
}

RemoteStream::RemoteStream(const std::string& id, const std::string& from)
    :Stream(id),
     origin_(from), encoded_audio_observation_(std::make_shared<EncodedAudioObservation>()) {
}

void RemoteStream::AttachEncodedAudioFrameObserver(
    std::shared_ptr<EncodedAudioFrameObserver> observer) {
  encoded_audio_observation_->Attach(std::move(observer));
}

void RemoteStream::DetachEncodedAudioFrameObserver() {
  encoded_audio_observation_->Attach(nullptr);
}

void RemoteStream::MediaStream(MediaStreamInterface* media_stream) {
  Stream::MediaStream(media_stream);
}
MediaStreamInterface* RemoteStream::MediaStream() {
  return media_stream_;
}

#ifdef OWT_ENABLE_QUIC
QuicStream::QuicStream(owt::quic::WebTransportStreamInterface* quic_stream,
           const std::string& session_id)
    : quic_stream_(quic_stream), session_id_(session_id), can_read_(true),
      can_write_(true), fin_read_(false) {
}

QuicStream::~QuicStream() {
}

size_t QuicStream::Write(uint8_t* data, size_t length) {
  if (quic_stream_ && data != nullptr && length > 0) {
    return quic_stream_->Write(data, length);
  }
  return 0;
}

size_t QuicStream::Read(uint8_t* data, size_t length) {
  if (quic_stream_ && data != nullptr && length > 0 && !fin_read_) {
    return quic_stream_->Read(data, length);
  } else {
    return 0;
  }
}

size_t QuicStream::ReadableBytes() const {
  if (quic_stream_ && !fin_read_) {
    return quic_stream_->ReadableBytes();
  } else {
    return 0;
  }
}

uint64_t QuicStream::BufferedDataBytes() const {
  if (quic_stream_) {
    return quic_stream_->BufferedDataBytes();
  } else {
    return 0;
  }
}

std::shared_ptr<owt::base::QuicStream> LocalStream::Stream() {
  return quic_stream_;
}
#endif
}  // namespace base
}  // namespace owt
