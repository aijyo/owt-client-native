// Copyright (C) <20> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/win/d3d11_video_decoder.h"
#include <algorithm>
#include <limits>

// WEBRTC_VIDEO_CODEC_OK / _ERROR / _UNINITIALIZED. These used to arrive
// transitively through the H264 codec headers; M151 needs the include explicitly.
#include "modules/video_coding/include/video_error_codes.h"
#include "system_wrappers/include/metrics.h"
#include "talk/owt/sdk/base/mediautils.h"
#include "talk/owt/sdk/base/nativehandlebuffer.h"
#include "talk/owt/sdk/base/win/ffmpegframebuffer.h"
#include "webrtc/api/video/color_space.h"
#include "webrtc/api/video/i420_buffer.h"
#include "webrtc/common_video/include/video_frame_buffer.h"
#include "webrtc/modules/video_coding/codecs/h264/h264_color_space.h"
#include "webrtc/rtc_base/checks.h"
#include "webrtc/rtc_base/logging.h"
#include "webrtc/system_wrappers/include/clock.h"

namespace owt {
namespace base {

namespace {

const AVPixelFormat kPixelFormatDefault = AV_PIX_FMT_YUV420P;
const AVPixelFormat kPixelFormatFullRange = AV_PIX_FMT_YUVJ420P;
const size_t kYPlaneIndex = 0;
const size_t kUPlaneIndex = 1;
const size_t kVPlaneIndex = 2;
static const int kMaxSideDataListSize = 20;

// Used by histograms. Values of entries should not be changed.
enum D3D11VideoDecoderEvent {
  kD3D11VideoDecoderEventInit = 0,
  kD3D11VideoDecoderEventError = 1,
  kD3D11VideoDecoderEventMax = 16,
};

}  // namespace

static const uint8_t frame_number_sei_guid[16] = {
    0xef, 0xc8, 0xe7, 0xb0, 0x26, 0x26, 0x47, 0xfd,
    0x9d, 0xa3, 0x49, 0x4f, 0x60, 0xb8, 0x5b, 0xf0};

static const uint8_t cursor_data_sei_guid[16] = {
    0x2f, 0x69, 0xe7, 0xb0, 0x16, 0x56, 0x87, 0xfd,
    0x2d, 0x14, 0x26, 0x37, 0x14, 0x22, 0x23, 0x38};

D3D11VideoDecoder::D3D11VideoDecoder(ID3D11Device* external_device)
    : decoded_image_callback_(nullptr),
      external_device_(external_device),
      has_reported_init_(false),
      has_reported_error_(false),
      clock_(webrtc::Clock::GetRealTimeClock()) {
  surface_handle_.reset(new D3D11VAHandle());
}

D3D11VideoDecoder::~D3D11VideoDecoder() {
  Release();
}

int D3D11VideoDecoder::InitHwContext(AVCodecContext* ctx,
                                       const enum AVHWDeviceType type) {
  AVBufferRef* device = nullptr;
  int result;
  if (external_device_) {
    device = av_hwdevice_ctx_alloc(type);
    if (!device)
      return AVERROR(ENOMEM);
    auto* hw =
        static_cast<AVHWDeviceContext*>(static_cast<void*>(device->data));
    auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
    d3d->device = external_device_;
    d3d->device->AddRef();
    result = av_hwdevice_ctx_init(device);
  } else {
    result = av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0);
    if (result < 0) {
      // On hybrid systems the default rendering device can lack a video engine.
      // Ask FFmpeg to open a hardware adapter explicitly.
      CComPtr<IDXGIFactory1> factory;
      if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT index = 0; result < 0; ++index) {
          CComPtr<IDXGIAdapter1> adapter;
          if (FAILED(factory->EnumAdapters1(index, &adapter)))
            break;
          DXGI_ADAPTER_DESC1 desc{};
          if (FAILED(adapter->GetDesc1(&desc)) ||
              (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
          const auto id = std::to_string(index);
          result =
              av_hwdevice_ctx_create(&device, type, id.c_str(), nullptr, 0);
        }
      }
    }
  }
  if (result < 0) {
    av_buffer_unref(&device);
    return result;
  }
  auto* hw = static_cast<AVHWDeviceContext*>(static_cast<void*>(device->data));
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
  d3d11_device_ = d3d->device;
  d3d11_video_device_ = d3d->video_device;
  d3d11_video_context_ = d3d->video_context;
  ctx->hw_device_ctx = av_buffer_ref(device);
  hw_device_ctx = device;
  return ctx->hw_device_ctx ? 0 : AVERROR(ENOMEM);
}

int D3D11VideoDecoder::PrepareHwDecoder(webrtc::VideoCodecType codec_type) {
  int ret = 0;
  enum AVHWDeviceType type;

  type = av_hwdevice_find_type_by_name("d3d11va");
  if (type == AV_HWDEVICE_TYPE_NONE) {
    RTC_LOG(LS_ERROR) << "D3D11VA HW decoder not found. Avaiable decoders: ";
    while ((type = av_hwdevice_iterate_types(type)) != AV_HWDEVICE_TYPE_NONE) {
      RTC_LOG(LS_ERROR) << av_hwdevice_get_type_name(type);
      return -1;
    }
  }

  auto codec_id = MediaUtils::GetFfmpegCodecId(codec_type);
  if (!codec_id.has_value()) {
    RTC_LOG(LS_ERROR) << "Unsupported codec type.";
    return -1;
  }

  decoder = avcodec_find_decoder(codec_id.value());
  if (!decoder) {
    RTC_LOG(LS_ERROR) << "Decoder not found by avcodec_find_decoder.";
    return -1;
  }

  for (int i = 0;; i++) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, i);
    if (!config) {
      RTC_LOG(LS_ERROR) << "Decoder " << decoder->name
        << " does not support device type: "
        << av_hwdevice_get_type_name(type);
      return -1;
    }
    if (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX &&
      config->device_type == type) {
      hw_pix_fmt_ = config->pix_fmt;
      break;
    }
  }

  if (!(decoder_ctx = avcodec_alloc_context3(decoder))) {
    RTC_LOG(LS_ERROR) << "Failed on alloc_context.";
    return -1;
  }

  hw_format_rejected_ = false;
  decoder_ctx->opaque = this;
  decoder_ctx->get_format = [](AVCodecContext* ctx,
                               const AVPixelFormat* formats) {
    auto* decoder = static_cast<D3D11VideoDecoder*>(ctx->opaque);
    auto format = decoder->hw_pix_fmt_;
    for (; *formats != AV_PIX_FMT_NONE; ++formats) {
      if (*formats == format)
        return format;
    }
    // FFmpeg retries get_format without D3D11 after driver/configuration
    // rejection. Only this explicit signal requests immediate SW fallback.
    decoder->hw_format_rejected_ = true;
    return AV_PIX_FMT_NONE;
  };

  if (InitHwContext(decoder_ctx, type) < 0) {
    RTC_LOG(LS_ERROR) << "Failed InitHwContext.";
    return -1;
  }

  if ((ret = avcodec_open2(decoder_ctx, decoder, NULL)) < 0) {
    RTC_LOG(LS_ERROR) << "Failed to open decoder.";
    return -1;
  }
  return 0;
}

bool D3D11VideoDecoder::Configure(const Settings& settings) {
  ReportInit();

  // Release necessary in case of re-initializing.
  int32_t ret = Release();
  if (ret != WEBRTC_VIDEO_CODEC_OK) {
    ReportError();
    return false;
  }

  ret = PrepareHwDecoder(settings.codec_type());
  if (ret < 0) {
    RTC_LOG(LS_ERROR) << "Failed to prepare the hw decoder.";
    return false;
  }
  settings_ = settings;
  return true;
}

int32_t D3D11VideoDecoder::Release() {
  // Do we need to flush the decoder? Currently we don't.
  if (decoder_ctx != nullptr) {
    avcodec_free_context(&decoder_ctx);
    decoder_ctx = nullptr;
  }
  d3d11_device_.Release();
  d3d11_video_device_.Release();
  d3d11_video_context_.Release();
  if (hw_device_ctx != nullptr) {
    av_buffer_unref(&hw_device_ctx);
    hw_device_ctx = nullptr;
  }
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t D3D11VideoDecoder::RegisterDecodeCompleteCallback(
    webrtc::DecodedImageCallback* callback) {
  decoded_image_callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t D3D11VideoDecoder::Decode(const webrtc::EncodedImage& input_image,
                                bool /*missing_frames*/,
                                int64_t /*render_time_ms*/) {
  if (!IsInitialized()) {
    ReportError();
    RTC_LOG(LS_ERROR) << "Decoder not initialized.";
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }
  if (!decoded_image_callback_) {
    RTC_LOG(LS_WARNING)
        << "InitDecode() has been called, but a callback function "
           "has not been set with RegisterDecodeCompleteCallback()";
    ReportError();
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }
  if (!input_image.data() || !input_image.size()) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }

  int64_t decode_start_time = clock_->CurrentTime().ms_or(0);
  AVFrame* frame = nullptr;
  AVPacket packet;
  av_init_packet(&packet);
  // M151: EncodedImageBuffer::data() is const; AVPacket::data is not.
  packet.data = const_cast<uint8_t*>(input_image.GetEncodedData()->data());

  if (input_image.size() >
      static_cast<size_t>(std::numeric_limits<int>::max())) {
    ReportError();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  packet.size = static_cast<int>(input_image.size());

  GetSideData(input_image.data(), input_image.size(),
              current_side_data_, current_cursor_data_);
  if (current_side_data_.size() > 0) {
    side_data_list_[input_image.RtpTimestamp()] = current_side_data_;
  }
  // FFmpeg 62 removed reordered_opaque; carry the RTP timestamp on the
  // packet pts instead, which libavcodec propagates to the decoded frame.
  packet.pts = (int64_t)input_image.RtpTimestamp();

  int result = avcodec_send_packet(decoder_ctx, &packet);
  if (result < 0) {
    RTC_LOG(LS_ERROR) << "Send packet returned error: " << result;
    return hw_format_rejected_ ? WEBRTC_VIDEO_CODEC_FALLBACK_SOFTWARE
                               : WEBRTC_VIDEO_CODEC_ERROR;
  }

  // Consume buffer until we have a frame.
  while (true) {
    if (!(frame = av_frame_alloc())) {
      RTC_LOG(LS_ERROR) << "Failed to alloc frame for decoding.";
      goto fail;
    }

    result = avcodec_receive_frame(decoder_ctx, frame);
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
      av_frame_free(&frame);
      RTC_LOG(LS_VERBOSE) << "No frame. Return from decoder.";
      return WEBRTC_VIDEO_CODEC_OK;
    }
    else if (result < 0) {
      RTC_LOG(LS_ERROR) << "Error happend during decoding.";
      goto fail;
    }

    // We get one frame from the decoder.
    if (frame != nullptr && frame->format == hw_pix_fmt_) {
      ID3D11Texture2D* texture = (ID3D11Texture2D*)frame->data[0];
      int width = frame->width;
      int height = frame->height;
      int index = (intptr_t)frame->data[1];
      D3D11_TEXTURE2D_DESC texture_desc;

      if (texture == nullptr) {
        RTC_LOG(LS_ERROR) << "Invalid output texture.";
        goto fail;
      }
      texture->GetDesc(&texture_desc);
      if (decoded_image_callback_) {
        if (!d3d11_device_ || !d3d11_video_device_ || !d3d11_video_context_) {
          RTC_LOG(LS_ERROR)
            << "Invalid d3d11 context to be passed to renderer.";
          goto fail;
        }

        uint32_t pts = static_cast<uint32_t>(frame->pts);
        size_t side_data_size = 0;
        RtlZeroMemory(&surface_handle_->side_data[0],
                      OWT_ENCODED_IMAGE_SIDE_DATA_SIZE_MAX);
        if (side_data_list_.find(pts) != side_data_list_.end()) {
          side_data_size = std::min(side_data_list_[pts].size(),
                                    sizeof(surface_handle_->side_data));
          for (int i = 0; i < side_data_size; i++) {
            surface_handle_->side_data[i] = side_data_list_[pts][i];
          }
          side_data_list_.erase(pts);
          if (side_data_list_.size() > kMaxSideDataListSize) {
            // If side_data_list_ grows too large, clear it.
            side_data_list_.clear();
          }
        }
        size_t cursor_data_size = std::min(
            current_cursor_data_.size(), sizeof(surface_handle_->cursor_data));
        if (cursor_data_size > 0) {
          RtlZeroMemory(&surface_handle_->cursor_data[0],
                        OWT_CURSOR_DATA_SIZE_MAX);
          std::copy_n(current_cursor_data_.begin(), cursor_data_size,
                      surface_handle_->cursor_data);
          current_cursor_data_.clear();
        }
        // Should we only send the d3d11device, and let renderer derive video
        // device and context by itself?
        surface_handle_->texture = texture;
        surface_handle_->d3d11_device = d3d11_device_.p;
        surface_handle_->d3d11_video_device = d3d11_video_device_.p;
        surface_handle_->context = d3d11_video_context_.p;
        surface_handle_->array_index = index;
        surface_handle_->side_data_size = side_data_size;
        surface_handle_->cursor_data_size = cursor_data_size;
        surface_handle_->decode_start = decode_start_time;
        surface_handle_->decode_end = clock_->CurrentTime().ms_or(0);
        // EncodedImage::bwe_stats_ was an owt-deps-webrtc fork addition holding
        // Cloud-gaming latency telemetry. Vanilla M151 has no such
        // field, and that feature set was intentionally excluded from this port,
        // so there is no source for these values. Zeroed rather than deleted so
        // the gap stays visible to whoever re-adds GPRA.
        surface_handle_->start_duration = 0;
        surface_handle_->last_duration = 0;
        surface_handle_->packet_loss = 0;
        surface_handle_->frame_size = input_image.size();
        auto retained = RetainDecodedFrame(frame);
        if (!retained)
          goto fail;
        std::shared_ptr<D3D11VAHandle> handle(std::move(surface_handle_));
        surface_handle_.reset(new D3D11VAHandle());
        auto buffer = webrtc::make_ref_counted<owt::base::NativeHandleBuffer>(
            std::move(handle), width, height,
            [retained, device = d3d11_device_, video = d3d11_video_device_,
             context = d3d11_video_context_] {
              return MapDecodedFrame(retained);
            });
        webrtc::VideoFrame decoded_frame(buffer, input_image.RtpTimestamp(), 0,
          webrtc::kVideoRotation_0);
        decoded_frame.set_ntp_time_ms(input_image.ntp_time_ms_);
        // M151 renamed VideoFrame::set_timestamp -> set_rtp_timestamp.
        decoded_frame.set_rtp_timestamp(input_image.RtpTimestamp());
        decoded_image_callback_->Decoded(decoded_frame);

      }
      av_frame_free(&frame);
    }
  }
  return WEBRTC_VIDEO_CODEC_OK;

fail:
  av_frame_free(&frame);
  return hw_format_rejected_ ? WEBRTC_VIDEO_CODEC_FALLBACK_SOFTWARE
                             : WEBRTC_VIDEO_CODEC_ERROR;
}

// Helper function to extract the prefix-SEI.
int64_t D3D11VideoDecoder::GetSideData(const uint8_t* frame_data,
                                         size_t frame_size,
                                         std::vector<uint8_t>& side_data,
                                         std::vector<uint8_t>& cursor_data) {
  side_data.clear();
  if (frame_size < 24)  // with prefix-frame-num sei, frame size needs to be at
                        // least 24 bytes.
    return -1;

  const uint8_t* head = frame_data;
  unsigned int payload_size = 0;

  if (head[0] != 0 || head[1] != 0 || head[2] != 0 || head[3] != 1) {
    return -1;
  }

  if (settings_.codec_type() == webrtc::kVideoCodecH264 &&
      (head[4] & 0x1f) == 0x06) {
    if (head[5] == 0x05) { // user data unregistered.
      payload_size = head[6];
      if (payload_size > frame_size - 4 - 4 || payload_size < 17) //. 4-byte start code + 4 byte NAL HDR/Payload Type/Size/RBSP
        return -1;
      for (int i = 7; i < 23; i++) {
        if (head[i] != frame_number_sei_guid[i - 7]) {
          return -1;
        }
      }
      // Read the entire side-data payload
      for (unsigned int i = 0; i < payload_size - 16; i++)
        side_data.push_back(head[i + 23]);

      // Proceed with cursor data SEI, if any.
      unsigned int sei_idx = 23 + payload_size - 16;
      if (head[sei_idx] != 0x05) {
        return payload_size;
      } else {
        sei_idx++;
        unsigned int cursor_data_size = 0;
        while (head[sei_idx] == 0xFF) {
          cursor_data_size += head[sei_idx];
          sei_idx++;
        }
        cursor_data_size += head[sei_idx];
        cursor_data_size -= 16;
        sei_idx++;

        for (int i = 0; i < 16; i++) {
          if (head[sei_idx] != cursor_data_sei_guid[i]) {
            return -1;
          }
          sei_idx++;
        }

        if (cursor_data_size > 0) {
          if (!cursor_data.empty()) {
            cursor_data.clear();
          }
          cursor_data.insert(cursor_data.end(), head + sei_idx,
                             head + sei_idx + cursor_data_size);
        }
      }
      return payload_size;
    }
  } else if (settings_.codec_type() == webrtc::kVideoCodecH265 &&
             (head[4] & 0x7E) >> 1 == 0x27 && frame_size >= 25) {
    // skip byte #5 and check byte #6
    if (head[6] == 0x05) {
      payload_size = head[7];
      if (payload_size > frame_size - 4 - 5 ||
          payload_size < 17) {  // 4-byte start code + 5 byte NAL HDR/Payload
                                // Type/Size/RBSP
        RTC_LOG(LS_INFO) << "Invalid payload size.";
        return -1;
      }
      for (int i = 8; i < 24; i++) {
        if (head[i] != frame_number_sei_guid[i - 8]) {
          return -1;
        }
      }
      // Read the entire side-data payload
      for (unsigned int i = 0; i < payload_size - 16; i++)
        side_data.push_back(head[i + 24]);

      // Proceed with cursor data SEI, if any.
      unsigned int sei_idx = 24 + payload_size - 16;
      if (head[sei_idx] != 0x05) {
        return payload_size;
      } else {
        sei_idx++;
        unsigned int cursor_data_size = 0;
        while (head[sei_idx] == 0xFF) {
          cursor_data_size += head[sei_idx];
          sei_idx++;
        }
        cursor_data_size += head[sei_idx];
        cursor_data_size -= 16;
        sei_idx++;

        for (int i = 0; i < 16; i++) {
          if (head[sei_idx] != cursor_data_sei_guid[i]) {
            return -1;
          }
          sei_idx++;
        }

        if (cursor_data_size > 0) {
          if (!cursor_data.empty()) {
            cursor_data.clear();
          }
          cursor_data.insert(cursor_data.end(), head + sei_idx,
                             head + sei_idx + cursor_data_size);
        }
      }
      return payload_size;
    }
  }
  return payload_size;
}

const char* D3D11VideoDecoder::ImplementationName() const {
  return "OWTD3D11VA";
}

bool D3D11VideoDecoder::IsInitialized() const {
  return decoder_ctx != nullptr;
}

void D3D11VideoDecoder::ReportInit() {
  if (has_reported_init_)
    return;
  RTC_HISTOGRAM_ENUMERATION("WebRTC.Video.D3D11VideoDecoder.Event",
                            kD3D11VideoDecoderEventInit,
                            kD3D11VideoDecoderEventMax);
  has_reported_init_ = true;
}

void D3D11VideoDecoder::ReportError() {
  if (has_reported_error_)
    return;
  RTC_HISTOGRAM_ENUMERATION("WebRTC.Video.D3D11VideoDecoder.Event",
                            kD3D11VideoDecoderEventError,
                            kD3D11VideoDecoderEventMax);
  has_reported_error_ = true;
}

std::unique_ptr<D3D11VideoDecoder> D3D11VideoDecoder::Create(
    const webrtc::SdpVideoFormat& /*format*/) {
  // The format has never been consulted here; the decoder configures itself from
  // the Settings passed to Configure(). Kept as a parameter so the factory call
  // site reads naturally and so a future implementation can use it.
  return absl::make_unique<D3D11VideoDecoder>(nullptr);
}

}  // namespace base
}  // namespace owt
