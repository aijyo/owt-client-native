# C++ 音视频帧处理

Windows C++ SDK 可以保留 OWT 的麦克风、摄像头和播放设备，同时在下列位置注册处理器。音频使用交错 PCM16，原始视频使用 I420。所有回调都运行在媒体线程。回调内完成处理后立即返回，异步分析或录制需要复制数据，然后在应用自己的线程上处理。

这次扩展调整了 C++ 类和视频缓冲区的布局。升级时请用同一分支的头文件和库重新编译应用。

| 位置 | 公共入口 | 作用范围 |
|---|---|---|
| 麦克风或自定义输入，经格式转换、进入 APM 前 | `AudioProcessingHooks::capture_pre_apm` | 工厂内共用设备 APM 的发送轨 |
| 仅一路麦克风轨，在 WebRTC 的 AEC/NS/AGC 之前 | `LocalStream::SetAudioCaptureFrameProcessor` | 复用设备采集，给选中的源独立的 APM 状态，其他源继续走共享路径 |
| 自定义 AEC | `AudioProcessingHooks::echo_canceller` | 独占 SDK 的回声消除，同时取得播放参考与采集延迟 |
| APM 结束、分发到各发送轨前 | `AudioProcessingHooks::capture_post_apm` | 工厂共享，适合统一降噪 |
| 单条本地轨，APM 后、编码前 | `LocalStream::SetAudioFrameProcessor` | 修改该轨发布的声音，适合只对一路加变声 |
| 业务提供编码音频、远端读取编码音频 | `EncodedAudioStreamProvider::SendOneFrame`、`RemoteStream::AttachEncodedAudioFrameObserver` | 发送完整 RTP 负载，接收端可在正常解码播放的同时观察负载 |
| 单条远端轨，解码后、音量调整与混音前 | `RemoteStream::SetAudioFrameProcessor` | 该轨的 PCM 观察器和扬声器混音都使用修改后的样本 |
| 多路远端音频混合后 | `AudioProcessingHooks::mixed_playout` | 改动送入反向 APM，再转换到设备采样率 |
| 本地视频，采集后、预览与编码前 | `LocalStream::SetVideoFrameProcessor` | 同一轨的预览和接收端均看到处理效果 |
| 视频发送编码后 / 接收解码前 | `Stream::AttachEncodedVideoFrameProcessor` | 发送端处理分包前的编码帧，接收端处理组包后的编码帧 |
| 远端视频，解码后、交给应用渲染前 | `RemoteStream::SetVideoFrameProcessor` | 修改本机收到的画面 |

## 单条音轨

以下示例把某个本地流的音量减半。使用 `remote` 调用同一个方法可处理远端解码的 PCM。`AudioTrackIds()` 返回流当前的音轨 ID，只有一条音轨时可以传空字符串。操作前应有可用的媒体轨，例如 P2P 的 `OnStreamAdded` 或会议订阅建轨后。

```cpp
#include "owt/base/audioframeprocessorinterface.h"
#include "owt/base/stream.h"

class HalfVolume final : public owt::base::AudioFrameProcessorInterface {
 public:
  void Process(int16_t* data, int, size_t channels, size_t frames) override {
    for (size_t i = 0; i < frames * channels; ++i)
      data[i] /= 2;
  }
};

bool EnableHalfVolume(owt::base::LocalStream& local) {
  return local.SetAudioFrameProcessor("", std::make_shared<HalfVolume>());
}
```

通过 `SetAudioFrameProcessor(track_id, nullptr)` 解除绑定，已经进入的回调可能完成。每条需要不同处理效果的发布应使用独立的本地轨。业务通过 `EncodedAudioStreamProvider` 发送的负载会绕过发送 PCM 阶段。接收端只读旁路可以继续使用 `AttachAudioPlayer` 或 `AttachEncodedAudioFrameObserver`。

如果效果必须在麦克风信号进入软件 AEC 之前执行，可以对同一个 `local` 调用 `SetAudioCaptureFrameProcessor(track_id, processor)`。该源独立执行逐轨回调、自己的 APM 和已注册的逐轨编码前回调。独立 APM 跟随共享 APM 的有效配置，使用同一播放参考和设备延迟。工厂级 `capture_pre_apm` 和 `capture_post_apm` 继续处理走共享路径的源。同一源发布给多个 peer 时只处理一次。传入 `nullptr` 可恢复共享处理。全局自定义 AEC 拥有独立的自适应状态，注册它后，新增此类逐轨采集处理器会返回 `false`。逐轨编码前的 `SetAudioFrameProcessor` 仍可使用。

## 自定义 AEC 和混音

在创建第一个本地流或 PeerConnection **之前**构造 `owt::base::AudioProcessingHooks`，按需填入处理器，并调用 `GlobalConfiguration::SetAudioProcessingHooks(hooks)`。成功返回 `true`。工厂创建后配置固定，运行时开关某个全局效果可由已注册的处理器管理。

`EchoCancellerInterface::AnalyzeRender` 接收实际提交给音频设备的 PCM，包括混音处理与设备格式转换。`ProcessCapture` 接收采集 PCM 和音频设备报告的延迟，单位为毫秒。注册自定义 AEC 后，SDK 让自定义实现承担回声消除，NS 和 AGC 继续服从各自配置。播放和采集可能在不同线程、以不同采样率和声道数到达。设备下游的系统效果、硬件音量和声学传播仍在此参考点之后。

## 原始视频与编码视频

对摄像头、屏幕共享或产生原始帧的自定义源，使用 `VideoTrackIds()` 选轨，再调用 `SetVideoFrameProcessor(track_id, processor)`。在 `ProcessFrame` 中按三个平面的 stride 访问 Y、U、V。返回 `true` 交付修改后的帧，返回 `false` 丢弃本帧。原始视频接口保持尺寸、旋转和时间戳；应用可连续执行美颜和背景替换后一次提交。远端同一接口作用于该端的解码画面。业务提交已编码视频时，可在其外部编码之前处理原始图像。

如需旁路记录压缩码流，实现 `EncodedVideoFrameProcessor::OnEncodedVideoFrame`，按需要复制负载并返回 `kForward`。需要替换载荷时，写入 `replacement` 后返回 `kReplace`；`kDrop` 会中止交付。编码帧的 SSRC、RTP 时间戳、负载类型和关键帧信息由 WebRTC 维护。替换后的负载必须符合已协商的编解码器和帧依赖，丢弃参考帧可能使后续画面需要等待关键帧。用 `DetachEncodedVideoFrameProcessor()` 解除注册。

更多音频编解码器及编码帧收发示例见[自定义音频编解码与编码帧收发](CUSTOM-AUDIO.zh-CN.md)。

启用原始处理器后，FFmpeg D3D11VA 解码的 NV12、P010 帧会读回并转换为 8 位 I420，使用时要计入 GPU 读回和像素复制的成本。外部显存源需实现到 I420 的映射。旧版 Media SDK 的 VA/D3D11 解码表面仅支持原生渲染；挂载原始处理器时，无法映射的帧会被丢弃。业务直接交付已建好的原生媒体轨时，本地原始帧注册返回 `false`，应用可在自己的采集源内处理像素。

Windows FFmpeg 配置下，H.265 解码工厂支持 Main 和 Main 10。硬件解码器无法初始化或驱动拒绝该码流的硬件格式时，工厂可切换到 FFmpeg 软件解码，继续向同一个原始帧处理器交付画面。Main 10 在进入 8 位 I420 回调时会降低位深。

## Windows 本机验证

从 SDK 源码目录运行以下命令。两个 P2P 用例分别启动，使用可重复的合成输入、内置媒体通道和本机 ICE/DTLS 连接。

```powershell
py -3 scripts/build_windows.py --skip-sync --tests
.\out\owt-release-x64\owt_unittests.exe --gtest_also_run_disabled_tests --gtest_filter=EncodedAudioLoopback.*
.\out\owt-release-x64\owt_unittests.exe --gtest_also_run_disabled_tests --gtest_filter=EncodedVideoLoopback.*
```
