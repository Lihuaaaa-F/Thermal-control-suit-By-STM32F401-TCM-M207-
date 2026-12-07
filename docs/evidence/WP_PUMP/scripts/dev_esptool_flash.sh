#!/usr/bin/env bash
# dev_esptool_flash.sh <构建目录> — 用 esptool 直接烧一份**现成的**矩阵产物（不经过 idf.py，不会触发重建）
# 用法：bash dev_esptool_flash.sh <esp32 构建目录（含 flash_args）> [标签]
# 烧前烧后各算一次固件 sha256，并打印出来（证据里"烧的是什么"以它为准）。
set -u
D="$1"; TAG="${2:-adhoc}"
[ -f "$D/flash_args" ] && [ -f "$D/tcs_wireless.bin" ] || { echo "not a build dir: $D"; exit 2; }
powershell.exe -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { \$_.CommandLine -match 'esp_bridge' -and \$_.Name -match 'python' } | ForEach-Object { Stop-Process -Id \$_.ProcessId -Force; 'stopped bridge pid ' + \$_.ProcessId }"
sleep 1
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH"
source ~/.claude/skills/embedded-dev-loop/platforms/esp32/scripts/activate_idf.sh >/dev/null 2>&1
B=$(sha256sum "$D/tcs_wireless.bin" | cut -c1-16)
echo "[$TAG] $(date '+%H:%M:%S') app sha256(before)=${B:0:16}"
( cd "$D" && python -m esptool --chip esp32s3 -p COM7 -b 921600 --before default_reset --after hard_reset write_flash "@flash_args" ) > "/tmp/tcsui/esptool_$TAG.out" 2>&1
rc=$?
A=$(sha256sum "$D/tcs_wireless.bin" | cut -c1-16)
echo "[$TAG] esptool rc=$rc sha256(after)=${A:0:16} $([ "$B" = "$A" ] && echo same || echo CHANGED)  $(date '+%H:%M:%S')"
grep -a "Hash of data verified\|Wrote\|Hard resetting\|error\|Error" "/tmp/tcsui/esptool_$TAG.out" | tail -6
exit $rc
