// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/encodedvideoframepipeline.h"

#include "testing/gtest/include/gtest/gtest.h"
#include "webrtc/api/make_ref_counted.h"
#include "webrtc/api/task_queue/default_task_queue_factory.h"
#include "webrtc/modules/rtp_rtcp/source/rtp_sender_video_frame_transformer_delegate.h"

namespace owt {
namespace base {
namespace {
using Frame = std::unique_ptr<webrtc::TransformableFrameInterface>;
const std::vector<uint8_t> kOriginal{1, 2, 3};
const std::vector<uint8_t> kRewritten{5, 4};

class CaptureFrame : public webrtc::FrameTransformerInterface {
 public:
  void Transform(Frame frame) override { last = std::move(frame); }
  Frame last;
};

Frame NativeVideoFrame(uint32_t ssrc) {
  auto queues = webrtc::CreateDefaultTaskQueueFactory();
  auto capture = webrtc::make_ref_counted<CaptureFrame>();
  auto sender =
      webrtc::make_ref_counted<webrtc::RTPSenderVideoFrameTransformerDelegate>(
          nullptr, capture, ssrc, "high", queues.get());
  webrtc::EncodedImage encoded;
  encoded.SetEncodedData(
      webrtc::EncodedImageBuffer::Create(kOriginal.data(), kOriginal.size()));
  encoded.set_frame_type(webrtc::VideoFrameType::kVideoFrameKey);
  sender->TransformFrame(98, webrtc::kVideoCodecVP8, 12345, encoded,
                         webrtc::RTPVideoHeader(), webrtc::TimeDelta::Zero());
  return std::move(capture->last);
}

class RecordingSink : public webrtc::TransformedFrameCallback {
 public:
  void OnTransformedFrame(Frame frame) override {
    ++calls;
    last = std::move(frame);
  }
  std::vector<uint8_t> Bytes() const {
    auto bytes = last->GetData();
    return {bytes.begin(), bytes.end()};
  }
  int calls = 0;
  Frame last;
};

class TestProcessor : public EncodedVideoFrameProcessor {
 public:
  EncodedVideoFrameAction OnEncodedVideoFrame(
      const EncodedVideoFrameView& frame,
      std::vector<uint8_t>& replacement) override {
    EXPECT_EQ("video/VP8", frame.mime_type);
    EXPECT_EQ(EncodedVideoFrameDirection::kSend, frame.direction);
    EXPECT_EQ("track", frame.track_id);
    EXPECT_EQ("high", frame.rid);
    EXPECT_EQ(98, frame.payload_type);
    EXPECT_EQ(12345u, frame.rtp_timestamp);
    EXPECT_TRUE(frame.is_key_frame);
    last_ssrc = frame.ssrc;
    seen.assign(frame.data, frame.data + frame.size);
    replacement = output;
    ++calls;
    return action;
  }
  int calls = 0;
  uint32_t last_ssrc = 0;
  std::vector<uint8_t> seen;
  std::vector<uint8_t> output = kRewritten;
  EncodedVideoFrameAction action = EncodedVideoFrameAction::kReplace;
};

TEST(EncodedVideoFramePipeline,
     RewritesOriginalNativeFrameAndRoutesBySimulcastSsrc) {
  auto transform = webrtc::make_ref_counted<EncodedVideoFrameTransformer>();
  auto first = webrtc::make_ref_counted<RecordingSink>();
  auto second = webrtc::make_ref_counted<RecordingSink>();
  transform->RegisterTransformedFrameSinkCallback(first, 11);
  transform->RegisterTransformedFrameSinkCallback(second, 22);
  auto state = std::make_shared<EncodedVideoProcessing>();
  auto processor = std::make_shared<TestProcessor>();
  state->Attach(processor);
  transform->SetStreams("track", {state});
  auto frame = NativeVideoFrame(22);
  auto identity = frame.get();
  transform->Transform(std::move(frame));
  EXPECT_EQ(0, first->calls);
  ASSERT_EQ(1, second->calls);
  EXPECT_EQ(identity, second->last.get());
  EXPECT_EQ(22u, processor->last_ssrc);
  EXPECT_EQ(kOriginal, processor->seen);
  EXPECT_EQ(kRewritten, second->Bytes());
  transform->UnregisterTransformedFrameSinkCallback(22);
  transform->Transform(NativeVideoFrame(22));
  EXPECT_EQ(1, processor->calls);
  EXPECT_EQ(0, first->calls);
  EXPECT_EQ(1, second->calls);
}

TEST(EncodedVideoFramePipeline, DropDetachAndReattachKeepTheOriginalSink) {
  auto transform = webrtc::make_ref_counted<EncodedVideoFrameTransformer>();
  auto sink = webrtc::make_ref_counted<RecordingSink>();
  transform->RegisterTransformedFrameSinkCallback(sink, 11);
  auto state = std::make_shared<EncodedVideoProcessing>();
  auto processor = std::make_shared<TestProcessor>();
  transform->SetStreams("track", {state});
  state->Attach(processor);
  processor->action = EncodedVideoFrameAction::kDrop;
  transform->Transform(NativeVideoFrame(11));
  processor->action = EncodedVideoFrameAction::kReplace;
  processor->output.clear();
  transform->Transform(NativeVideoFrame(11));
  EXPECT_EQ(0, sink->calls);
  state->Attach(nullptr);
  transform->Transform(NativeVideoFrame(11));
  ASSERT_EQ(1, sink->calls);
  EXPECT_EQ(kOriginal, sink->Bytes());
  state->Attach(processor);
  processor->action = EncodedVideoFrameAction::kForward;
  transform->Transform(NativeVideoFrame(11));
  EXPECT_EQ(3, processor->calls);
  EXPECT_EQ(kOriginal, sink->Bytes());
  transform->SetStreams("", {});
  transform->Transform(NativeVideoFrame(11));
  EXPECT_EQ(3, processor->calls);
  EXPECT_EQ(3, sink->calls);
}
}  // namespace
}  // namespace base
}  // namespace owt
