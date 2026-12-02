// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/customizedaudiocodecfactory.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>
#include <utility>

#include "webrtc/api/audio_codecs/builtin_audio_decoder_factory.h"
#include "webrtc/api/audio_codecs/builtin_audio_encoder_factory.h"
#include "webrtc/api/make_ref_counted.h"
#include "webrtc/rtc_base/logging.h"

namespace owt {
namespace base {
namespace {

constexpr size_t kMaxPayloadBytes = 65535;
using webrtc::AudioCodecInfo;
using webrtc::AudioCodecSpec;
using webrtc::SdpAudioFormat;

std::string Lower(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  }
  return value;
}

bool IsToken(std::string_view text) {
  constexpr std::string_view symbols = "!#$%&'*+-.^_`|~";
  return !text.empty() && std::all_of(text.begin(), text.end(), [&](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || symbols.find(c) != symbols.npos;
  });
}

bool IsTiming(std::string_view key) {
  return key == "ptime" || key == "minptime" || key == "maxptime";
}

using Parameters = std::map<std::string, std::string>;

std::optional<Parameters> Normalize(const Parameters& parameters) {
  Parameters result;
  for (const auto& [key, value] : parameters) {
    if (!IsToken(key) ||
        !std::all_of(
            value.begin(), value.end(),
            [](unsigned char c) { return c >= 32 && c < 127 && c != ';'; }) ||
        !result.emplace(Lower(key), value).second) {
      return std::nullopt;
    }
  }
  return result;
}

bool PacketTimeMatches(int duration, const Parameters& parameters) {
  for (const auto& [key, text] : parameters) {
    if (!IsTiming(key))
      continue;
    int value = 0;
    auto parsed =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() ||
        value <= 0 || (key == "ptime" && value != duration) ||
        (key == "minptime" && duration < value) ||
        (key == "maxptime" && duration > value)) {
      return false;
    }
  }
  return true;
}

bool MatchesTuple(const AudioCodecFormat& a, const AudioCodecFormat& b) {
  return Lower(a.name) == Lower(b.name) && a.channels == b.channels &&
         a.clock_rate == b.clock_rate;
}

int MinBitrate(const AudioCodecSettings& s) {
  return s.min_bitrate_bps ? s.min_bitrate_bps : s.bitrate_bps;
}
int MaxBitrate(const AudioCodecSettings& s) {
  return s.max_bitrate_bps ? s.max_bitrate_bps : s.bitrate_bps;
}

bool Valid(const AudioCodecSettings& s) {
  const auto& f = s.format;
  const std::string name = Lower(f.name);
  auto parameters = Normalize(f.parameters);
  return IsToken(f.name) && name != "cn" && name != "telephone-event" &&
         name != "red" && f.channels >= 1 && f.channels <= 2 &&
         f.clock_rate > 0 && f.clock_rate <= 192000 &&
         f.clock_rate % 100 == 0 && s.encoder_sample_rate_hz >= 8000 &&
         s.encoder_sample_rate_hz <= 48000 &&
         s.encoder_sample_rate_hz % 100 == 0 &&
         (s.decoder_sample_rate_hz == 8000 ||
          s.decoder_sample_rate_hz == 16000 ||
          s.decoder_sample_rate_hz == 32000 ||
          s.decoder_sample_rate_hz == 48000) &&
         s.packet_time_ms >= 10 && s.packet_time_ms <= 120 &&
         s.packet_time_ms % 10 == 0 && MinBitrate(s) > 0 &&
         MinBitrate(s) <= s.bitrate_bps && s.bitrate_bps <= MaxBitrate(s) &&
         s.max_payload_bytes > 0 && s.max_payload_bytes <= kMaxPayloadBytes &&
         parameters && PacketTimeMatches(s.packet_time_ms, *parameters);
}

AudioCodecFormat FromSdp(const SdpAudioFormat& f) {
  return {f.name, f.clockrate_hz, static_cast<int>(f.num_channels),
          f.parameters};
}

SdpAudioFormat ToSdp(const AudioCodecFormat& f) {
  return {f.name, f.clock_rate, static_cast<size_t>(f.channels), f.parameters};
}

bool BuiltinCanEncode(const AudioCodecFormat& f) {
  if (!IsToken(f.name) || f.channels <= 0 || f.clock_rate <= 0)
    return false;
  static const auto builtin = webrtc::CreateBuiltinAudioEncoderFactory();
  return builtin->QueryAudioEncoder(ToSdp(f)).has_value();
}

bool SupportsFormat(const AudioCodecSettings& s, const AudioCodecFormat& f) {
  auto params = Normalize(f.parameters);
  return params && AudioCodecFormatsMatch(s.format, f) &&
         PacketTimeMatches(s.packet_time_ms, *params);
}

AudioCodecSettings NegotiatedSettings(AudioCodecSettings settings,
                                      const SdpAudioFormat& format) {
  // Matching already validated the parameters, including remote ptime bounds.
  settings.format.parameters = *Normalize(format.parameters);
  return settings;
}

template <class Entries>
auto Find(const Entries& entries, const AudioCodecFormat& f) {
  return std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
    return SupportsFormat(entry->settings, f);
  });
}

template <class Codec>
using Entry = std::shared_ptr<RegisteredAudioCodec<Codec>>;
template <class Codec>
using Entries = std::vector<Entry<Codec>>;

template <class Codec>
Entry<Codec> NewEntry(const AudioCodecSettings& settings,
                      std::unique_ptr<Codec> prototype) {
  auto entry = std::make_shared<RegisteredAudioCodec<Codec>>();
  entry->settings = settings;
  entry->settings.format.parameters = *Normalize(settings.format.parameters);
  entry->prototype = std::move(prototype);
  return entry;
}

template <class Codec>
std::unique_ptr<Codec> Clone(const Entry<Codec>& entry) {
  std::lock_guard<std::mutex> lock(entry->copy_mutex);
  return entry->prototype->Copy();
}

AudioCodecInfo Describe(const AudioCodecSettings& s, bool sending) {
  AudioCodecInfo info(
      sending ? s.encoder_sample_rate_hz : s.decoder_sample_rate_hz,
      s.format.channels, s.bitrate_bps, MinBitrate(s), MaxBitrate(s));
  info.allow_comfort_noise = false;
  info.supports_network_adaption = MinBitrate(s) != MaxBitrate(s);
  return info;
}

template <class Codec>
std::vector<AudioCodecSpec> Merge(std::vector<AudioCodecSpec> specs,
                                  const Entries<Codec>& entries,
                                  bool sending) {
  for (const auto& entry : entries) {
    const auto& s = entry->settings;
    auto spec =
        std::find_if(specs.begin(), specs.end(), [&](const auto& existing) {
          return AudioCodecFormatsMatch(s.format, FromSdp(existing.format));
        });
    AudioCodecSpec replacement{ToSdp(s.format), Describe(s, sending)};
    if (spec == specs.end()) {
      specs.push_back(std::move(replacement));
    } else {
      *spec = std::move(replacement);
    }
  }
  return specs;
}

class Encoder final : public webrtc::AudioEncoder {
 public:
  Encoder(const AudioCodecSettings& settings,
          int pt,
          std::unique_ptr<AudioEncoderInterface> codec)
      : settings_(settings),
        pt_(pt),
        codec_(std::move(codec)),
        buffer_(settings.max_payload_bytes),
        bitrate_(settings.bitrate_bps) {}

  ~Encoder() override {
    if (codec_)
      codec_->Release();
  }
  bool Init() {
    return ready_ = !codec_ || codec_->InitEncoderContext(settings_);
  }
  int SampleRateHz() const override { return settings_.encoder_sample_rate_hz; }
  size_t NumChannels() const override { return settings_.format.channels; }
  int RtpTimestampRateHz() const override {
    return settings_.format.clock_rate;
  }
  size_t Num10MsFramesInNextPacket() const override {
    return settings_.packet_time_ms / 10;
  }
  size_t Max10MsFramesInAPacket() const override {
    return Num10MsFramesInNextPacket();
  }
  int GetTargetBitrate() const override { return bitrate_; }
  std::optional<std::pair<webrtc::TimeDelta, webrtc::TimeDelta>>
  GetFrameLengthRange() const override {
    auto time = webrtc::TimeDelta::Millis(settings_.packet_time_ms);
    return std::make_pair(time, time);
  }
  std::optional<std::pair<webrtc::DataRate, webrtc::DataRate>> GetBitrateRange()
      const override {
    return std::make_pair(webrtc::DataRate::BitsPerSec(MinBitrate(settings_)),
                          webrtc::DataRate::BitsPerSec(MaxBitrate(settings_)));
  }
  void OnReceivedUplinkBandwidth(int requested,
                                 std::optional<int64_t>) override {
    const int target =
        std::clamp(requested, MinBitrate(settings_), MaxBitrate(settings_));
    if (ready_ && codec_ && target != bitrate_ &&
        codec_->SetTargetBitrate(target))
      bitrate_ = target;
  }
  void Reset() override {
    blocks_ = 0;
    if (codec_)
      codec_->Release();
    const int target = bitrate_;
    bitrate_ = settings_.bitrate_bps;
    if (Init())
      OnReceivedUplinkBandwidth(target, std::nullopt);
  }

 private:
  EncodedInfo EncodeImpl(uint32_t timestamp,
                         std::span<const int16_t> audio,
                         webrtc::Buffer* out) override {
    EncodedInfo info;
    if (!ready_ || !codec_)
      return info;
    const uint32_t step = RtpTimestampRateHz() / 100;
    if (blocks_ && timestamp != first_timestamp_ + blocks_ * step)
      Reset();
    if (!ready_)
      return info;
    if (!blocks_)
      first_timestamp_ = timestamp;
    ++blocks_;
    size_t bytes = 0;
    auto status = codec_->EncodeOneFrame(audio.data(), audio.size(), timestamp,
                                         buffer_.data(), buffer_.size(), bytes);
    if (blocks_ < Num10MsFramesInNextPacket() &&
        status == AudioEncodeStatus::kNeedMoreInput && bytes == 0) {
      return info;
    }
    if (blocks_ != Num10MsFramesInNextPacket() ||
        status != AudioEncodeStatus::kPacket || bytes == 0 ||
        bytes > buffer_.size()) {
      RTC_LOG(LS_WARNING) << "Custom audio encoder returned an invalid packet";
      Reset();
      return info;
    }
    out->AppendData(buffer_.data(), bytes);
    info.encoded_bytes = bytes;
    info.encoded_timestamp = first_timestamp_;
    info.payload_type = pt_;
    blocks_ = 0;
    return info;
  }

  const AudioCodecSettings settings_;
  const int pt_;
  std::unique_ptr<AudioEncoderInterface> codec_;
  std::vector<uint8_t> buffer_;
  int bitrate_;
  bool ready_ = false;
  uint32_t blocks_ = 0;
  uint32_t first_timestamp_ = 0;
};

class Decoder final : public webrtc::AudioDecoder {
 public:
  Decoder(const AudioCodecSettings& settings,
          std::unique_ptr<AudioDecoderInterface> codec)
      : settings_(settings), codec_(std::move(codec)) {}
  ~Decoder() override { codec_->Release(); }
  bool Init() { return ready_ = codec_->InitDecodeContext(settings_); }
  void Reset() override {
    codec_->Release();
    Init();
  }
  int SampleRateHz() const override { return settings_.decoder_sample_rate_hz; }
  size_t Channels() const override { return settings_.format.channels; }
  int PacketDuration(const uint8_t* payload, size_t bytes) const override {
    if (!payload || !bytes || bytes > settings_.max_payload_bytes)
      return -1;
    return SampleRateHz() / 1000 * settings_.packet_time_ms;
  }
  int PacketDurationRedundant(const uint8_t* payload,
                              size_t bytes) const override {
    return PacketDuration(payload, bytes);
  }

 private:
  int DecodeInternal(const uint8_t* payload,
                     size_t bytes,
                     int rate,
                     int16_t* pcm,
                     SpeechType* type) override {
    const int duration = PacketDuration(payload, bytes);
    if (!ready_ || rate != SampleRateHz() || duration < 0 || !pcm || !type)
      return -1;
    const size_t capacity = duration * Channels();
    size_t samples = 0;
    if (!codec_->OnEncodedFrame(payload, bytes, pcm, capacity, samples) ||
        samples != capacity)
      return -1;
    *type = kSpeech;
    return static_cast<int>(samples);
  }

  const AudioCodecSettings settings_;
  std::unique_ptr<AudioDecoderInterface> codec_;
  bool ready_ = false;
};

class EncoderFactory : public webrtc::AudioEncoderFactory {
 public:
  EncoderFactory(Entries<AudioEncoderInterface> entries,
                 webrtc::scoped_refptr<webrtc::AudioEncoderFactory> builtin)
      : entries_(std::move(entries)), builtin_(std::move(builtin)) {}

  std::vector<AudioCodecSpec> GetSupportedEncoders() override {
    return Merge(builtin_->GetSupportedEncoders(), entries_, true);
  }

  std::optional<AudioCodecInfo> QueryAudioEncoder(
      const SdpAudioFormat& format) override {
    auto it = Find(entries_, FromSdp(format));
    if (it != entries_.end())
      return Describe((*it)->settings, true);
    return builtin_->QueryAudioEncoder(format);
  }

  std::unique_ptr<webrtc::AudioEncoder> Create(const webrtc::Environment& env,
                                               const SdpAudioFormat& format,
                                               Options options) override {
    auto it = Find(entries_, FromSdp(format));
    if (it == entries_.end())
      return builtin_->Create(env, format, options);
    if (options.payload_type < 0 || options.payload_type > 127)
      return nullptr;
    auto& entry = *it;
    auto codec = entry->prototype ? Clone(entry) : nullptr;
    if (entry->prototype && !codec)
      return nullptr;
    auto encoder =
        std::make_unique<Encoder>(NegotiatedSettings(entry->settings, format),
                                  options.payload_type, std::move(codec));
    if (!encoder->Init())
      return nullptr;
    return encoder;
  }

 private:
  Entries<AudioEncoderInterface> entries_;
  webrtc::scoped_refptr<webrtc::AudioEncoderFactory> builtin_;
};

class DecoderFactory : public webrtc::AudioDecoderFactory {
 public:
  DecoderFactory(Entries<AudioDecoderInterface> entries,
                 webrtc::scoped_refptr<webrtc::AudioDecoderFactory> builtin)
      : entries_(std::move(entries)), builtin_(std::move(builtin)) {}

  std::vector<AudioCodecSpec> GetSupportedDecoders() override {
    return Merge(builtin_->GetSupportedDecoders(), entries_, false);
  }
  bool IsSupportedDecoder(const SdpAudioFormat& format) override {
    return Find(entries_, FromSdp(format)) != entries_.end() ||
           builtin_->IsSupportedDecoder(format);
  }
  std::unique_ptr<webrtc::AudioDecoder> Create(
      const webrtc::Environment& env,
      const SdpAudioFormat& format) override {
    auto it = Find(entries_, FromSdp(format));
    if (it == entries_.end())
      return builtin_->Create(env, format);
    auto codec = Clone(*it);
    if (!codec)
      return nullptr;
    auto decoder = std::make_unique<Decoder>(
        NegotiatedSettings((*it)->settings, format), std::move(codec));
    if (!decoder->Init())
      return nullptr;
    return decoder;
  }

 private:
  Entries<AudioDecoderInterface> entries_;
  webrtc::scoped_refptr<webrtc::AudioDecoderFactory> builtin_;
};

template <class Codec>
std::vector<AudioCodecFormat> PublicFormats(const Entries<Codec>& entries) {
  std::vector<AudioCodecFormat> result;
  result.reserve(entries.size());
  for (const auto& entry : entries)
    result.push_back(entry->settings.format);
  return result;
}

}  // namespace

bool AudioEncoderInterface::SetTargetBitrate(int /*bitrate_bps*/) {
  return false;
}

CustomizedAudioCodecRegistry::CustomizedAudioCodecRegistry() = default;
CustomizedAudioCodecRegistry::~CustomizedAudioCodecRegistry() = default;

bool AudioCodecFormatsMatch(const AudioCodecFormat& registered,
                            const AudioCodecFormat& offered) {
  if (!MatchesTuple(registered, offered))
    return false;
  auto a = Normalize(registered.parameters);
  auto b = Normalize(offered.parameters);
  if (!a || !b)
    return false;
  for (auto key : {"ptime", "minptime", "maxptime"}) {
    a->erase(key);
    b->erase(key);
  }
  return *a == *b;
}

bool CustomizedAudioCodecRegistry::SetEncoder(
    const AudioCodecSettings& s,
    std::unique_ptr<AudioEncoderInterface> codec) {
  if (!codec || !Valid(s))
    return false;
  auto entry = NewEntry(s, std::move(codec));
  std::lock_guard<std::mutex> lock(mutex_);
  if (frozen_)
    return false;
  auto it = std::find_if(
      encoders_.begin(), encoders_.end(), [&](const auto& existing) {
        return AudioCodecFormatsMatch(existing->settings.format, s.format);
      });
  if (it != encoders_.end()) {
    // A provider created before the PCM encoder already uses this duration.
    if ((*it)->prototype || (*it)->settings.packet_time_ms != s.packet_time_ms)
      return false;
    *it = std::move(entry);
  } else {
    encoders_.push_back(std::move(entry));
  }
  return true;
}

bool CustomizedAudioCodecRegistry::SetDecoder(
    const AudioCodecSettings& s,
    std::unique_ptr<AudioDecoderInterface> codec) {
  if (!codec || !Valid(s))
    return false;
  auto entry = NewEntry(s, std::move(codec));
  std::lock_guard<std::mutex> lock(mutex_);
  if (frozen_ || std::any_of(decoders_.begin(), decoders_.end(),
                             [&](const auto& existing) {
                               return AudioCodecFormatsMatch(
                                   existing->settings.format, s.format);
                             }))
    return false;
  decoders_.push_back(std::move(entry));
  return true;
}

bool CustomizedAudioCodecRegistry::RegisterEncodedFormat(
    const AudioCodecSettings& s,
    int* fixed_packet_time_ms,
    bool require_packet_time_match) {
  // A source already supplying RTP payloads does not have an encoder bitrate.
  // WebRTC still requires a positive nominal bitrate to negotiate a new format.
  AudioCodecSettings descriptor = s;
  if (!descriptor.bitrate_bps)
    descriptor.bitrate_bps = 32000;
  const auto parameters = Normalize(s.format.parameters);
  if (!parameters)
    return false;
  if (auto it = parameters->find("ptime"); it != parameters->end()) {
    const auto& text = it->second;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(),
                                        descriptor.packet_time_ms);
    if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size())
      return false;
  }
  if (require_packet_time_match &&
      (descriptor.packet_time_ms != s.packet_time_ms || !Valid(descriptor)))
    return false;
  const bool builtin = BuiltinCanEncode(s.format);
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& existing : encoders_) {
    if (AudioCodecFormatsMatch(existing->settings.format, s.format)) {
      if (!SupportsFormat(existing->settings, s.format) ||
          (require_packet_time_match &&
           s.packet_time_ms != existing->settings.packet_time_ms))
        return false;
      if (fixed_packet_time_ms)
        *fixed_packet_time_ms = existing->settings.packet_time_ms;
      return true;
    }
  }
  if (builtin) {
    if (!Valid(descriptor))
      return false;
    if (fixed_packet_time_ms)
      *fixed_packet_time_ms =
          parameters->count("ptime") ? descriptor.packet_time_ms : 0;
    return true;
  }
  if (frozen_ || !Valid(descriptor))
    return false;
  encoders_.push_back(NewEntry<AudioEncoderInterface>(descriptor, nullptr));
  if (fixed_packet_time_ms)
    *fixed_packet_time_ms = descriptor.packet_time_ms;
  return true;
}

std::vector<AudioCodecFormat> CustomizedAudioCodecRegistry::Formats(
    bool encoding) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return encoding ? PublicFormats(encoders_) : PublicFormats(decoders_);
}

bool CustomizedAudioCodecRegistry::Supports(const AudioCodecFormat& format,
                                            bool encoding) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return encoding ? Find(encoders_, format) != encoders_.end()
                  : Find(decoders_, format) != decoders_.end();
}

AudioCodecFactories CustomizedAudioCodecRegistry::CreateFactories() {
  AudioCodecFactories result{webrtc::CreateBuiltinAudioEncoderFactory(),
                             webrtc::CreateBuiltinAudioDecoderFactory()};
  std::lock_guard<std::mutex> lock(mutex_);
  frozen_ = true;
  if (!encoders_.empty())
    result.encoder =
        webrtc::make_ref_counted<EncoderFactory>(encoders_, result.encoder);
  if (!decoders_.empty())
    result.decoder =
        webrtc::make_ref_counted<DecoderFactory>(decoders_, result.decoder);
  return result;
}

bool CustomizedAudioCodecRegistry::CanEncodePcm(
    const AudioCodecFormat& f) const {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = Find(encoders_, f);
    if (it != encoders_.end())
      return (*it)->prototype != nullptr;
  }
  return BuiltinCanEncode(f);
}

CustomizedAudioCodecRegistry& GetCustomizedAudioCodecRegistry() {
  static CustomizedAudioCodecRegistry registry;
  return registry;
}

bool RegisterEncodedAudioFormat(const AudioCodecSettings& settings,
                                int* fixed_packet_time_ms,
                                bool require_packet_time_match) {
  return GetCustomizedAudioCodecRegistry().RegisterEncodedFormat(
      settings, fixed_packet_time_ms, require_packet_time_match);
}

std::vector<AudioCodecFormat> GetCustomizedAudioCodecFormats(bool encoding) {
  return GetCustomizedAudioCodecRegistry().Formats(encoding);
}

bool IsCustomizedAudioCodecFormatSupported(const AudioCodecFormat& format,
                                           bool encoding) {
  return GetCustomizedAudioCodecRegistry().Supports(format, encoding);
}

bool CanEncodeAudioPcm(const AudioCodecFormat& format) {
  return GetCustomizedAudioCodecRegistry().CanEncodePcm(format);
}

}  // namespace base
}  // namespace owt
