# 真机脚本（默认不自动连接设备）

这些脚本只做三件需要 HDC 的事：读取界面、重启接收端、抓日志。它们不安装包、不改系统设置、不绕过锁屏，也不会在无参数时自动挑选设备。

前提：已用 DevEco Studio 或命令行完成签名安装，设备已通过 USB 或无线调试连接（`hdc list targets` 能看到序列号）。`hdc` 优先取 PATH，其次取 DevEco 默认路径。

```sh
SERIAL=<你的设备序列号>
python3 tools/device/hc_ui.py dump --serial "$SERIAL"          # 打印带文本/类型的控件树
python3 tools/device/hc_ui.py tap --serial "$SERIAL" --text 启动接收   # 唯一匹配才点击
python3 tools/device/hc_ui.py tap-toggle --serial "$SERIAL" --index 0  # 切换第 1 个 Toggle
sh tools/device/hc_restart.sh "$SERIAL"                        # 重启并打印新 PID 与最近日志
sh tools/device/hc_capture.sh "$SERIAL" <PID> /tmp/hc-live.log  # Ctrl-C 结束抓取
python3 tools/device/summarize_log.py /tmp/hc-live.log          # 握手/尺寸/解码/关闭摘要
```

注意：

- 每次操作前脚本都会重新 dump，坐标匹配不唯一时直接失败；不要复用旧坐标。
- `--text`/`--type` 是针对当前 UI 语言的匹配，界面改版后先 `dump` 再点击。
- 日志摘要只统计出现情况，不代表验收结论；实际尺寸、听感和后台行为仍需按下文手工确认。
- 设备序列号、IP、日志和设备授权安装包不要提交到仓库。
