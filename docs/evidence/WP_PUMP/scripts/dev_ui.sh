#!/usr/bin/env bash
# dev_ui.sh — 真机取证的小工具集合（只调用仓库里现有的现场工具；不新增任何写探针的代码）
#   dev_ui.sh cap <名字>        整屏帧缓冲 → %TEMP%\tcsui\frames\<名字>.png
#   dev_ui.sh cmd <走查命令号>   wvar.py g_ui_cmd <n>（固件取走命令后回读为 0，wvar 会报 mismatch，属正常）
#   dev_ui.sh stat              H743 ver/stat（mb_console）
#   dev_ui.sh esp <控制台命令>   经桥给 ESP32 发一条命令
#   dev_ui.sh tap <x> <y>       tap.py（带执行器禁区）
# 环境变量 TCS_ELF 必须指向板上在跑的 H743 ELF（写探针前的固件身份核对要用）。
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH" PYTHONUTF8=1 ESP_PORT=COM7
R=/d/Espressif/ws/tcs
S=$R/project_tcs/tools/site
FR='C:/Users/ShiyuFang/AppData/Local/Temp/tcsui/frames'
mkdir -p /tmp/tcsui/frames
case "${1:-}" in
    cap)
        t0=$(date +%s)
        (cd "$R/project_tcs" && $PY tools/fb_dump.py "$FR/$2.png") || exit 1
        echo "cap $2: $(( $(date +%s) - t0 ))s  $(date '+%H:%M:%S')"
        ;;
    cmd)  $PY "$S/wvar.py" g_ui_cmd "$2" ;;
    stat) (cd "$R/project_tcs" && $PY tools/mb_console.py ver stat 2>&1 | grep -av "^\[") ;;
    esp)  $PY "$S/esp_cmd.py" "$2" "${3:-6}" ;;
    tap)  $PY "$S/tap.py" "$2" "$3" ;;
    *) sed -n '2,9p' "$0"; exit 2 ;;
esac
