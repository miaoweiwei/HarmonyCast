# 交接指南（给另一台电脑上的 agent）

目标：让新环境只凭本仓库即可构建、跑离线回归，并在接上真机后按同样的判据复验。原始日志与安装包不在仓库内，见[证据索引](docs/EVIDENCE.md)。

## 1. 环境

- 手机 Stage 工程以 HarmonyOS 6.0.2（API 22）为目标，最低 API 12。已分别用官方 API 22 和 API 26 工具链构建。Vision 5 使用独立的 API 8 FA 工程和 API 7 原生 SDK。[手机构建配置](build-profile.example.json5) · [电视构建说明](compat/vision5/README.md)
- 下方 macOS 命令需要 DevEco Studio、Python 3.9+、Perl、make 和 Xcode Command Line Tools。主机 TypeScript 回归使用 Node.js 24。
- 本地构建配置及签名材料由开发机保管。首次构建可复制仓库模板，真机签名再配置开发者账号。

## 2. 首次构建手机 HAP（macOS）

先将 `JAVA_HOME` 设为当前 DevEco Studio 支持的 JDK。

```sh
cp -n build-profile.example.json5 build-profile.json5
export DEVECO_SDK_HOME="/Applications/DevEco-Studio.app/Contents/sdk"
python3 tools/prepare_deps.py                     # OpenSSL 3.4.4 + FDK-AAC 2.0.3 进 .deps/
"/Applications/DevEco-Studio.app/Contents/tools/ohpm/bin/ohpm" install --all
"/Applications/DevEco-Studio.app/Contents/tools/node/bin/node" "/Applications/DevEco-Studio.app/Contents/tools/hvigor/bin/hvigorw.js" \
  --mode module -p product=default -p module=entry@default assembleHap --no-daemon
```

模板默认生成未签名 HAP。原生代码改动后，可比对包内 `libs/arm64-v8a/libentry.so` 与本次构建剥离符号后的原生库，确认打包版本。真机安装需要开发者账号签名及对应设备的调试授权，签名产物为 `entry/build/default/outputs/default/entry-default-signed.hap`。[构建记录](docs/STATUS.md)

## 3. 离线回归（改代码后每次必跑）

```sh
python3 tools/run_checks.py
```

Linux 上完成全量验收请运行 `python3 tools/run_checks.py --require-all`。此模式遇到跳过项即失败，覆盖手机 N-API、电视回环收发及音频编解码。普通模式允许跳过依赖未就绪或平台不支持的检查。[主机依赖及运行说明](README.md#离线回归)

## 4. 真机操作

见 [tools/device/README.md](tools/device/README.md)：`hc_ui.py`（dump/唯一匹配点击）、`hc_restart.sh`、`hc_capture.sh`、`summarize_log.py`。设备序列号不要写进仓库或提交信息。

## 5. 已知坑

- 只申请 SDK 里存在的权限；`.json5` 里写 `ohos.permission.MULTICAST` 会让 hvigor 预构建直接失败。
- `OH_VideoDecoder_QueryInputBuffer` 在异步模式返回 `AV_ERR_OPERATE_NOT_PERMIT(2)`；缓冲区只能从 `OnInputBufferAvailable` 取，必须缓存空闲槽并从 RTP 线程泵入。
- 异步 `OH_VideoDecoder_Flush` 后不再派发输入缓冲；重连只清 pending 并置 `want_idr`，不要清空空闲队列。
- AirPlay 的 AAC-ELD 需要 FDK-AAC；ELD 特定配置需补终止位（`f8 e8 50` → `f8 e8 50 00`）。
- mDNS 必须每个接口一个 socket 并各自 `IP_MULTICAST_IF`；还要回 legacy-unicast/QU 查询，否则部分发送端发现不了。
- 后台任务主模式/子模式必须配对（`MODE_AV_PLAYBACK_AND_RECORD(12)` + `SUBMODE_AVSESSION_AUDIO_PLAYBACK(5)`），否则 `9800005`。
- 高像素分辨率声明最高 30fps（`entry/src/main/cpp/display_profile.h`）；1080p 以内保留配置的最高 60fps。200 回执不等于实际尺寸，要看解码 PIC 与发送端模式。
- 手机在 UIAbility 进入后台时主动结束接收，回到前台后按用户此前的接收状态恢复。分屏焦点变化不触发停止。旧版在 Mate 上曾记录系统冻结 `FROZEN_AFTER_ENTER_BG`。
- 真机上的按键/位置每次都要重新 dump；界面语言或布局变化会让旧坐标失效。

## 6. 当前未完成

- AirPlay 事件通道已区分 EOF、套接字错误和空闲时收到的数据。空闲时收到对端数据仍会关闭事件通道，尚待真机确认发送端是否依赖此类消息。[事件通道记录](docs/EVIDENCE.md#3-事件通道)
- Vision 5 已验证 Mac 镜像、扩展桌面和 iPhone 13 镜像。当前候选包仍需在 Mate 80 Pro 复测退后台后断开、分屏继续接收及解锁后重连，在 Vision 5 复测换网重连。iPad、真实发送端到手机的 HEVC 投屏、IPv6 与加密事件通道、长期性能仍待验证。[机型与版本记录](docs/STATUS.md)
- 上架前的依赖许可（UxPlay GPLv3 + FDK-AAC）与发行签名未解决。

## 7. 改动与提交习惯

- 提交前检查 `git status --short`、`git diff --check`，并按第 3 节运行回归，记录跳过项。
- 不要提交 `validation/` 原始资料、`*.hap`、签名材料、`build-profile.json5`、`local.properties`。
- 结论要区分“回执成功”与“实际尺寸/听感”，未知原因直接写未知。
