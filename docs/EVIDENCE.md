# 证据索引：做过哪些测试、结果与未解决问题

更新：2026-11-20。本索引只列结论与可复跑入口。**原始报告、设备日志、截图和签名安装包留在本机 `validation/`（已被 Git 忽略，标为“仅本机”）**，仓库不发布这些含设备信息的原始资料。

环境：接收端华为 Mate80 Pro / HarmonyOS 7 / API 26；发送端 macOS 26.6.2（原生 AirPlay，无 Mac 配套程序）；网络为手机热点；签名使用开发者账号的设备授权调试证书。

## 1. 主机离线回归（可在任意开发机复跑）

`python3 tools/run_checks.py` 一次跑完：

| 覆盖 | 规模 | 说明 |
| --- | --- | --- |
| 生命周期/任务 ID/窗口亮屏/诊断脱敏（`tools/test_lifecycle.ts`、`tools/test_receiver_runtime.ts`） | 25 项 | Node 24 `--experimental-strip-types --test`，加载真实状态机与 SDK 替身 |
| 音量协议（`tools/verify_airplay_volume.py --selftest`） | 10 个用例 + 失败恢复 | 夹紧、mute、非有限值、`/info` 短 plist 分支 |
| 原生事件 TCP/显示快照（`tools/test_airplay_events.py`） | 4K30→1080p→4K30、竖屏/1440p、两种请求顺序 | 本机 loopback，不接触真机 |
| 音频静音、显示请求、可见尺寸（`tools/test_*.cpp`） | 3 个 C++ 程序 | 用 SDK 头文件与真实回调实现 |

结论：25 项与全部协议检查通过。局限：SDK 用替身，不能代替真实后台授权、硬件解码、文件保存或听感。

## 2. 真机分项验收（历史结果，不可在仓库复现）

| 主题 | 结论 | 证据（仅本机） |
| --- | --- | --- |
| 首次投屏（镜像/窗口/扩展桌面） | Mac 三种模式均出图，H.264 硬解 | `validation/lifecycle-2026-11-19/`、`validation/native-airplay-2026-11-19/` |
| 屏幕适配 | 等比/居中裁剪无拉伸；手动与传感器横竖屏通过 | `validation/screen-device-2026-11-19/REPORT.md` |
| 本机声音开关 | 关闭时仅本地静音、流仍协商，不再触发 Mac Code 14；播放中开关不重启接收端 | 同上音频段落（`validation/audio-regression-*.log`） |
| 主动分辨率协商 | 原生 `updateDisplayInfo` 收到真实 1080p/1440p/4K 码流；同一控制 owner 多轮切换 | `validation/native-airplay-2026-11-19/REPORT.md` |
| 4K 回切稳定性 | 首次握手与热切换统一为高像素最高 30fps；初连 + 三轮 1080p→4K + 1440p→4K 均达目标尺寸 | `validation/display-2026-11-20/REPORT.md` |
| 生命周期/亮屏/诊断 | 真实任务 ID、窗口亮屏读回、文件选择器导出并回读脱敏 JSON | `validation/lifecycle-2026-11-19/REPORT.md` |
| 后台约 31 秒中断 | 判定为系统后台冻结（`FROZEN_AFTER_ENTER_BG` + 视频服务 SuspendHandler），未改保活逻辑 | `validation/display-2026-11-20/REPORT.md` |
| 异常状态与关闭诊断 | 释放失败保留所有权、亮屏读回、申请期通知合并；关闭原因/errno 有界脱敏 | `validation/fixes-2026-11-20/REPORT.md` |

## 3. 已确认但未修复

`validation/review-2026-11-20/REPORT.md`（基准 2f44a24）用故障注入复现了 3 项状态机缺陷，**已在 `2908c66` 修复**；该报告另有一项仍未处理：

- 事件通道把 `POLLIN/HUP/ERR/NVAL` 统一当成关闭，未用 `recv` 区分 EOF 与真实数据。loopback 发送语法完整的 RTSP `OPTIONS` 会把 `ready` 置 0（对端 `errno=54`）。历史后台断线的 `ECONNRESET` 与此行为相符，但**当时输入未知，不能宣称根因已定位**。当前只做了有界关闭诊断，没有吞掉未知字节。

## 4. 未验证

- 华为 Vision 智慧屏 5：安装格式、开发者访问、签名授权、API 能力全部未验证。
- iOS/iPadOS 及 macOS 之外的通知发送端；HEVC 实流；IPv6 与加密事件通道。
- 手动锁屏后的持续接收；长时间音视频同步、4K 长期帧率/温度/功耗；端到端延迟未测量。
- 手机外放/耳机听感只在有限场景由用户口头确认，不是仪器测量。
- 发行签名、UxPlay GPLv3 + FDK-AAC 组合许可与 AAC 专利（见 `README.md` Licensing）。
