// Copyright (C) <2020> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#include "talk/owt/sdk/base/nativehandlebuffer.h"
#include "talk/owt/sdk/base/linux/msdkvideodecoder.h"
#include "webrtc/api/make_ref_counted.h"
#include "webrtc/modules/video_coding/include/video_error_codes.h"
#include "webrtc/rtc_base/logging.h"
#include "msdkcommon.h"
#include "msdkvideobase.h"
#include <mfxvp8.h>
#include "vaapi_allocator.h"
#include "xwindownativeframe.h"

#define MSDK_BS_INIT_SIZE (1024 * 1024)
#include <sstream>
#include <iostream>
#include <fstream>
#include <sys/time.h>

using namespace std;

namespace owt {
namespace base {

MsdkVideoDecoder::MsdkVideoDecoder()
    : inited_(false),
      frame_allocator_(nullptr),
      bit_stream_(nullptr),
      input_surfaces_(nullptr),
      video_param_extracted_(false),
      bit_stream_offset_(0),
      search_start(0),
      decoder_thread_(webrtc::Thread::Create()),
      decoder_session_(nullptr),
      decoder_(nullptr),
      callback_(nullptr) {
  video_parameter_.reset(new mfxVideoParam);
  memset(video_parameter_.get(), 0, sizeof(mfxVideoParam));
  memset(&allocate_response_, 0, sizeof(mfxFrameAllocResponse));
  decoder_thread_->SetName("MsdkDecoderThread", nullptr);
  RTC_CHECK(decoder_thread_->Start())
      << "Failed to start H264 MSDK decoder thread";
}

MsdkVideoDecoder::~MsdkVideoDecoder() {
  Release();
  decoder_thread_->Stop();
}

bool MsdkVideoDecoder::Configure(const Settings& settings) {
  return decoder_thread_->BlockingCall([this, codec = settings.codec_type()] {
    ReleaseOnDecoderThread();
    codec_type_ = codec;
    if (InitDecodeOnDecoderThread() == WEBRTC_VIDEO_CODEC_OK)
      return true;
    ReleaseOnDecoderThread();
    return false;
  });
}

int32_t MsdkVideoDecoder::InitDecodeOnDecoderThread() {
  RTC_CHECK(decoder_thread_.get() ==
            webrtc::ThreadManager::Instance()->CurrentThread())
      << "MSDK decoder is running on wrong thread!";

  // Set video_param_extracted_ flag to false to make sure the delayed
  // DecoderHeader call will happen in Decode() after initialization here.
  video_param_extracted_ = false;
  mfxStatus sts = MFX_ERR_NONE;

  if (!inited_) {
    MsdkVideoSession* msdk_session = MsdkVideoSession::get();
    if (!msdk_session) {
      RTC_LOG(LS_ERROR) << "Failed to get the main MSDK video session.";
      return WEBRTC_VIDEO_CODEC_ERROR;
    }

    decoder_session_ = msdk_session->createSession();
    if (!decoder_session_) {
      RTC_LOG(LS_ERROR) << "Failed to create a new MSDK video session.";
      return WEBRTC_VIDEO_CODEC_ERROR;
    }

    frame_allocator_ = msdk_session->createFrameAllocator();
    if (!frame_allocator_) {
      RTC_LOG(LS_ERROR) << "Failed to create frame allocator.";
      return WEBRTC_VIDEO_CODEC_ERROR;
    }

    sts = decoder_session_->SetFrameAllocator(frame_allocator_.get());
    if (sts != MFX_ERR_NONE) {
      RTC_LOG(LS_ERROR)
          << "Failed to set frame allocator for this video session.";
      return WEBRTC_VIDEO_CODEC_ERROR;
    }

    decoder_ = new MFXVideoDECODE(*decoder_session_);
  }

  if (!decoder_) {
    RTC_LOG(LS_ERROR) << "Failed to create MSDK H264 decoder.";
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  bit_stream_.reset(new mfxBitstream());
  memset((void*)bit_stream_.get(), 0, sizeof(mfxBitstream));
  bit_stream_->Data = new mfxU8[MSDK_BS_INIT_SIZE];
  bit_stream_->MaxLength = MSDK_BS_INIT_SIZE;

  switch (codec_type_) {
    case webrtc::kVideoCodecH264:
      video_parameter_->mfx.CodecId = MFX_CODEC_AVC;
      break;
    case webrtc::kVideoCodecH265:
      video_parameter_->mfx.CodecId = MFX_CODEC_HEVC;
      break;
    case webrtc::kVideoCodecVP8:
      video_parameter_->mfx.CodecId = MFX_CODEC_VP8;
      break;
    default:
      return WEBRTC_VIDEO_CODEC_ERROR;
  }
  inited_ = true;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t MsdkVideoDecoder::Decode(
    const webrtc::EncodedImage& input_image,
    int64_t render_time_ms) {

  if (!inited_) {
    RTC_LOG(LS_WARNING) << "Decoder needs to be initialized first.";
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  // The decoding process involves following steps:
  // 1. Get the bitstream from input image
  // 2. For the first valid frame, extract the video parameters
  // 3. Get the surface for transcoding and do the decode
  // 4. Invoke the callback to send decoded image to video sink.
  ReadFromInputStream(bit_stream_.get(), input_image.data(),
                      input_image.size());
  // M151 delivers a complete encoded frame to VideoDecoder::Decode.
  bit_stream_->DataFlag = MFX_BITSTREAM_COMPLETE_FRAME;
  mfxStatus sts = MFX_ERR_NONE;
  // First try to extract the video parameters from the frame after the
  // initialization
  if (!video_param_extracted_) {
    // Decode the frame header to fill the video parameter
    sts = decoder_->DecodeHeader(bit_stream_.get(), video_parameter_.get());
    if (MFX_ERR_NONE == sts || MFX_WRN_PARTIAL_ACCELERATION == sts) {
      // Initialize the decoder
      video_parameter_->IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
      video_parameter_->AsyncDepth = 1;
      video_parameter_->mfx.DecodedOrder = 1;
      // Need to get the query from input to output?
      sts = decoder_->Query(video_parameter_.get(), video_parameter_.get());
      if (MFX_WRN_PARTIAL_ACCELERATION != sts && MFX_ERR_NONE != sts) {
        RTC_LOG(LS_ERROR) << "Failed on Query method";
        return WEBRTC_VIDEO_CODEC_ERROR;
      }

      MSDK_ZERO_MEMORY(allocate_request_);
      sts = decoder_->QueryIOSurf(video_parameter_.get(), &allocate_request_);
      if (MFX_WRN_PARTIAL_ACCELERATION != sts && MFX_ERR_NONE != sts) {
        RTC_LOG(LS_ERROR) << "Failed on QueryIOSurf method";
        return WEBRTC_VIDEO_CODEC_ERROR;
      }

      allocate_request_.NumFrameSuggested = 32;
      sts = frame_allocator_->Alloc(frame_allocator_->pthis, &allocate_request_,
                                    &allocate_response_);
      if (MFX_ERR_NONE != sts) {
        RTC_LOG(LS_ERROR) << "Failed on allocator's alloc method";
        return WEBRTC_VIDEO_CODEC_ERROR;
      }

      // A renderer may retain a surface across decoder Release or reconfigure.
      // Keep its original allocator response alive with the last frame lease.
      surface_pool_ = std::shared_ptr<msdkFrameSurface2[]>(
          new msdkFrameSurface2[allocate_response_.NumFrameActual],
          [allocator = frame_allocator_,
           response = allocate_response_](msdkFrameSurface2* pool) mutable {
            allocator->Free(allocator->pthis, &response);
            delete[] pool;
          });
      // Allocate both the input and output surfaces.
      input_surfaces_ = new mfxFrameSurface1[allocate_response_.NumFrameActual];
      if (nullptr == input_surfaces_) {
        RTC_LOG(LS_ERROR) << "Failed allocating input surfaces.";
        return WEBRTC_VIDEO_CODEC_ERROR;
      }


      for (int i = 0; i < allocate_response_.NumFrameActual; i++) {
        memset(&(input_surfaces_[i]), 0, sizeof(mfxFrameSurface1));
        MSDK_MEMCPY_VAR(input_surfaces_[i].Info,
                        &(video_parameter_->mfx.FrameInfo),
                        sizeof(mfxFrameInfo));
        input_surfaces_[i].Data.MemId = allocate_response_.mids[i];
        surface_pool_[i].frame = &input_surfaces_[i];
      }

      // Finally we're done with all configurations and we're OK to init the
      // decoder
      sts = decoder_->Init(video_parameter_.get());
      if (MFX_ERR_NONE != sts) {
        RTC_LOG(LS_ERROR) << "Failed to init the decoder.";
        return WEBRTC_VIDEO_CODEC_ERROR;
      }

      video_param_extracted_ = true;
    } else {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
  }

  mfxSyncPoint syncp;
  mfxFrameSurface1* pOutputSurface = nullptr;
  mfxFrameSurface1* moreFreeSurf = nullptr;

  frame_num++;

  while (true) {
more_surface:
  mfxU16 moreIdx = DecGetFreeSurface2(surface_pool_.get(),
                                      allocate_response_.NumFrameActual);
  if (moreIdx != MSDK_INVALID_SURF_IDX) {
    moreFreeSurf = &input_surfaces_[moreIdx];
    } else {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }

retry:
    bit_stream_offset_ = bit_stream_->DataOffset;
    if(bit_stream_->DataLength <=0 ){
      sts = MFX_ERR_MORE_DATA;
    }else{
      sts = decoder_->DecodeFrameAsync(bit_stream_.get(), moreFreeSurf,
                                     &pOutputSurface, &syncp);
    }
    // Get the output frame from the output surface
    if (sts == MFX_ERR_NONE && syncp != nullptr) {
      sts = decoder_session_->SyncOperation(syncp, MSDK_DEC_WAIT_INTERVAL);
      if (sts >= MFX_ERR_NONE) {
        vaapiMemId* memId = (vaapiMemId*)(pOutputSurface->Data.MemId);
        if (!memId) {
          return WEBRTC_VIDEO_CODEC_ERROR;
        }
        VADisplay dpy = (MsdkVideoSession::get())->GetVADisplay();
        if (callback_) {
          mfxU16 index = 0;
          while (index < allocate_response_.NumFrameActual &&
                 surface_pool_[index].frame->Data.MemId !=
                     pOutputSurface->Data.MemId)
            ++index;
          if (index == allocate_response_.NumFrameActual)
            return WEBRTC_VIDEO_CODEC_ERROR;
          ++surface_pool_[index].render_lock;
          auto surface = std::shared_ptr<NativeXWindowSurfaceHandle>(
              new NativeXWindowSurfaceHandle{},
              [pool = surface_pool_,
               index](NativeXWindowSurfaceHandle* handle) {
                --pool[index].render_lock;
                delete handle;
              });
          surface->display_ = dpy;
          surface->surface_ = *memId->m_surface;
          surface->width_ = pOutputSurface->Info.CropW;
          surface->height_ = pOutputSurface->Info.CropH;
          surface->frameno = frame_num;
          surface->bufferid = index;
          auto buffer = webrtc::make_ref_counted<NativeHandleBuffer>(
              std::move(surface), pOutputSurface->Info.CropW,
              pOutputSurface->Info.CropH,
              NativeHandleBuffer::Layout::kVaSurface);
          webrtc::VideoFrame decoded_frame(buffer, input_image.RtpTimestamp(), 0,
                                           webrtc::kVideoRotation_0);
          decoded_frame.set_ntp_time_ms(input_image.ntp_time_ms_);
          callback_->Decoded(decoded_frame);
        }
      }
    } else if (MFX_ERR_NONE <= sts) {
      goto retry;
    } else if (MFX_WRN_DEVICE_BUSY == sts) {
      MSDK_SLEEP(10);
      goto retry;
    } else if (MFX_ERR_MORE_DATA == sts) {
      return WEBRTC_VIDEO_CODEC_OK;
    } else if (MFX_ERR_MORE_SURFACE == sts) {
      goto more_surface;
    } else if (MFX_ERR_NONE != sts) {
      bit_stream_->DataLength += bit_stream_->DataOffset - bit_stream_offset_;
      bit_stream_->DataOffset = bit_stream_offset_;
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
  }
}

int32_t MsdkVideoDecoder::RegisterDecodeCompleteCallback(
    webrtc::DecodedImageCallback* callback) {
  callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t MsdkVideoDecoder::Release() {
  decoder_thread_->BlockingCall([this] { ReleaseOnDecoderThread(); });
  return WEBRTC_VIDEO_CODEC_OK;
}

void MsdkVideoDecoder::ReleaseOnDecoderThread() {
  if (decoder_) {
    decoder_->Close();
    delete decoder_;
    decoder_ = nullptr;
  }
  MSDK_SAFE_DELETE_ARRAY(input_surfaces_);
  surface_pool_.reset();
  allocate_response_ = {};
  if (decoder_session_) {
    MsdkVideoSession::get()->destroySession(decoder_session_);
    decoder_session_ = nullptr;
  }
  frame_allocator_.reset();
  if (bit_stream_) {
    WipeMfxBitstream(bit_stream_.get());
    bit_stream_.reset();
  }
  *video_parameter_ = {};
  video_param_extracted_ = false;
  inited_ = false;
}

mfxStatus MsdkVideoDecoder::ExtendMfxBitstream(mfxBitstream* pBitstream,
                                               mfxU32 nSize) {
  MSDK_CHECK_POINTER(pBitstream, MFX_ERR_NULL_PTR);
  MSDK_CHECK_ERROR(nSize <= pBitstream->MaxLength, true, MFX_ERR_UNSUPPORTED);

  mfxU8* pData = new mfxU8[nSize];
  MSDK_CHECK_POINTER(pData, MFX_ERR_MEMORY_ALLOC);

  memmove(pData, pBitstream->Data + pBitstream->DataOffset,
          pBitstream->DataLength);

  WipeMfxBitstream(pBitstream);

  pBitstream->Data = pData;
  pBitstream->DataOffset = 0;
  pBitstream->MaxLength = nSize;

  return MFX_ERR_NONE;
}



void MsdkVideoDecoder::ReadFromInputStream(mfxBitstream* pBitstream,
                                           const uint8_t* data,
                                           size_t len) {
  if (bit_stream_->MaxLength - bit_stream_->DataLength < len) {
    // Remaining BS size is not enough to hold current image, we enlarge it the
    // gap*2.
    mfxU32 newSize = static_cast<mfxU32>(
        bit_stream_->MaxLength > len ? bit_stream_->MaxLength * 2 : len * 2);
    ExtendMfxBitstream(bit_stream_.get(), newSize);
  }
  memmove(bit_stream_->Data + bit_stream_->DataLength, data, len);
  bit_stream_->DataLength += static_cast<mfxU32>(len);
  bit_stream_->DataOffset = 0;
  return;
}

void MsdkVideoDecoder::WipeMfxBitstream(mfxBitstream* pBitstream) {
  MSDK_CHECK_POINTER(pBitstream);
  MSDK_SAFE_DELETE_ARRAY(pBitstream->Data);
}

mfxU16 MsdkVideoDecoder::DecGetFreeSurface2(msdkFrameSurface2* pSurfacesPool,
                                           mfxU16 nPoolSize) {
  mfxU32 SleepInterval = 2;  // milliseconds
  mfxU16 idx = MSDK_INVALID_SURF_IDX;
  for (mfxU32 i = 0; i < MSDK_WAIT_INTERVAL; i += SleepInterval) {
    idx = DecGetFreeSurfaceIndex2(pSurfacesPool, nPoolSize);
    if (MSDK_INVALID_SURF_IDX != idx)
      break;
    else{
      MSDK_SLEEP(SleepInterval);
    }
  }
  return idx;
}

mfxU16 MsdkVideoDecoder::DecGetFreeSurfaceIndex2(msdkFrameSurface2* pSurfacesPool,
                                                mfxU16 nPoolSize) {
  if (pSurfacesPool)
    for (mfxU16 i = 0; i < nPoolSize; i++) {
      if (0 == pSurfacesPool[i].frame->Data.Locked &&
          (pSurfacesPool[i].render_lock.load() == 0)) {
        search_start = i + 1;
        if (search_start >= nPoolSize)
          search_start = 0;
        return i;
      }
    }

  return MSDK_INVALID_SURF_IDX;
}

mfxU16 MsdkVideoDecoder::DecGetFreeSurface(mfxFrameSurface1* pSurfacesPool,
                                           mfxU16 nPoolSize) {
  mfxU32 SleepInterval = 10;  // milliseconds
  mfxU16 idx = MSDK_INVALID_SURF_IDX;
  for (mfxU32 i = 0; i < MSDK_WAIT_INTERVAL; i += SleepInterval) {
    idx = DecGetFreeSurfaceIndex(pSurfacesPool, nPoolSize);
    if (MSDK_INVALID_SURF_IDX != idx)
      break;
    else
      MSDK_SLEEP(SleepInterval);
  }
  return idx;
}

mfxU16 MsdkVideoDecoder::DecGetFreeSurfaceIndex(mfxFrameSurface1* pSurfacesPool,
                                                mfxU16 nPoolSize) {
  if (pSurfacesPool)
    for (mfxU16 i = 0; i < nPoolSize; i++) {
      if (0 == pSurfacesPool[i].Data.Locked) {
        return i;
      }
    }

  return MSDK_INVALID_SURF_IDX;
}

}  // namespace base
}  // namespace owt
