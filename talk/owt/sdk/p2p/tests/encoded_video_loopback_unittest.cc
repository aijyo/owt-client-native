// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

#include "owt/base/framegeneratorinterface.h"
#include "owt/base/videoframeprocessorinterface.h"
#include "owt/p2p/p2pclient.h"
#include "owt/p2p/p2ppublication.h"
#include "talk/owt/sdk/p2p/tests/fake_signaling_channel.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/task_queue/default_task_queue_factory.h"
#include "webrtc/rtc_base/win32_socket_init.h"

namespace owt {
namespace p2p {
namespace test {
namespace {
using namespace owt::base;
using namespace std::chrono_literals;
constexpr int kWidth = 160;
constexpr int kHeight = 96;
constexpr std::array<uint8_t, 7> kMarker{0x42, 0x91, 0xfc, 0x2c,
                                         0x7d, 0x99, 0xb6};

class GrayGenerator final : public VideoFrameGeneratorInterface {
 public:
  uint32_t GenerateNextFrame(uint8_t* buffer,
                             const uint32_t capacity) override {
    if (capacity < GetNextFrameSize())
      return 0;
    std::fill_n(buffer, GetNextFrameSize(), 128);
    return GetNextFrameSize();
  }
  uint32_t GetNextFrameSize() override { return kWidth * kHeight * 3 / 2; }
  int GetHeight() override { return kHeight; }
  int GetWidth() override { return kWidth; }
  int GetFps() override { return 15; }
  VideoFrameCodec GetType() override { return I420; }
};

class PaintLuma final : public VideoFrameProcessorInterface {
 public:
  bool ProcessFrame(const MutableI420VideoFrame& frame) override {
    const int pulse = (frames_++ % 2) * 12;
    for (int y = 0; y < frame.height; ++y) {
      auto* row = frame.y + y * frame.stride_y;
      std::fill_n(row, frame.width / 2, 40 + pulse);
      std::fill(row + frame.width / 2, row + frame.width, 202 - pulse);
    }
    return true;
  }

 private:
  int frames_ = 0;
};

struct Trace {
  void Record(uint32_t timestamp) {
    std::lock_guard lock(mutex);
    timestamps.push_back(timestamp);
    if (timestamps.size() > 128)
      timestamps.pop_front();
  }
  bool WasMarked(uint32_t timestamp) {
    std::lock_guard lock(mutex);
    return std::find(timestamps.begin(), timestamps.end(), timestamp) !=
           timestamps.end();
  }
  std::mutex mutex;
  std::deque<uint32_t> timestamps;
  std::atomic<int> stamped{0}, restored{0}, decoded{0}, decoded_marked{0};
};

class MarkedPayload final : public EncodedVideoFrameProcessor {
 public:
  explicit MarkedPayload(std::shared_ptr<Trace> trace)
      : trace_(std::move(trace)) {}
  EncodedVideoFrameAction OnEncodedVideoFrame(
      const EncodedVideoFrameView& frame,
      std::vector<uint8_t>& replacement) override {
    if (frame.mime_type != "video/VP8" || !frame.size)
      return EncodedVideoFrameAction::kForward;
    if (frame.direction == EncodedVideoFrameDirection::kSend) {
      replacement.assign(frame.data, frame.data + frame.size);
      replacement.insert(replacement.end(), kMarker.begin(), kMarker.end());
      ++trace_->stamped;
      return EncodedVideoFrameAction::kReplace;
    }
    if (frame.size <= kMarker.size() ||
        !std::equal(kMarker.begin(), kMarker.end(),
                    frame.data + frame.size - kMarker.size()))
      return EncodedVideoFrameAction::kForward;
    replacement.assign(frame.data, frame.data + frame.size - kMarker.size());
    trace_->Record(frame.rtp_timestamp);
    ++trace_->restored;
    return EncodedVideoFrameAction::kReplace;
  }

 private:
  std::shared_ptr<Trace> trace_;
};

class CheckDecodedPixels final : public VideoFrameProcessorInterface {
 public:
  explicit CheckDecodedPixels(std::shared_ptr<Trace> trace)
      : trace_(std::move(trace)) {}
  bool ProcessFrame(const MutableI420VideoFrame& frame) override {
    const auto* row = frame.y + (frame.height / 2) * frame.stride_y;
    if (row[frame.width / 4] < 70 && row[3 * frame.width / 4] > 170) {
      ++trace_->decoded;
      if (trace_->WasMarked(frame.rtp_timestamp))
        ++trace_->decoded_marked;
    }
    return true;
  }

 private:
  std::shared_ptr<Trace> trace_;
};

class VideoObserver final : public P2PClientObserver,
                            public owt::base::StreamObserver {
 public:
  explicit VideoObserver(std::shared_ptr<Trace> trace)
      : encoded(std::make_shared<MarkedPayload>(trace)),
        pixels(std::make_shared<CheckDecodedPixels>(trace)) {}
  void OnStreamAdded(std::shared_ptr<RemoteStream> stream) override {
    stream->AddObserver(*this);
    stream->AttachEncodedVideoFrameProcessor(encoded);
    EXPECT_TRUE(stream->SetVideoFrameProcessor("", pixels));
    std::lock_guard lock(mutex);
    remotes_.push_back(std::move(stream));
  }
  std::shared_ptr<RemoteStream> Remote() {
    std::lock_guard lock(mutex);
    return remotes_.empty() ? nullptr : remotes_.back();
  }
  void RemoveStreamObservers() {
    std::lock_guard lock(mutex);
    for (auto& remote : remotes_)
      remote->RemoveObserver(*this);
  }
  const std::shared_ptr<MarkedPayload> encoded;
  void OnEnded() override { ended = true; }
  std::atomic<bool> ended{false};

 private:
  const std::shared_ptr<CheckDecodedPixels> pixels;
  std::mutex mutex;
  std::vector<std::shared_ptr<RemoteStream>> remotes_;
};

// Opt-in: exercises real ICE, DTLS, VP8 packetization, and the built-in
// decoder.
TEST(EncodedVideoLoopback,
     DISABLED_TransformsPixelsAndEncodedPayloadOnBothPeers) {
  webrtc::WinsockInitializer sockets;
  ASSERT_EQ(0, sockets.error());
  auto parameters =
      std::make_shared<LocalCustomizedStreamParameters>(false, true);
  parameters->Resolution(kWidth, kHeight);
  parameters->Fps(15);
  auto local =
      LocalStream::Create(parameters, std::make_unique<GrayGenerator>());
  ASSERT_TRUE(local);
  auto trace = std::make_shared<Trace>();
  ASSERT_TRUE(local->SetVideoFrameProcessor("", std::make_shared<PaintLuma>()));
  auto marker = std::make_shared<MarkedPayload>(trace);
  local->AttachEncodedVideoFrameProcessor(marker);
  auto queues = webrtc::CreateDefaultTaskQueueFactory();
  std::shared_ptr<P2PSignalingChannelInterface> signaling =
      std::make_shared<FakeSignalingChannel>(
          queues->CreateTaskQueue("video-loopback-signaling",
                                  webrtc::TaskQueueFactory::Priority::kNormal));
  P2PClientConfiguration config;
  config.video_encodings.emplace_back(
      VideoCodecParameters(VideoCodec::kVp8, ""), 0, false);
  VideoObserver observer(trace);
  auto sender = std::make_shared<P2PClient>(config, signaling);
  auto receiver = std::make_shared<P2PClient>(config, signaling);
  receiver->AddObserver(observer);
  sender->Connect("", "client1", nullptr, nullptr);
  receiver->Connect("", "client2", nullptr, nullptr);
  sender->AddAllowedRemoteId("client2");
  receiver->AddAllowedRemoteId("client1");
  auto failed = std::make_shared<std::atomic<bool>>(false);
  auto publication =
      std::make_shared<std::atomic<std::shared_ptr<P2PPublication>>>();
  sender->Publish(
      "client2", local,
      [publication](std::shared_ptr<P2PPublication> pub) {
        publication->store(std::move(pub));
      },
      [failed](std::unique_ptr<Exception> error) {
        ADD_FAILURE() << error->Message();
        *failed = true;
      });
  auto wait_for = [&](auto predicate, auto duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (!*failed && !predicate() &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(20ms);
    return predicate();
  };
  const bool received =
      wait_for([&] { return trace->decoded_marked.load() >= 3; }, 15s);
  EXPECT_TRUE(received) << "stamped=" << trace->stamped
                        << " restored=" << trace->restored
                        << " decoded patterned frames=" << trace->decoded;
  if (received) {
    auto remote = observer.Remote();
    if (remote) {
      local->DetachEncodedVideoFrameProcessor();
      remote->DetachEncodedVideoFrameProcessor();
      const int before = trace->decoded;
      EXPECT_TRUE(wait_for([&] { return trace->decoded >= before + 5; }, 5s));
      const int marked = trace->decoded_marked;
      remote->AttachEncodedVideoFrameProcessor(observer.encoded);
      local->AttachEncodedVideoFrameProcessor(marker);
      EXPECT_TRUE(
          wait_for([&] { return trace->decoded_marked >= marked + 3; }, 5s));
      if (auto pub = publication->load()) {
        pub->Stop();
        const bool ended = wait_for([&] { return observer.ended.load(); }, 5s);
        EXPECT_TRUE(ended);
        if (ended) {
          const int stopped_at = trace->decoded_marked;
          sender->Publish("client2", local, nullptr,
                          [failed](std::unique_ptr<Exception> error) {
                            ADD_FAILURE() << error->Message();
                            *failed = true;
                          });
          EXPECT_TRUE(wait_for(
              [&] {
                return observer.Remote() != remote &&
                       trace->decoded_marked >= stopped_at + 3;
              },
              6s));
        }
      } else {
        ADD_FAILURE() << "Missing local publication";
      }
    } else {
      ADD_FAILURE() << "Missing remote stream";
    }
  }
  signaling->RemoveObserver(*sender);
  signaling->RemoveObserver(*receiver);
  receiver->RemoveObserver(observer);
  sender->Stop("client2", nullptr, nullptr);
  receiver->Stop("client1", nullptr, nullptr);
  observer.RemoveStreamObservers();
}
}  // namespace
}  // namespace test
}  // namespace p2p
}  // namespace owt
