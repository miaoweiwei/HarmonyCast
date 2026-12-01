# 交接指南（给另一台电脑上的 agent）

目标：让新环境只凭本仓库即可构建、跑离线回归，并在接上真机后按同样的判据复验。原始日志与安装包不在仓库内，见[证据索引](docs/EVIDENCE.md)。

## 1. 环境

- macOS + DevEco Studio（含 HarmonyOS Native SDK，本项目按 API 26 开发）与 HarmonyOS 设备。
- Python 3.9+、Perl、make、Xcode Command Line Tools；主机 TS 回归需要 Node.js 24。
- 构建所需的 `build-profile.json5`、`local.properties` 与签名材料**不在 Git**，需在本机用开发者账号重新配置。

## 2. 首次构建

```sh
cp -n build-profile.example.json5 build-profile.json5
export DEVECO_SDK_HOME="/Applications/DevEco-Studio.app/Contents/sdk"
python3 tools/prepare_deps.py                     # OpenSSL 3.4.4 + FDK-AAC 2.0.3 进 .deps/
"/Applications/DevEco-Studio.app/Contents/tools/ohpm/bin/ohpm" install --all
rm -rf entry/build/default/intermediates/stripped_native_libs entry/build/default/outputs
node /Applications/DevEco-Studio.app/Contents/tools/hvigor/bin/hvigorw.js \
  --mode module -p product=default -p module=entry@default assembleHap --no-daemon
```

原生代码改动后必须清掉上面两个目录，否则可能打包旧的 `libentry.so`。签名成功后产物为 `entry/build/default/outputs/default/entry-default-signed.hap`；自签名包在零售设备上会被拒绝（`code:9568320 no signature file` / `code:9568257 fail to verify pkcs7 file`）。

## 3. 离线回归（改代码后每次必跑）

```sh
python3 tools/run_checks.py
```

期望 25 项 Node 测试 + 音量自测 + 协议 TCP/plist + 3 个 C++ 检查全部通过。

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

- 事件通道 `POLLIN` 一律当关闭，未区分 EOF 与真实数据（问题与建议见[证据索引第 3 节](docs/EVIDENCE.md)）。
- 智慧屏 5、iOS/iPadOS、HEVC 实流、IPv6/加密事件通道、锁屏后解锁重连、长期性能均未验证。
- 上架前的依赖许可（UxPlay GPLv3 + FDK-AAC）与发行签名未解决。

## 7. 改动与提交习惯

- 提交前跑 `git status --short`、`python3 tools/run_checks.py`、`git diff --check`。
- 不要提交 `validation/` 原始资料、`*.hap`、签名材料、`build-profile.json5`、`local.properties`。
- 结论要区分“回执成功”与“实际尺寸/听感”，未知原因直接写未知。
