# HarmonyCast

流光易显（FlowCast）的目标是让安装应用的鸿蒙设备成为 Apple 设备的无线显示器。第一阶段验证 Mac 原生镜像和扩展桌面，以及 iPhone/iPad 原生 AirPlay 屏幕镜像。接收端覆盖鸿蒙手机、平板和智慧屏，兼容性以各设备的真机结果为准。主工程使用 ArkTS/ArkUI、C/C++ 协议核心、系统视频解码和 OHAudio。

## 功能与边界

- 多接口 mDNS、原生 AirPlay 视频和 AAC-ELD 音频接收；Mac 不需要配套控制程序。
- 手机和电视主页显示局域网离线、正在发布或已广播。看到“正在广播，等待连接”后，可在同一局域网的 Apple 设备上选择显示的名称。
- 手机上，应用完全退到后台时会结束投屏并停止广播。回到前台后会重新等待连接，发送端可再次选择手机。分屏切换焦点可以继续投屏。在应用里手动停止接收后，同一次打开期间切换前后台会保留停止状态。
- 手机和电视分别在「设置 → 连接配对码」选择「关闭」「首次连接输码」或「每次连接都输码」。首次模式记住已配对的发送设备。每次模式在新投屏开始时显示新的四位码，可在两分钟内输入。新安装默认关闭，升级沿用这台接收器已有的选择。
- 断开投屏后可在设置中确认清除已配对设备。电视需要先启动接收。清除后，首次输码模式会要求原先已配对的发送端重新输码。
- 分辨率默认「自动」，优先选最高可接收尺寸。「流畅优先」会在 1080p 像素量以内优先选择能协商 60 fps 的尺寸。发送端决定实际视频尺寸和帧率。
- 手机和电视都能记住等比显示或居中裁剪。手机支持手动与自动横竖屏，两端均有本机声音开关。
- 原生 `updateDisplayInfo` 主动请求当前会话调整分辨率；分别显示目标、已请求和实际解码尺寸。
- 会话资源管理、前台投屏窗口保持亮屏、诊断页与用户选择位置的脱敏 JSON 导出。
- 手机导出诊断时，请保留默认的时间戳文件名，或输入一个新名称。如果所选文档已有内容，应用会提示另存。
- Vision 5 的诊断页分别显示接收、解码和呈现帧率。全屏投屏后打开控制面板导出报告，可以查看最近一次完整全屏采样的时长和采样距今多久。

已在 Mate80 Pro / HarmonyOS 7 与 macOS 26.6.2 上分项验证，实际达到 1080p、1440p、4K 码流。2026-11-20 将首次握手和原生热切换统一为高分辨率最高 30fps 的兼容配置，最终包首次实际收到 4K，同一控制会话内三轮 1080p→4K 回切均达到真实码流尺寸；不保证 4K60 或任意设备结果。超过 1920×1080 像素量时将声明上限及刷新率限制在 30，较低配置保留；1080p 以内保留最高 60fps 能力，发送端仍可能选择 30Hz。异常清理、窗口状态和通知竞争修复及脱敏关闭诊断保留，25 项相关主机回归及协议检查通过。旧版曾在退后台时被系统冻结。新版主动断开后的分屏切换、锁屏和重连还需在手机上复测。详见[验证范围](docs/STATUS.md)。

华为 Vision 5 使用兼容 API 8 的签名调试 HAP。Mac 原生扩展桌面已实测 4K 输入并全屏显示在系统提供的 1080p 窗口。早期版本也已验证 Mac 镜像和 iPhone 13 原生屏幕镜像。各机型的验证进度见[验证范围](docs/STATUS.md)。当前不包含 Miracast、跨网、反控或多设备同屏。

## 目录

| 路径 | 内容 |
| --- | --- |
| `entry/src/main/ets` | 页面、生命周期、诊断 |
| `entry/src/main/cpp` | 协议、视频、音频、系统桥接及第三方源码 |
| `compat/vision5` | Vision 5 的 API 8 FA 入口，沿用手机页面布局及公共 AirPlay 核心 |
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

模板默认生成无签名包。真机安装前在 DevEco 本机配置开发者账号签名及设备授权。`build-profile.json5` 和 `local.properties` 不进入 Git；不要覆盖已有本机签名配置。

## 离线回归

```sh
python3 tools/run_checks.py
```

统一入口在本机验证窗口快速重建、设置保存失败后的恢复、双端分辨率选择、清除配对记录、诊断脱敏、音量、原生事件 TCP、解码尺寸和 DNS-SD 广播。Linux 使用主机 Clang、JDK、Node.js 24 和已准备的 HarmonyOS Native SDK，并将 `FLOWCAST_HOST_LIBCRYPTO` 设为本机 OpenSSL 3 共享库的完整路径。macOS 默认使用 SDK 随附的主机 OpenSSL。设备端的电源、帧率及接收表现见[真机验收步骤](tools/device/README.md)。

Linux 上执行 `python3 tools/run_checks.py --require-all` 可检查是否有项目跳过。此模式包含电视接收器的回环连接、手机 N-API 回调及音频编解码回归。回环测试需要主机 OpenSSL 开发头文件和支持 `--wrap` 的链接器。音频测试可使用主机的 FDK-AAC、FFmpeg 开发库，也可将 `FLOWCAST_TV_AUDIO_DEPS` 指向已按电视构建流程准备的源码缓存目录。

要单独验证手机的视频输入路径，可运行 `python3 tools/test_video_replay.py`。主机需安装带 libx264、libx265 的 FFmpeg 及 ffprobe。测试生成 H.264 和 HEVC 码流，经接收器送入解码缓冲区，再用 FFmpeg 解码并逐帧比较。

`verify_airplay_volume.py` 非 selftest 模式会创建新 RAOP 连接并可能抢占发送端；只在所有发送端断开后明确使用 `--allow-session-takeover`。

## 本地资料

Git 不包含签名材料、凭据、HAP、构建产物和 `validation/` 的原始日志/截图。已有本机记录保留原处；仓库提供不含个人设备信息的状态摘要。诊断导出虽按已知字段/日志规则脱敏，分享前仍应检查。

## 换机器接手

构建、回归、真机脚本与已知坑见[交接指南](HANDOFF.md)；测试结论与未解决问题见[证据索引](docs/EVIDENCE.md)。

## Licensing

项目按 GPLv3 组织，第三方文件保留各自原始许可。顶层[LICENSE](LICENSE)不改变第三方许可，详见[第三方说明](THIRD_PARTY_NOTICES.md)。

FDK-AAC 使用独立 Fraunhofer 许可，不授予 AAC 专利许可。与 GPLv3 组合发行的兼容性及专利授权仍需解决。当前不提供公开二进制或 AppGallery 合规承诺。

后续工作见[功能清单](BACKLOG.md)。
