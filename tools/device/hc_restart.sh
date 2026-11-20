#!/bin/sh
# 重启接收端并打印新 PID 与监听端口；不安装包，不修改设备设置。
set -eu
SERIAL="\${1:?usage: hc_restart.sh SERIAL [HDC]}"
HDC="\${2:-}"
if [ -z "$HDC" ]; then
  if command -v hdc >/dev/null 2>&1; then HDC="$(command -v hdc)"
  else HDC="/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc"; fi
fi
"$HDC" -t "$SERIAL" shell aa force-stop com.harmonycast.receiver
"$HDC" -t "$SERIAL" shell aa start -a EntryAbility -b com.harmonycast.receiver
sleep 2
PID="$("$HDC" -t "$SERIAL" shell pidof com.harmonycast.receiver | tr -d '\r\n')"
echo "pid=$PID"
if [ -n "$PID" ]; then
  "$HDC" -t "$SERIAL" shell hilog -x -T HarmonyCast -P "$PID" | tail -n 40
fi
