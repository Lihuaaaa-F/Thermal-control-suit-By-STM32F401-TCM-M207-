#!/usr/bin/env bash
# lat_once_seq.sh — 用"每试验只读一次探针"的方式量时延（见 lat_once.py 头注）。
# 每个试验：on（量"开"这一下）→ 等 2s → off 8s（量"关"这一下，同时让泵尽快停）→ 等 10s（回自动）。
set -u
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH" PYTHONUTF8=1 ESP_PORT=COM7
export TCS_ELF="${TCS_ELF:?需要 TCS_ELF}"
D=/tmp/tcsui/dev_ui.sh
log(){ echo "$(date '+%H:%M:%S') $*"; }
trial() {  # trial <页面> <ch> <x0> <x1> <y> <offset>
    local page="$1" ch="$2" x0="$3" x1="$4" y="$5" off="$6"
    log "[$page ch$ch on  @$off]"; $PY /tmp/tcsui/lat_once.py "$off" "pump $ch on 6" "$x0" "$y" "$x1" "PUMP: ch$ch ON"
    sleep 2
    log "[$page ch$ch off @$off]"; $PY /tmp/tcsui/lat_once.py "$off" "pump $ch off 8" "$x0" "$y" "$x1" "PUMP: ch$ch OFF"
    sleep 10
}
log "== 主页（胶囊跟实际输出）"; bash $D cmd 13 >/dev/null 2>&1; sleep 3
trial home 1 378 468 176 0.30
trial home 1 378 468 176 0.20
trial home 1 378 468 176 0.15
trial home 1 378 468 176 0.10
trial home 1 378 468 176 0.05
trial home 1 378 468 176 0.00
trial home 2 878 968 176 0.15
trial home 2 878 968 176 0.10
trial home 2 878 968 176 0.05
log "== 水泵页（键高亮跟设置）"; bash $D cmd 17 >/dev/null 2>&1; sleep 2; bash $D cmd 19 >/dev/null 2>&1; sleep 3
trial pump 1 504 968 180 0.15
trial pump 1 504 968 180 0.10
trial pump 2 504 968 180 0.10
log "esp pump (expect both auto, off)"; bash $D esp "pump"
bash $D cmd 18 >/dev/null 2>&1; sleep 1; bash $D cmd 13 >/dev/null 2>&1
log "esp status"; bash $D esp "status"
log "done"
