// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_CUSTOMIZEDAUDIOCODECFACTORY_H_
#define OWT_BASE_CUSTOMIZEDAUDIOCODECFACTORY_H_

#include <memory>
#include <mutex>
#include <vector>

#include "owt/base/audiocodecinterface.h"
#include "webrtc/api/audio_codecs/audio_decoder_factory.h"
#include "webrtc/api/audio_codecs/audio_encoder_factory.h"
#include "webrtc/api/scoped_refptr.h"

namespace owt {
namespace base {

template <class Codec>
struct RegisteredAudioCodec {
  AudioCodecSettings settings;
  // Empty only for a passthrough-only sending capability.
  std::unique_ptr<Codec> prototype;
  mutable std::mutex copy_mutex;
};

struct AudioCodecFactories {
  webrtc::scoped_refptr<webrtc::AudioEncoderFactory> encoder;
  webrtc::scoped_refptr<webrtc::AudioDecoderFactory> decoder;
};

class CustomizedAudioCodecRegistry {
 public:
  CustomizedAudioCodecRegistry();
  ~CustomizedAudioCodecRegistry();

  bool SetEncoder(const AudioCodecSettings& settings,
                  std::unique_ptr<AudioEncoderInterface> encoder);
  bool SetDecoder(const AudioCodecSettings& settings,
                  std::unique_ptr<AudioDecoderInterface> decoder);
  bool RegisterEncodedFormat(const AudioCodecSettings& settings,
                             int* fixed_packet_time_ms = nullptr,
                             bool require_packet_time_match = false);
  std::vector<AudioCodecFormat> Formats(bool encoding) const;
  bool Supports(const AudioCodecFormat& format, bool encoding) const;
  bool CanEncodePcm(const AudioCodecFormat& format) const;
  AudioCodecFactories CreateFactories();

 private:
  mutable std::mutex mutex_;
  bool frozen_ = false;
  std::vector<std::shared_ptr<RegisteredAudioCodec<AudioEncoderInterface>>>
      encoders_;
  std::vector<std::shared_ptr<RegisteredAudioCodec<AudioDecoderInterface>>>
      decoders_;
};

CustomizedAudioCodecRegistry& GetCustomizedAudioCodecRegistry();
bool RegisterEncodedAudioFormat(const AudioCodecSettings& settings,
                                int* fixed_packet_time_ms = nullptr,
                                bool require_packet_time_match = false);
std::vector<AudioCodecFormat> GetCustomizedAudioCodecFormats(bool encoding);
bool AudioCodecFormatsMatch(const AudioCodecFormat& registered,
                            const AudioCodecFormat& offered);
bool IsCustomizedAudioCodecFormatSupported(const AudioCodecFormat& offered,
                                           bool encoding);
bool CanEncodeAudioPcm(const AudioCodecFormat& format);

}  // namespace base
}  // namespace owt

#endif  // OWT_BASE_CUSTOMIZEDAUDIOCODECFACTORY_H_
