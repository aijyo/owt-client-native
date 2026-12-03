# 从源码编译 OWT Native SDK（Windows x64）

`dev_2026` 以 `aijyo/owt-client-native` 的 `3281044` 为起点，将 OWT 从 WebRTC M108 移植到上游 WebRTC M151。本文的产物是包含 OWT base、conference、P2P 和 WebRTC 的静态库 `owt.lib`。以下命令均在 PowerShell 中运行。

## 首次编译

1. 安装 Git for Windows 和可通过 `py -3` 启动的 Python 3（建议 3.11 或更高版本）。
2. 在 Visual Studio Installer 安装 Visual Studio 2022 或 Build Tools 2022，选择“使用 C++ 的桌面开发”、MSVC v143 x64/x86 工具和 **Windows SDK 10.0.26100.0**。在 Windows SDK 安装程序中启用 **Debugging Tools for Windows**，构建脚本会用到其中的调试 DLL。
3. 在有充足空间的本地盘上创建独立工作目录。首次下载需要访问 GitHub、各依赖的 googlesource 主机、CIPD 和 Google Cloud Storage。选择短路径有助于避免嵌套依赖触及 Windows 路径长度限制。

```powershell
mkdir owt-work
cd owt-work
git clone --branch dev_2026 https://github.com/aijyo/owt-client-native.git src
cd src
py -3 scripts/build_windows.py --tests
```

请保留末尾的 `src`。这是 `DEPS` 和 gclient 使用的 solution 名。脚本从所在仓库定位源码，在上一级写入 `.gclient`；使用 unmanaged solution，以便保留当前分支。它从 `DEPS` 读取固定的 depot_tools 版本，下载依赖，执行补丁 hook，用 VS Installer 查找本机 C++ 工具链，然后调用依赖树中的 GN 和 Ninja。中断后可重新执行同一条命令。

| 结果 | Release 位置（相对仓库根目录） |
|---|---|
| SDK 完整静态库 | `out/owt-release-x64/obj/talk/owt/owt.lib` |
| SDK 公共 C++ 头文件根目录 | `talk/owt/sdk/include/cpp` |
| 编译参数 | `out/owt-release-x64/args.gn` |
| 使用 `--tests` 时的测试程序 | `out/owt-release-x64/owt_unittests.exe` |

## 常用命令

音频插件注册、编码帧发布和订阅回调见[自定义音频编解码与编码帧收发](CUSTOM-AUDIO.zh-CN.md)。
采集、混音、编码前后和渲染的处理接口见[C++ 音视频帧处理](MEDIA-PROCESSING.zh-CN.md)。

```powershell
# 已同步相同版本的依赖，只编译变更并运行测试
py -3 scripts/build_windows.py --skip-sync --tests

# Debug 使用单独的 out/owt-debug-x64；内存紧张时降低并行度
py -3 scripts/build_windows.py --config debug --jobs 4

# 仅生成用于浏览与调试的 Visual Studio 解决方案
.\generate_owt_sln.bat --skip-sync
```

默认配置为 Release x64，使用 clang-cl、lld-link 和 MSVC STL。生成解决方案后仍用同一脚本驱动 Ninja，项目中的 GN 目标和编译选项只有一个来源。修改 `DEPS` 或切换 WebRTC 版本后，重新运行首次编译命令，让 gclient 同步新版本。

## 已验证的构建环境

在 Windows x64、VS 2022 17.14、Windows SDK 10.0.26100.0 下，使用该版本锁定的 GN 2428、Ninja 1.12.1 和 clang-cl 23，分别从空的 Release 和 Debug 输出目录编出 `owt.lib`。每种配置完成 4001 项构建动作，各通过 11 项 SDK 单测。Release 的增量构建和测试也已通过。独立的 MSVC C++20 程序仅引用公共头文件，已分别链接这两个库并运行。Debug 配置已生成可用来浏览工程的 `owt.sln`。

此次编译复用了固定版本的依赖缓存，并在原始 WebRTC 文件上重放补丁。清单解析、hook 路径和生成的 `build_with_owt` 参数已核对。当前验证网络访问 CIPD 时超时，因此首次公网下载到编译完成的流程尚未在这台机器上完整重跑。

## 依赖与可选功能

| 组件 | 此分支的选择 | 用途 |
|---|---|---|
| WebRTC | `refs/branch-heads/7922`，`f20ebb8adbf4fa781830e4384c61f732bd28a217` | 从公开上游获取；Chromium build、GN、Ninja、clang、Rust 等与该版本配套 |
| Socket.IO C++ | 3.1.0，`aba189cad8da36fb18cf2cd5ba0dec1ef7a9e652` | gclient 获取到 `third_party/owt_socketio`；OWT 编译会议模块时读取其 `src` 头文件 |
| FFmpeg | 可选，外部 x64 开发包 | 为 Windows 启用 OWT 的 FFmpeg H.265 解码路径 |

将 SDK 链入应用时保持架构、Debug/Release、C++ 标准库和 CRT 配置一致。使用 OWT 标准会议信令的应用还需要链接与上述头文件匹配的 Socket.IO 客户端库及其依赖。编出 `owt.lib` 与链接最终应用是两个独立步骤。

可以用一个小程序验证公共头文件、静态库和应用的 C++ ABI。将以下代码保存为 `smoke.cc`：

```cpp
#include <string>
#include "owt/base/exception.h"

int main() {
  const std::string message = "OWT SDK link test";
  const auto type = owt::base::ExceptionType::kLocalNotSupported;
  const owt::base::Exception result(type, message);
  return result.Type() == type && result.Message() == message ? 0 : 1;
}
```

在 VS 2022 的 **x64 Native Tools Command Prompt** 中进入源码根目录并执行。退出码 0 表示 MSVC 应用能从当前 Release 库调用 OWT 并跨接口传递 `std::string`。

```bat
cl /nologo /std:c++20 /EHsc /O2 /MT /Italk\owt\sdk\include\cpp smoke.cc out\owt-release-x64\obj\talk\owt\owt.lib /Fesmoke.exe
smoke.exe
echo %ERRORLEVEL%
```

验证 Debug 库时，应用需要使用与 SDK 一致的 Debug CRT 和 STL 迭代器配置。可在同一个命令提示符中运行以下命令。

```bat
cl /nologo /std:c++20 /EHsc /Od /MTd /D_HAS_ITERATOR_DEBUGGING=0 /Italk\owt\sdk\include\cpp smoke.cc out\owt-debug-x64\obj\talk\owt\owt.lib /Fesmoke-debug.exe
smoke-debug.exe
echo %ERRORLEVEL%
```

已有 FFmpeg 开发包时，传入含 `include/libavcodec`、`include/libavutil`、`lib/avcodec.lib` 和 `lib/avutil.lib` 的安装前缀。已核对的版本为 FFmpeg 8.0.1（libavcodec 62）。已有 vcpkg 的环境可使用以下命令；Debug 配置会优先选用该 triplet 的 `debug/lib`：

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install ffmpeg:x64-windows-static
py -3 scripts/build_windows.py --skip-sync --ffmpeg-root "$env:VCPKG_ROOT/installed/x64-windows-static" --tests
```

Release 的 FFmpeg 构建使用单独的 `out/owt-release-x64-ffmpeg`。脚本会将 FFmpeg 的头文件和导入或静态库放入其中的隔离前缀，并启用 `rtc_use_h265`。这样 WebRTC 仍使用自己固定的 Abseil 等头文件。最终应用需链接相应的 FFmpeg 库，以及该 FFmpeg 包启用的传递依赖；使用 DLL 版本时一并部署 DLL。

使用 vcpkg 的静态包时，脚本也会从同一安装前缀提取可用的 `swresample.lib` 和 `vpx.lib`，供测试程序解析该版本 `avcodec.lib` 的依赖。Windows x64 的 FFmpeg Release 配置已验证可以生成完整的 `owt.lib`、链接并运行 SDK 测试。

## M108 → M151 的改动与维护

### OWT 如何封装 WebRTC

应用从 `talk/owt/sdk/include/cpp/owt` 引入公共头文件。以会议发布为例，`ConferenceClient` 接收发布请求，`ConferencePeerConnectionChannel` 配置媒体轨、调用 WebRTC 的 `CreateOffer` 和 `SetLocalDescription`，再通过会议信令通道与服务端交换协商信息。P2P 入口是 `P2PClient`，它使用独立的 `P2PPeerConnectionChannel`，应用通过 `P2PSignalingChannelInterface` 提供信令传输。

两条路径共用 `sdk/base/peerconnectiondependencyfactory.cc`。这个工厂把 OWT 的音频设备、编解码器工厂和线程配置传给 `webrtc::CreatePeerConnectionFactory`，再通过 `CreatePeerConnectionOrError` 创建底层连接。升级后若创建连接失败，从这个工厂查起；若已创建连接但发布或订阅协商失败，从对应通道的 SDP 和 ICE 回调查起。

### 升级涉及的文件

| 位置 | 维护内容 |
|---|---|
| `DEPS`、`scripts/roll_webrtc.py`、`scripts/gen_deps_from_webrtc.py` | 由对应 WebRTC 提交的 DEPS 派生顶层依赖，固定 WebRTC 和构建工具，重定位嵌套源码路径 |
| `scripts/prepare_dev.py`、`talk/owt/patches` | 维护与固定依赖配套的嵌入补丁，在同步后自动应用，可重复运行 |
| `.gn`、`build_overrides/`、`talk/owt/BUILD.gn` | 适配新版 GN 配置、WebRTC 目标拆分、头文件路径和 SDK 测试入口 |
| `talk/owt/sdk/base` | 适配 `webrtc::Environment`、PeerConnection 工厂、线程与任务队列、音频设备、采集和编解码工厂；保留 SDK 使用的 H.264 前缀解析 |
| `talk/owt/sdk/conference`、`sdk/p2p`、`sdk/include` | 适配媒体轨、SDP、ICE、统计和观察者接口；对外头文件与静态库应按同一提交使用 |

旧 `owt-deps-webrtc` fork 中的 `OWT-LowLatencyMode`、`OWT-LinkMTU`、`OWT-Bwe-RateLimits` 依赖当时的私有 field trial 实现。M151 使用上游的拥塞控制和传输逻辑。H.264 时域层数等由 OWT 自己消费的设置改从 `GlobalConfiguration` 读取。默认编译配置以 Windows x64 原生 SDK 为目标。Linux、移动端、硬件编解码器和真实会议互通需要各自的验证环境。

下次升级时，在单独分支、独立工作区操作：

1. 从目标 WebRTC release 分支选取完整的 40 位提交哈希，执行下面的滚版命令。命令优先从本地 WebRTC 读取该提交，缺少时临时从公开上游获取，并根据该提交的依赖图更新顶层 `DEPS`。准备脚本和核对命令都从顶层 `DEPS` 读取同一个版本。
2. 审查 `git diff -- DEPS`，复核嵌入补丁的上下文、目标路径、构建工具版本和 `talk/owt/sdk/base/sysinfo.cc` 的运行时版本。跨 milestone 升级时按实际编译诊断适配 WebRTC 接口。
3. 重新同步并构建 Release，运行 OWT 单测，再用实际消费 SDK 的应用验证创建连接、发布、订阅及设备行为。验证后将清单、补丁和必要的 SDK 适配一起提交。

```powershell
$revision = Read-Host "输入目标 WebRTC 的 40 位提交哈希"
py -3 scripts/roll_webrtc.py $revision
py -3 scripts/roll_webrtc.py --check
py -3 scripts/build_windows.py --tests
py -3 scripts/prepare_dev.py --check
```

## 常见故障

| 现象 | 检查方法 |
|---|---|
| 首次同步在下载某个 Git 或 CIPD 依赖时停止 | 查看第一条失败命令和主机名，恢复网络后原目录重跑；保留已完成的下载 |
| GN 报 VS、Windows SDK 或调试 DLL 缺失 | 用 Visual Studio Installer 检查 v143、26100 SDK 和 Debugging Tools，重新运行构建 |
| `sio_client.h` 缺失 | 检查 `third_party/owt_socketio/src/sio_client.h`，重新执行含同步的命令 |
| 依赖目录的补丁无法应用 | 查看报错指向的依赖仓库，执行 `git status`、`git rev-parse HEAD` 并对照 `DEPS`。先保存自己的改动，再在干净工作区复现 |
| clang-cl 编译中途退出或机器内存耗尽 | 用 `--jobs 4` 或 `--jobs 2` 从现有输出恢复；检查系统提交内存及磁盘空间 |
