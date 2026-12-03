// Copyright (C) <2023> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/win/ffmpeg_decoder_impl.h"
#include "talk/owt/sdk/base/win/ffmpegframebuffer.h"

#include <algorithm>
#include <limits>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
}  // extern "C"

#include "api/scoped_refptr.h"
#include "api/video/color_space.h"
#include "api/video/i420_buffer.h"
#include "api/video/i444_buffer.h"
#include "api/video/render_resolution.h"
#include "api/video/video_frame.h"
#include "common_video/include/video_frame_buffer.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/checks.h"
#include "rtc_base/logging.h"
#include "system_wrappers/include/metrics.h"


namespace owt {
namespace base {

namespace {

constexpr std::array<AVPixelFormat, 2> kPixelFormatsSupported = {
    AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV444P};
constexpr size_t kYPlaneIndex = 0;
constexpr size_t kUPlaneIndex = 1;
constexpr size_t kVPlaneIndex = 2;

struct ScopedPtrAVFreePacket {
  void operator()(AVPacket* packet) { av_packet_free(&packet); }
};
typedef std::unique_ptr<AVPacket, ScopedPtrAVFreePacket> ScopedAVPacket;

ScopedAVPacket MakeScopedAVPacket() {
  ScopedAVPacket packet(av_packet_alloc());
  return packet;
}

}  // namespace

int FFMpegDecoderImpl::AVGetBuffer2(AVCodecContext* context,
                                    AVFrame* av_frame,
                                    int flags) {
  // Set in `Configure`.
  FFMpegDecoderImpl* decoder = static_cast<FFMpegDecoderImpl*>(context->opaque);
  // DCHECK values set in `Configure`.
  RTC_DCHECK(decoder);
  // Necessary capability to be allowed to provide our own buffers.
  RTC_DCHECK(context->codec->capabilities | AV_CODEC_CAP_DR1);

  auto pixelFormatSupported = std::find_if(
      kPixelFormatsSupported.begin(), kPixelFormatsSupported.end(),
      [context](AVPixelFormat format) { return context->pix_fmt == format; });

  if (pixelFormatSupported == kPixelFormatsSupported.end()) {
    // H.265 Main 10 is also advertised. FFmpeg owns its aligned 16-bit planes.
    return context->pix_fmt == AV_PIX_FMT_YUV420P10LE
               ? avcodec_default_get_buffer2(context, av_frame, flags)
               : AVERROR(ENOSYS);
  }

  // `av_frame->width` and `av_frame->height` are set by FFmpeg. These are the
  // actual image's dimensions and may be different from `context->width` and
  // `context->coded_width` due to reordering.
  int width = av_frame->width;
  int height = av_frame->height;
  // See `lowres`, if used the decoder scales the image by 1/2^(lowres). This
  // has implications on which resolutions are valid, but we don't use it.
  RTC_CHECK_EQ(context->lowres, 0);
  // Adjust the `width` and `height` to values acceptable by the decoder.
  // Without this, FFmpeg may overflow the buffer. If modified, `width` and/or
  // `height` are larger than the actual image and the image has to be cropped
  // (top-left corner) after decoding to avoid visible borders to the right and
  // bottom of the actual image.
  avcodec_align_dimensions(context, &width, &height);

  RTC_CHECK_GE(width, 0);
  RTC_CHECK_GE(height, 0);
  int ret = av_image_check_size(static_cast<unsigned int>(width),
                                static_cast<unsigned int>(height), 0, nullptr);
  if (ret < 0) {
    RTC_LOG(LS_ERROR) << "Invalid picture size " << width << "x" << height;
    decoder->ReportError();
    return ret;
  }

  // The video frame is stored in `frame_buffer`. `av_frame` is FFmpeg's version
  // of a video frame and will be set up to reference `frame_buffer`'s data.
  webrtc::scoped_refptr<webrtc::PlanarYuvBuffer> frame_buffer;
  webrtc::scoped_refptr<webrtc::I444Buffer> i444_buffer;
  webrtc::scoped_refptr<webrtc::I420Buffer> i420_buffer;

  // TODO:We only support 8bpp formats. If 10b/12b-444 is going to be supported,
  // will need to update this.
  int bytes_per_pixel = 1;
  switch (context->pix_fmt) {
    case AV_PIX_FMT_YUV420P:
      i420_buffer =
          decoder->ffmpeg_buffer_pool_.CreateI420Buffer(width, height);
      // Set `av_frame` members as required by FFmpeg.
      av_frame->data[kYPlaneIndex] = i420_buffer->MutableDataY();
      av_frame->linesize[kYPlaneIndex] = i420_buffer->StrideY();
      av_frame->data[kUPlaneIndex] = i420_buffer->MutableDataU();
      av_frame->linesize[kUPlaneIndex] = i420_buffer->StrideU();
      av_frame->data[kVPlaneIndex] = i420_buffer->MutableDataV();
      av_frame->linesize[kVPlaneIndex] = i420_buffer->StrideV();
      RTC_DCHECK_EQ(av_frame->extended_data, av_frame->data);
      frame_buffer = i420_buffer;
      break;
    case AV_PIX_FMT_YUV444P:
      i444_buffer =
          decoder->ffmpeg_buffer_pool_.CreateI444Buffer(width, height);
      // Set `av_frame` members as required by FFmpeg.
      av_frame->data[kYPlaneIndex] = i444_buffer->MutableDataY();
      av_frame->linesize[kYPlaneIndex] = i444_buffer->StrideY();
      av_frame->data[kUPlaneIndex] = i444_buffer->MutableDataU();
      av_frame->linesize[kUPlaneIndex] = i444_buffer->StrideU();
      av_frame->data[kVPlaneIndex] = i444_buffer->MutableDataV();
      av_frame->linesize[kVPlaneIndex] = i444_buffer->StrideV();
      frame_buffer = i444_buffer;
      break;
    default:
      RTC_LOG(LS_ERROR) << "Unsupported buffer type " << context->pix_fmt
                        << ". Check supported supported pixel formats!";
      decoder->ReportError();
      return -1;
  }

  int y_size = width * height * bytes_per_pixel;
  int uv_size = frame_buffer->ChromaWidth() * frame_buffer->ChromaHeight() *
                bytes_per_pixel;
  // DCHECK that we have a continuous buffer as is required.
  RTC_DCHECK_EQ(av_frame->data[kUPlaneIndex],
                av_frame->data[kYPlaneIndex] + y_size);
  RTC_DCHECK_EQ(av_frame->data[kVPlaneIndex],
                av_frame->data[kUPlaneIndex] + uv_size);
  int total_size = y_size + 2 * uv_size;

  av_frame->format = context->pix_fmt;
  // FFmpeg 62 removed AVCodecContext/AVFrame::reordered_opaque. The timestamp
  // round-trip it served now rides on AVPacket::pts -> AVFrame::pts, which
  // libavcodec propagates itself, so there is nothing to copy across here.

  // Create a VideoFrame object, to keep a reference to the buffer.
  av_frame->buf[0] = av_buffer_create(
      av_frame->data[kYPlaneIndex], total_size, AVFreeBuffer2,
      static_cast<void*>(std::make_unique<webrtc::VideoFrame>(
                             webrtc::VideoFrame::Builder()
                                 .set_video_frame_buffer(frame_buffer)
                                 .set_rotation(webrtc::kVideoRotation_0)
                                 .set_timestamp_us(0)
                                 .build())
                             .release()),
      0);
  RTC_CHECK(av_frame->buf[0]);
  return 0;
}

void FFMpegDecoderImpl::AVFreeBuffer2(void* opaque, uint8_t* data) {
  // The buffer pool recycles the buffer used by `video_frame` when there are no
  // more references to it. `video_frame` is a thin buffer holder and is not
  // recycled.
  webrtc::VideoFrame* video_frame = static_cast<webrtc::VideoFrame*>(opaque);
  delete video_frame;
}

FFMpegDecoderImpl::FFMpegDecoderImpl()
    : ffmpeg_buffer_pool_(true),
      decoded_image_callback_(nullptr),
      has_reported_init_(false),
      has_reported_error_(false) {}

FFMpegDecoderImpl::~FFMpegDecoderImpl() {
  Release();
}

bool FFMpegDecoderImpl::Configure(
    const webrtc::VideoDecoder::Settings& settings) {
  ReportInit();
  if (settings.codec_type() != webrtc::kVideoCodecH265) {
    RTC_LOG(LS_ERROR) << "FFmpegDecoder only supports H265 codec.";
    ReportError();
    return false;
  }

  // Release necessary in case of re-initializing.
  int32_t ret = Release();
  if (ret != WEBRTC_VIDEO_CODEC_OK) {
    ReportError();
    return false;
  }
  RTC_DCHECK(!av_context_);

  // Initialize AVCodecContext.
  av_context_.reset(avcodec_alloc_context3(nullptr));

  av_context_->codec_type = AVMEDIA_TYPE_VIDEO;
  av_context_->codec_id = AV_CODEC_ID_H265;
  const webrtc::RenderResolution& resolution = settings.max_render_resolution();
  if (resolution.Valid()) {
    av_context_->coded_width = resolution.Width();
    av_context_->coded_height = resolution.Height();
  }
  av_context_->extradata = nullptr;
  av_context_->extradata_size = 0;

  // If this is ever increased, look at `av_context_->thread_safe_callbacks` and
  // make it possible to disable the thread checker in the frame buffer pool.
  av_context_->thread_count = 1;
  av_context_->thread_type = FF_THREAD_SLICE;

  // Function used by FFmpeg to get buffers to store decoded frames in.
  av_context_->get_buffer2 = AVGetBuffer2;
  // `get_buffer2` is called with the context, there `opaque` can be used to get
  // a pointer `this`.
  av_context_->opaque = this;

  const AVCodec* codec = avcodec_find_decoder(av_context_->codec_id);
  if (!codec) {
    // This is an indication that FFmpeg has not been initialized or it has not
    // been compiled/initialized with the correct set of codecs.
    RTC_LOG(LS_ERROR) << "FFmpeg H.265 decoder not found.";
    Release();
    ReportError();
    return false;
  }
  int res = avcodec_open2(av_context_.get(), codec, nullptr);
  if (res < 0) {
    RTC_LOG(LS_ERROR) << "avcodec_open2 error: " << res;
    Release();
    ReportError();
    return false;
  }

  av_frame_.reset(av_frame_alloc());

  if (std::optional<int> buffer_pool_size = settings.buffer_pool_size()) {
    if (!ffmpeg_buffer_pool_.Resize(*buffer_pool_size)) {
      return false;
    }
  }
  return true;
}

int32_t FFMpegDecoderImpl::Release() {
  av_context_.reset();
  av_frame_.reset();
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t FFMpegDecoderImpl::RegisterDecodeCompleteCallback(
    webrtc::DecodedImageCallback* callback) {
  decoded_image_callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t FFMpegDecoderImpl::Decode(const webrtc::EncodedImage& input_image,
                                  bool /*missing_frames*/,
                                  int64_t /*render_time_ms*/) {
  if (!IsInitialized()) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }
  if (!decoded_image_callback_) {
    RTC_LOG(LS_WARNING)
        << "Configure() has been called, but a callback function "
           "has not been set with RegisterDecodeCompleteCallback()";
    ReportError();
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }
  if (!input_image.data() || !input_image.size()) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }


  ScopedAVPacket packet = MakeScopedAVPacket();
  if (!packet) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  // packet.data has a non-const type, but isn't modified by
  // avcodec_send_packet.
  packet->data = const_cast<uint8_t*>(input_image.data());
  if (input_image.size() >
      static_cast<size_t>(std::numeric_limits<int>::max())) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  packet->size = static_cast<int>(input_image.size());
  int64_t frame_timestamp_us = input_image.ntp_time_ms_ * 1000;  // ms -> μs
  // FFmpeg 62: reordered_opaque is gone. pts carries the value instead and
  // libavcodec propagates packet pts through to the decoded frame.
  packet->pts = frame_timestamp_us;

  int result = avcodec_send_packet(av_context_.get(), packet.get());

  if (result < 0) {
    RTC_LOG(LS_ERROR) << "avcodec_send_packet error: " << result;
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  result = avcodec_receive_frame(av_context_.get(), av_frame_.get());
  if (result < 0) {
    RTC_LOG(LS_ERROR) << "avcodec_receive_frame error: " << result;
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  // We don't expect reordering. Decoded frame timestamp should match
  // the input one.
  RTC_DCHECK_EQ(av_frame_->pts, frame_timestamp_us);

  // Maybe it is possible to get QP directly from FFmpeg.
  h265_bitstream_parser_.ParseBitstream(input_image);
  std::optional<int> qp = h265_bitstream_parser_.GetLastSliceQp();

  auto backing = RetainDecodedFrame(av_frame_.get());
  if (!backing)
    return WEBRTC_VIDEO_CODEC_MEMORY;
  // FFmpeg applies cropping by adjusting the plane pointers and visible size.
  // Retain the decoded planes for the lifetime of the output frame. A D3D11
  // application renderer can upload this frame on its own device.
  webrtc::scoped_refptr<webrtc::VideoFrameBuffer> visible;
  if (av_frame_->format == AV_PIX_FMT_YUV420P) {
    visible = webrtc::WrapI420Buffer(
        av_frame_->width, av_frame_->height, av_frame_->data[0],
        av_frame_->linesize[0], av_frame_->data[1], av_frame_->linesize[1],
        av_frame_->data[2], av_frame_->linesize[2], [backing] {});
  } else if (av_frame_->format == AV_PIX_FMT_YUV444P) {
    visible = webrtc::WrapI444Buffer(
        av_frame_->width, av_frame_->height, av_frame_->data[0],
        av_frame_->linesize[0], av_frame_->data[1], av_frame_->linesize[1],
        av_frame_->data[2], av_frame_->linesize[2], [backing] {});
  } else if (av_frame_->format == AV_PIX_FMT_YUV420P10LE) {
    visible = webrtc::WrapI010Buffer(
        av_frame_->width, av_frame_->height,
        reinterpret_cast<const uint16_t*>(av_frame_->data[0]),
        av_frame_->linesize[0] / 2,
        reinterpret_cast<const uint16_t*>(av_frame_->data[1]),
        av_frame_->linesize[1] / 2,
        reinterpret_cast<const uint16_t*>(av_frame_->data[2]),
        av_frame_->linesize[2] / 2, [backing] {});
  } else {
    av_frame_unref(av_frame_.get());
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  webrtc::VideoFrame decoded_frame(visible, input_image.RtpTimestamp(), 0,
                                   webrtc::kVideoRotation_0);
  decoded_frame.set_ntp_time_ms(input_image.ntp_time_ms_);
  // M151 renamed VideoFrame::set_timestamp -> set_rtp_timestamp.
  decoded_frame.set_rtp_timestamp(input_image.RtpTimestamp());
  decoded_image_callback_->Decoded(decoded_frame, std::nullopt, qp);

  av_frame_unref(av_frame_.get());

  return WEBRTC_VIDEO_CODEC_OK;
}

const char* FFMpegDecoderImpl::ImplementationName() const {
  return "FFmpegDecoder";
}

bool FFMpegDecoderImpl::IsInitialized() const {
  return av_context_ != nullptr;
}

void FFMpegDecoderImpl::ReportInit() {
  if (has_reported_init_)
    return;
  has_reported_init_ = true;
}

void FFMpegDecoderImpl::ReportError() {
  if (has_reported_error_)
    return;
  has_reported_error_ = true;
}

}  // namespace base
}  // namespace owt
