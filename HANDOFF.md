# 交接指南（给另一台电脑上的 agent）

本指南说明如何准备外部 SDK 和依赖、构建手机或电视 HAP，以及如何复验真机结果。仓库提供源码、构建模板和测试脚本。历史原始日志与设备授权安装包保留在原开发机。[证据索引](docs/EVIDENCE.md)

## 1. 环境

- 手机 Stage 工程以 HarmonyOS 6.0.2（API 22）为目标，最低 API 12。已分别用官方 API 22 和 API 26 工具链构建。Vision 5 使用独立的 API 8 FA 工程和 API 7 原生 SDK。[手机构建配置](build-profile.example.json5) · [电视构建说明](compat/vision5/README.md)
- 下方 macOS 命令需要 DevEco Studio、Python 3.9+、Perl、make 和 Xcode Command Line Tools。主机 TypeScript 回归使用 Node.js 24。
- Linux x86_64 可用官方 Command Line Tools 和 JDK 21 构建手机包。工具自带的 Node 用于构建，运行 TypeScript 回归时使用 Node.js 24。[Linux 手机构建命令](README.md#构建手机-haplinux-x86_64)
- 本地构建配置及签名材料由开发机保管。首次构建可复制仓库模板，真机签名再配置开发者账号。

## 2. 首次构建手机 HAP（macOS）

在仓库根目录执行。先将 `JAVA_HOME` 设为当前 DevEco Studio 支持的 JDK，并确保首次准备依赖时可联网。

```sh
cp -n build-profile.example.json5 build-profile.json5
export DEVECO_SDK_HOME="/Applications/DevEco-Studio.app/Contents/sdk"
python3 tools/prepare_deps.py                     # OpenSSL 3.4.4 + FDK-AAC 2.0.3 进 .deps/
"/Applications/DevEco-Studio.app/Contents/tools/ohpm/bin/ohpm" install --all
"/Applications/DevEco-Studio.app/Contents/tools/node/bin/node" "/Applications/DevEco-Studio.app/Contents/tools/hvigor/bin/hvigorw.js" \
  --mode module -p product=default -p module=entry@default assembleHap --no-daemon
```

模板默认生成未签名 HAP。原生代码改动后，可比对包内 `libs/arm64-v8a/libentry.so` 与本次构建剥离符号后的原生库，确认打包版本。使用调试包在真机上开发时，需要开发者账号签名及对应设备的调试授权，签名产物为 `entry/build/default/outputs/default/entry-default-signed.hap`。[构建记录](docs/STATUS.md)

手机版使用 `-p buildMode=release` 构建时，`CheckReleaseArkVersion` 会在封装 HAP 前检查编译清单的 `module.virtualMachine`。如果看到 `"ark"`，说明 SDK 没有写入 Ark 版本号。请检查构建日志中的 `Cannot get ark version` 或 `spawnSync … EPERM`，确认 Hvigor 使用的 Node 能在同一环境中启动 SDK 的 `ts2abc.js`。恢复子进程执行权限后，用 `hvigorw --mode module -p product=default -p module=entry@default clean` 清理模块并重新打包，让 SDK 生成版本号。

上传前可从最终 `.app` 中取出 `.hap`，用 `unzip -p 文件名.hap module.json` 核对 `module.virtualMachine`。本项目用 API 22 工具链验证过的值为 `ark12.0.2.0`，其他工具链以实际编译结果为准。

## 3. 离线回归（改代码后每次必跑）

```sh
python3 tools/run_checks.py
```

Linux 上运行 `python3 tools/run_checks.py --require-all`，可要求统一入口列出的检查全部执行。其中包括手机 N-API、手机与电视的本机 TCP 回环、电视打包失败处理和音频编解码。普通模式允许跳过未配置的电视 Java 和音频检查，非 Linux 平台会跳过接收器回环。单独运行 `python3 tools/test_video_replay.py` 可用 FFmpeg 验证 H.264 和 HEVC 视频输入。[主机依赖及运行说明](README.md#离线回归)

## 4. 真机操作

先用 HDC 确认已连接目标设备。手机 Stage 应用可用 `hc_ui.py` 检查控件、`hc_restart.sh` 重启入口、`hc_capture.sh` 抓主进程日志，再用 `summarize_log.py` 提取摘要。Vision 5 用遥控器从桌面打开应用，通过诊断面板导出报告。设备序列号留在本机。[真机操作与验收步骤](tools/device/README.md)

## 5. 已知坑

- 只申请 SDK 里存在的权限；`.json5` 里写 `ohos.permission.MULTICAST` 会让 hvigor 预构建直接失败。
- 手机使用异步解码。通过 `OH_VideoDecoder_RegisterCallback` 注册的 `onNeedInputBuffer` 提供可写缓冲区，接收器缓存空闲槽并在有数据时提交。`OH_VideoDecoder_QueryInputBuffer` 是同步接口。
- 此前的手机异步解码路径在调用系统 Flush 后出现过输入槽未重新派发。当前 `video_decoder_flush` 清除待提交的画面、重置时间基准并等待关键帧，同时保留该解码器已交付的空闲槽。完整停止接收时会销毁解码器、清空其槽位，下一次投屏再按需创建。[解码器实现](entry/src/main/cpp/video_decoder.cpp)
- AirPlay 的 AAC-ELD 需要 FDK-AAC；ELD 特定配置需补终止位（`f8 e8 50` → `f8 e8 50 00`）。
- mDNS 必须每个接口一个 socket 并各自 `IP_MULTICAST_IF`；还要回 legacy-unicast/QU 查询，否则部分发送端发现不了。
- API 22 及以上申请媒体长时任务时，先检查设备支持，再搭配 `MODE_AV_PLAYBACK_AND_RECORD(12)` 和 `SUBMODE_AVSESSION_AUDIO_PLAYBACK(5)`。较早系统走 `BackgroundMode.AUDIO_PLAYBACK` 接口。[手机系统适配](entry/src/main/ets/services/ReceiverRuntime.ets)
- 高像素分辨率声明最高 30fps（`entry/src/main/cpp/display_profile.h`）；1080p 以内保留配置的最高 60fps。200 回执不等于实际尺寸，要看解码 PIC 与发送端模式。
- 手机在 UIAbility 进入后台时主动结束接收，回到前台后按用户此前的接收状态恢复。分屏焦点变化不触发停止。旧版在 Mate 上曾记录系统冻结 `FROZEN_AFTER_ENTER_BG`。
- 真机上的按键/位置每次都要重新 dump；界面语言或布局变化会让旧坐标失效。

## 6. 当前未完成

- AirPlay 事件通道已区分 EOF、套接字错误和空闲时收到的数据。空闲时收到对端数据仍会关闭事件通道，尚待真机确认发送端是否依赖此类消息。[事件通道记录](docs/EVIDENCE.md#3-事件通道)
- 原生分辨率调整的 `eventPort` 当前使用 IPv4 监听并匹配发送端地址，通过普通 TCP 发送 RTSP 请求。这条调整路径要支持 IPv6 或加密事件会话，还需要相应实现。[事件通道源码](entry/src/main/cpp/airplay_events.cpp)
- Vision 5 已验证 Mac 镜像、扩展桌面和 iPhone 13 镜像。当前候选包仍需在 Mate 80 Pro 复测退后台后断开、分屏继续接收及解锁后重连，在 Vision 5 复测换网重连。iPad、真实发送端到手机的 HEVC 投屏及长期性能仍待验证。[机型与版本记录](docs/STATUS.md)
- Vision 5 的发布签名和发行前的依赖许可（UxPlay GPLv3 + FDK-AAC）仍待确认。手机版 1.0.0 的发布签名包已通过云真机安装和启动测试。[已测安装包](docs/EVIDENCE.md#手机版发布签名包)

## 7. 改动与提交习惯

- 提交前检查 `git status --short`、`git diff --check`，并按第 3 节运行回归，记录跳过项。
- `validation/` 原始资料、`*.hap`、签名材料以及仓库根目录的 `build-profile.json5` 和 `local.properties` 仅保存在本机。模块构建配置 `entry/build-profile.json5` 纳入版本管理。
- 结论要区分“回执成功”与“实际尺寸/听感”，未知原因直接写未知。
