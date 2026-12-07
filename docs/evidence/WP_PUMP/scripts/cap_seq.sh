#!/usr/bin/env bash
# cap_seq.sh <前缀> — 按固定顺序抓四帧：主页(手动) / 温控页(手动) / 温控页(自动) / 水泵页；最后回主页、手动
set -u
P="${1:-fx}"
D=/tmp/tcsui/dev_ui.sh
export TCS_ELF="${TCS_ELF:?需要 TCS_ELF}"
log(){ echo "$(date '+%H:%M:%S') $*"; }
log "cmd 13 (home)";            bash $D cmd 13;  sleep 3
log "cap ${P}_home";            bash $D cap "${P}_home"
log "cmd 17 (mode page)";       bash $D cmd 17; sleep 3
log "cap ${P}_mode_manual";     bash $D cap "${P}_mode_manual"
log "cmd 2 (mode popup)";       bash $D cmd 2;  sleep 2
log "tap auto (392 388)";       bash $D tap 392 388; sleep 3
log "cap ${P}_mode_auto";       bash $D cap "${P}_mode_auto"
log "cmd 7 (back to manual)";   bash $D cmd 7;  sleep 3
log "cap ${P}_mode_manual_back"; bash $D cap "${P}_mode_manual_back"
log "cmd 19 (pump tab)";        bash $D cmd 19; sleep 3
log "cap ${P}_pump";            bash $D cap "${P}_pump"
log "cmd 18 (temp tab)";        bash $D cmd 18; sleep 2
log "cmd 13 (home)";            bash $D cmd 13; sleep 2
log "esp status";               bash $D esp "status"
log "done"
