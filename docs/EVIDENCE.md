# 证据索引：做过哪些测试、结果与未解决问题

本索引于 2026-12-07 更新。11 月的原始报告、设备日志、截图和签名安装包保存在测试开发机的 `validation/` 目录，该目录已被 Git 忽略。12 月的云真机报告可在华为开发者中心的「质量和运维 → 云测试」查看。

11 月 19–20 日的手机测试使用 Mate80 Pro（HarmonyOS 7 / API 26）接收 macOS 26.6.2 的原生 AirPlay。设备使用手机热点及开发者账号的设备授权调试证书。

## 1. 主机离线回归

`python3 tools/run_checks.py` 执行当前平台支持的检查。Linux 全量验收使用 `python3 tools/run_checks.py --require-all`，任何跳过项都会导致失败。覆盖范围包括手机生命周期与诊断导出、原生回调、电视接收器的 TCP 回环连接和音频编解码。主机回归中的系统授权、窗口和硬件解码回调使用替身。设备上的真实表现见下一节。[主机依赖及运行说明](../README.md#离线回归) · [构建与回归记录](STATUS.md)

## 2. 真机分项验收

### 手机版发布签名包

2026-12-06，任务 `FlowCast_100_安装启动_1206` 在 Mate 60 Pro 上运行，报告编号为 `1336475233179348290`。被测文件 `FlowCast-Phone-1.0.0-release-signed.hap` 的 SHA-256 为 `30e47b1f2ccb7fba06ea1e16f37cb4ef48af506d494658761b779dfacb44b084`。[测试结论及范围](STATUS.md#2026-12-06-手机版发布签名包的云真机兼容性)

同日的 `FlowCast_双端接收修复_1206` 任务单独上传了含双发送端交接和手机控制面板修复的 1.0.0 发布签名包，在 Mate X5 上运行。上传文件 `FlowCast-Phone-1.0.0-api22-media-fix-signed.hap` 的 SHA-256 为 `672f1591a3457357f909d3194db98d2b0a58be1592375158f6dc17e7f0ecf548`。[华为云测试报告 1336488281558007197](https://developer.huawei.com/consumer/cn/service/josp/agc/cloud-testing/cn/index.html?_=20261125031048#/newTestReports/agAppStoreReport/1336488281558007197?productId=101653523865795712&ScenesType=28)

手机版 1.0.1（1000001）由提交 `6f74210` 使用官方 API 22 工具链构建并签名。华为已在软件包管理将该 `.app` 标为「仅测试」「已达标」。官方解包工具提取的 HAP 与上传云测的 HAP 逐字节一致。同一提交也通过了官方 API 26 工具链的 Release 构建，两种构建的目标均为 API 22，最低 API 12。

| 1.0.1 文件 | SHA-256 |
| --- | --- |
| 内测分发 `.app` | `189fb10d39941823ccb6a59aad07de4cc63ae75bac12b756e67df95495be4a80` |
| 云真机测试 `.hap` | `b5db47447bc20da98b1d6b71c6b8a612d4a26872553df2583b065a8142e852db` |

任务 `FlowCast_1_0_1_AppTest` 在 Mate X5（ALT-AL10，HarmonyOS 7.0.0.111）上耗时 9 分 14 秒，34 项兼容性用例全部通过，包括安装、启动和卸载。[华为云测试报告 1336502623133671466](https://developer.huawei.com/consumer/cn/service/josp/agc/cloud-testing/cn/index.html?_=20261125031048#/newTestReports/agAppStoreReport/1336502623133671466?productId=101653523865795712&ScenesType=28)

### 历史投屏实测

| 主题 | 结论 | 证据（仅本机） |
| --- | --- | --- |
| 首次投屏（镜像/窗口/扩展桌面） | Mac 三种模式均出图，H.264 硬解 | `validation/lifecycle-2026-11-19/`、`validation/native-airplay-2026-11-19/` |
| 屏幕适配 | 等比/居中裁剪无拉伸；手动与传感器横竖屏通过 | `validation/screen-device-2026-11-19/REPORT.md` |
| 本机声音开关 | 关闭时仅本地静音、流仍协商，不再触发 Mac Code 14；播放中开关不重启接收端 | 同上音频段落（`validation/audio-regression-*.log`） |
| 主动分辨率协商 | 原生 `updateDisplayInfo` 收到真实 1080p/1440p/4K 码流；同一控制 owner 多轮切换 | `validation/native-airplay-2026-11-19/REPORT.md` |
| 4K 回切稳定性 | 首次握手与热切换统一为高像素最高 30fps；初连 + 三轮 1080p→4K + 1440p→4K 均达目标尺寸 | `validation/display-2026-11-20/REPORT.md` |
| 生命周期/亮屏/诊断 | 真实任务 ID、窗口亮屏读回、文件选择器导出并回读脱敏 JSON | `validation/lifecycle-2026-11-19/REPORT.md` |
| 旧版手机退后台 | 约半分钟后解码停止。系统记录 `FROZEN_AFTER_ENTER_BG`，随后视频服务执行 SuspendHandler，连接之后超时。当前手机收到后台通知时会主动断开，仍需用新包复测 | `validation/display-2026-11-20/REPORT.md` |
| 关闭诊断 | 真机导出过含套接字错误分类及 errno 的报告。同轮主机测试使用 SDK 替身验证释放失败保留所有权、窗口属性读回和申请期间的通知合并 | `validation/fixes-2026-11-20/REPORT.md` |

Vision 5（NYHS-360A）已安装 API 8 FA 签名调试包。macOS 13.7.7 验证了原生镜像和扩展桌面，4K 扩展桌面的输入为 3840 × 2160，电视应用窗口为 1920 × 1080。iPhone 13 原生镜像已验证，并有用户从 Mate 80 Pro 直接切换到电视、再次输码成功的记录。[分机型真机记录](STATUS.md)

## 3. 事件通道

接收器使用 `updateDisplayInfo` 主动请求发送端切换分辨率。该事件通道仅接受 IPv4 地址，通过明文 RTSP/TCP 传送命令，尚未实现 IPv6 或加密事件传输。[事件通道实现](../entry/src/main/cpp/airplay_events.cpp)

本机 `validation/review-2026-11-20/REPORT.md` 记录的三项状态机缺陷已在 `2908c66` 修复。评审还观察到空闲事件通道收到数据时会关闭。当前实现用 `recv(MSG_PEEK)` 查看最多 16 字节，区分 EOF、套接字错误和空闲输入。诊断对输入前缀仅记录长度及类型。TCP 回环回归覆盖 EOF、文本和二进制数据。空闲时收到未预期输入仍会关闭事件通道，真机上是否存在需要处理的此类消息仍待确认。[通道实现](../entry/src/main/cpp/airplay_events.cpp) · [回环用例](../tools/test_airplay_events.py)

旧版 Mate 退后台时，系统冻结早于事件通道报错，当时收到的字节未知。[后台断线的时间顺序](STATUS.md#边界)

## 4. 未验证

- 当前候选包仍待真机复测手机退后台断开、保持分屏可见时继续接收、锁屏解锁后重新发现与投屏，以及电视断网恢复。[验收步骤](../tools/device/README.md)
- iPad 等其他发送设备、真实发送端到手机的 HEVC 投屏仍待实测。主机单独用 FFmpeg 回放 H.264 和 HEVC，各 30 帧经过手机解码输入和 SDK 替身后，软件解码的逐帧结果均与原码流一致。Vision 5 当前只接收 H.264 视频。[手机码流回放](../tools/test_video_replay.py) · [电视接收器](../compat/vision5/receiver.cpp)
- 长时间音视频同步、4K 长期帧率、温度与功耗待测。现有延迟数据覆盖截图时间区间和合成器呈现，实体面板端到端延迟仍待测量。[逐帧取样记录](STATUS.md)
- 手机外放与耳机听感仅有有限场景的用户反馈。
- Vision 5 的发布签名、UxPlay GPLv3 与 FDK-AAC 组合许可及 AAC 专利仍待发行前确认。[许可说明](../README.md#licensing)
