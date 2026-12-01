// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0

#ifndef OWT_BASE_ENCODEDVIDEOENCODERFACTORY_H_
#define OWT_BASE_ENCODEDVIDEOENCODERFACTORY_H_

#include <vector>
#include "webrtc/api/video_codecs/sdp_video_format.h"
#include "api/environment/environment.h"
#include "webrtc/api/video_codecs/video_encoder.h"
#include "webrtc/api/video_codecs/video_encoder_factory.h"

namespace owt {
namespace base {
class EncodedVideoEncoderFactory : public webrtc::VideoEncoderFactory {
 public:
  EncodedVideoEncoderFactory();
  virtual ~EncodedVideoEncoderFactory(){}

  std::unique_ptr<webrtc::VideoEncoder> Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) override;

  std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override;
};

}  // namespace base
}  // namespace owt
#endif  // OWT_BASE_ENCODEDVIDEOENCODERFACTORY_H_
