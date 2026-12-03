// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/videotrackprocessing.h"

#include "testing/gtest/include/gtest/gtest.h"
#include "api/make_ref_counted.h"
#include "api/video/i420_buffer.h"
#include "talk/owt/sdk/base/nativehandlebuffer.h"
#include "pc/video_track_source.h"
#include "talk/owt/sdk/base/webrtcvideorendererimpl.h"

namespace owt {
namespace base {
namespace {

class EditCorners : public VideoFrameProcessorInterface {
 public:
  bool ProcessFrame(const MutableI420VideoFrame& frame) override {
    ++calls;
    EXPECT_EQ(frame.rotation, 90);
    EXPECT_EQ(frame.rtp_timestamp, 1234u);
    EXPECT_EQ(frame.timestamp_us, 1000000);
    frame.y[(frame.height - 1) * frame.stride_y + frame.width - 1] = 92;
    frame.u[((frame.height - 1) / 2) * frame.stride_u + (frame.width - 1) / 2] =
        74;
    frame.v[0] = 56;
    return deliver;
  }
  int calls = 0;
  bool deliver = true;
};

webrtc::VideoFrame TestFrame(
    webrtc::scoped_refptr<webrtc::VideoFrameBuffer> buffer) {
  return webrtc::VideoFrame::Builder()
      .set_video_frame_buffer(buffer)
      .set_rotation(webrtc::kVideoRotation_90)
      .set_timestamp_us(1000000)
      .set_rtp_timestamp(1234)
      .set_id(87)
      .set_is_repeat_frame(true)
      .set_update_rect(webrtc::VideoFrame::UpdateRect{0, 0, 1, 1})
      .build();
}

TEST(VideoTrackProcessing, IsolatedPixelsOddDimensionsAndFrameMetadata) {
  VideoProcessorSlot slot;
  auto original = webrtc::I420Buffer::Create(5, 3);
  webrtc::I420Buffer::SetBlack(original.get());
  const auto frame = TestFrame(original);
  auto processor = std::make_shared<EditCorners>();
  slot.Set(processor);
  auto edited = slot.Process(frame);
  ASSERT_TRUE(edited);
  EXPECT_EQ(processor->calls, 1);
  const auto* pixels = edited->video_frame_buffer()->GetI420();
  ASSERT_NE(pixels, nullptr);
  EXPECT_EQ(pixels->DataY()[2 * pixels->StrideY() + 4], 92);
  EXPECT_EQ(pixels->DataU()[pixels->StrideU() + 2], 74);
  EXPECT_EQ(pixels->DataV()[0], 56);
  EXPECT_NE(original->DataV()[0], 56);
  EXPECT_EQ(edited->id(), frame.id());
  EXPECT_EQ(edited->rotation(), frame.rotation());
  EXPECT_EQ(edited->timestamp_us(), frame.timestamp_us());
  EXPECT_EQ(edited->rtp_timestamp(), frame.rtp_timestamp());
  EXPECT_FALSE(edited->is_repeat_frame());
  EXPECT_EQ(edited->update_rect().width, 5);
  EXPECT_EQ(edited->update_rect().height, 3);
  processor->deliver = false;
  EXPECT_FALSE(slot.Process(frame));
  slot.Set(nullptr);
  auto restored = slot.Process(frame);
  EXPECT_EQ(restored->video_frame_buffer(), original);
  EXPECT_EQ(restored->update_rect().width, 5);
  EXPECT_FALSE(restored->is_repeat_frame());
}

TEST(VideoTrackProcessing, PassthroughAndIndependentProcessorSlots) {
  VideoProcessorSlot track_a;
  VideoProcessorSlot track_b;
  const auto frame =
      TestFrame(webrtc::make_ref_counted<NativeHandleBuffer>(nullptr, 5, 3));
  const auto passthrough = track_a.Process(frame);
  ASSERT_TRUE(passthrough);
  EXPECT_EQ(frame.video_frame_buffer(), passthrough->video_frame_buffer());
  EXPECT_TRUE(passthrough->is_repeat_frame());
  EXPECT_EQ(passthrough->update_rect().width, 1);
  auto edit = std::make_shared<EditCorners>();
  track_a.Set(edit);
  EXPECT_FALSE(track_a.Process(frame));
  EXPECT_EQ(edit->calls, 0);
  EXPECT_TRUE(track_b.Process(frame));
}

TEST(VideoTrackProcessing, NativeRendererChecksConcreteLayout) {
  int native = 7;
  auto image = webrtc::make_ref_counted<NativeHandleBuffer>(
      &native, 5, 3, NativeHandleBuffer::Layout::kD3D11Image);
  EXPECT_EQ(NativeHandleBuffer::Find(image.get(),
                                     NativeHandleBuffer::Layout::kD3D11Image),
            &native);
  EXPECT_EQ(NativeHandleBuffer::Find(image.get(),
                                     NativeHandleBuffer::Layout::kD3D11VA),
            nullptr);
  EXPECT_EQ(NativeHandleBuffer::Find(image.get(),
                                     NativeHandleBuffer::Layout::kVaSurface),
            nullptr);
  EXPECT_FALSE(image->ToI420());

  int releases = 0;
  {
    auto lease = std::shared_ptr<int>(new int(1), [&](int* surface) {
      ++releases;
      delete surface;
    });
    auto surface = webrtc::make_ref_counted<NativeHandleBuffer>(
        std::move(lease), 5, 3, NativeHandleBuffer::Layout::kVaSurface);
    VideoProcessorSlot slot;
    slot.Set(std::make_shared<EditCorners>());
    EXPECT_FALSE(slot.Process(TestFrame(surface)));
    EXPECT_EQ(releases, 0);
  }
  EXPECT_EQ(releases, 1);
}

class RawCapture : public webrtc::VideoTrackSource {
 public:
  RawCapture() : VideoTrackSource(false) {}
  webrtc::VideoBroadcaster camera;

 private:
  webrtc::VideoSourceInterface<webrtc::VideoFrame>* source() override {
    return &camera;
  }
};

class LastFrame : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
 public:
  void OnFrame(const webrtc::VideoFrame& input) override { last = input; }
  std::optional<webrtc::VideoFrame> last;
};

TEST(VideoTrackProcessing, SingleCaptureEditFeedsPreviewAndSender) {
  auto capture = webrtc::make_ref_counted<RawCapture>();
  auto slot = std::make_shared<VideoProcessorSlot>();
  auto source = MakeProcessingVideoSource(capture.get(), slot);
  auto edit = std::make_shared<EditCorners>();
  slot->Set(edit);
  LastFrame preview;
  LastFrame encoder;
  source->AddOrUpdateSink(&preview, webrtc::VideoSinkWants());
  source->AddOrUpdateSink(&encoder, webrtc::VideoSinkWants());
  const auto original = TestFrame(webrtc::I420Buffer::Create(5, 3));
  capture->camera.OnFrame(original);
  EXPECT_EQ(edit->calls, 1);
  ASSERT_TRUE(preview.last);
  ASSERT_TRUE(encoder.last);
  EXPECT_EQ(preview.last->video_frame_buffer(),
            encoder.last->video_frame_buffer());
  EXPECT_EQ(encoder.last->video_frame_buffer()->GetI420()->DataV()[0], 56);
  source->RemoveSink(&preview);
  source->RemoveSink(&encoder);
  EXPECT_FALSE(capture->camera.frame_wanted());
}

#if defined(WEBRTC_WIN) || defined(WEBRTC_LINUX)
class I420Renderer : public VideoRendererInterface {
 public:
  VideoRendererType Type() override { return VideoRendererType::kI420; }
  void RenderFrame(std::unique_ptr<VideoBuffer> buffer) override {
    last = std::move(buffer);
  }
  std::unique_ptr<VideoBuffer> last;
};

TEST(VideoTrackProcessing, CpuRendererMapsNativeOnceWithOddChromaDimensions) {
  int maps = 0;
  auto pixels = webrtc::I420Buffer::Create(5, 3);
  webrtc::I420Buffer::SetBlack(pixels.get());
  pixels->MutableDataV()[pixels->StrideV() + 2] = 67;
  auto native = webrtc::make_ref_counted<NativeHandleBuffer>(
      std::make_shared<int>(7), 5, 3, [&] {
        ++maps;
        return pixels;
      });
  I420Renderer renderer;
  WebrtcVideoRendererImpl sink(renderer);
  sink.OnFrame(TestFrame(native));
  EXPECT_EQ(maps, 1);
  ASSERT_TRUE(renderer.last);
  EXPECT_EQ(renderer.last->type, VideoBufferType::kI420);
  EXPECT_EQ(renderer.last->buffer[5 * 3 + 3 * 2 + 5], 67);
}
#endif

}  // namespace
}  // namespace base
}  // namespace owt
