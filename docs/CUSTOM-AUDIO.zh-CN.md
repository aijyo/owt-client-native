# 自定义音频编解码与编码帧收发

本接口面向 Windows C++ SDK。应用可以继续使用内置 Opus，也可以在创建第一个本地流或 PeerConnection 之前，向 `owt::base::GlobalConfiguration` 注册外部音频编码器和解码器。两端需要约定相同的 RTP 负载格式。使用会议模式时，服务器也需要支持该格式。

## 让 SDK 调用编解码器

实现 `owt/base/audiocodecinterface.h` 中的 `AudioEncoderInterface`、`AudioDecoderInterface`。下面的 `encoder` 和 `decoder` 是应用创建的两个实现对象。

```cpp
using namespace owt::base;
AudioCodecSettings settings;
settings.format = {"x-example-voice", 48000, 1, {{"profile", "1"}}};
settings.encoder_sample_rate_hz = 24000;
settings.decoder_sample_rate_hz = 48000;
settings.packet_time_ms = 20;
settings.bitrate_bps = 6000;

if (!GlobalConfiguration::SetCustomizedAudioEncoderEnabled(settings, std::move(encoder)) ||
    !GlobalConfiguration::SetCustomizedAudioDecoderEnabled(settings, std::move(decoder))) {
  return false;
}
```

- SDK 对每个编解码实例调用 `Copy()`，然后调用 `InitEncoderContext` 或 `InitDecodeContext`。模型权重可以共享。跨帧状态、缓冲区和重采样状态由各副本独立持有。
- `EncodeOneFrame` 每次接收 10 ms 交错 PCM16。示例中每次输入 240 个采样，第一块返回 `kNeedMoreInput`，第二块填入一个完整 RTP 音频负载并返回 `kPacket`。SDK 以第一块的媒体时间戳标记该包。
- `OnEncodedFrame` 将一个负载解成 PCM16，写入 SDK 提供的输出缓冲。示例每包输出 960 个单声道采样。如果模型输出 24 kHz，解码器适配层负责连续重采样至配置的 48 kHz。NetEq 支持的解码 PCM 采样率为 8、16、32 和 48 kHz。
- 注册能力后，在 P2P 的 `audio_encodings` 或会议发布的 `PublishOptions::audio` 中设置优先级。例如 `emplace_back(AudioCodecParameters(settings.format), 0)` 将该格式加入偏好。希望允许回退时，在后面加入 Opus。仅注册格式不会改变现有应用的默认首选项。

## 发送业务已有的编码音频

```cpp
auto provider = EncodedAudioStreamProvider::Create(settings.format);
if (!provider) return false;
auto local = LocalStream::Create(provider);
if (!local) return false;
// 按常规流程发布 local。发布成功后，每产生一个负载就提交一次。
bool accepted = provider->SendOneFrame(payload, timestamp, 960);
```

发送只需要一个 provider。首次使用的新格式要在 SDK 建厂之前声明。仅提供 `format` 时，新的自定义格式默认每包 20 ms。其他固定帧长可用 `CreateWithSettings(settings)` 声明。发送方提交不含 RTP 头的完整负载，以及该轨的 RTP 时间戳和时长，两者均以协商时钟为单位。在 48 kHz 时钟上，20 ms 等于 960 ticks。返回 `true` 表示至少一个活动发送通道已接收此负载进入发送队列。静音、协商不匹配、重复或重叠的时间范围以及超过负载大小限制都可能返回 `false`。只生产一种压缩格式的音轨只协商该格式。

## 接收业务编码数据

在 P2P 的 `OnStreamAdded` 中，或会议订阅的 `RemoteStream` 上，调用 `AttachEncodedAudioFrameObserver(observer)`。观察器的 `OnEncodedFrame` 接收解密后的 RTP 负载、MIME 类型、时间戳、序号、SSRC、负载类型和轨道 ID。交付顺序是到包顺序，可能发生丢包、重复、乱序，一个负载也可能包含多个编解码帧。需要异步保存时请在回调内复制数据。SDK 继续正常解码播放。`DetachEncodedAudioFrameObserver()` 只取消观察，一个已进入的回调仍可能完成。

## 本机验证

在已同步依赖的工作区编译并执行单元测试，再显式运行本机双端 P2P 测试。P2P 测试使用本机 ICE/DTLS 连接及系统音频输出设备。

```powershell
py -3 scripts/build_windows.py --skip-sync --tests
.\out\owt-release-x64\owt_unittests.exe --gtest_also_run_disabled_tests --gtest_filter=EncodedAudioLoopback.*
```
