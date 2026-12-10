#!/usr/bin/env bash
# dev_pair_flash2.sh <ESP32 构建目录> <H743 ELF> <标签>
# 配对烧录（第二版，2026-12-10 WP-UCON）：**等 ESP32 真的进了下载模式再停屏**。
#
# 为什么要改：旧版（dev_pair_flash.sh）先起烧录助手、固定等 3 秒再停屏；而助手在跑 esptool 之前要先关桥、
# 激活 IDF 环境（实测 2 ~ 10 秒不等）。于是有时屏已经停了、主控应用还在跑 → 主控判"屏链路断开满 3 秒"→ 急停锁存
# （落盘），烧完一启动就在安全态，还要再解一次。
# 这一版把顺序钉死：助手的前置动作先做完 → esptool 开始连芯片 → **日志里出现 "Chip is ESP32"**（芯片已进下载模式、
# 应用不跑）→ 这时才停屏、写屏。主控应用停止到屏被停住之间不到 1 秒，两边的"断链 3 秒"都够不着。
set -u
T=/tmp/tcsui
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
D="$1"; ELF="$2"; TAG="$3"
[ -f "$D/flash_args" ] && [ -f "$D/tcs_wireless.bin" ] || { echo "bad esp32 dir"; exit 2; }
[ -f "$ELF" ] || { echo "bad elf"; exit 2; }
echo "[pair2 $TAG] start $(date '+%H:%M:%S')"
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH"
source ~/.claude/skills/embedded-dev-loop/platforms/esp32/scripts/activate_idf.sh >/dev/null 2>&1
B=$(sha256sum "$D/tcs_wireless.bin" | cut -c1-16)
echo "[pair2 $TAG] app sha256(before)=${B:0:16}  esptool starts $(date '+%H:%M:%S')"
( cd "$D" && python -m esptool --chip esp32s3 -p COM7 -b 921600 --before default_reset --after hard_reset write_flash "@flash_args" ) > "$T/esptool_$TAG.out" 2>&1 &
E=$!
# 等 ESP32 进下载模式（最多 20 秒）
ok=0
for i in $(seq 1 200); do
    if grep -aq "Chip is ESP32" "$T/esptool_$TAG.out" 2>/dev/null; then ok=1; break; fi
    if ! kill -0 $E 2>/dev/null; then break; fi
    sleep 0.1
done
echo "[pair2 $TAG] esp32 in download mode=$ok $(date '+%H:%M:%S') → H743 download starts"
[ "$ok" = 1 ] || { echo "[pair2 $TAG] ESP32 没进下载模式，不碰屏。esptool 输出："; cat "$T/esptool_$TAG.out"; wait $E; exit 3; }
( cd /d/Espressif/ws/tcs/project_tcs && bash tools/flash_lvgl.sh "$ELF" ) > "$T/pair_$TAG.h743.txt" 2>&1 &
H=$!
wait $E; ER=$?
wait $H; H=$?
A=$(sha256sum "$D/tcs_wireless.bin" | cut -c1-16)
echo "[pair2 $TAG] h743 rc=$H esp32 rc=$ER sha256(after)=${A:0:16} $([ "$B" = "$A" ] && echo same || echo CHANGED) end $(date '+%H:%M:%S')"
echo "--- esp32:"; grep -a "Chip is ESP32\|Hash of data verified\|Wrote\|Hard resetting\|error\|Error" "$T/esptool_$TAG.out" | tail -8
echo "--- h743 (tail):"; tail -14 "$T/pair_$TAG.h743.txt"
[ "$H" -eq 0 ] && [ "$ER" -eq 0 ]
