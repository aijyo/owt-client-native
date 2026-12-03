// Copyright (C) <2020> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#ifndef OWT_BASE_LINUX_MSDKVIDEODECODER_H_
#define OWT_BASE_LINUX_MSDKVIDEODECODER_H_

#include <atomic>
#include <memory>
#include "webrtc/api/video_codecs/video_decoder.h"
#include "webrtc/rtc_base/checks.h"
#include "webrtc/rtc_base/thread.h"

#include "displayutils.h"
#include "msdkvideosession.h"

namespace owt {
namespace base {

typedef struct msdkFrameSurface2 {
  mfxFrameSurface1 * frame;
  std::atomic<mfxU16> render_lock{0};
} msdkFrameSurface2;

class MsdkVideoDecoder : public webrtc::VideoDecoder {
 public:
  MsdkVideoDecoder();
  ~MsdkVideoDecoder() override;

  bool Configure(const Settings& settings) override;

  int32_t Decode(const webrtc::EncodedImage& inputImage,
                 int64_t renderTimeMs = -1) override;


  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* callback) override;

  int32_t Release() override;

  const char* ImplementationName() const override {
    return "Intel MediaSDK";
  }

 private:
  std::shared_ptr<msdkFrameSurface2[]> surface_pool_;
  int32_t InitDecodeOnDecoderThread();
  void ReleaseOnDecoderThread();

  mfxStatus ExtendMfxBitstream(mfxBitstream* pBitstream, mfxU32 nSize);
  void WipeMfxBitstream(mfxBitstream* pBitstream);
  void ReadFromInputStream(mfxBitstream* pBitstream, const uint8_t* data, size_t len);
  mfxU16 DecGetFreeSurface(mfxFrameSurface1* pSurfacesPool,
                               mfxU16 nPoolSize);
  mfxU16 DecGetFreeSurfaceIndex(mfxFrameSurface1* pSurfacesPool,
                                    mfxU16 nPoolSize);
  mfxU16 DecGetFreeSurface2(msdkFrameSurface2* pSurfacesPool,
                               mfxU16 nPoolSize);
  mfxU16 DecGetFreeSurfaceIndex2(msdkFrameSurface2* pSurfacesPool,
                                    mfxU16 nPoolSize);

  bool inited_;
  webrtc::VideoCodecType codec_type_ = webrtc::kVideoCodecGeneric;

  std::shared_ptr<mfxFrameAllocator> frame_allocator_;
  std::unique_ptr<mfxVideoParam> video_parameter_;
  std::unique_ptr<mfxBitstream> bit_stream_;
  mfxFrameAllocResponse allocate_response_;
  mfxFrameSurface1* input_surfaces_;
  mfxFrameAllocRequest allocate_request_;

  bool video_param_extracted_;
  uint32_t bit_stream_offset_;
  uint32_t search_start;

  std::unique_ptr<webrtc::Thread> decoder_thread_;
  MFXVideoSession* decoder_session_;
  MFXVideoDECODE* decoder_;

  webrtc::DecodedImageCallback* callback_;
  unsigned int frame_num = 0;
};

}  // namespace base
}  // namespace owt

#endif  // OWT_BASE_LINUX_MSDKVIDEODECODER_H_
