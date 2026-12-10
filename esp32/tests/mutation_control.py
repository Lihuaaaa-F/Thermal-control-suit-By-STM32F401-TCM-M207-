#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_control.py — control.c 判别性验证：旧实现 + 变异必须被单测抓红

两种证明，缺一不可：
  1. 旧实现：把**U 线基线版本**的 control.c 配上现在的 tests/test_control_esp32.c 编译运行，
     新增的 W2 用例必须有足够多条失败（否则测试没有判别力，旧代码照样过 = 假绿）。
     基线固定是 d061041（U 线开工前的最后一个提交）——它是这批 W2 用例的对照物，
     以后不会随分支前进而变；要对照别的版本用 --old 指定路径。
  2. 变异：对现行 control.c 逐个施加"改坏一处"的变异（见 MUTATIONS），每个变异
     都必须让单测变红。没被抓住 = 该路径缺用例，或者这处代码与另一道防线等价。
     等价的必须在表里以"等价"开头注明理由，并且配一个"把等价的几道防线一起删掉"的
     变异（D 开头），后者必须被抓住——否则"等价"只是没测到的托词。

用法（在 esp32/ 根目录）：python tests/mutation_control.py [--old <旧 control.c 路径>]
编译器与 tests/run_m207_tests.sh 相同（MSVC cl + vcvars64）。
退出码 0 = 全部按预期（旧实现红、每个非等价变异红、原版绿）。

WP-ZONE（2026-12-10，老师新要求）之后的两处变化：
  - 自动模式的判据换成"分区模拟体温 → 冷热阀 → 冷源 / 热源两路"。规则本体在 zone_sim.h
    （tests/mutation_zone_sim.py）；这里新增 ZC 段，专改 control.c 里的接线（用例 ZA-1…ZA-9）。
  - 体温读数的卡死判据停用：原先围着它的 M33 / M38 / M42 / M75 / M78 / M79 / M80 随判据退役，
    反向变异 M83 守住"不许加回来"（用例 K1 / K2 / K9 / K9b：体温冻住也不进 SAFE）。
  - "旧实现必须红"多一个对照物 ZONE_BASELINE（WP-ZONE 之前的最后一个提交）。
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ESP = os.path.dirname(HERE)
CORE = os.path.join(ESP, "components", "tcs_core")
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
TEST = os.path.join(HERE, "test_control_esp32.c")
BASELINE = "d061041"
ZONE_BASELINE = "2499370"     # WP-ZONE 之前的最后一个提交：ZA 接线用例与"体温冻住不判"反向用例的对照物

_A = "if (!g_tcs.m207_online || g_tcs.m207_sensor_open\n"
_B = "            || (s_safety_latch & (uint8_t)~SAFETY_BIT_BODY_LOST)) {"
_SAFE_CHECK = _A + _B                      # SAFE 期间逐拍检查（三条件）
_RESTORE = "if (s_restore_tec2_ok && s_exit_by_recover) out_tec_sw(2, s_tec2_before_safe);"
# pump_tick 的两行调用（tec_on = 该路 TEC 在转 或 该路有阀开；"安全态强制、用户动过的那一路除外"的判据在
# pump_tick_ch 里、TTL 处理之后算）
_PUMP_TICK = ("    pump_tick_ch(1, now, (uint8_t)(g_tcs.tec1_on || control_zone_any(ZONE_PUMP_COLD)), safety);\n"
              "    pump_tick_ch(2, now, (uint8_t)(g_tcs.tec2_on || control_zone_any(ZONE_PUMP_HOT)), safety);")
_PUMP_TICK_TEC = ("    pump_tick_ch(1, now, (uint8_t)g_tcs.tec1_on, safety);\n"
                  "    pump_tick_ch(2, now, (uint8_t)g_tcs.tec2_on, safety);")
_PUMP_TICK_SWAP = ("    pump_tick_ch(1, now, (uint8_t)(g_tcs.tec1_on || control_zone_any(ZONE_PUMP_HOT)), safety);\n"
                   "    pump_tick_ch(2, now, (uint8_t)(g_tcs.tec2_on || control_zone_any(ZONE_PUMP_COLD)), safety);")
_PUMP_STEP = ("    uint8_t want = pump_ch_step(&s_pump[i], now, tec_on, (uint8_t)(safety && !s_pump_user[i]));\n"
              "    out_pump_ch(ch, want);")
_PUMP_STEP_NOUNSER = ("    uint8_t want = pump_ch_step(&s_pump[i], now, tec_on, safety);\n"
                      "    out_pump_ch(ch, want);")
_PUMP_TTL_CLEAR = "        s_pump_user[i] = 0;                    /* 回自动 = 交还给规则（安全态里就是重新强制运行）*/\n"

# 每项：(名称, [(原文, 替换文), ...], 备注)。每段原文必须在 control.c 里恰好出现一次。
# 备注以"等价"开头 = 预期存活（与别的防御等价），否则必须被单测抓红。
MUTATIONS = [
    # 2026-12-10（WP-UCON，用户要求"手动模式下所有情况都能手动控制风扇与泵"）：安全态里用户动过的风扇 / 泵以用户
    # 为准，所以 leave_safe / enter_safe / 急停入口的原文都变了——M01 / M05 / M07 / M10 重锚，新增 UC 段。
    ("M01 手动模式退出 SAFE 风扇一律关",
     [("        out_fan(s_fan_manual_valid ? s_fan_manual_on\n"
       "                                   : (uint8_t)((s_auto_before_safe && !auto_now) ? 0u : s_fan_before_safe));",
       "        out_fan(0);")], ""),
    ("M02 退出 SAFE 不复原 TEC2",
     [(_RESTORE, ";")], ""),
    ("M03 模块掉线不作废 TEC2 复原",
     [(_SAFE_CHECK, "if (g_tcs.m207_sensor_open\n" + _B)], ""),
    ("M04 重申间隔跟节拍变密",
     [("(uint32_t)(now_ms - s_safe_assert_ms) >= CTRL_SAFE_REASSERT_MS) {",
       "(uint32_t)(now_ms - s_safe_assert_ms) >= 100u) {")], ""),
    ("M05 急停不再区分自动被切手动",
     [("(s_auto_before_safe && !auto_now) ? 0u : s_fan_before_safe));",
       "(0 && !auto_now) ? 0u : s_fan_before_safe));")], ""),
    ("M06 不记忆故障前模式",
     [("s_auto_before_safe = (uint8_t)(g_tcs.mode != 0);", "s_auto_before_safe = 1;")], ""),
    ("M07 每次重申都重记故障前输出",
     [("    if (s_state != CTRL_SAFE) {\n        safe_remember_outputs();\n        safe_forget_manual();\n    }\n    safe_outputs();",
       "    safe_remember_outputs();\n    if (s_state != CTRL_SAFE) {\n        safe_forget_manual();\n    }\n    safe_outputs();")], ""),
    ("M08 退出后不强制当拍评估",
     [("    s_last_eval = now_ms - CTRL_EVAL_MS;      /* 让评估节拍闸放行：当拍就评估 */\n    goto_state(CTRL_IDLE);",
       "    goto_state(CTRL_IDLE);")], ""),
    ("M09 上电首拍不重申",
     [("        s_safe_assert_ms = now_ms - CTRL_SAFE_REASSERT_MS;",
       "        s_safe_assert_ms = now_ms;")], ""),
    ("M10 急停不记忆故障前输出（直接进 SAFE）",
     [("    if (s_state != CTRL_SAFE) {\n        safe_remember_outputs();\n        safe_forget_manual();               /* 进入沿",
       "    if (s_state != CTRL_SAFE) {\n        safe_forget_manual();               /* 进入沿")], ""),
    # ---- UC 段（2026-12-10）：安全态 / 联动期间"用户动过的以用户为准"的每一道 ----
    ("UC01 急停进入沿不清掉先前的手动设定（急停前风扇关着 → 急停后风扇不开）",
     [("        safe_forget_manual();               /* 进入沿：急停的这一拍风扇和两泵按安全侧先开（2026-12-10）*/\n", "")], ""),
    ("UC02 enter_safe 进入沿不清掉先前的手动设定",
     [("    if (s_state != CTRL_SAFE) {\n        safe_remember_outputs();\n        safe_forget_manual();\n    }\n    safe_outputs();",
       "    if (s_state != CTRL_SAFE) {\n        safe_remember_outputs();\n    }\n    safe_outputs();")], ""),
    ("UC03 进安全态那一拍风扇不按安全侧开",
     [("    out_fan(s_fan_manual_valid ? s_fan_manual_on : 1u);", "    out_fan(s_fan_manual_valid ? s_fan_manual_on : 0u);")], ""),
    ("UC04 安全态重申把用户关掉的风扇又打开",
     [("    out_fan(s_fan_manual_valid ? s_fan_manual_on : 1u);", "    out_fan(1u);")], ""),
    ("UC05 安全态的强制泵不看用户设定（用户关掉的泵又被打开）",
     [("        if (s_pump_user[i]) continue;             /* 2026-12-10：用户在安全态里动过这一路，以用户为准 */\n", "")], ""),
    ("UC06 安全态里泵的用户设定不生效（策略仍按强制运行走）",
     [(_PUMP_STEP, _PUMP_STEP_NOUNSER)], ""),
    ("UC07 退出安全态不带出用户的风扇设定",
     [("        out_fan(s_fan_manual_valid ? s_fan_manual_on\n"
       "                                   : (uint8_t)((s_auto_before_safe && !auto_now) ? 0u : s_fan_before_safe));",
       "        out_fan((uint8_t)((s_auto_before_safe && !auto_now) ? 0u : s_fan_before_safe));")], ""),
    ("UC08 泵 TTL 到期不交还给规则（用户记号留着，安全态里不再强制运行）",
     [(_PUMP_TTL_CLEAR, "")], ""),
    ("UC11 TTL 到点那一拍的强制判据用了旧记号（强制开晚一拍）",
     [(_PUMP_TTL_CLEAR,
       "        s_pump_user[i] = 2;                    /* 变异：记号先留着 */\n"),
      (_PUMP_STEP,
       "    uint8_t want = pump_ch_step(&s_pump[i], now, tec_on, (uint8_t)(safety && !s_pump_user[i]));\n"
       "    if (s_pump_user[i] == 2u) s_pump_user[i] = 0;\n"
       "    out_pump_ch(ch, want);")], ""),
    ("UC09 手动模式下风扇切换在安全态又被拒（回到修前）",
     [("        && (cmd == TCS_CMD_TEC1_ON || cmd == TCS_CMD_TEC1_OFF\n",
       "        && (cmd == TCS_CMD_FAN_TOGGLE || cmd == TCS_CMD_TEC1_ON || cmd == TCS_CMD_TEC1_OFF\n")], ""),
    ("UC10 泵命令在安全态又被拒（回到修前）",
     [("            || cmd == TCS_CMD_TEC2_ON || cmd == TCS_CMD_TEC2_OFF)) {",
       "            || cmd == TCS_CMD_TEC2_ON || cmd == TCS_CMD_TEC2_OFF || cmd == TCS_CMD_P1_OFF\n"
       "            || cmd == TCS_CMD_P2_OFF || cmd == TCS_CMD_P1_ON || cmd == TCS_CMD_P2_ON)) {")], ""),
    ("M11 自动模式退出 SAFE 复原故障前风扇（P1-1 回归）",
     [("        out_fan(0);                 /* 风扇归状态机管：先归零，本函数末尾当拍评估 */",
       "        out_fan(s_fan_before_safe);")],
      "等价：leave_safe 末尾必调 auto_evaluate（M12 钉住），评估拍当拍把风扇同步成规则的结果——先归零与先复原故障前的选择都被它盖掉；两道一起删见 D03"),
    ("M12 自动模式退出 SAFE 不当拍评估",
     [("    if (auto_now) auto_evaluate(now_ms);", "    ;")], ""),
    ("M13 人工确认退出也复原 TEC2（P1-3）",
     [(_RESTORE, "if (s_restore_tec2_ok) out_tec_sw(2, s_tec2_before_safe);")], ""),
    ("M14 TEC2 复原恒为开",
     [(_RESTORE, "if (s_restore_tec2_ok && s_exit_by_recover) out_tec_sw(2, 1);")], ""),
    ("M15 TEC2 故障前值采样恒为开",
     [("s_tec2_before_safe = g_tcs.tec2_on;", "s_tec2_before_safe = 1;")], ""),
    ("M16 SAFE 期间探头断线不作废 TEC2 复原",
     [(_SAFE_CHECK, "if (!g_tcs.m207_online\n" + _B)], ""),
    ("M17 自愈时间 2000ms 改 1900ms",
     [("#define COMM_AUTO_RECOVER_MS   2000u", "#define COMM_AUTO_RECOVER_MS   1900u")], ""),
    ("M18 自愈时间 2000ms 改 2100ms",
     [("#define COMM_AUTO_RECOVER_MS   2000u", "#define COMM_AUTO_RECOVER_MS   2100u")], ""),
    ("M19 毫秒换算回到 32 位截断（P1-2）",
     [("return (uint32_t)((uint64_t)us / 1000u);",
       "return (uint32_t)((int32_t)us / 1000);")], ""),
    # ---- 2026-11-24 网页复核后补：命令来源、锁存期间禁切自动 ----
    ("M23 急停/超温锁存期间可以切自动（绕过'复位后单独启动'）",
     [("    if (id == PARAM_ID_MODE && v != 0.0f\n"
       "        && (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP))) return -2;",
       "    if (0) return -2;")], ""),
    ("M24 通信类锁存也拦着不让切自动（过严）",
     [("        && (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP))) return -2;",
       "        && s_safety_latch) return -2;")], ""),
    ("M25 网页切模式一律记成'控制台'",
     [("    case TCS_CMD_MODE_AUTO:     rv = param_set(PARAM_ID_MODE, 1.0f, src); return rv < 0 ? rv : 0;",
       "    case TCS_CMD_MODE_AUTO:     rv = param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_CONSOLE); return rv < 0 ? rv : 0;")], ""),
    ("M26 急停强制切手动一律记成'控制台'",
     [("    case TCS_CMD_ESTOP:         tcs_emergency_stop_src(src); return 0;",
       "    case TCS_CMD_ESTOP:         tcs_emergency_stop_src(PARAM_SRC_CONSOLE); return 0;")], ""),
    # ---- 以下三处各有两道防线，单删一处与另一处等价；D01 把两道一起删，必须被抓住 ----
    ("M20 置位时统一作废 TEC2 复原资格",
     [("    if (bit & (uint8_t)~SAFETY_BIT_BODY_LOST) s_restore_tec2_ok = 0;", "    ;")],
     "等价：SAFE 期间的逐拍检查（M21 的那段）还会作废；两道一起删见 D01"),
    ("M21 SAFE 期间逐拍检查不再看\"别的锁存位\"",
     [(_SAFE_CHECK, "if (!g_tcs.m207_online || g_tcs.m207_sensor_open) {")],
     "等价：safety_trip 置位时已统一作废（M20 的那段）；两道一起删见 D01"),
    ("M22 急停路径不再显式作废 TEC2 复原",
     [("    s_restore_tec2_ok = 0;                  /* 急停不复原 TEC（safety_trip 已作废，这里再写一次表明意图）*/\n", "")],
     "等价：tcs_emergency_stop 先调 safety_trip(ESTOP)，那里已作废"),
    ("D01 置位不作废 + 逐拍检查不看别的锁存位（两道防线一起删）",
     [("    if (bit & (uint8_t)~SAFETY_BIT_BODY_LOST) s_restore_tec2_ok = 0;", "    ;"),
      (_SAFE_CHECK, "if (!g_tcs.m207_online || g_tcs.m207_sensor_open) {")], ""),
    # ---- 2026-11-25 S 线：未布防时体温源不计入"解除急停 / 退出 SAFE"（真机发现：交付固件上急停解除不了）----
    ("M27 未布防时解除急停仍要求体温源恢复（回到修前的口径）",
     [("    need = (uint8_t)(commissioned() ? SAFETY_SENSOR_MASK\n"
       "                                    : (SAFETY_SENSOR_MASK & (uint8_t)~SAFETY_BIT_BODY_LOST));",
       "    need = (uint8_t)SAFETY_SENSOR_MASK;")], ""),
    ("M28 未布防时退出 SAFE 仍要求体温源恢复",
     [("    if (commissioned() && !g_tcs.body_sensor_ok) return 0;",
       "    if (!g_tcs.body_sensor_ok) return 0;")], ""),
    ("M29 已布防时解除急停不再要求体温源",
     [("    need = (uint8_t)(commissioned() ? SAFETY_SENSOR_MASK\n"
       "                                    : (SAFETY_SENSOR_MASK & (uint8_t)~SAFETY_BIT_BODY_LOST));",
       "    need = (uint8_t)(!commissioned() ? SAFETY_SENSOR_MASK\n"
       "                                    : (SAFETY_SENSOR_MASK & (uint8_t)~SAFETY_BIT_BODY_LOST));")], ""),
    ("M30 退出 SAFE 时的布防判断写反（未布防才要求体温源）",
     [("    if (commissioned() && !g_tcs.body_sensor_ok) return 0;",
       "    if (!commissioned() && !g_tcs.body_sensor_ok) return 0;")], ""),
    # ---- 2026-11-25 S 线 e3a：读数卡死 → SAFE（M09-F-09 / X04-F-06）。用例 K1–K17 在 test_control_esp32.c ----
    ("M31 卡死窗口无限长（永远判不出卡死）",
     [("#define CTRL_STUCK_WINDOW_MS    30000u", "#define CTRL_STUCK_WINDOW_MS    0xFFFFFFFFu")], ""),
    ("M32 卡死窗口 30000ms 改 30100ms",
     [("#define CTRL_STUCK_WINDOW_MS    30000u", "#define CTRL_STUCK_WINDOW_MS    30100u")], ""),
# ---- WP-ZONE（2026-12-10）：体温那一路的卡死判据停用（自动模式不再读真实体温，模拟体温是常数）。
#      原先围着它的 M33 / M38 / M42 / M75 / M78 / M79 / M80 随判据退役（改的都是已经不存在的支路）；
#      反向变异 M83 守住"不许加回来"，用例是 test_control_esp32.c 的 K1 / K2 / K9 / K9b。----
    ("M83 体温卡死判据恢复（WP-ZONE 回退：自动模式 TEC 开着 + 体温冻满 30 秒又进 SAFE）",
     [("        if (tc1_stuck || tc2_stuck) {\n            tcs_alarm_raise(ALM_SENSOR_OPEN);",
       "        if (g_tcs.mode != 0u && (s_state == CTRL_HEAT || s_state == CTRL_COOL)\n"
       "            && stuck_is(&s_stuck_body, now_ms, s_tec_on_since[s_state == CTRL_COOL ? 0u : 1u])) tc1_stuck = 1;\n"
       "        if (tc1_stuck || tc2_stuck) {\n            tcs_alarm_raise(ALM_SENSOR_OPEN);")], ""),
    ("M34 水温卡死不看 TEC 是否开着",
     [("        tc1_stuck  = (uint8_t)(s_tec_cmd_on[0] && stuck_is(&s_stuck_tc1, now_ms, s_tec_on_since[0]));",
       "        tc1_stuck  = (uint8_t)(m207_src_ok && stuck_is(&s_stuck_tc1, now_ms, now_ms - CTRL_STUCK_WINDOW_MS));")], ""),
    ("M51 卡死判据读模块回显（晚到的“关”回显会掩盖卡死；X03-F-08）",
     # S 线 i3：回显改成独立字段后，"读回显"就是把命令意图换成 control_tec_act()（K18 同时喂两处，
     # 所以读旧混用字段也照样会被抓）
     [("        tc1_stuck  = (uint8_t)(s_tec_cmd_on[0] && stuck_is(&s_stuck_tc1, now_ms, s_tec_on_since[0]));",
       "        tc1_stuck  = (uint8_t)(control_tec_act(1) && stuck_is(&s_stuck_tc1, now_ms, s_tec_on_since[0]));")], ""),
    ("M35 卡死窗口不把 TEC 开沿算在内（读数冻够了立刻判）",
     [("    if (!c->last_change || stuck_live(c, now_ms) || !on_since) return 0;",
       "    if (!c->last_change || stuck_live(c, now_ms)) return 0;"),
      ("    return (uint8_t)((uint32_t)(now_ms - on_since) >= CTRL_STUCK_WINDOW_MS);",
       "    (void)on_since; return 1;")], ""),
    ("M36 源不健康期间不清卡死样本（陈旧读数被当成卡死）",
     [("        c->last_change = 0;", "        ;")], ""),
    ("M37 STUCK 自愈不看读数是否恢复变化（还冻着也 2s 自清）",
     [("                          | (stuck_recovered(now_ms, stuck_chn) ? SAFETY_BIT_STUCK : 0u));",
       "                          | SAFETY_BIT_STUCK);")], ""),
    # （M38 随体温卡死判据退役：涉事通道的 bit0 不再置位，"ack 不清借来的体温报警位"没有可判别的用例；
    #   水温那一路的同一条保护由 M77 守住。）
    ("M39 ack 不看读数是否恢复变化就清 STUCK",
     [("        safety_set_ok(SAFETY_BIT_STUCK, stuck_recovered(s_poll_now_ms, stuck_chn));",
       "        safety_set_ok(SAFETY_BIT_STUCK, 1);")], ""),
    ("M40 STUCK 位落盘",
     [("#define SAFETY_PERSIST_MASK     ((uint8_t)~SAFETY_BIT_STUCK)",
       "#define SAFETY_PERSIST_MASK     (0xFFu)")], ""),
    ("M41 上电不丢弃存储里留着的 STUCK 位",
     [("        s_safety_latch = (uint8_t)(lat & SAFETY_PERSIST_MASK);",
       "        s_safety_latch = lat;")], ""),
    # （M42 随体温卡死判据退役，见上面的说明。）
    # ---- 2026-11-25 S 线 e3a：SAFE 到得了执行器（P1-09）。用例 P9-1…P9-7 在 test_control_esp32.c ----
    ("M43 SAFE 的关断不走安全关断通道（回到只占普通队列）",
     [("    if (force && s_ops.tec_force) s_ops.tec_force(ch, on);",
       "    if (0 && force && s_ops.tec_force) s_ops.tec_force(ch, on);")], ""),
    ("M44 cmd 11 的停机不走安全关断通道",
     [("        out_tec_sw_ex(1, 0, 1);", "        out_tec_sw_ex(1, 0, 0);"),
      ("        out_tec_sw_ex(2, 0, 1);", "        out_tec_sw_ex(2, 0, 0);")], ""),
    ("M45 普通的“开”也走安全关断通道（通道不再只留给“关”）",
     [("static void out_tec_sw(uint8_t ch, uint8_t on) { out_tec_sw_ex(ch, on, 0); }",
       "static void out_tec_sw(uint8_t ch, uint8_t on) { out_tec_sw_ex(ch, on, 1); }")], ""),
    ("M46 模块离线时开关状态仍显示“已知”",
     [("    return (uint8_t)(g_tcs.m207_online ? 0x03u : 0x00u);", "    return 0x03u;")], ""),
    # ---- 2026-11-26 r7f（独立复核 R7-02，P1）：急停"模式 = 手动"与急停锁存一起落盘、上电再兜一次。
    #      用例 R7-02a…e 在 test_control_esp32.c ----
    ("M57 上电读到急停锁存不把模式置回手动（回到修前：重启带回自动模式）",
     [("    if (s_safety_latch & SAFETY_BIT_ESTOP) estop_boot_force_manual();", "    ;")], ""),
    ("M58 上电置回手动之后不立刻落盘（等 2 秒防抖）",
     [("    (void)param_persist_now();                  /* r7f R7-02 ① */", "    ;")], ""),
    ("M59 急停路径里模式 = 手动不同步落盘（回到只置脏）",
     [("    (void)param_persist_now();                  /* r7f R7-02 ② */", "    ;")], ""),
    # ---- 2026-11-26 r7f（独立复核 R7-08 / R7-11，P1）：TC2 那一路的水温参与超温硬切断与卡死判据。
    #      用例 K22 / K23 在 test_control_esp32.c；服务层那一半（旁路关断）在 test_m207_core.c ----
    ("M60 TC2 超温不锁存（回到只看 tc1_act）",
     [("    } else if (g_tcs.tc2_act > ALM_OVERTEMP_HARD_C) {   /* r7f R7-08：TC2 那一路的水温同样硬切断 */",
       "    } else if (0) {")], ""),
    ("M61 退出 SAFE / 自愈的超温判据只看 TC1",
     [("    if (water_overtemp()) return 0;         /* r7f R7-08：两路水温都算（原来看 tc1_act）*/",
       "    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) return 0;")],
     "等价：TC2 超温本身会锁存 OVERTEMP（M60 那道），锁存没清之前到不了这个退出判据；"),
    ("D02 超温的三道显式判据全按 TC1 算（退出 / ack / 报警位清除；防线一起删）",
     [("    if (water_overtemp()) return 0;         /* r7f R7-08：两路水温都算（原来看 tc1_act）*/",
       "    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) return 0;"),
      ("    safety_set_ok(SAFETY_BIT_OVERTEMP, (uint8_t)!water_overtemp());   /* r7f R7-08：两路水温 */",
       "    safety_set_ok(SAFETY_BIT_OVERTEMP, (uint8_t)(g_tcs.tc1_act <= ALM_OVERTEMP_HARD_C));"),
      ("    if (!(lat & SAFETY_BIT_OVERTEMP) && !water_overtemp())   /* r7f R7-08：两路水温 */",
        "    if (!(lat & SAFETY_BIT_OVERTEMP) && g_tcs.tc1_act <= ALM_OVERTEMP_HARD_C)")], ""),
    ("D03 自动模式退出 SAFE 先复原故障前的风扇 + 评估拍不下发风扇（两道一起删：风扇从此不跟规则）",
      [("        out_fan(0);                 /* 风扇归状态机管：先归零，本函数末尾当拍评估 */",
        "        out_fan(s_fan_before_safe);"),
       ("    if (fan != (uint8_t)(g_tcs.fan_on ? 1u : 0u)) out_fan(fan);", "    (void)fan;")], ""),
    # ---- 2026-11-26 r7f（独立复核 R7-04，P2）：卡死判据的 30 秒起步盲窗 + 体温遮住水温。
    #      用例 K9b / K9c / K24 在 test_control_esp32.c ----
    ("M66 TEC 开沿不预判「读数早就冻住」（回到 30 秒起步盲窗）",
     [("    if (!c->last_change || !on_since) return 0;", "    if (1) return 0;")],
     "等价：R9-03 起预冻判据的收益被 30 秒确认窗吸收——预冻成立时挂起 30 秒才判，撤掉预冻则"
     "走 stuck_is 的 30 秒宽限，两条路径都在开沿 +30 秒判（K9c 的 29.9 s / 30.0 s 两条断言"
     "在变异前后一模一样）。预冻路径本身由 M82 钉住。"),
    # ---- 2026-11-26 r8f（独立复核 R8-01 / R8-02，P2）。用例 K25 / K24（K24b 是对照）在
#      test_control_esp32.c。R8-02 的修法撤掉了 r7f R7-04 的 tc1_pre 支路（它用 30 秒短窗口把稳态水温
#      也拖进涉事通道），原来的 M67 / M68 没有锚点了。
#      （M78 / M79 / M80 随体温卡死判据退役，WP-ZONE 2026-12-10：它们改的都是"体温先判出来时"的支路；
#        R9-02 的"锁存期间复查水温长窗口"一段随之从 control.c 删除——STUCK 只可能由水温自己判出来，
#        涉事通道在 trip 那一拍就已经记全。）----
    ("M77 ack 清借来的报警位只认 TC1（TC2-only 卡死时屏上“没有原因”）",
     [("!(stuck_chn & (2u | 4u))", "!(stuck_chn & 2u)")], ""),
("M81 只含 STUCK 的锁存也落盘（R9-04 回退：ack+重锁每对 2 次 NVS 写，STUCK 写进去的值从没变过）",
     [("    if (changed && (bit & SAFETY_PERSIST_MASK)) {", "    if (changed) {"),
      ("    if (drop && view_changed) safety_persist_now();", "    if (drop) safety_persist_now();")], ""),
    ("M82 水温预冻回到'开沿当拍'判卡死（R9-03 回退：热稳态 10 分钟不动就报探头断线）",
     [("                               || (stuck_water_prefrozen(0u, &s_stuck_tc1, now_ms)\n"
       "                                   && stuck_water_is(&s_stuck_tc1, now_ms)));",
       "                               || (s_tec_cmd_on[0]\n"
       "                                   && stuck_prefrozen(&s_stuck_tc1, now_ms, s_tec_on_since[0], CTRL_STUCK_WATER_WINDOW_MS)));")], ""),
    ("M62 ack 的超温判据只看 TC1",
     [("    safety_set_ok(SAFETY_BIT_OVERTEMP, (uint8_t)!water_overtemp());   /* r7f R7-08：两路水温 */",
       "    safety_set_ok(SAFETY_BIT_OVERTEMP, (uint8_t)(g_tcs.tc1_act <= ALM_OVERTEMP_HARD_C));")], ""),
("M63 TC2 卡死判据不参与（回到只判 TC1）",
     [("        if (tc1_stuck || tc2_stuck) {", "        if (tc1_stuck) {")], ""),
    # M64 / M65：TC2 卡死时既不进涉事通道，也不出可见报警（R9-02 的"锁存期间复查"一段已随体温卡死判据
    # 退役从 control.c 删除，这两条回到只改 trip 那一处。）
("M64 TC2 卡死不进涉事通道（自愈 / 确认不等它恢复变化）",
     [("            s_stuck_chn |= (uint8_t)((tc1_stuck ? 2u : 0u) | (tc2_stuck ? 4u : 0u));",
       "            s_stuck_chn |= (uint8_t)(tc1_stuck ? 2u : 0u);")], ""),
("M65 TC2 卡死不报水路的报警位（屏上说不清为什么停在 SAFE）",
     [("            tcs_alarm_raise(ALM_SENSOR_OPEN);           /* 两路水温共用借来的这一位 */",
       "            if (tc1_stuck) tcs_alarm_raise(ALM_SENSOR_OPEN);   /* 变异：TC2 那一路不报 */")], ""),
    # ---- 2026-11-26 S 线 e3a（X06-F-03）：把 5 条 P0 安全路径的修复回退成修前写法，必须被抓住 ----
    ("M47 超温只报警不锁存（回到 P0-01 修前）",
     [("    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) {\n        tcs_alarm_raise(ALM_OVERTEMP);\n        safety_trip(SAFETY_BIT_OVERTEMP);",
       "    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) {\n        tcs_alarm_raise(ALM_OVERTEMP);")], ""),
    ("M48 锁存不拦在途的“开”（P0-04 门控）",
     [("    if (on && s_safety_latch) on = 0;", "    ;")], ""),
    ("M49 上电丢弃持久化的锁存（复位即解除安全态）",
     [("        s_safety_latch = (uint8_t)(lat & SAFETY_PERSIST_MASK);", "        s_safety_latch = 0;")], ""),
    ("M50 超温门控受布防影响",
     [("    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) {",
       "    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C && commissioned()) {")], ""),
    # ---- 2026-11-26：水温卡死窗口由 30 秒改为 10 分钟（真机 F2：健康读数逐位不变 30–53 秒是常事）。
    #      用例 K6 / K17 / K18 在 test_control_esp32.c；手动模式下的 M13 在 test_control_manual.c。
    ("M52 水温卡死窗口等同体温的 30 秒（健康读数会被误判）",
     [("#define CTRL_STUCK_WATER_WINDOW_MS 600000u", "#define CTRL_STUCK_WATER_WINDOW_MS 30000u")], ""),
    ("M53 水温卡死窗口无限长（水温冻结永远判不出）",
     [("#define CTRL_STUCK_WATER_WINDOW_MS 600000u", "#define CTRL_STUCK_WATER_WINDOW_MS 0xFFFFFFFFu")], ""),
    ("M54 水温的长窗口不生效（30 秒一成立就判）",
     [("        tc1_stuck  = (uint8_t)(tc1_stuck && stuck_water_is(&s_stuck_tc1, now_ms));",
       "        ;")], ""),
    # ---- 2026-11-26 S 线 i3（P1-09 的另一半）：模块离线时关断也要一直敲安全关断通道。
    #      服务侧的 m207_tec_force 靠这每 500ms 的一次保持"有关断还没送到"，复联第一帧才补得上。
    #      执行器那一侧的用例与变异在 tests/test_m207_force.c / tests/mutation_m207_force.py。
    ("M55 模块离线时锁存不再重申关断（离线期不重试，复联后关断补不上）",
     [("        if (s_state != CTRL_SAFE || (uint32_t)(now_ms - s_safe_assert_ms) >= CTRL_SAFE_REASSERT_MS) {",
       "        if (s_state != CTRL_SAFE || (g_tcs.m207_online && (uint32_t)(now_ms - s_safe_assert_ms) >= CTRL_SAFE_REASSERT_MS)) {")], ""),
    # ---- 2026-11-26 S 线 i3（P1-09 收口）：快照里的模块回显必须是独立的量。用例 K19 在 test_control_esp32.c ----
    ("M56 模块回显回去读命令与回显混用的字段（控制一下命令，回显就跟着变）",
     [("uint8_t control_tec_act(uint8_t ch) { return (ch == 2) ? s_tec_act_on[1] : s_tec_act_on[0]; }",
       "uint8_t control_tec_act(uint8_t ch) { return (ch == 2) ? (g_tcs.tec2_on ? 1u : 0u) : (g_tcs.tec1_on ? 1u : 0u); }")], ""),
    # ---- 2026-11-26 S 线 i3（M09-F-09 的注入档口径）：注入源在生效的那一路不判卡死。用例 K22 在
    #      test_control_esp32.c；执行器那一侧的注入实现（water 命令 / m207_sim_water）在 SIM 档。
    ("M74 水温注入在生效也照判卡死（恒定水温的台架流程被自己打断）",
     [("        if (tc1_stuck  && stuck_src_injected(2u)) tc1_stuck  = 0;", "        ;")], ""),
    # （M75 随体温卡死判据退役，见上面的说明；注入档里体温注入不再需要豁免——它本来就不判。）
    ("M76 豁免恒成立（交付档也豁免：真实读数冻结判不出来）",
     [("    uint8_t r = (uint8_t)((s_ops.stuck_exempt && s_ops.stuck_exempt(ch)) ? 1u : 0u);",
       "    uint8_t r = 1u;")], ""),
    # ---- WP-ZONE（2026-12-10，老师新要求）：分区规则接进控制回路的接线。规则本体在 zone_sim.h
    #      （tests/mutation_zone_sim.py）；这里改坏的是 control.c 里的接线，用例 ZA-1…ZA-9 在
    #      test_control_esp32.c。----
    # 2026-12-10 晚（用户："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：两路同向、按相位开。
    # ZC02–ZC04 / ZC21–ZC24 按新代码重写（原文已不存在）；相位本体 zone_sim_phase 的变异在 mutation_zone_sim.py。
    ("ZC01 自动规则不跑（阀不摆、两路都不开）",
     [("    (void)zone_sim_auto(&s_zone, tgt);\n    phase = zone_sim_phase(&s_zone);",
       "    phase = zone_sim_phase(&s_zone);")], ""),
    ("ZC01b 相位只看阀、不把阀收成同向（冷热阀能同时开着）",
     [("    phase = zone_sim_phase(&s_zone);",
       "    phase = (uint8_t)(zone_sim_any(&s_zone, 1) ? ZONE_PHASE_COOL : "
       "zone_sim_any(&s_zone, 2) ? ZONE_PHASE_HEAT : ZONE_PHASE_IDLE);")], ""),
    ("ZC02 第二路不跟相位（TEC2 永远不开）",
     [("    auto_channel(0, need, target);\n    auto_channel(1, need, target);",
       "    auto_channel(0, need, target);\n    auto_channel(1, 0, target);")], ""),
    ("ZC03 相位目标写反（制热相位写 15.0、制冷相位写 45.0）",
     [("    target = (phase == ZONE_PHASE_HEAT) ? TEC_HEAT_TARGET_C : TEC_COOL_TARGET_C;",
       "    target = (phase == ZONE_PHASE_HEAT) ? TEC_COOL_TARGET_C : TEC_HEAT_TARGET_C;")], ""),
    ("ZC04 换向不先关（带着输出从制冷直接换制热，目标也不重写）",
     [("        if (s_auto_phase != ZONE_PHASE_IDLE) auto_stop_both();", "        ;")], ""),
    ("ZC04b 相位不记（状态与快照方向永远按制冷报）",
     [("        s_auto_phase = phase;", "        ;")], ""),
    ("ZC05 目标不每拍从参数表现取（永远用默认 36.5）",
     [("    for (i = 0; i < ZONE_N; i++) tgt[i] = zone_target_tenths(param_get(PARAM_ID_ZONE_TGT(i)));",
       "    for (i = 0; i < ZONE_N; i++) tgt[i] = ZONE_T_DEFAULT;")], ""),
    ("ZC06 进 / 退自动与退出安全态的收尾不关 TEC（auto_release）",
     [("        if (tec_is_on((uint8_t)i)) out_tec_sw((uint8_t)(i + 1u), 0);\n    }\n    s_auto_phase = ZONE_PHASE_IDLE;",
       "    }\n    s_auto_phase = ZONE_PHASE_IDLE;")], ""),
    ("ZC06b 相位换向 / 回待机时两路不关（auto_stop_both 只清记账；2026-12-10 两路同向）",
     [("        if (tec_is_on((uint8_t)i)) out_tec_sw((uint8_t)(i + 1u), 0);\n    }\n}\n\n/* 一路的开。",
       "    }\n}\n\n/* 一路的开。")], ""),
    ("ZC07 进 / 退自动的收尾不关风扇",
     [("    if (g_tcs.fan_on) out_fan(0);\n    s_last_eval = s_poll_now_ms - CTRL_EVAL_MS;",
       "    s_last_eval = s_poll_now_ms - CTRL_EVAL_MS;")], ""),
    ("ZC08 评估拍不下发风扇（风扇不跟自动输出走）",
     [("    if (fan != (uint8_t)(g_tcs.fan_on ? 1u : 0u)) out_fan(fan);", "    (void)fan;")], ""),
    ("ZC09 自动输出期间每拍重申风扇删掉（别处关了要等下一个评估拍）",
     [("    if (!g_tcs.fan_on && g_tcs.mode != 0 && (s_auto_on[0] || s_auto_on[1])) out_fan(1);", "    ;")], ""),
    ("ZC10 自动模式不再拒绝切风扇",
     [("        if (g_tcs.mode != 0) return -2;\n        control_manual_fan(g_tcs.fan_on ? 0 : 1); return 0;",
       "        control_manual_fan(g_tcs.fan_on ? 0 : 1); return 0;")], ""),
    ("ZC11 急停 / 超温的安全态不全关阀",
     [("    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) {\n        ZONE_LOCK();\n        zone_sim_valves_close(&s_zone);",
       "    if (0) {\n        ZONE_LOCK();\n        zone_sim_valves_close(&s_zone);")], ""),
    ("ZC12 通信类安全态也关阀（过严：自愈后规则要重新开阀、泵要重新起）",
     [("    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) {\n        ZONE_LOCK();\n        zone_sim_valves_close(&s_zone);",
       "    if (s_safety_latch) {\n        ZONE_LOCK();\n        zone_sim_valves_close(&s_zone);")], ""),
    ("ZC13 急停 / 超温锁存期间切阀不拒绝",
     [("    if (g_tcs.mode != 0u) return -2;\n    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) return -2;",
       "    if (g_tcs.mode != 0u) return -2;")], ""),
    ("ZC14 自动模式下切阀不拒绝（阀不归规则）",
     [("    if (g_tcs.mode != 0u) return -2;\n    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) return -2;",
       "    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) return -2;")], ""),
    ("ZC15 泵的自动只看 TEC、不看阀",
     [(_PUMP_TICK, _PUMP_TICK_TEC)], ""),
    ("ZC16 两路泵看的是对方那一路的阀",
     [(_PUMP_TICK, _PUMP_TICK_SWAP)], ""),
    ("ZC17 阀命令的泵号算反（28..31 落到泵 2、32..35 落到泵 1）",
     [("            return control_zone_valve_toggle(cmd >= TCS_CMD_V5_TOGGLE ? 2 : 1,",
       "            return control_zone_valve_toggle(cmd >= TCS_CMD_V5_TOGGLE ? 1 : 2,")], ""),
    ("ZC18 分区加减命令的区号写死成分区 1",
     [("            return control_zone_step((cmd - TCS_CMD_ZONE1_DOWN) & 3, cmd >= TCS_CMD_ZONE1_UP);",
       "            return control_zone_step(0, cmd >= TCS_CMD_ZONE1_UP);")], ""),
    ("ZC19 到范围端点不报告（屏 / 网页把夹住当成功）",
     [("    rv = zone_sim_step(&s_zone, zone, up);\n    ZONE_UNLOCK();\n    return rv;",
       "    (void)zone_sim_step(&s_zone, zone, up);\n    ZONE_UNLOCK();\n    return 0;")], ""),
    ("ZC20 上电不回默认（分区体温与阀留着上一次的）",
     [("    zone_sim_init(&s_zone);", "    ;")], ""),
    ("ZC21 快照方向：相位报反（制冷的报制热、制热的报制冷）",
     [("        if (s_auto_on[ch - 1u]) return (s_auto_phase == ZONE_PHASE_HEAT) ? TEC_DIR_HEAT : TEC_DIR_COOL;", "        if (s_auto_on[ch - 1u]) return (s_auto_phase == ZONE_PHASE_HEAT) ? TEC_DIR_COOL : TEC_DIR_HEAT;")], ""),
    ("ZC22 快照方向：制热相位也报制冷",
     [("        if (s_auto_on[ch - 1u]) return (s_auto_phase == ZONE_PHASE_HEAT) ? TEC_DIR_HEAT : TEC_DIR_COOL;", "        if (s_auto_on[ch - 1u]) return TEC_DIR_COOL;")], ""),
    ("ZC23 快照方向：自动模式的方向整段不报（规则开的通道被当成网页旧命令）",
     [("        if (s_auto_on[ch - 1u]) return (s_auto_phase == ZONE_PHASE_HEAT) ? TEC_DIR_HEAT : TEC_DIR_COOL;", "        ;")], ""),
    ("ZC24 制热相位的状态不报 HEAT",
     [("    return (s_auto_phase == ZONE_PHASE_HEAT) ? CTRL_HEAT : CTRL_COOL;", "    return CTRL_COOL;")], ""),
    ("ZC24b 两路都关时状态不回 IDLE",
     [("    if (!s_auto_on[0] && !s_auto_on[1]) return CTRL_IDLE;", "    ;")], ""),
    ("ZC25 评估节拍闸失效（每 100ms 都评估）",
     [("    if (now_ms - s_last_eval < CTRL_EVAL_MS) return;", "    if (0) return;")], ""),
    ("ZC26 没有有效体温样本时自动照常出力（M06-F-06 联锁去掉）",
     [("    if (!g_tcs.body_sensor_ok) {\n        auto_release();", "    if (0) {\n        auto_release();")], ""),
    ("ZC27 退回手动时不收自动输出",
     [("        if (s_auto_engaged) {\n            s_auto_engaged = 0;\n            auto_release();\n        }",
       "        s_auto_engaged = 0;")], ""),
    ("ZC28 要开的那一路不看目标有没有被受理",
     [("        if (out_tec_temp(ch, target_c) == 0) {", "        if (1) {")], ""),
    ("ZC29 相位回待机时不关两路（auto_stop_both 的调用只在换向时有，回待机时没有）",
     [("        if (s_auto_phase != ZONE_PHASE_IDLE) auto_stop_both();",
       "        if (s_auto_phase != ZONE_PHASE_IDLE && phase != ZONE_PHASE_IDLE) auto_stop_both();")], ""),
    ("ZC30 通道被别处关了仍算'规则开着'（不重开）",
     [("    if (s_auto_on[i] && !tec_is_on(i)) s_auto_on[i] = 0;", "    ;")], ""),
]



def run_cl(work, control_c):
    """用 cl 编译并运行单测；返回 (编译成功, 运行输出, 运行返回码)"""
    bat = os.path.join(work, "cl_run.bat")
    inc = [os.path.join(ESP, "components", "tcs_m207", "include"),
           os.path.join(ESP, "components", "tcs_tmp117", "include"),
           CORE,
           os.path.join(ESP, "components", "tcs_link", "include"),
           os.path.join(ESP, "components", "tcs_link")]
    srcs = [TEST, control_c,
            os.path.join(CORE, "param_registry.c"),
            os.path.join(CORE, "control_manual.c"),   # m1（模式页）：control.c 调用它
            os.path.join(CORE, "pump_policy.c"),      # WP-PUMP：control.c 调用它
            os.path.join(CORE, "post_pure.c"),
            os.path.join(ESP, "components", "tcs_link", "proto.c")]
    objs = " ".join('"%s"' % s for s in srcs)
    incs = " ".join('/I"%s"' % i for i in inc)
    lines = ["@echo off",
             'call "%s" >nul 2>&1' % VARS64,
             'cd /d "%s"' % work,
             "cl /nologo /W4 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST %s %s /Fe:test_ctl.exe"
             % (incs, objs),
             "exit /b %ERRORLEVEL%"]
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True,
                        errors="replace", timeout=300)
    log = os.path.join(work, "cl.log")
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        f.write(cp.stdout + cp.stderr)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    # cl 把 .obj/exe 放在当前目录；运行
    rp = subprocess.run([os.path.join(work, "test_ctl.exe")], capture_output=True,
                        text=True, errors="replace", timeout=120, cwd=work)
    return True, rp.stdout + rp.stderr, rp.returncode


def compile_run(control_src_text):
    d = tempfile.mkdtemp(prefix="tcs_mut_")
    c = os.path.join(d, "control.c")
    with open(c, "w", encoding="utf-8", newline="\n") as f:
        f.write(control_src_text)
    return run_cl(d, c)


# 旧实现里没有的新接口：只为链接补上"什么都不改"的桩——各自的用例在旧实现上必须是红的。
# 每项 (符号名, 桩代码)；按"旧 control.c 里没有这个符号"逐个补。
# 桩的取值沿用本脚本原先那几条：control_tec_known 恒回"已知"（P9-6 的"离线 = 未知"在旧实现上照样红）、
# control_tec_cmd / control_tec_act 回修前那个与命令混用的字段。
_LINK_STUBS = (
    ("control_ms_from_us",
     "uint32_t control_ms_from_us(int64_t us) { return (uint32_t)((uint64_t)us / 1000u); }\n"),
    ("control_param_check",
     "int control_param_check(uint16_t id, float v) { (void)id; (void)v; return 0; }\n"),
    ("control_apply_cmd_src",
     "int control_apply_cmd_src(uint8_t cmd, uint8_t src) { (void)src; return control_apply_cmd(cmd); }\n"),
    ("tcs_emergency_stop_src",
     "void tcs_emergency_stop_src(uint8_t src) { (void)src; tcs_emergency_stop(); }\n"),
    ("control_tec_known", "uint8_t control_tec_known(void) { return 0x03u; }\n"),
    ("control_tec_cmd",
     "uint8_t control_tec_cmd(uint8_t ch) { (void)ch; return g_tcs.tec1_on; }\n"
     "uint8_t control_tec_act(uint8_t ch) { (void)ch; return g_tcs.tec1_on; }\n"),
    ("control_tec_echo_set",
     "void control_tec_echo_set(uint8_t ch, uint8_t on) {\n"
     "    if (ch == 1) g_tcs.tec1_on = on ? 1u : 0u; else if (ch == 2) g_tcs.tec2_on = on ? 1u : 0u; }\n"),
    ("control_safety_persist", "void control_safety_persist(void) {}\n"),
    ("control_tec_dir", "uint8_t control_tec_dir(uint8_t ch) { (void)ch; return 0; }\n"),
    ("control_pump_mode", "uint8_t control_pump_mode(uint8_t ch) { (void)ch; return 0xFF; }\n"),
    ("control_pump_warn", "uint8_t control_pump_warn(void) { return 0; }\n"),
    ("control_manual_pump",
     "int control_manual_pump(uint8_t ch, uint8_t mode, uint32_t ttl_ms) { (void)ch; (void)mode; (void)ttl_ms; return -1; }\n"),
    # WP-ZONE：分区接口与单测钩子（旧实现没有分区规则，桩一律"拒绝 / 空"）
    ("control_zone_step", "int control_zone_step(int zone, int up) { (void)zone; (void)up; return -1; }\n"),
    ("control_zone_reset", "int control_zone_reset(void) { return -1; }\n"),
    ("control_zone_valve_toggle",
     "int control_zone_valve_toggle(int pump, int zone) { (void)pump; (void)zone; return -1; }\n"),
    ("control_zone_any", "uint8_t control_zone_any(int pump) { (void)pump; return 0; }\n"),
    ("control_zone_view",
     "void control_zone_view(zone_view_t *out) { int i; if (!out) return;\n"
     "    for (i = 0; i < ZONE_N; i++) out->temp_c[i] = 0.0f; out->valve = 0; out->zflags = 0; }\n"),
    ("control_test_zone_set", "void control_test_zone_set(int zone, uint16_t t) { (void)zone; (void)t; }\n"),
    ("control_test_valve_set", "void control_test_valve_set(uint8_t valve) { (void)valve; }\n"),
)


def with_stubs(text):
    """给旧实现补上它没有的新接口（只为链接）。按"符号名后紧跟括号"找，注释里提到的不算。"""
    for sym, code in _LINK_STUBS:
        if not re.search(r"\b%s\s*\(" % re.escape(sym), text):
            text += "\n/* mutation_control.py: 基线没有 %s，为链接补上 */\n%s" % (sym, code)
    return text



def fails_of(out):
    return re.findall(r"^FAIL: (.+?) \(line", out, flags=re.M)


def main():
    cur_path = os.path.join(CORE, "control.c")
    with open(cur_path, encoding="utf-8") as f:
        cur = f.read()

    bad = 0

    # 0) 原版必须绿
    ok, out, rc = compile_run(cur)
    if not ok or rc != 0:
        print("[current] NOT GREEN (compile_ok=%s rc=%s)" % (ok, rc))
        print(out[-2000:])
        return 1
    m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
    print("[current] PASS=%s FAIL=%s" % (m.group(1), m.group(2)))

    # 1) 旧实现必须红，且红在新用例上。两个对照物：
    #    BASELINE（d061041，U 线开工前）—— W2 用例的对照物，以后不随分支前进而变；
    #    ZONE_BASELINE（2499370，WP-ZONE 之前）—— ZA 接线用例与"体温冻住不判"反向用例的对照物。
    #    要对照别的版本用 --old 指定路径（只跑那一个）。
    def old_check(label, text, prefixes, need):
        """text = 旧 control.c；prefixes = 必须变红的用例名前缀；need = 至少几条。返回 0 = 符合预期。"""
        if not text.strip():
            print("[%s] SKIP: 取不到旧实现" % label)
            return 1
        text = with_stubs(text)
        ok, out, rc = compile_run(text)
        if not ok:
            print("[%s] COMPILE FAIL（旧实现缺少新接口？不得如此——测试只用旧接口 + with_stubs 的链接桩）" % label)
            print(out[-1500:])
            return 1
        fl = fails_of(out)
        m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
        hit = [x for x in fl if x.startswith(prefixes)]
        print("[%s] rc=%s PASS=%s FAIL=%s (%s fails: %d)"
              % (label, rc, m and m.group(1), m and m.group(2), "/".join(prefixes), len(hit)))
        for x in fl:
            print("    red: " + x)
        if rc == 0 or len(hit) < need:
            print("[%s] NOT DISCRIMINATING: 旧实现没有被足够多的新用例抓红" % label)
            return 1
        return 0

    def git_show(commit):
        return subprocess.run(["git", "-C", ESP, "show", commit + ":esp32/components/tcs_core/control.c"],
                              capture_output=True, text=True, encoding="utf-8").stdout

    old_arg = None
    if "--old" in sys.argv:
        old_arg = sys.argv[sys.argv.index("--old") + 1]
    if old_arg:
        with open(old_arg, encoding="utf-8") as fh:
            bad += old_check("old impl", fh.read(), ("W2-",), 5)
    else:
        bad += old_check("old impl", git_show(BASELINE), ("W2-",), 5)
        bad += old_check("pre-zone impl", git_show(ZONE_BASELINE), ("ZA-", "K1 ", "K2 "), 10)


    # 2) 变异必须红（注明"等价"的允许存活）
    for name, edits, note in MUTATIONS:
        mutated = cur
        stale = None
        for a, b in edits:
            n = mutated.count(a)
            if n != 1:
                stale = (a, n)
                break
            mutated = mutated.replace(a, b)
        if stale:
            print("[mut] %-44s SKIP: 原文出现 %d 次（变异表过期）: %r" % (name, stale[1], stale[0][:50]))
            bad += 1
            continue
        ok, out, rc = compile_run(mutated)
        verbose = bool(os.environ.get("MUT_VERBOSE"))
        equivalent = note.startswith("等价")
        if ok and rc != 0:
            fl = fails_of(out)
            print("[mut] %-44s CAUGHT by %d checks, e.g. %s" % (name, len(fl), fl[0] if fl else "?"))
            if verbose:
                print(out[-800:])
        elif ok:
            if equivalent:
                print("[mut] %-44s survives as expected (%s)" % (name, note))
            else:
                print("[mut] %-44s SURVIVED —— 没有任何用例抓到" % name)
                bad += 1
        else:
            print("[mut] %-44s COMPILE FAIL" % name)
            print(out[-800:])
            bad += 1

    print("mutation_control: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
