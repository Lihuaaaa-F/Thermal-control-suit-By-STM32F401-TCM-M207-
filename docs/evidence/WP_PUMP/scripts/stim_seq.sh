#!/usr/bin/env bash
# stim_seq.sh — 诊断档 console 的 pump 命令做刺激，量屏上键高亮 / 主页胶囊的跟随与时延。
# 只经控制台改"泵设置"（带 TTL，到期自动回自动）；不写触摸、不碰 TEC。泵最长转 6 秒。
set -u
PY=/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312/python.exe
export PATH="/c/Users/ShiyuFang/AppData/Local/Programs/Python/Python312:$PATH" PYTHONUTF8=1 ESP_PORT=COM7
export TCS_ELF='D:\Espressif\ws\tcs\project_tcs\build-bench\tcs_main.elf'
D=/tmp/tcsui/dev_ui.sh
S=/d/Espressif/ws/tcs/project_tcs/tools/site
log(){ echo "$(date '+%H:%M:%S') $*"; }
log "esp pump (read-only, before)";  bash $D esp "pump"
log "cmd 17 + cmd 19 (pump tab)";    bash $D cmd 17; sleep 2; bash $D cmd 19; sleep 3
log "[A] 水泵页：pump 1 on 6s";      $PY /tmp/tcsui/pill_poll.py "pump 1 on 6" 504 180 968 12 freeze
log "cap fx_pump_p1on";              bash $D cap fx_pump_p1on
log "unfreeze";                      $PY $S/wvar.py g_lvgl_freeze 0
sleep 2
log "esp pump (expect p1 auto again)"; bash $D esp "pump"
log "[B] 水泵页：pump 1 off 60s";    $PY /tmp/tcsui/pill_poll.py "pump 1 off 60" 504 180 968 12 freeze
log "cap fx_pump_p1off";             bash $D cap fx_pump_p1off
log "unfreeze";                      $PY $S/wvar.py g_lvgl_freeze 0
sleep 2
log "esp: pump 1 auto (restore)";    bash $D esp "pump 1 auto"; sleep 2
log "esp pump (expect both auto)";   bash $D esp "pump"
log "cmd 13 (home)";                 bash $D cmd 13; sleep 3
log "[C] 主页：pump 1 on 6s";        $PY /tmp/tcsui/pill_poll.py "pump 1 on 6" 378 176 468 12 freeze
log "cap fx_home_p1on";              bash $D cap fx_home_p1on
log "unfreeze";                      $PY $S/wvar.py g_lvgl_freeze 0
sleep 3
log "[D] 主页：pump 2 on 4s (on + revert)"; $PY /tmp/tcsui/pill_poll.py "pump 2 on 4" 878 176 968 12 revert
sleep 3
log "esp pump (expect both auto, off)"; bash $D esp "pump"
log "cap fx_home_end";               bash $D cap fx_home_end
log "esp status";                    bash $D esp "status"
log "done"
