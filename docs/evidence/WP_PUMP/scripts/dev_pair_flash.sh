#!/usr/bin/env bash
# dev_pair_flash.sh <ESP32 构建目录> <H743 ELF> <标签>
# 配对烧录：先开始烧 ESP32（芯片进 bootloader，应用不跑），3 秒后开始烧 H743。
# 为什么配对：ESP32 的"屏链路断开满 3 秒 = 急停"只在"上电后见过屏、然后断开"时触发。
# ESP32 应用在 H743 已被探针停住之后才重新起来 → 从没"见过"屏 → 不触发。
# （台架上 M207 不在线时，触发了的急停在屏上解不掉：ack 与退出 SAFE 都要求模块在线。）
set -u
T=/tmp/tcsui
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
D="$1"; ELF="$2"; TAG="$3"
[ -f "$D/flash_args" ] && [ -f "$D/tcs_wireless.bin" ] || { echo "bad esp32 dir"; exit 2; }
[ -f "$ELF" ] || { echo "bad elf"; exit 2; }
echo "[pair $TAG] start $(date '+%H:%M:%S')"
bash "$T/dev_esptool_flash.sh" "$D" "$TAG-esp32" > "$T/pair_$TAG.esp32.txt" 2>&1 &
E=$!
sleep 3
echo "[pair $TAG] esp32 flashing in background (pid $E); H743 download starts $(date '+%H:%M:%S')"
( export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH"
  cd /d/Espressif/ws/tcs/project_tcs && bash tools/flash_lvgl.sh "$ELF" ) > "$T/pair_$TAG.h743.txt" 2>&1
H=$?
wait $E; ER=$?
echo "[pair $TAG] h743 rc=$H esp32 rc=$ER end $(date '+%H:%M:%S')"
echo "--- esp32:"; cat "$T/pair_$TAG.esp32.txt"
echo "--- h743 (tail):"; tail -12 "$T/pair_$TAG.h743.txt"
[ "$H" -eq 0 ] && [ "$ER" -eq 0 ]
