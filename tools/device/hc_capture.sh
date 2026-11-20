#!/bin/sh
# 抓取 HarmonyCast 日志到本机文件：hc_capture.sh SERIAL PID OUT
set -eu
SERIAL="\${1:?usage: hc_capture.sh SERIAL PID OUT}"
PID="\${2:?missing PID}"
OUT="\${3:?missing OUT}"
HDC="\${HDC:-}"
if [ -z "$HDC" ]; then
  if command -v hdc >/dev/null 2>&1; then HDC="$(command -v hdc)"
  else HDC="/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc"; fi
fi
echo "capturing HarmonyCast logs of $PID to $OUT (Ctrl-C to stop)"
exec "$HDC" -t "$SERIAL" shell hilog -T HarmonyCast -P "$PID" > "$OUT"
