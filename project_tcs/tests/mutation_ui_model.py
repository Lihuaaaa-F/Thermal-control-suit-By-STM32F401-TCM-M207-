#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_ui_model.py — ui_model.c 判别性验证：逐个"改坏一处"，单测必须变红

ui_model.c 是新文件（没有旧实现可对照），所以判别性用变异证明：
把每个变异单独施加到 ui_model.c 上，配 tests/test_ui_model.c 编译运行，必须失败。
有变异存活 = 该路径缺用例（或变异与别的防御等价，需在下表注明"等价"）。

用法（在 project_tcs/ 下）：python tests/mutation_ui_model.py
编译器与 tests/run_all.sh 相同（MSVC cl + vcvars64）。退出码 0 = 全部按预期。
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJ = HERE.parent
SRC = PROJ / "App" / "lvgl_ui" / "ui_model.c"
TEST = HERE / "test_ui_model.c"
# S 线 i3（2026-11-26）：TEC 开关状态"未知"的用例。变异表里带第 4 个元素的条目配这一份编译运行。
TEST_KNOWN = HERE / "test_ui_known.c"
# WP-PUMP（2026-12-07）：主页泵胶囊 / 模式页"水泵"标签页 / 强关告警横幅的用例。P 系列变异配这一份。
TEST_PUMP = HERE / "test_ui_pump.c"
# WP-ZONE（2026-12-09）：水箱 / 水泵改名、分区状态、阀键、状态块、等回读的用例。Z 系列配这一份。
TEST_ZONE = HERE / "test_ui_zone.c"
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"

# (名称, 文件内唯一原文, 替换文)。原文必须在 ui_model.c 里恰好出现一次。
MUTATIONS = [
    ("M01 快照判活的 500ms 边界写成 <",
     "ever && in->snap_age_ms <= UI_LINK_STALE_MS",
     "ever && in->snap_age_ms < UI_LINK_STALE_MS"),
    ("M02 主控断开时不把三个源置为未知（沿用陈旧值）",
     "        v.module = UI_SRC_UNKNOWN;\n        v.body = UI_SRC_UNKNOWN;\n        v.down_ms",
     "        v.down_ms"),
    ("M03 不标记陈旧",
     "v.stale = (uint8_t)(v.link != UI_LINK_UP);",
     "v.stale = 0;"),
    ("M04 链路断开的横幅不再压过陈旧报警位",
     "    if (lv->link != UI_LINK_UP) {\n        char detail[80];",
     "    if (0) {\n        char detail[80];"),
    # ---- r7f（独立复核 R7-06，2026-11-26）：链路不新鲜时风扇入口也不可用。用例 test_ui_model.c 的 F4 / E ----
    # 2026-12-10（用户："主页的风扇开关点击没反应""手动模式下所有情况都可以手动控制"）重锚并补四条：
    # 链路断了 / 自动模式 → 提示、不发帧（主控在自动模式下回 -2）；手动模式的安全态里、TEC 运行中都放行。
    ("R06-1 模式页风扇键不看链路（回到修前：链路断了照发 0x15）",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    /* 模式页的风扇键只在手动页上有',
     "    /* 模式页的风扇键只在手动页上有"),
    ("R06-3 模式页风扇键：自动模式也放行（主控回 -2，屏上点了没反应）",
     '    if (!s->manual) return "自动模式下不能手动开关风扇";\n    return NULL;\n}\n\nconst char *ui_home_fan_block',
     "    return NULL;\n}\n\nconst char *ui_home_fan_block"),
    ("R06-6 模式页风扇键：手动模式的安全态里又拦回去（回到修前：急停后风扇键点不动）",
     '    if (!s->manual) return "自动模式下不能手动开关风扇";\n    return NULL;\n}\n\nconst char *ui_home_fan_block',
     '    if (!s->manual) return "自动模式下不能手动开关风扇";\n    if (s->safe) return "安全态下不可操作，请先解除报警";\n    return NULL;\n}\n\nconst char *ui_home_fan_block'),
    ("R06-2 首页风扇卡片不看链路（回到修前：无条件发 0x15）",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    if (s->mode)               return "自动模式下不能手动开关风扇";',
     '    if (s->mode)               return "自动模式下不能手动开关风扇";'),
    ("R06-4 首页风扇卡片：自动模式下也放行（主控回 -2，屏上点了没反应）",
     '    if (s->mode)               return "自动模式下不能手动开关风扇";\n    return NULL;',
     "    return NULL;"),
    ("R06-5 首页风扇卡片：急停锁存下又拦回去（回到修前：急停后点风扇没反应）",
     '    if (s->mode)               return "自动模式下不能手动开关风扇";\n    return NULL;',
     '    if (s->mode)               return "自动模式下不能手动开关风扇";\n    if (s->estop) return "安全态下不可操作，请先解除报警";\n    return NULL;'),
    ("M05 通信类横幅画成红色",
     'set_banner(out, UI_BN_AUTO, 0, UI_BN_TAP_HINT, auto_title,',
     'set_banner(out, UI_BN_AUTO, 1, UI_BN_TAP_HINT, auto_title,'),
    ("M06 通信类横幅点击去发确认（源没好时必然被拒）",
     'set_banner(out, UI_BN_AUTO, 0, UI_BN_TAP_HINT, auto_title,',
     'set_banner(out, UI_BN_AUTO, 0, UI_BN_TAP_ACK, auto_title,'),
    ("M07 急停横幅的\"还有 N 条\"多算自己",
     '"TEC 已停 · 风扇全速 · 点击解除", extra);',
     '"TEC 已停 · 风扇全速 · 点击解除", (uint8_t)(extra + 1u));'),
    ("M08 通信类横幅的优先级错位（探头压过体温）",
     'if (a & ALM_BODY_SENSOR)      auto_title = "体温传感器失联";',
     'if (0)      auto_title = "体温传感器失联";'),
    ("M09 确认反馈的超时边界写错（差 1ms 就判没回话）",
     "if ((uint32_t)(in->now_ms - a->sent_ms) < UI_ACK_TIMEOUT_MS) return UI_ACK_WAIT;",
     "if ((uint32_t)(in->now_ms - a->sent_ms) <= UI_ACK_TIMEOUT_MS) return UI_ACK_WAIT;"),
    ("M10 部分解除时不带回残留位",
     "    if (still) *still = in->alarm;",
     "    if (still) *still = 0;"),
    ("M11 残留原因说错",
     'if (still & ALM_BODY_SENSOR) return "体温传感器仍失联";',
     'if (still & ALM_BODY_SENSOR) return "x";'),
    ("M12 主页差分漏掉风扇",
     "if (was->fan != now->fan)     m |= UI_H_FAN;",
     "if (was->fan != now->fan)     ;"),
    ("M13 主控断开时输出/模式/急停不归零（陈旧值上屏当实时）",
     "    if (lv->link != UI_LINK_UP) return;",
     "    if (0) return;"),
    ("M14 主控断开的灯仍是绿",
     '            *led = UI_LED_RED;\n            break;\n        }\n    }\n}\n\nvoid ui_status_module',
     '            *led = UI_LED_GREEN;\n            break;\n        }\n    }\n}\n\nvoid ui_status_module'),
    ("M15 主控断开时模块胶囊显示\"在线\"",
     'snprintf(text, cap, "模块未知");',
     'snprintf(text, cap, "模块在线");'),
    ("M16 去掉确认后的静置期（拿在途旧帧下结论）",
     "if ((uint32_t)(in->now_ms - a->sent_ms) < UI_ACK_SETTLE_MS) return UI_ACK_WAIT;",
     "if (0) return UI_ACK_WAIT;"),
    # ---- 2026-11-24 独立复核后补：急停文案须经主控确认；复核抽查出的存活变异 ----
    ("M17 急停位恒 0（急停键永远不变灰）",
     "    out->estop = in->estop_local ? 1u : 0u;",
     "    out->estop = 0;"),
    ("M18 主控断开时急停位归零（没送到也显示成红键）",
     "    out->estop = in->estop_local ? 1u : 0u;\n"
     "    /* WP-ZONE：水箱名字的记忆原样带过来——主控不在时沿用上一次的名字（下面直接 return 之前先记）*/\n"
     "    out->tank_hot = in->tank_hot;\n"
     "    /* 主控不在时，执行器/模式都是陈旧值：保持 0，屏幕按\"未知\"画，不做乐观显示 */\n"
     "    if (lv->link != UI_LINK_UP) return;",
     "    /* WP-ZONE：水箱名字的记忆原样带过来——主控不在时沿用上一次的名字（下面直接 return 之前先记）*/\n"
     "    out->tank_hot = in->tank_hot;\n"
     "    /* 主控不在时，执行器/模式都是陈旧值：保持 0，屏幕按\"未知\"画，不做乐观显示 */\n"
     "    if (lv->link != UI_LINK_UP) return;\n"
     "    out->estop = in->estop_local ? 1u : 0u;"),
    ("M19 急停没送到主控时不出专门横幅（被“连接中断”盖掉）",
     "        if (in->estop_local) {",
     "        if (0) {"),
    ("M20 主控没确认急停时也说“TEC 已停”",
     "        if (in->estop_peer && !in->tec1 && !in->tec2 && in->fan)",
     "        if (1)"),
    ("M21 不看快照里的风扇状态就写“风扇全速”",
     "        if (in->estop_peer && !in->tec1 && !in->tec2 && in->fan)",
     "        if (in->estop_peer)"),
    ("M22 TEC2 还开着也说“TEC 已停”",
     "        if (in->estop_peer && !in->tec1 && !in->tec2 && in->fan)",
     "        if (in->estop_peer && !in->tec1 && in->fan)"),
    ("M23 急停未确认的横幅点击去发确认",
     'set_banner(out, UI_BN_ESTOP_PENDING, 1, UI_BN_TAP_HINT, "急停指令已发出",',
     'set_banner(out, UI_BN_ESTOP_PENDING, 1, UI_BN_TAP_ACK, "急停指令已发出",'),
    ("M24 急停没送达的横幅点击去发确认",
     'set_banner(out, UI_BN_ESTOP_UNSENT, 1, UI_BN_TAP_HINT, "急停尚未送达主控", detail, 0);',
     'set_banner(out, UI_BN_ESTOP_UNSENT, 1, UI_BN_TAP_ACK, "急停尚未送达主控", detail, 0);'),
    ("M25 断开多久都只说秒（分钟分支不可达）",
     '            if (s < UI_DOWN_MIN_S)\n'
     '                snprintf(detail, sizeof detail, "数据停在 %us 前 · 自动重连中", (unsigned)s);',
     '            if (1)\n'
     '                snprintf(detail, sizeof detail, "数据停在 %us 前 · 自动重连中", (unsigned)s);'),
    ("M26 超温横幅的“还有 N 条”不算别的报警",
     '"已停止加热 · 降下来后点击解除", (uint8_t)(alarm_count(a) - 1u));',
     '"已停止加热 · 降下来后点击解除", 0);'),
    ("M27 点击后断链仍拿陈旧报警位下结论",
     "    if (in->snap_age_ms > UI_LINK_STALE_MS) {",
     "    if (0) {"),
    ("M28 放弃等待后仍在等",
     "void ui_ack_cancel(ui_ack_t *a)\n{\n    a->waiting = 0;",
     "void ui_ack_cancel(ui_ack_t *a)\n{\n    a->waiting = 1;"),
    ("M29 “主控未连接”的灯是绿",
     '            snprintf(text, cap, "主控未连接");\n            *led = UI_LED_RED;',
             '            snprintf(text, cap, "主控未连接");\n            *led = UI_LED_GREEN;'),
    # ---- S 线 i3（2026-11-26；P1-09 收口）：TEC 开关状态不可信时画"未知"。用例 tests/test_ui_known.c ----
    ("M30 首页：TEC 开关状态一律当可信（M207 离线也画成停止）",
     "    out->tec_known = (uint8_t)(in->tec_known & 0x03u);",
     "    out->tec_known = 0x03u;", TEST_KNOWN),
    ("M31 首页：可信度变了不重画 TEC 胶囊（停在上一帧的文案上）",
     "    if (was->tec_known != now->tec_known) m |= UI_H_TECK;",
     "    ;", TEST_KNOWN),
    ("M32 模式页：TEC1 状态不可信仍报上一次的方向",
     "    out->dir[0] = (in->tec_known & 1u) ? ui_mode_dir_of(in->dir1) : UI_TD_UNKNOWN;",
     "    out->dir[0] = ui_mode_dir_of(in->dir1);", TEST_KNOWN),
    ("M33 模式页：TEC2 状态不可信仍报上一次的方向",
     "    out->dir[1] = ((in->tec_known >> 1) & 1u) ? ui_mode_dir_of(in->dir2) : UI_TD_UNKNOWN;",
     "    out->dir[1] = ui_mode_dir_of(in->dir2);", TEST_KNOWN),
    ("M34 模式页：TEC2 的可信度看错位（跟着 TEC1 走）",
     "    out->dir[1] = ((in->tec_known >> 1) & 1u) ? ui_mode_dir_of(in->dir2) : UI_TD_UNKNOWN;",
     "    out->dir[1] = (in->tec_known & 1u) ? ui_mode_dir_of(in->dir2) : UI_TD_UNKNOWN;", TEST_KNOWN),
    # S-G r9f（R9-08，2026-11-26）：ALM_PROTO 是提示位——不进"还有 N 条"（用户找不到那一条）。
    ("M35 ALM_PROTO 重新算进\"还有 N 条\"（提示位虚增未知报警）",
     "    alarm = (uint16_t)(alarm & (uint16_t)~UI_ALARM_TIPS_MASK);\n", ""),
    # ---- WP-PUMP（2026-12-07）：主页"泵开 / 泵关"、模式页"水泵"标签页、强关告警横幅、等回读。
    #      用例 tests/test_ui_pump.c（每条的第 4 个元素）。----
    ("P01 主页：泵2 的开关跟着泵1 走",
     "    out->pump2 = (uint8_t)((in->pump_on >> 1) & 1u);\n    out->pump_warn",
     "    out->pump2 = (uint8_t)(in->pump_on & 1u);\n    out->pump_warn", TEST_PUMP),
    ("P02 主页：强关告警不上主页（胶囊不会画红）",
     "    out->pump_warn = (uint8_t)(in->pump_warn & 0x03u);",
     "    out->pump_warn = 0;", TEST_PUMP),
    ("P03 主页：告警变了不重画泵胶囊",
     "        was->pump_warn != now->pump_warn) m |= UI_H_PUMP;",
     "        0) m |= UI_H_PUMP;", TEST_PUMP),
    ("P04 水泵页：泵2 的实际输出跟着泵1 走",
     "    out->on[1]   = (uint8_t)((in->pump_on >> 1) & 1u);",
     "    out->on[1]   = (uint8_t)(in->pump_on & 1u);", TEST_PUMP),
    ("P05 水泵页：泵2 的设置读成泵1 的",
     "    out->mode[1] = (uint8_t)((in->pump_mode >> 2) & 0x03u);",
     "    out->mode[1] = (uint8_t)(in->pump_mode & 0x03u);", TEST_PUMP),
    ("P06 水泵页：主控断了仍把旧的设置 / 输出当真",
     "    if (out->link != UI_LINK_UP) return;\n    out->safe    = (uint8_t)((in->alarm & UI_SAFE_ALARMS) != 0);",
     "    out->safe    = (uint8_t)((in->alarm & UI_SAFE_ALARMS) != 0);", TEST_PUMP),
    ("P07 水泵页：三个键全高亮",
     '    return (s->mode[ch] == (uint8_t)mode) ? UI_MD_BTN_ON : UI_MD_BTN_NORMAL;',
     "    return UI_MD_BTN_ON;", TEST_PUMP),
    ("P08 水泵页：主控断了键不置灰",
     "    if (s->link != UI_LINK_UP) return UI_MD_BTN_OFF;\n    if (ch < 0 || ch > 1) return UI_MD_BTN_NORMAL;\n    /* 高亮的是主控回读里",
     "    if (ch < 0 || ch > 1) return UI_MD_BTN_NORMAL;\n    /* 高亮的是主控回读里", TEST_PUMP),
    # 2026-12-10（用户："泵也要能够在手动页面中手动开关"，急停后的安全态里也算）：P09 / P10 按新规则重锚。
    # 急停 / 超温下不再拦（主控放行：进安全态那一拍两泵先强制运行，用户点过哪一路就以用户为准）。
    ("P09 水泵页：急停 / 超温下点了又拦回去（回到 2026-12-10 之前：急停后泵键点不动）",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    /* 2026-12-10（用户要求：泵要能在手动页面里手动开关',
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    if (s->trip) return "安全态下不可操作，请先解除报警";\n    /* 2026-12-10（用户要求：泵要能在手动页面里手动开关', TEST_PUMP),
    ("P10 水泵页：链路断了点了照发",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    /* 2026-12-10（用户要求：泵要能在手动页面里手动开关',
     '    /* 2026-12-10（用户要求：泵要能在手动页面里手动开关', TEST_PUMP),
    ("P11 水泵页：安全态强制开时仍只写\"停止 / 运行\"（设置停在关时看着像没生效）",
     '    if (s->safe && on && s->mode[ch ? 1 : 0] != UI_PUMP_ON) return "强制运行";',
     "", TEST_PUMP),
    ("P12 水泵页：强关告警不写进状态文字",
     '    if (s->warn[ch])           return "强关告警";',
     '    if (0)           return "强关告警";', TEST_PUMP),
    ("P13 水泵页：告警变了不重画那一张卡",
     "        if (was->warn[ch] != now->warn[ch]) m |= (uint32_t)UI_P_WARN << ch;",
     "        if (was->warn[ch] != now->warn[ch]) ;", TEST_PUMP),
    ("P14 等回读：点击之前到的那一帧也算回话",
     "    if (mode_now == c->mode && in->snap_seq != c->seq_at_send) {",
     "    if (mode_now == c->mode) {", TEST_PUMP),
    ("P15 等回读：去掉静置期（拿在途旧帧下结论）",
     '    if (dt < UI_ACK_SETTLE_MS) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */\n    /* 点击之后链路断了：屏上残留的设置',
     '    if (0) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */\n    /* 点击之后链路断了：屏上残留的设置', TEST_PUMP),
    ("P16 等回读：点击之后断链仍拿陈旧设置下结论",
     '屏上残留的设置是断开那一刻的旧值，说明不了"没改成" */\n    if (link_is_stale(in)) {',
     '屏上残留的设置是断开那一刻的旧值，说明不了"没改成" */\n    if (0) {', TEST_PUMP),
    ("P17 横幅：强关泵不出横幅",
     "    if (in->pump_warn & 0x03u) {\n        uint8_t w = (uint8_t)(in->pump_warn & 0x03u);",
     "    if (0) {\n        uint8_t w = (uint8_t)(in->pump_warn & 0x03u);", TEST_PUMP),
    ("P18 横幅：强关泵画成黄底",
     'set_banner(out, UI_BN_PUMP_WARN, 1, UI_BN_TAP_HINT, who,',
     'set_banner(out, UI_BN_PUMP_WARN, 0, UI_BN_TAP_HINT, who,', TEST_PUMP),
    ("P19 横幅：强关泵点击去发确认（确认清不掉它）",
     'set_banner(out, UI_BN_PUMP_WARN, 1, UI_BN_TAP_HINT, who,',
     'set_banner(out, UI_BN_PUMP_WARN, 1, UI_BN_TAP_ACK, who,', TEST_PUMP),
    # WP-ZONE（2026-12-09）重锚：横幅改叫冷水泵 / 热水泵（ui_pump_name），不再写"贴身 / 环境"
    ("P20 横幅：泵1 / 泵2 写反",
     'ui_pump_name(in->tank_hot, (w & 0x02u) ? 1 : 0)',
     'ui_pump_name(in->tank_hot, (w & 0x02u) ? 0 : 1)', TEST_PUMP),
    ("P21 横幅：别的报警不算进\"还有 N 条\"",
     '                   "TEC 运行或有阀开 · 请打开水泵", alarm_count(a));',
     '                   "TEC 运行或有阀开 · 请打开水泵", 0);', TEST_PUMP),
    ("P27 横幅：强关告警的说明不提阀（WP-ZONE 起有阀开着也会告警）",
     '                   "TEC 运行或有阀开 · 请打开水泵", alarm_count(a));',
     '                   "TEC 运行中 · 请打开水泵", alarm_count(a));', TEST_PUMP),
    # ---- 2026-12-08 真机帧发现：不接模块的台架上泵键点不动。只有急停 / 超温是"主控一定在安全态"。----
    ("P22 水泵页：把模块 / 探头 / 体温报警也当成一定在安全态（回到改前：不接模块的台架上泵键点不动）",
     "#define UI_PUMP_TRIP_ALARMS  (ALM_ESTOP | ALM_OVERTEMP)",
     "#define UI_PUMP_TRIP_ALARMS  UI_SAFE_ALARMS", TEST_PUMP),
    ("P23 水泵页：trip 不跟报警位（恒 0：急停 / 超温也不拦）",
     "    out->trip    = (uint8_t)((in->alarm & UI_PUMP_TRIP_ALARMS) != 0);",
     "    out->trip    = 0;", TEST_PUMP),
    ("P24 水泵页：trip 漏掉超温",
     "#define UI_PUMP_TRIP_ALARMS  (ALM_ESTOP | ALM_OVERTEMP)",
     "#define UI_PUMP_TRIP_ALARMS  (ALM_ESTOP)", TEST_PUMP),
    ("P25 水泵页：trip 漏掉急停",
     "#define UI_PUMP_TRIP_ALARMS  (ALM_ESTOP | ALM_OVERTEMP)",
     "#define UI_PUMP_TRIP_ALARMS  (ALM_OVERTEMP)", TEST_PUMP),
    ("P26 水泵页：设成\"开\"时在安全态也写\"强制运行\"（未布防、模块报警的台架上主控并不强制）",
     '    if (s->safe && on && s->mode[ch ? 1 : 0] != UI_PUMP_ON) return "强制运行";',
     '    if (s->safe && on) return "强制运行";', TEST_PUMP),
    # ---- WP-ZONE（2026-12-09，老师新要求）：水箱 / 水泵改名、分区状态、阀键、状态块、等回读。Z 系列配 test_ui_zone.c ----
    ("Z01 水箱名字：制冷不改叫冷水箱",
     "    if (dir1 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x01u);",
     "    if (0) h = (uint8_t)(h & (uint8_t)~0x01u);", TEST_ZONE),
    ("Z02 水箱名字：制热不改叫热水箱",
     "    if (dir2 == UI_TD_HEAT) h = (uint8_t)(h | 0x02u);",
     "    if (0) h = (uint8_t)(h | 0x02u);", TEST_ZONE),
    ("Z03 水箱名字：暂停 / 未知也当成冷（名字来回跳）",
     "    if (dir1 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x01u);",
     "    if (dir1 != UI_TD_HEAT) h = (uint8_t)(h & (uint8_t)~0x01u);", TEST_ZONE),
    ("Z04 水箱名字：TEC1 的方向动了 TEC2 的位",
     "    if (dir1 == UI_TD_HEAT) h = (uint8_t)(h | 0x01u);",
     "    if (dir1 == UI_TD_HEAT) h = (uint8_t)(h | 0x02u);", TEST_ZONE),
    ("Z05 水箱名字：冷 / 热写反",
     '    return is_hot ? "热水箱" : "冷水箱";',
     '    return is_hot ? "冷水箱" : "热水箱";', TEST_ZONE),
    ("Z06 水泵名字：跟错水箱（两路都看 TEC1 的）",
     'const char *ui_pump_name(uint8_t hot, int ch)\n{\n    uint8_t is_hot = (uint8_t)((ch ? (hot >> 1) : hot) & 0x01u);',
     'const char *ui_pump_name(uint8_t hot, int ch)\n{\n    uint8_t is_hot = (uint8_t)(hot & 0x01u);', TEST_ZONE),
    ("Z07 主页差分：名字翻转不置 UI_H_NAME（卡标题停在旧名字）",
     "    if (was->tank_hot != now->tank_hot) m |= UI_H_NAME;",
     "    if (0) m |= UI_H_NAME;", TEST_ZONE),
    ("Z08 主页：主控不在时把名字记忆清零",
     "    out->tank_hot = in->tank_hot;",
     "    out->tank_hot = 0;", TEST_ZONE),
    ("Z09 横幅：强关提示仍指向已经取消的水泵标签页",
     'if (b->kind == UI_BN_PUMP_WARN)     return "到手动页把水泵切回自动或打开";',
     'if (b->kind == UI_BN_PUMP_WARN)     return "到水泵标签页把水泵切回自动或打开";', TEST_ZONE),
    ("Z10 分区状态：主控不在时仍抄陈旧的阀 / 目标",
     '    /* 主控不在：阀与目标都是断开那一刻的旧值——一律"未知 / 不可点"，不抢先也不假装实时 */\n'
     "    if (out->link != UI_LINK_UP) return;",
     '    /* 主控不在：阀与目标都是断开那一刻的旧值——一律"未知 / 不可点"，不抢先也不假装实时 */', TEST_ZONE),
    ("Z11 分区状态：trip 不跟报警位（急停 / 超温也不拦）",
     "    out->trip = (uint8_t)((in->alarm & UI_PUMP_TRIP_ALARMS) != 0);\n"
     "    for (p = 0; p < 2; p++)\n        for (z = 0; z < 4; z++)\n            out->valve[p][z]",
     "    out->trip = 0;\n"
     "    for (p = 0; p < 2; p++)\n        for (z = 0; z < 4; z++)\n            out->valve[p][z]", TEST_ZONE),
    ("Z12 分区状态：阀字节高低 4 位取反（泵1 拿到泵2 的阀）",
     "(in->valve >> (p * 4 + z)) & 1u",
     "(in->valve >> ((1 - p) * 4 + z)) & 1u", TEST_ZONE),
    ("Z13 分区状态：目标温度不抄镜像",
     "    for (z = 0; z < 4; z++) out->target[z] = in->zone_tgt[z];",
     "    for (z = 0; z < 4; z++) out->target[z] = 0.0f;", TEST_ZONE),
    ("Z14 分区差分：阀变了不报",
     "            if (was->valve[p][z] != now->valve[p][z]) m |= UI_Z_VALVE;",
     "            if (0) m |= UI_Z_VALVE;", TEST_ZONE),
    ("Z15 分区差分：目标变了不报",
     "        if (was->target[z] != now->target[z]) m |= UI_Z_TGT;",
     "        if (0) m |= UI_Z_TGT;", TEST_ZONE),
    ("Z16 分区差分：trip 变了不报",
     "    if (was->trip != now->trip) m |= UI_Z_TRIP;",
     "    if (0) m |= UI_Z_TRIP;", TEST_ZONE),
    ("Z17 分区差分：链路变了不报",
     "    if (was->link != now->link) m |= UI_Z_LINK;",
     "    if (0) m |= UI_Z_LINK;", TEST_ZONE),
    ("Z18 区名顺序错",
     'static const char *const name[4] = { "腋下", "前胸", "后背", "手臂" };',
     'static const char *const name[4] = { "前胸", "腋下", "后背", "手臂" };', TEST_ZONE),
    ("Z19 区名下标越界不防",
     'return (z >= 0 && z < 4) ? name[z] : "";',
     'return name[z & 3];', TEST_ZONE),
    ("Z20 分区加减键：安全态下也不让调（改的只是主控内存里的模拟值，主控接受）",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能调整";\n    return NULL;',
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能调整";\n'
     '    if (s->trip) return "安全态下不可操作，请先解除报警";\n    return NULL;', TEST_ZONE),
    ("Z21 阀键：急停 / 超温时不拦（主控一定拒绝，白发一帧）",
     '被拒时 ui_valve_cmd_poll 给同一句话 */\n    if (s->trip)               return "安全态下不可操作，请先解除报警";',
     '被拒时 ui_valve_cmd_poll 给同一句话 */\n    if (0)                     return "安全态下不可操作，请先解除报警";', TEST_ZONE),
    ("Z22 阀键：链路断了也放行",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";\n    /* 急停 / 超温',
     '    if (0) return "主控连接中断，现在不能操作";\n    /* 急停 / 超温', TEST_ZONE),
    ("Z23 阀键样式：主控断开不置灰",
     "    if (s->link != UI_LINK_UP) return UI_VB_GRAY;",
     "    if (0) return UI_VB_GRAY;", TEST_ZONE),
    ("Z24 阀键样式：关着的阀也高亮",
     "    return s->valve[pump][z] ? UI_VB_ON : UI_VB_OFF;",
     "    return UI_VB_ON;", TEST_ZONE),
    ("Z25 阀键样式：下标越界时不挡（泵1 的分区 4 读到泵2 的分区 0）",
     "    if (pump < 0 || pump > 1 || z < 0 || z > 3) return UI_VB_OFF;",
     "    if (0) return UI_VB_OFF;", TEST_ZONE),
    ("Z26 状态块：主控断开时画成\"已关\"（把不知道画成已关）",
     '    if (s->link != UI_LINK_UP) {            /* 主控不在：不知道阀开着没有',
     '    if (0) {            /* 主控不在：不知道阀开着没有', TEST_ZONE),
    ("Z27 状态块：冷阀 / 热阀看错泵",
     "    on = s->valve[hot ? 1 : 0][z];",
     "    on = s->valve[hot ? 0 : 1][z];", TEST_ZONE),
    ("Z28 状态块：阀关着也点亮",
     "    out->lit = (uint8_t)(on ? (hot ? 2u : 1u) : 0u);",
     "    out->lit = (uint8_t)(hot ? 2u : 1u);", TEST_ZONE),
    ("Z29 状态块：开 / 关文字反了",
     '    out->text = hot ? (on ? "热阀开" : "热阀关") : (on ? "冷阀开" : "冷阀关");',
     '    out->text = hot ? (on ? "热阀关" : "热阀开") : (on ? "冷阀关" : "冷阀开");', TEST_ZONE),
    ("Z30 等回读：拿点击那一刻的旧帧下结论",
     "    if ((valve_now ? 1u : 0u) == c->want && in->snap_seq != c->seq_at_send) {",
     "    if ((valve_now ? 1u : 0u) == c->want) {", TEST_ZONE),
    ("Z31 等回读：去掉静置期",
     '    if (dt < UI_ACK_SETTLE_MS) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */\n'
     '    /* 点击之后链路断了：屏上残留的阀状态是断开那一刻的旧值',
     '    if (0) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */\n'
     '    /* 点击之后链路断了：屏上残留的阀状态是断开那一刻的旧值', TEST_ZONE),
    ("Z32 等回读：点击之后断链仍拿陈旧阀状态下结论",
     '屏上残留的阀状态是断开那一刻的旧值，说明不了"没切成" */\n    if (link_is_stale(in)) {',
     '屏上残留的阀状态是断开那一刻的旧值，说明不了"没切成" */\n    if (0) {', TEST_ZONE),
    ("Z33 等回读：一帧新快照都没来也不等到超时",
     '屏上残留的阀状态是断开那一刻的旧值，说明不了"没切成" */\n'
     "    if (link_is_stale(in)) {\n"
     "        c->waiting = 0;\n"
     "        return UI_MC_NO_REPLY;\n"
     "    }\n"
     "    if (in->snap_seq == c->seq_at_send) {              /* 一帧新快照都没来 */\n"
     "        if (dt < UI_ACK_TIMEOUT_MS) return UI_MC_WAIT;",
     '屏上残留的阀状态是断开那一刻的旧值，说明不了"没切成" */\n'
     "    if (link_is_stale(in)) {\n"
     "        c->waiting = 0;\n"
     "        return UI_MC_NO_REPLY;\n"
     "    }\n"
     "    if (in->snap_seq == c->seq_at_send) {              /* 一帧新快照都没来 */\n"
     "        if (0) return UI_MC_WAIT;", TEST_ZONE),
    ("Z34 等回读：急停锁存时说成普通拒绝",
     "    if (in->alarm & UI_PUMP_TRIP_ALARMS) return UI_MC_SAFE;",
     "    if (0) return UI_MC_SAFE;", TEST_ZONE),
    # ---- 2026-12-10 补：首轮跑完变异表后的缺口（断链、名字文字、记忆的位）----
    ("Z35 分区加减键：链路断了也放行（白发一帧 0x15）",
     '    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能调整";\n    return NULL;',
     "    return NULL;", TEST_ZONE),
    ("Z36 水泵名字：冷 / 热写反",
     'return is_hot ? "热水泵" : "冷水泵";',
     'return is_hot ? "冷水泵" : "热水泵";', TEST_ZONE),
    ("Z37 水箱名字：两路都看 TEC1 的位",
     'const char *ui_tank_name(uint8_t hot, int ch)\n{\n    uint8_t is_hot = (uint8_t)((ch ? (hot >> 1) : hot) & 0x01u);',
     'const char *ui_tank_name(uint8_t hot, int ch)\n{\n    uint8_t is_hot = (uint8_t)(hot & 0x01u);', TEST_ZONE),
    ("Z38 名字记忆：TEC2 的方向动了 TEC1 的位",
     "    if (dir2 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x02u);",
     "    if (dir2 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x01u);", TEST_ZONE),
    ("Z39 名字记忆：高位不带掉（bit2 以上留在记忆里）",
     "    uint8_t h = (uint8_t)(hot & 0x03u);",
    "    uint8_t h = hot;", TEST_ZONE),
    # ---- 2026-12-10 补：自动温控模式下的阀键（阀归主控的分区规则管，主控拒绝手动切阀）----
    ("Z40 分区状态：自动模式不记（阀键在自动模式下也放行，主控一定拒绝）",
     "    out->auto_mode = (uint8_t)(in->mode != 0);",
     "    out->auto_mode = 0;", TEST_ZONE),
    ("Z41 分区差分：手动 / 自动换了不报",
     "    if (was->auto_mode != now->auto_mode) m |= UI_Z_AUTO;",
     "    if (0) m |= UI_Z_AUTO;", TEST_ZONE),
    ("Z42 阀键：自动模式下不拦（阀归规则管，主控拒绝手动切换，白发一帧）",
     '    if (s->auto_mode)          return "只能在手动模式下调节";',
     '    if (0)          return "只能在手动模式下调节";', TEST_ZONE),
    ("Z43 等回读：主控切到自动时说成普通拒绝",
     "    if (in->mode != 0) return UI_MC_NOT_MANUAL;",
     "    if (0) return UI_MC_NOT_MANUAL;", TEST_ZONE),
    ("Z44 等回读：自动模式的原因压过急停（安全态说成\"不在手动模式\"）",
     "    if (in->alarm & UI_PUMP_TRIP_ALARMS) return UI_MC_SAFE;\n    /* 点击之后主控被切到了自动（网页 / 另一端切的）：阀归规则管，手动切换被拒 */\n    if (in->mode != 0) return UI_MC_NOT_MANUAL;",
     "    if (in->mode != 0) return UI_MC_NOT_MANUAL;\n    if (in->alarm & UI_PUMP_TRIP_ALARMS) return UI_MC_SAFE;\n    /* 点击之后主控被切到了自动（网页 / 另一端切的）：阀归规则管，手动切换被拒 */", TEST_ZONE),
    # ---- 2026-12-10（用户要求）：主页每张水箱卡的"设定"= 这一层水箱当前的目标温度（ui_tank_target），
            #      跟着显示的名字走；自动模式两路 TEC 同向 → 两块同一个相位（ui_tank_auto_remember / ui_tank_hot_show）。
            #      用例 test_ui_model.c 的 G 段 ----
    ("T01 主页设定：自动模式也读参数（不是主控的安全常量）",
     "    if (in->mode != 0u) return is_hot ? UI_TGT_AUTO_HEAT : UI_TGT_AUTO_COOL;",
     "    if (0) return is_hot ? UI_TGT_AUTO_HEAT : UI_TGT_AUTO_COOL;"),
    ("T02 主页设定：自动模式冷 / 热两个常量写反",
     "    if (in->mode != 0u) return is_hot ? UI_TGT_AUTO_HEAT : UI_TGT_AUTO_COOL;",
     "    if (in->mode != 0u) return is_hot ? UI_TGT_AUTO_COOL : UI_TGT_AUTO_HEAT;"),
    ("T03 主页设定：手动模式不看水箱身份（两块都当冷水箱）",
     "    return is_hot ? in->heat_tgt : in->cool_tgt;",
     "    return in->cool_tgt;"),
    ("T04 主页设定：手动模式冷 / 热两个参数取反",
     "    return is_hot ? in->heat_tgt : in->cool_tgt;",
     "    return is_hot ? in->cool_tgt : in->heat_tgt;"),
    ("T05 主页设定：两块都看 TEC1 的身份",
     "    is_hot = (uint8_t)((ch ? (in->tank_hot >> 1) : in->tank_hot) & 0x01u);",
     "    is_hot = (uint8_t)(in->tank_hot & 0x01u);"),
    ("T06 自动模式的名字沿用手动方向的记忆（不按相位）",
     "    if (auto_mode) return (uint8_t)(auto_hot & 0x03u);",
     "    if (auto_mode) return (uint8_t)(hot & 0x03u);"),
    ("T07 自动模式的名字不跟相位（恒为待机的左冷右热）",
     "    if (auto_mode) return (uint8_t)(auto_hot & 0x03u);",
     "    if (auto_mode) return UI_TANK_AUTO_HOT;"),
    ("T08 手动模式显示的名字不用记忆",
     "    return (uint8_t)(hot & 0x03u);",
     "    return UI_TANK_AUTO_HOT;"),
    ("T09 相位记忆：要两路都在制冷才记成冷水箱（换向那一拍 / 一路没开就丢相位）",
     "    if (dir1 == UI_TD_COOL || dir2 == UI_TD_COOL) h = 0x00u;",
     "    if (dir1 == UI_TD_COOL && dir2 == UI_TD_COOL) h = 0x00u;"),
    ("T10 相位记忆：要两路都在制热才记成热水箱",
     "    else if (dir1 == UI_TD_HEAT || dir2 == UI_TD_HEAT) h = 0x03u;",
     "    else if (dir1 == UI_TD_HEAT && dir2 == UI_TD_HEAT) h = 0x03u;"),
    ("T11 相位记忆：没开的时候被拨回默认（自动待机时名字闪回左冷右热）",
     "    uint8_t h = (uint8_t)(auto_hot & 0x03u);",
     "    uint8_t h = UI_TANK_AUTO_HOT;"),
    ("T12 相位记忆：只认第一路的方向",
     "    if (dir1 == UI_TD_COOL || dir2 == UI_TD_COOL) h = 0x00u;",
     "    if (dir1 == UI_TD_COOL) h = 0x00u;"),
    ("T13 相位记忆：手动模式也记（手动时反着用过再切自动，待机的名字被手动那次带偏）",
     "    if (!auto_mode) return (uint8_t)(auto_hot & 0x03u);",
     "    ;"),
    ("T14 相位记忆：自动模式也不记（永远停在开机的左冷右热）",
     "    return ui_tank_auto_remember(auto_hot, dir1, dir2);",
     "    return (uint8_t)(auto_hot & 0x03u);"),
    ("T15 曲线图例：贴身 / 环境两条线写反",
     "    return ch ? \"环境水箱\" : \"贴身水箱\";",
     "    return ch ? \"贴身水箱\" : \"环境水箱\";"),
    ("T16 曲线图例：又改回跟 TEC 方向叫冷水箱 / 热水箱（自动模式两路同向时两条线同名）",
     "    return ch ? \"环境水箱\" : \"贴身水箱\";",
     "    return ch ? \"热水箱\" : \"冷水箱\";"),
]


def compile_run(src_text, test=None):
    test = test or TEST
    d = tempfile.mkdtemp(prefix="tcs_uimut_")
    c = os.path.join(d, "ui_model.c")
    with open(c, "w", encoding="utf-8", newline="\n") as f:
        f.write(src_text)
    bat = os.path.join(d, "run.bat")
    inc = [PROJ / "App" / "tcs", PROJ / "App" / "proto", PROJ / "App" / "comm",
           PROJ / "App" / "lvgl_ui", PROJ / "Core" / "Inc"]
    cmd = ("cl /nologo /W4 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST /DTCS_PROFILE=1 "
           + " ".join('/I"%s"' % p for p in inc)
           + ' "%s" "%s" /Fe:t.exe' % (test, c))
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("@echo off\ncall \"%s\" >nul 2>&1\ncd /d \"%s\"\n%s\nexit /b %%ERRORLEVEL%%\n"
                % (VARS64, d, cmd))
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, errors="replace",
                        timeout=300)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    rp = subprocess.run([os.path.join(d, "t.exe")], capture_output=True, text=True,
                        errors="replace", timeout=120, cwd=d)
    return True, rp.stdout + rp.stderr, rp.returncode


def fails_of(out):
    """测试打印的每个失败项：CHECK 的"名称 (line N)"与 STREQ 的"名称 (line N): 得到 …"都算"""
    return [x.strip() for x in re.findall(r"^FAIL: (.+)$", out, flags=re.M)]


def main():
    cur = SRC.read_text(encoding="utf-8")
    ok, out, rc = compile_run(cur)
    m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
    if not ok or rc != 0:
        print("[current] NOT GREEN (compile_ok=%s rc=%s)" % (ok, rc))
        print(out[-1500:])
        return 1
    print("[current] PASS=%s FAIL=%s" % (m.group(1), m.group(2)))

    bad = 0
    for entry in MUTATIONS:
        name, a, b = entry[0], entry[1], entry[2]
        test = entry[3] if len(entry) > 3 else TEST       # S 线 i3：可选的第 4 个元素指定用例文件
        n = cur.count(a)
        if n != 1:
            print("[mut] %-44s SKIP: 原文出现 %d 次（变异表过期）" % (name, n))
            bad += 1
            continue
        ok, out, rc = compile_run(cur.replace(a, b), test)
        if ok and rc != 0:
            fl = fails_of(out)
            print("[mut] %-44s CAUGHT by %d checks, e.g. %s" % (name, len(fl), fl[0] if fl else "?"))
        elif ok:
            print("[mut] %-44s SURVIVED —— 没有任何用例抓到" % name)
            bad += 1
        else:
            print("[mut] %-44s COMPILE FAIL" % name)
            bad += 1
    print("mutation_ui_model: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
