# HarmonyCast

流光易显（FlowCast）的目标是让安装应用的鸿蒙设备成为 Apple 设备的无线显示器。第一阶段验证 Mac 原生镜像和扩展桌面，以及 iPhone/iPad 原生 AirPlay 屏幕镜像。接收端覆盖鸿蒙手机、平板和智慧屏，兼容性以各设备的真机结果为准。主工程使用 ArkTS/ArkUI、C/C++ 协议核心、系统视频解码和 OHAudio。

## 功能与边界

- 多接口 mDNS、原生 AirPlay 视频和 AAC-ELD 音频接收；Mac 不需要配套控制程序。
- 手机和电视主页显示局域网离线、正在发布或已广播。看到“正在广播，等待连接”后，可在同一局域网的 Apple 设备上选择显示的名称。
- 手机和电视分别在「设置 → 连接配对码」选择「关闭」「首次连接输码」或「每次连接都输码」。首次模式记住已配对的发送设备。每次模式在新投屏开始时显示新的四位码，可在两分钟内输入。新安装默认关闭，升级沿用这台接收器已有的选择。
- 等比显示/居中裁剪、手动与自动横竖屏、本机声音开关。
- 原生 `updateDisplayInfo` 主动请求当前会话调整分辨率；分别显示目标、已请求和实际解码尺寸。
- 会话资源管理、前台投屏窗口保持亮屏、诊断页与用户选择位置的脱敏 JSON 导出。

已在 Mate80 Pro / HarmonyOS 7 与 macOS 26.6.2 上分项验证，实际达到 1080p、1440p、4K 码流。2026-11-20 将首次握手和原生热切换统一为高分辨率最高 30fps 的兼容配置，最终包首次实际收到 4K，同一控制会话内三轮 1080p→4K 回切均达到真实码流尺寸；不保证 4K60 或任意设备结果。超过 1920×1080 像素量时将声明上限及刷新率限制在 30，较低配置保留；1080p 以内保留最高 60fps 能力，发送端仍可能选择 30Hz。异常清理、窗口状态和通知竞争修复及脱敏关闭诊断保留，25 项相关主机回归及协议检查通过。后台中断已观察到系统明确的 FROZEN_AFTER_ENTER_BG 冻结及视频服务暂停，当前作为该设备的系统后台限制处理，没有新增绕过策略，不承诺后台常驻；手动锁屏未验证。详见[验证范围](docs/STATUS.md)。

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

统一入口在本机验证生命周期、诊断脱敏、音量协议、原生事件 TCP、显示快照、解码 PIC/crop、DNS-SD 广播状态和原生 PIN 配对。PIN 回归使用 DevEco SDK 随附的 Mac 版 OpenSSL，亦可通过 `FLOWCAST_HOST_LIBCRYPTO` 指定本机兼容的 libcrypto 路径。SDK 替身不能代替实际后台授权、硬件解码、文件保存或听感验证。

`verify_airplay_volume.py` 非 selftest 模式会创建新 RAOP 连接并可能抢占发送端；只在所有发送端断开后明确使用 `--allow-session-takeover`。

## 本地资料

Git 不包含签名材料、凭据、HAP、构建产物和 `validation/` 的原始日志/截图。已有本机记录保留原处；仓库提供不含个人设备信息的状态摘要。诊断导出虽按已知字段/日志规则脱敏，分享前仍应检查。

## 换机器接手

构建、回归、真机脚本与已知坑见[交接指南](HANDOFF.md)；测试结论与未解决问题见[证据索引](docs/EVIDENCE.md)。

## Licensing

项目按 GPLv3 组织，第三方文件保留各自原始许可。顶层[LICENSE](LICENSE)不改变第三方许可，详见[第三方说明](THIRD_PARTY_NOTICES.md)。

FDK-AAC 使用独立 Fraunhofer 许可，不授予 AAC 专利许可。与 GPLv3 组合发行的兼容性及专利授权仍需解决。当前不提供公开二进制或 AppGallery 合规承诺。

后续工作见[功能清单](BACKLOG.md)。
