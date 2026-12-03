// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include "talk/owt/sdk/p2p/tests/fake_signaling_channel.h"

#include "owt/base/encodedaudiostreamprovider.h"
#include "owt/base/audioframeprocessorinterface.h"
#include "owt/base/globalconfiguration.h"
#include "owt/p2p/p2pclient.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/task_queue/default_task_queue_factory.h"
#include "webrtc/rtc_base/win32_socket_init.h"

namespace owt::p2p::test {
namespace {
using namespace owt::base;
using namespace std::chrono_literals;
const std::vector<uint8_t> kTestPayload{0xAC, 0x00, 0x7F, 0xB2};

// Each byte describes whether the corresponding 10 ms block contains both
// positive and negative samples. Silence produces a different RTP payload.
const std::vector<uint8_t> kTonePayload{1, 1};

class ToneGenerator final : public AudioFrameGeneratorInterface {
 public:
  uint32_t GenerateFramesForNext10Ms(uint8_t* buffer,
                                     uint32_t capacity) override {
    std::array<int16_t, 480> samples;
    if (capacity < sizeof(samples))
      return 0;
    for (size_t i = 0; i < samples.size(); ++i)
      samples[i] = (i / 48) % 2 ? -8192 : 8192;
    std::memcpy(buffer, samples.data(), sizeof(samples));
    return sizeof(samples);
  }
  int GetSampleRate() override { return 48000; }
  int GetChannelNumber() override { return 1; }
};

class ToneEncoder final : public AudioEncoderInterface {
 public:
  std::unique_ptr<AudioEncoderInterface> Copy() const override {
    return std::make_unique<ToneEncoder>();
  }
  bool InitEncoderContext(const AudioCodecSettings& settings) override {
    blocks_ = 0;
    return settings.encoder_sample_rate_hz == 48000 &&
           settings.packet_time_ms == 20;
  }
  AudioEncodeStatus EncodeOneFrame(const int16_t* pcm,
                                   size_t count,
                                   uint32_t,
                                   uint8_t* payload,
                                   size_t capacity,
                                   size_t& written) override {
    written = 0;
    if (count != 480 || capacity < signs_.size())
      return AudioEncodeStatus::kError;
    const auto extremes = std::minmax_element(pcm, pcm + count);
    signs_[blocks_++] = *extremes.first < -16 && *extremes.second > 16;
    if (blocks_ < signs_.size())
      return AudioEncodeStatus::kNeedMoreInput;
    std::copy(signs_.begin(), signs_.end(), payload);
    written = signs_.size();
    blocks_ = 0;
    return AudioEncodeStatus::kPacket;
  }
  void Release() override {}

 private:
  std::array<uint8_t, 2> signs_{};
  size_t blocks_ = 0;
};

class SilentDecoder final : public AudioDecoderInterface {
 public:
  SilentDecoder(std::shared_ptr<std::atomic<int>> count,
                std::vector<uint8_t> expected)
      : count_(std::move(count)), expected_(std::move(expected)) {}
  std::unique_ptr<AudioDecoderInterface> Copy() const override {
    return std::make_unique<SilentDecoder>(count_, expected_);
  }
  bool InitDecodeContext(const AudioCodecSettings&) override { return true; }
  bool OnEncodedFrame(const uint8_t* payload,
                      size_t size,
                      int16_t* pcm,
                      size_t capacity,
                      size_t& written) override {
    if (size != expected_.size() ||
        !std::equal(payload, payload + size, expected_.begin()))
      return false;
    std::fill_n(pcm, capacity, 0);
    written = capacity;
    ++*count_;
    return true;
  }
  void Release() override {}

 private:
  std::shared_ptr<std::atomic<int>> count_;
  const std::vector<uint8_t> expected_;
};

class PayloadObserver final : public EncodedAudioFrameObserver {
 public:
  explicit PayloadObserver(const std::vector<uint8_t>& expected)
      : expected_(expected) {}
  void OnEncodedFrame(const ReceivedEncodedAudioFrame& frame) override {
    if (frame.size == 2 && frame.data[0] == 0 && frame.data[1] == 0)
      ++silent_packets;
    if (frame.size == expected_.size() &&
        std::equal(frame.data, frame.data + frame.size, expected_.begin())) {
      ++received;
    }
  }
  std::atomic<int> received{0};
  std::atomic<int> silent_packets{0};

 private:
  const std::vector<uint8_t> expected_;
};

class FillPcm final : public AudioFrameProcessorInterface {
 public:
  explicit FillPcm(int16_t value) : value_(value) {}
  void Process(int16_t* data, int, size_t channels, size_t frames) override {
    std::fill_n(data, channels * frames, value_);
  }

 private:
  const int16_t value_;
};

class StreamObserver final : public P2PClientObserver,
                             public AudioPlayerInterface {
 public:
  explicit StreamObserver(const std::vector<uint8_t>& expected)
      : payload(std::make_shared<PayloadObserver>(expected)) {}
  void OnStreamAdded(std::shared_ptr<RemoteStream> stream) override {
    stream->AttachEncodedAudioFrameObserver(payload);
    stream->AttachAudioPlayer(*this);
    std::lock_guard lock(mutex);
    remote = std::move(stream);
  }
  std::mutex mutex;
  std::atomic<int> edited_frames{0};
  void OnData(const void* data,
              int bits,
              int,
              size_t channels,
              size_t frames) override {
    auto* samples = static_cast<const int16_t*>(data);
    if (bits == 16 && frames && channels &&
        std::all_of(samples, samples + frames * channels,
                    [](int16_t sample) { return sample == 432; }))
      ++edited_frames;
  }
  std::shared_ptr<RemoteStream> remote;
  std::shared_ptr<PayloadObserver> payload;
};

void ExerciseLoopback(
    const AudioCodecFormat& format,
    std::shared_ptr<LocalStream> local,
    std::shared_ptr<std::atomic<int>> decoded,
    const std::vector<uint8_t>& expected,
    std::shared_ptr<EncodedAudioStreamProvider> provider = nullptr) {
  SCOPED_TRACE(format.name);
  ASSERT_TRUE(local);
  auto queues = webrtc::CreateDefaultTaskQueueFactory();
  std::shared_ptr<P2PSignalingChannelInterface> signaling =
      std::make_shared<FakeSignalingChannel>(
          queues->CreateTaskQueue("encoded-audio-signaling",
                                  webrtc::TaskQueueFactory::Priority::kNormal));
  P2PClientConfiguration config;
  config.audio_encodings.emplace_back(AudioCodecParameters(format), 0);
  StreamObserver observer(expected);
  auto sender = std::make_shared<P2PClient>(config, signaling);
  auto receiver = std::make_shared<P2PClient>(config, signaling);
  receiver->AddObserver(observer);
  sender->Connect("", "client1", nullptr, nullptr);
  receiver->Connect("", "client2", nullptr, nullptr);
  sender->AddAllowedRemoteId("client2");
  receiver->AddAllowedRemoteId("client1");
  auto failed = std::make_shared<std::atomic<bool>>(false);
  sender->Publish("client2", local, nullptr,
                  [failed](std::unique_ptr<Exception> error) {
                    ADD_FAILURE() << error->Message();
                    failed->store(true);
                  });
  uint32_t timestamp = 0;
  auto send_until = [&](auto predicate, auto timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!failed->load() && !predicate() &&
           std::chrono::steady_clock::now() < deadline) {
      if (provider) {
        provider->SendOneFrame(kTestPayload, timestamp, 960);
        timestamp += 960;
      }
      std::this_thread::sleep_for(20ms);
    }
    return predicate();
  };
  const bool received = send_until(
      [&] {
        return observer.payload->received.load() >= 3 && decoded->load() >= 3;
      },
      12s);
  EXPECT_TRUE(received) << "observed=" << observer.payload->received
                        << " decoded=" << *decoded;
  if (received) {
    std::shared_ptr<RemoteStream> remote;
    {
      std::lock_guard lock(observer.mutex);
      remote = observer.remote;
    }
    if (remote) {
      EXPECT_EQ(1u, remote->AudioTrackIds().size());
      EXPECT_TRUE(
          remote->SetAudioFrameProcessor("", std::make_shared<FillPcm>(432)));
      EXPECT_TRUE(send_until([&] { return observer.edited_frames >= 3; }, 3s));
      EXPECT_TRUE(remote->SetAudioFrameProcessor("", nullptr));
    }
    EXPECT_FALSE(
        local->SetAudioFrameProcessor("unknown", std::make_shared<FillPcm>(0)));
    if (provider) {
      EXPECT_FALSE(
          local->SetAudioFrameProcessor("", std::make_shared<FillPcm>(0)));
      EXPECT_FALSE(local->SetAudioCaptureFrameProcessor(
          "", std::make_shared<FillPcm>(0)));
    } else {
      EXPECT_TRUE(
          local->SetAudioFrameProcessor("", std::make_shared<FillPcm>(0)));
      const int silent = observer.payload->silent_packets;
      EXPECT_TRUE(send_until(
          [&] { return observer.payload->silent_packets >= silent + 3; }, 3s));
      EXPECT_TRUE(local->SetAudioFrameProcessor("", nullptr));
      const int tones = observer.payload->received;
      EXPECT_TRUE(send_until(
          [&] { return observer.payload->received >= tones + 3; }, 3s));
      EXPECT_TRUE(local->SetAudioCaptureFrameProcessor(
          "", std::make_shared<FillPcm>(0)));
      const int before_capture_edit = observer.payload->silent_packets;
      EXPECT_TRUE(send_until(
          [&] {
            return observer.payload->silent_packets >= before_capture_edit + 3;
          },
          3s));
      EXPECT_TRUE(local->SetAudioCaptureFrameProcessor("", nullptr));
      const int before_restore = observer.payload->received;
      EXPECT_TRUE(send_until(
          [&] { return observer.payload->received >= before_restore + 3; },
          3s));
    }
  }
  if (received && provider) {
    std::shared_ptr<RemoteStream> remote;
    {
      std::lock_guard lock(observer.mutex);
      remote = observer.remote;
    }
    remote->DetachEncodedAudioFrameObserver();
    const int before = decoded->load();
    EXPECT_TRUE(send_until([&] { return decoded->load() >= before + 3; }, 2s));
    const int observed = observer.payload->received.load();
    remote->AttachEncodedAudioFrameObserver(observer.payload);
    EXPECT_TRUE(send_until(
        [&] { return observer.payload->received.load() >= observed + 2; }, 2s));
    local->DisableAudio();
    EXPECT_FALSE(provider->SendOneFrame(kTestPayload, timestamp, 960));
    local->EnableAudio();
    EXPECT_TRUE(send_until(
        [&] { return observer.payload->received.load() >= observed + 5; }, 2s));
  }
  std::shared_ptr<RemoteStream> observed_stream;
  {
    std::lock_guard lock(observer.mutex);
    observed_stream = observer.remote;
  }
  if (observed_stream)
    observed_stream->DetachAudioPlayer();
  signaling->RemoveObserver(*sender);
  signaling->RemoveObserver(*receiver);
  receiver->RemoveObserver(observer);
  sender->Stop("client2", nullptr, nullptr);
  receiver->Stop("client1", nullptr, nullptr);
}
// Opt-in: uses actual ICE/DTLS sockets and the host's audio playout device.
TEST(EncodedAudioLoopback, DISABLED_ProviderPublishesPayloadAndDecoderPlays) {
  webrtc::WinsockInitializer sockets;
  ASSERT_EQ(0, sockets.error());
  AudioCodecSettings direct;
  direct.format = {"x-owt-loopback", 48000, 1, {{"profile", "1"}}};
  direct.bitrate_bps = 6000;
  AudioCodecSettings pcm = direct;
  pcm.format.name = "x-owt-pcm-loopback";
  auto direct_decoded = std::make_shared<std::atomic<int>>(0);
  auto pcm_decoded = std::make_shared<std::atomic<int>>(0);
  // LocalStream's first factory snapshot must include both send paths.
  GlobalConfiguration::SetCustomizedAudioInputEnabled(
      true, std::make_unique<ToneGenerator>());
  ASSERT_TRUE(GlobalConfiguration::SetCustomizedAudioDecoderEnabled(
      direct, std::make_unique<SilentDecoder>(direct_decoded, kTestPayload)));
  ASSERT_TRUE(GlobalConfiguration::SetCustomizedAudioEncoderEnabled(
      pcm, std::make_unique<ToneEncoder>()));
  ASSERT_TRUE(GlobalConfiguration::SetCustomizedAudioDecoderEnabled(
      pcm, std::make_unique<SilentDecoder>(pcm_decoded, kTonePayload)));
  auto provider = EncodedAudioStreamProvider::Create(direct.format);
  ASSERT_TRUE(provider);
  ExerciseLoopback(direct.format, LocalStream::Create(provider), direct_decoded,
                   kTestPayload, provider);
  int error = 0;
  auto audio =
      LocalStream::Create(LocalCameraStreamParameters(true, false), error);
  ASSERT_EQ(0, error);
  ExerciseLoopback(pcm.format, audio, pcm_decoded, kTonePayload);
}
}  // namespace
}  // namespace owt::p2p::test
