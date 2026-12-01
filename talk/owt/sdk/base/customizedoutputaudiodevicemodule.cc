// Copyright (C) <2023> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/customizedoutputaudiodevicemodule.h"
#include "rtc_base/platform_thread.h"
#include "third_party/webrtc/api/task_queue/default_task_queue_factory.h"
#include "third_party/webrtc/rtc_base/time_utils.h"
// M151: system_wrappers/include/sleep.h was removed; the remaining
// sleep helper is Thread::SleepMs.
#include "rtc_base/thread.h"
// M151: AudioDeviceBuffer (and AudioDeviceModuleImpl::Create) now take a const Environment&
// instead of a TaskQueueFactory*. CreateEnvironment() supplies the default clock and
// task queue factory, which is what the old task_queue_factory_ member provided.
#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"

namespace owt {
namespace base {
CustomizedOutputAudioDeviceModule::CustomizedOutputAudioDeviceModule()
    : env_(webrtc::CreateEnvironment()),
      task_queue_factory_(webrtc::CreateDefaultTaskQueueFactory()),
      audio_device_buffer_(
          new webrtc::AudioDeviceBuffer(env_)),
      playout_frames_in_10ms_(48000 / 100) {}

int32_t CustomizedOutputAudioDeviceModule::RegisterAudioCallback(
    webrtc::AudioTransport* audioCallback) {
  return audio_device_buffer_->RegisterAudioCallback(audioCallback);
}

int32_t CustomizedOutputAudioDeviceModule::StopPlayout() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    playing_ = false;
  }
  if (play_thread_.get()) {
    play_thread_->Finalize();
    play_thread_.reset();
  }
  return 0;
}

int32_t CustomizedOutputAudioDeviceModule::PlayoutIsAvailable(bool* available) {
  *available = true;
  return 0;
}

int32_t CustomizedOutputAudioDeviceModule::InitPlayout() {
  const std::lock_guard<std::mutex> lock(mutex_);
  if (audio_device_buffer_.get()) {
    audio_device_buffer_->SetPlayoutSampleRate(48000);
    audio_device_buffer_->SetPlayoutChannels(2);
  }
  return 0;
}

bool CustomizedOutputAudioDeviceModule::PlayThreadProcess() {
  if (!playing_)
    return false;
  int64_t current_time = webrtc::TimeMillis();

  mutex_.lock();
  if (last_call_millis_ == 0 || current_time - last_call_millis_ >= 10) {
    mutex_.unlock();
    audio_device_buffer_->RequestPlayoutData(playout_frames_in_10ms_);
    mutex_.lock();
    last_call_millis_ = current_time;
  }
  mutex_.unlock();
  int64_t delta_time = webrtc::TimeMillis() - current_time;
  if (delta_time < 10) {
    webrtc::Thread::SleepMs(10 - delta_time);
  }
  return true;
}

int32_t CustomizedOutputAudioDeviceModule::StartPlayout() {
  if (playing_)
    return 0;

  playing_ = true;
  play_thread_ =
      std::make_unique<webrtc::PlatformThread>(webrtc::PlatformThread::SpawnJoinable(
          [this] {
            while (PlayThreadProcess()) {
            }
          },
          "fake_audio_play_thread",
          webrtc::ThreadAttributes().SetPriority(webrtc::ThreadPriority::kRealtime)));
  return 0;
}

bool CustomizedOutputAudioDeviceModule::Playing() const {
  return playing_;
}

bool CustomizedOutputAudioDeviceModule::Recording() const {
  return true;
}

int32_t CustomizedOutputAudioDeviceModule::StereoPlayoutIsAvailable(
    bool* available) const {
  *available = true;
  return 0;
}

int32_t CustomizedOutputAudioDeviceModule::StereoRecordingIsAvailable(
    bool* available) const {
  *available = true;
  return 0;
}

}  // namespace base
}  // namespace owt