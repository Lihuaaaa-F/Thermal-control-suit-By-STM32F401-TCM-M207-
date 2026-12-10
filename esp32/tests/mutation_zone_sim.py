#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_zone_sim.py — 分区体温 / 分区阀纯逻辑（tcs_core/zone_sim.h）的判别性验证：变异必须被单测抓红

WP-ZONE（2026-12-10，老师新要求）。与 mutation_m207_force.py 同款做法，对象是
esp32/components/tcs_core/zone_sim.h（纯逻辑、头文件 inline）：把每条规则逐个改坏，
配 tests/test_zone_sim.c 编译运行，必须失败。有变异存活 = 该路径缺用例。
用例 = tests/test_zone_sim.c（只编这一份；变异过的头文件放在临时目录、排在包含路径最前面）。

用法（在 esp32/ 根目录）：python tests/mutation_zone_sim.py
编译器与 tests/run_m207_tests.sh 相同（MSVC cl + vcvars64）。退出码 0 = 全部按预期。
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
TEST = os.path.join(HERE, "test_zone_sim.c")
HDR = os.path.join(CORE, "zone_sim.h")

_STEP_UP = "    t = (int)z->t[zone] + (up ? ZONE_T_STEP : -ZONE_T_STEP);\n"
_CLAMP_HI = "    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    if ((uint16_t)t == z->t[zone]) return 1;"
_CLAMP_LO = "    if (t < ZONE_T_MIN) t = ZONE_T_MIN;\n    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    if ((uint16_t)t"
_HOT_OPEN = "            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 1);\n            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 0);"
_COLD_OPEN = "            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 1);\n            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 0);"
_TT_LO = "    if (t < ZONE_T_MIN) t = ZONE_T_MIN;\n    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    return (int16_t)t;"
_TT_HI = "    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    return (int16_t)t;"

# 每项：(名称, [(原文, 替换文), ...], 备注)。每段原文必须在 zone_sim.h 里恰好出现一次。
MUTATIONS = [
    ("Z01 加减：减也当成加", [(_STEP_UP, "    t = (int)z->t[zone] + ZONE_T_STEP;\n")], ""),
    ("Z02 加减：不夹上端（能加过 42.0）", [(_CLAMP_HI, "    if ((uint16_t)t == z->t[zone]) return 1;")], ""),
    ("Z03 加减：不夹下端（能减过 30.0）", [(_CLAMP_LO, "    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    if ((uint16_t)t")], ""),
    ("Z04 加减：到端点不报告（屏端会把夹住当成功）",
     [("    if ((uint16_t)t == z->t[zone]) return 1;", "    if ((uint16_t)t == z->t[zone]) return 0;")], ""),
    ("Z05 加减：分区下标不设防", [("    if (!z || !zone_idx_ok(zone) || (up != 0 && up != 1)) return -1;",
                               "    if (!z || (up != 0 && up != 1)) return -1;")], ""),
    ("Z06 加减：方向不设防", [("    if (!z || !zone_idx_ok(zone) || (up != 0 && up != 1)) return -1;",
                             "    if (!z || !zone_idx_ok(zone)) return -1;")], ""),
    ("Z07 步长不是 0.1", [("#define ZONE_T_STEP       1       /* 加减键一步 = 0.1°C = 1 个单位 */",
                          "#define ZONE_T_STEP       2       /* 变异 */")], ""),
    ("Z08 上电：阀不全关", [("    for (i = 0; i < ZONE_N; i++) z->t[i] = ZONE_T_DEFAULT;\n    z->valve = 0;\n}",
                            "    for (i = 0; i < ZONE_N; i++) z->t[i] = ZONE_T_DEFAULT;\n}")], ""),
    ("Z09 回默认：顺手把阀也关了",
     [("static inline void zone_sim_reset(zone_sim_t *z)\n{\n    int i;\n    if (!z) return;\n",
       "static inline void zone_sim_reset(zone_sim_t *z)\n{\n    int i;\n    if (!z) return;\n    z->valve = 0;\n")], ""),
    ("Z10 阀切换：只会开不会关", [("                             (uint8_t)(tcs_valve_get(z->valve, pump, zone) ? 0u : 1u));",
                                 "                             1u);")], ""),
    ("Z11 阀切换：泵不设防", [("    if (!z || !zone_pump_ok(pump) || !zone_idx_ok(zone)) return -1;",
                             "    if (!z || !zone_idx_ok(zone)) return -1;")], ""),
    ("Z12 阀切换：分区不设防", [("    if (!z || !zone_pump_ok(pump) || !zone_idx_ok(zone)) return -1;",
                               "    if (!z || !zone_pump_ok(pump)) return -1;")], ""),
    ("Z13 全关：没关", [("    if (z) z->valve = 0;\n}", "    (void)z;\n}")], ""),
    ("Z14 有阀开：两路都看泵1 的那 4 位", [("    return (uint8_t)(tcs_valve_any(z->valve, pump) ? 1u : 0u);",
                                         "    return (uint8_t)(tcs_valve_any(z->valve, 1) ? 1u : 0u);")], ""),
    ("Z15 有阀开：泵不合法也照读", [("    if (!z || !zone_pump_ok(pump)) return 0;\n    return (uint8_t)(tcs_valve_any",
                                   "    if (!z) return 0;\n    return (uint8_t)(tcs_valve_any")], ""),
    ("Z16 自动：太热的边界写成 ≥（刚好 +1.5 就开冷阀）",
     [("        if ((int)z->t[i] > (int)tgt + ZONE_HOT_DT) {", "        if ((int)z->t[i] >= (int)tgt + ZONE_HOT_DT) {")], ""),
    ("Z17 自动：太冷的边界写成 ≤（刚好 −1.0 就开热阀）",
     [("        } else if ((int)z->t[i] < (int)tgt - ZONE_COLD_DT) {", "        } else if ((int)z->t[i] <= (int)tgt - ZONE_COLD_DT) {")], ""),
    ("Z18 自动：太热时只开冷阀、不关热阀", [(_HOT_OPEN, "            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 1);")], ""),
    ("Z19 自动：太冷时只开热阀、不关冷阀", [(_COLD_OPEN, "            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 1);")], ""),
    ("Z20 自动：太热 / 太冷开的是同一边的阀", [(_HOT_OPEN, "            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 1);\n            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 0);")], ""),
    ("Z21 自动：中间带不保持（把两个阀都关掉）",
     [("        /* 中间：保持——两个阀都不动 */",
       "        else { v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 0); v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 0); }")], ""),
    ("Z22 自动：只判分区 0", [("    for (i = 0; i < ZONE_N; i++) {\n        tgt = target[i];", "    for (i = 0; i < 1; i++) {\n        tgt = target[i];")], ""),
    ("Z23 自动：目标不夹下限", [("        if (tgt < ZONE_T_MIN) tgt = ZONE_T_MIN;\n        if (tgt > ZONE_T_MAX) tgt = ZONE_T_MAX;\n        if ((int)z->t[i] >",
                               "        if (tgt > ZONE_T_MAX) tgt = ZONE_T_MAX;\n        if ((int)z->t[i] >")], ""),
    ("Z24 自动：目标不夹上限", [("        if (tgt > ZONE_T_MAX) tgt = ZONE_T_MAX;\n        if ((int)z->t[i] >",
                               "        if ((int)z->t[i] >")], ""),
    ("Z25 自动：返回值里冷热报反", [("    if (tcs_valve_any(v, ZONE_PUMP_COLD)) want |= 1u;", "    if (tcs_valve_any(v, ZONE_PUMP_COLD)) want |= 2u;")], ""),
    ("Z26 自动：空目标不设防", [("    if (!z || !target) return 0;\n    v = z->valve;", "    if (!z) return 0;\n    v = z->valve;")], ""),
    ("Z27 热阈值不是 +1.5", [("#define ZONE_HOT_DT       15      /* 实际 > 目标 + 1.5°C → 冷阀开、热阀关 */",
                             "#define ZONE_HOT_DT       16      /* 变异 */")], ""),
    ("Z28 冷阈值不是 −1.0", [("#define ZONE_COLD_DT      10      /* 实际 < 目标 − 1.0°C → 热阀开、冷阀关 */",
                             "#define ZONE_COLD_DT      11      /* 变异 */")], ""),
    ("Z29 换算：目标直接截尾不四舍五入", [("    t = lroundf(target_c * (float)ZONE_TENTHS);", "    t = (long)(target_c * (float)ZONE_TENTHS);")], ""),
    ("Z30 换算：目标不夹下限", [(_TT_LO, "    if (t > ZONE_T_MAX) t = ZONE_T_MAX;\n    return (int16_t)t;")], ""),
    ("Z31 换算：目标不夹上限", [(_TT_HI, "    return (int16_t)t;")], ""),
    ("Z32 换算：NaN 不设防", [("    if (!(target_c == target_c)) target_c = 0.0f;\n", "")],
     "等价（平台相关）：本机 lroundf(NaN) 回 LONG_MIN，被下面的夹限压成下限，结果与设防后相同；ARM 上不保证，设防保留"),
    ("Z33 标志：不说体温是模拟值", [("    return (uint8_t)TCS_ZFLAG_SIM;", "    return 0;")], ""),
    ("Z34 体温：十分之一度换算写错", [("    return (float)t_tenths / (float)ZONE_TENTHS;", "    return (float)t_tenths * (float)ZONE_TENTHS;")], ""),
    # ---- 两路 TEC 同向（2026-12-10 晚，用户："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：
    #      zone_sim_phase 把规则摆完的阀收成同一个方向。规则本体 zone_sim_auto 的变异（Z16–Z28）不变 ----
    ("Z35 相位：冷阀开着也不进制冷（回待机，两路都不开）",
     [("    if (tcs_valve_any(z->valve, ZONE_PUMP_COLD)) {\n        z->valve = (uint8_t)(z->valve & 0x0Fu);",
       "    if (0) {\n        z->valve = (uint8_t)(z->valve & 0x0Fu);")], ""),
    ("Z36 相位：制冷时不关热阀（两路又能一冷一热）",
     [("        z->valve = (uint8_t)(z->valve & 0x0Fu);", "        ;")], ""),
    ("Z37 相位：制冷时关掉的是冷阀",
     [("        z->valve = (uint8_t)(z->valve & 0x0Fu);", "        z->valve = (uint8_t)(z->valve & 0xF0u);")], ""),
    ("Z38 相位：热阀优先于冷阀（冷热都要时去制热）",
     [("    if (tcs_valve_any(z->valve, ZONE_PUMP_COLD)) {\n"
       "        z->valve = (uint8_t)(z->valve & 0x0Fu);   /* 制冷相位：热阀（bit4-7）全关 */\n"
       "        return ZONE_PHASE_COOL;\n"
       "    }\n"
       "    if (tcs_valve_any(z->valve, ZONE_PUMP_HOT)) return ZONE_PHASE_HEAT;",
       "    if (tcs_valve_any(z->valve, ZONE_PUMP_HOT)) {\n"
       "        z->valve = (uint8_t)(z->valve & 0xF0u);   /* 制热相位：冷阀（bit0-3）全关 */\n"
       "        return ZONE_PHASE_HEAT;\n"
       "    }\n"
       "    if (tcs_valve_any(z->valve, ZONE_PUMP_COLD)) return ZONE_PHASE_COOL;")], ""),
    ("Z39 相位：只有热阀开着也回待机（要热的区永远等不到）",
     [("    if (tcs_valve_any(z->valve, ZONE_PUMP_HOT)) return ZONE_PHASE_HEAT;", "    ;")], ""),
    ("Z40 相位：空指针不设防", [("    if (!z) return ZONE_PHASE_IDLE;\n", "")], ""),
]


def run_cl(work):
    bat = os.path.join(work, "cl_run.bat")
    inc = [work,
           os.path.join(ESP, "components", "tcs_m207", "include"),
           os.path.join(ESP, "components", "tcs_tmp117", "include"),
           CORE,
           os.path.join(ESP, "components", "tcs_link", "include"),
           os.path.join(ESP, "components", "tcs_link")]
    incs = " ".join('/I"%s"' % i for i in inc)
    lines = ["@echo off",
             'call "%s" >nul 2>&1' % VARS64,
             'cd /d "%s"' % work,
             "cl /nologo /W4 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST %s \"%s\" /Fe:test_zone.exe"
             % (incs, TEST),
             "exit /b %ERRORLEVEL%"]
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True,
                        errors="replace", timeout=300)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    rp = subprocess.run([os.path.join(work, "test_zone.exe")], capture_output=True,
                        text=True, errors="replace", timeout=300, cwd=work)
    return True, rp.stdout + rp.stderr, rp.returncode


def compile_run(text):
    d = tempfile.mkdtemp(prefix="tcs_zm_")
    with open(os.path.join(d, "zone_sim.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return run_cl(d)


def fails_of(out):
    return re.findall(r"^FAIL: (.+?) \(line", out, flags=re.M)


def main():
    for s in (sys.stdout, sys.stderr):
        s.reconfigure(encoding="utf-8", errors="replace")
    with open(HDR, encoding="utf-8") as f:
        cur = f.read().replace("\r\n", "\n")
    bad = 0
    ok, out, rc = compile_run(cur)
    m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
    if not ok or rc != 0:
        print("[current] NOT GREEN (compile_ok=%s rc=%s)" % (ok, rc))
        print(out[-2000:])
        return 1
    print("[current] PASS=%s FAIL=%s" % (m.group(1), m.group(2)))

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
            print("[mut] %-52s SKIP: 原文出现 %d 次（变异表过期）: %r" % (name, stale[1], stale[0][:50]))
            bad += 1
            continue
        ok, out, rc = compile_run(mutated)
        equivalent = note.startswith("等价")
        if ok and rc != 0:
            fl = fails_of(out)
            print("[mut] %-52s CAUGHT by %d checks, e.g. %s" % (name, len(fl), fl[0] if fl else "?"))
        elif ok:
            if equivalent:
                print("[mut] %-52s survives as expected (%s)" % (name, note))
            else:
                print("[mut] %-52s SURVIVED —— 没有任何用例抓到" % name)
                bad += 1
        else:
            print("[mut] %-52s COMPILE FAIL" % name)
            print(out[-800:])
            bad += 1

    print("mutation_zone_sim: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
