# HarmonyCast

流光易显（FlowCast）让鸿蒙设备接收 Apple 设备的无线投屏。Mate 80 Pro 和华为 Vision 5 已有 Mac 原生镜像、扩展桌面及 iPhone 13 屏幕镜像的真机记录。手机版 1.0.0 的发布签名包在 Mate 60 Pro 上通过了安装和启动测试，后续的双发送端交接修复包在 Mate X5 上通过了全部 34 项兼容性用例。主工程使用 ArkTS/ArkUI、C/C++ 协议核心、系统视频解码和 OHAudio。Stage 包声明支持手机、平板、二合一和电视，仅构建 ARM64 版本。Vision 5 使用独立的 API 8 电视包。iPad 发送端以及其他接收机型的投屏表现仍待验证。[机型与版本记录](docs/STATUS.md)

## 功能与边界

- 多接口 mDNS、原生 AirPlay 视频和 AAC-ELD 音频接收；Mac 不需要配套控制程序。
- 手机和电视主页显示局域网离线、正在发布或已广播。看到“正在广播，等待连接”后，可在同一局域网的 Apple 设备上选择显示的名称。
- 手机上，应用收到系统的进入后台通知时会结束投屏并停止广播，回到前台后重新等待连接。仅切换分屏焦点不会触发应用的停止逻辑，分屏画面能否持续更新仍待真机复测。在应用里手动停止接收后，同一次打开期间切换前后台会保留停止状态。
- 手机和电视分别在「设置 → 连接配对码」选择「关闭」「首次连接输码」或「每次连接都输码」。首次模式记住已配对的发送设备。每次模式在新投屏开始时显示新的四位码，可在两分钟内输入。新安装默认关闭，升级沿用这台接收器已有的选择。
- 断开投屏后可在设置中确认清除已配对设备。电视需要先启动接收。清除后，首次输码模式会要求原先已配对的发送端重新输码。
- 分辨率默认「自动」，优先选最高可接收尺寸。「流畅优先」会在 1080p 像素量以内优先选择能协商 60 fps 的尺寸。发送端决定实际视频尺寸和帧率。
- 手机和电视都能记住等比显示或居中裁剪。手机支持手动与自动横竖屏，两端均有本机声音开关。
- 原生 `updateDisplayInfo` 主动请求当前会话调整分辨率；分别显示目标、已请求和实际解码尺寸。
- 前台投屏时，应用请求保持窗口亮屏，断开后恢复原有窗口策略。使用日常电源设置时，静止画面能否持续显示到超过系统息屏时间，仍待两台设备复测。
- 手机通过系统文件选择器导出脱敏 JSON，建议使用默认时间戳或新文件名。若选择器交回的文件仍有内容，应用会提示另存。电视优先写入下载目录，下载服务不可用时会尝试应用目录并显示保存位置。
- Vision 5 的诊断页分别显示接收、解码和呈现帧率。全屏投屏后打开控制面板导出报告，可以查看最近一次完整全屏采样的时长和采样距今多久。

Mate 80 Pro（HarmonyOS 7）与 macOS 26.6.2 的历史真机测试收到过 1080p、1440p 和 4K 码流，同一会话内三轮从 1080p 切回 4K 均达到目标解码尺寸。超过 1920×1080 像素量时，协商帧率上限为 30 fps，1080p 以内最高可声明 60 fps。[验证范围](docs/STATUS.md)

Vision 5 的历史真机验收使用 API 8 签名调试 HAP。Mac 原生扩展桌面实测收到 4K 输入，画面全屏显示在系统提供的 1080p 窗口。当前电视接收器使用 H.264。手机按硬件解码能力声明 HEVC，真实发送端与手机的 HEVC 协商和显示仍待验证。[验证范围](docs/STATUS.md)

当前不包含 Miracast、跨网、反控或多设备同屏。


### 独立投送照片、音乐和本地视频

手机和 Vision 5 都能显示单张 JPEG、PNG，预载下一张照片，或按发送端指定的间隔播放 Classic 幻灯片。独立音频会话可显示发送端提供的曲名、艺人、专辑、封面和进度。普通视频直投目前接收发送设备自身 IP 地址提供的 MP4、M4V、MOV，由系统播放器处理播放、暂停和跳转。Apple 设备及具体 App 采用哪种投送方式，仍待两款设备的实测确认。

[媒体接收范围、性能限制与验证记录](docs/superpowers/plans/2026-12-01-airplay-media.md)

## 目录

| 路径 | 内容 |
| --- | --- |
| `entry/src/main/ets` | 页面、生命周期、诊断 |
| `entry/src/main/cpp` | 协议、视频、音频、系统桥接及第三方源码 |
| `compat/vision5` | Vision 5 的 API 8 Java FA 页面、遥控器和音视频适配，与手机共用 AirPlay 核心 |
| `entry/src/mock` | DevEco 预览替身，不验证真实协议 |
| `tools` | 依赖准备与离线回归 |
| `third_party/sources.json` | 外部依赖版本、URL、SHA-256 |
| `licenses` | 第三方许可原件 |
| `build-profile.example.json5` | 不含签名的构建模板 |
| `tools/device` | 需要连真机的手工脚本，默认不自动挑选设备 |
| `HANDOFF.md` | 换机器/换 agent 的接手步骤与已知坑 |
| `docs/EVIDENCE.md` | 已做测试、结论与未解决问题索引 |

## 构建（macOS）

Vision 5 的 API 8 HAP 使用[电视兼容入口](compat/vision5/README.md)构建。

需要 DevEco Studio/HarmonyOS Native SDK、Python 3.9+、Perl、make 与 Xcode Command Line Tools。主机 TypeScript 回归使用 Node.js 24。

首次克隆后：

```sh
cp -n build-profile.example.json5 build-profile.json5
export DEVECO_SDK_HOME="/Applications/DevEco-Studio.app/Contents/sdk"
python3 tools/prepare_deps.py
"/Applications/DevEco-Studio.app/Contents/tools/ohpm/bin/ohpm" install --all
```

依赖脚本校验锁定源码的 SHA-256，拒绝越界/链接归档成员，将 OpenSSL 3.4.4 和 FDK-AAC 2.0.3 准备到忽略的 `.deps/`。支持 `--sdk-root` 与 `--jobs`，不修改系统 SDK 或全局包管理器。

用 DevEco Studio 打开项目、同步并构建。命令行构建需先设置 DevEco 支持的本机 `JAVA_HOME`，再执行：

```sh
"/Applications/DevEco-Studio.app/Contents/tools/node/bin/node" "/Applications/DevEco-Studio.app/Contents/tools/hvigor/bin/hvigorw.js" --mode module -p product=default -p module=entry@default assembleHap --no-daemon
```

模板默认生成无签名包。在真机上安装调试包前，在 DevEco 本机配置开发者账号签名及设备授权。仓库根目录的 `build-profile.json5` 和 `local.properties` 仅保存在本机。上面的 `cp -n` 会保留已有签名配置。

## 构建手机 HAP（Linux x86_64）

已使用华为官方命令行工具 6.0.2.670 和 26.0.0.865 构建 ARM64 手机包。项目模板的目标为 API 22，最低 API 12。准备 Python 3.9+、Perl、make，并将 `JAVA_HOME` 指向与工具链兼容的 JDK（本项目在 Linux 上使用 JDK 21）。将 `HARMONY_CLT` 设为解压后含 `bin/` 和 `sdk/` 的 `command-line-tools` 目录，在仓库根目录运行：

```sh
cp -n build-profile.example.json5 build-profile.json5
export DEVECO_SDK_HOME="$HARMONY_CLT/sdk"
python3 tools/prepare_deps.py
"$HARMONY_CLT/bin/ohpm" install --all
"$HARMONY_CLT/bin/hvigorw" --mode module -p product=default -p module=entry@default assembleHap --no-daemon
```

首次准备源码和工具依赖需要网络。默认未签名产物位于 `entry/build/default/outputs/default/entry-default-unsigned.hap`。Vision 5 的 Linux 工具版本和离线缓存要求见[电视兼容入口](compat/vision5/README.md)。

## 离线回归

```sh
python3 tools/run_checks.py
```

先运行上面的依赖准备命令。统一入口使用主机 Clang、Clang++、Node.js 24 和 HarmonyOS Native SDK。Linux 还需将 `FLOWCAST_HOST_LIBCRYPTO` 设为主机 OpenSSL 3 共享库的完整路径。macOS 默认查找 SDK 自带的 `libcrypto.3.dylib`，也可用该变量指定主机库。已覆盖窗口重建、设置和配对、诊断导出、音视频适配、原生事件 TCP、DNS-SD，以及旧版电视打包的失败处理。设备端的电源、帧率及接收表现见[真机验收步骤](tools/device/README.md)。

Linux 上执行 `python3 tools/run_checks.py --require-all` 会在有检查跳过时返回失败。普通模式和严格模式都会运行手机、电视接收器的本机 TCP 回环测试，需要主机 OpenSSL 开发头文件和库、支持 `--wrap` 的链接器及本机套接字权限。macOS 跳过这一回环测试。电视 Java 测试需要 JDK。电视音频测试可通过 `pkg-config` 查找 FDK-AAC、FFmpeg 开发库，也可将 `FLOWCAST_TV_AUDIO_DEPS` 指向备有这两份源码归档的电视依赖缓存，再用 CMake 和 make 编译主机库。

要单独验证手机的视频输入路径，可运行 `python3 tools/test_video_replay.py`。主机需安装带 libx264、libx265 的 FFmpeg 及 ffprobe。测试生成 H.264 和 HEVC 码流，经接收器送入解码缓冲区，再用 FFmpeg 解码并逐帧比较。

`verify_airplay_volume.py` 非 selftest 模式会创建新 RAOP 连接并可能抢占发送端；只在所有发送端断开后明确使用 `--allow-session-takeover`。

## 本地资料

Git 不包含签名材料、凭据、HAP、构建产物和 `validation/` 的原始日志/截图。已有本机记录保留原处；仓库提供不含个人设备信息的状态摘要。诊断导出虽按已知字段/日志规则脱敏，分享前仍应检查。

## 换机器接手

构建、回归、真机脚本与已知坑见[交接指南](HANDOFF.md)；测试结论与未解决问题见[证据索引](docs/EVIDENCE.md)。

## Licensing

项目按 GPLv3 组织，第三方文件保留各自原始许可。顶层[LICENSE](LICENSE)不改变第三方许可，详见[第三方说明](THIRD_PARTY_NOTICES.md)。

FDK-AAC 使用独立的 Fraunhofer 许可。向他人分发含 FDK-AAC 的二进制时，随附材料须包含完整许可，并须向接收者免费提供完整的 FDK-AAC 源码及改动。该许可不授予 AAC 专利许可。与 GPLv3 组合发行及上架所需的授权仍待核查。[FDK-AAC 许可原文](licenses/FDK-AAC-NOTICE)

后续工作见[功能清单](BACKLOG.md)。
