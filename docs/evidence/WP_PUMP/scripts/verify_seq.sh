#!/usr/bin/env bash
# verify_seq.sh <前缀> — 口径修正后的真机复验（诊断档 console 的 pump 命令；泵每段只转几秒；不碰 TEC）
#  A 水泵页：键高亮跟主控回读的"设置"（以主控日志 "pump: chN mode=…" 到达时刻为基准量时延）
#  B 水泵页：设成"开"时的状态文字（应为"运行"，不再是"强制运行"）——冻结后整屏取证
#  C 主页：泵胶囊跟"实际输出"（以主控日志 "PUMP: chN ON/OFF" 为基准量时延），两路各 3 次
#  D 修正后的静态帧：水泵页 / 温控页 / 主页，与修正前逐像素比对（应完全一致）
set -u
P="${1:-f2}"
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH" PYTHONUTF8=1 ESP_PORT=COM7
export TCS_ELF="${TCS_ELF:?需要 TCS_ELF}"
D=/tmp/tcsui/dev_ui.sh
S=/d/Espressif/ws/tcs/project_tcs/tools/site
L=/tmp/tcsui/lat_measure.py
log(){ echo "$(date '+%H:%M:%S') $*"; }

log "== 0 状态"; bash $D esp "status"; bash $D esp "pump"
log "== A 水泵页：键高亮跟设置"
bash $D cmd 17 >/dev/null 2>&1; sleep 2; bash $D cmd 19 >/dev/null 2>&1; sleep 3
log "[A1] pump 1 on 8s";  $PY $L "pump 1 on 8"  504 180 968 'pump: ch1 mode=FORCE_ON'
sleep 3
log "[A2] pump 1 off 8s"; $PY $L "pump 1 off 8" 504 180 968 'pump: ch1 mode=FORCE_OFF'
sleep 10
log "esp pump (expect p1 auto)"; bash $D esp "pump"
log "== B 水泵页：设成'开'的状态文字"
log "[B] pump 1 on 6s + freeze"; $PY /tmp/tcsui/pill_poll.py "pump 1 on 6" 504 180 968 12 freeze
log "cap ${P}_pump_p1on"; bash $D cap "${P}_pump_p1on"
log "unfreeze"; $PY $S/wvar.py g_lvgl_freeze 0
log "pump 1 off 8s (让泵尽快停)"; bash $D esp "pump 1 off 8"
sleep 10
log "esp pump (expect p1 auto, off)"; bash $D esp "pump"
log "== C 主页：泵胶囊跟实际输出"
bash $D cmd 13 >/dev/null 2>&1; sleep 3
for i in 1 2 3; do
  for ch in 1 2; do
    if [ "$ch" = 1 ]; then X0=378; X1=468; else X0=878; X1=968; fi
    log "[C$i.$ch on]";  $PY $L "pump $ch on 6"  $X0 176 $X1 "PUMP: ch$ch ON"
    sleep 2
    log "[C$i.$ch off]"; $PY $L "pump $ch off 8" $X0 176 $X1 "PUMP: ch$ch OFF"
    sleep 10
  done
done
log "esp pump (expect both auto, off)"; bash $D esp "pump"
log "== D 修正后的静态帧"
log "cap ${P}_home"; bash $D cap "${P}_home"
bash $D cmd 17 >/dev/null 2>&1; sleep 3
log "cap ${P}_mode_manual"; bash $D cap "${P}_mode_manual"
bash $D cmd 19 >/dev/null 2>&1; sleep 3
log "cap ${P}_pump"; bash $D cap "${P}_pump"
bash $D cmd 18 >/dev/null 2>&1; sleep 1; bash $D cmd 13 >/dev/null 2>&1; sleep 2
log "esp status"; bash $D esp "status"
log "done"
