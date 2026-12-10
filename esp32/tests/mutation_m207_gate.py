#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_m207_gate.py — TEC 禁开闸（m207_core.c 的 M207_TEC_GATE 段）的判别性验证：变异必须被单测抓红

WP-ZONE 验收（2026-12-10）。用户不在现场、全程不许 TEC 出力的测试全靠这道闸，所以闸自己的每一条
防线都要有"改坏就红"的证明：
  - m207_tec(ch, 1) 与 raw 帧里的 TCSW=<非 0> 被丢弃并计数；
  - "关"与其它参数写照常放行；
  - 上电初始化重新落下、计数清零；
  - raw 判定不分大小写、看穿前导 0。
用例 = tests/test_m207_gate.c，编译时带 /DM207_TEC_GATE_TEST=1（只有它拨得动闸）。
与 mutation_m207_force.py 同款做法；那个脚本编的是 test_m207_force.c、不带这个宏，所以单独成文。

用法（在 esp32/ 根目录）：python tests/mutation_m207_gate.py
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
M207 = os.path.join(ESP, "components", "tcs_m207")
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
TEST = os.path.join(HERE, "test_m207_gate.c")

_TEC_ON = "    if (on && s_tec_gate) { tec_gate_block(ch); return -3; }"
_RAW_ON = "    if (s_tec_gate && raw_opens_tec(cmd)) { tec_gate_block(0); return -3; }"

# 每项：(名称, [(原文, 替换文), ...], 备注)。每段原文必须在 m207_core.c 里恰好出现一次。
MUTATIONS = [
    ("G01 闸不拦 m207_tec 的开", [(_TEC_ON, "    ;")], ""),
    ("G02 闸不拦 raw 帧里的开", [(_RAW_ON, "    ;")], ""),
    ("G03 上电不重新落下闸", [("    s_tec_gate = 1;", "    ;")], ""),
    ("G04 闸把\"关\"也拦了",
     [(_TEC_ON, "    if (s_tec_gate) { tec_gate_block(ch); return -3; }")], ""),
    ("G05 闸拦下但不计数", [("    s_tec_gate_blocked++;\n", "")], ""),
    ("G06 raw 判定认不出小写的 TCSW",
     [("        if ((p[0] | 0x20) != 't' || (p[1] | 0x20) != 'c' || (p[2] | 0x20) != 's' ||",
       "        if (p[0] != 'T' || p[1] != 'C' || p[2] != 'S' ||")], ""),
    ("G07 raw 判定只看有没有数字、不看是不是 0", [("            if (*q != '0') on = 1;", "            ;")], ""),
]


def run_cl(work, src):
    bat = os.path.join(work, "cl_run.bat")
    inc = [os.path.join(ESP, "components", "tcs_m207", "include"),
           os.path.join(ESP, "components", "tcs_tmp117", "include"),
           CORE,
           os.path.join(ESP, "components", "tcs_link", "include"),
           os.path.join(ESP, "components", "tcs_link")]
    srcs = [TEST, src,
            os.path.join(M207, "m207_proto.c"),
            os.path.join(CORE, "control.c"),
            os.path.join(CORE, "control_manual.c"),
            os.path.join(CORE, "pump_policy.c"),
            os.path.join(CORE, "param_registry.c"),
            os.path.join(CORE, "post_pure.c"),
            os.path.join(ESP, "components", "tcs_link", "proto.c")]
    objs = " ".join('"%s"' % s for s in srcs)
    incs = " ".join('/I"%s"' % i for i in inc)
    lines = ["@echo off",
             'call "%s" >nul 2>&1' % VARS64,
             'cd /d "%s"' % work,
             "cl /nologo /W4 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST "
             "/DM207_TEC_GATE_TEST=1 %s %s /Fe:test_gate.exe" % (incs, objs),
             "exit /b %ERRORLEVEL%"]
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True,
                        errors="replace", timeout=300)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    rp = subprocess.run([os.path.join(work, "test_gate.exe")], capture_output=True,
                        text=True, errors="replace", timeout=300, cwd=work)
    return True, rp.stdout + rp.stderr, rp.returncode


def compile_run(text):
    d = tempfile.mkdtemp(prefix="tcs_mg_")
    c = os.path.join(d, "m207_core.c")
    with open(c, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return run_cl(d, c)


def fails_of(out):
    return re.findall(r"^FAIL: (.+?) \(line", out, flags=re.M)


def main():
    cur_path = os.path.join(M207, "m207_core.c")
    with open(cur_path, encoding="utf-8") as f:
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
            print("[mut] %-44s SKIP: 原文出现 %d 次（变异表过期）: %r" % (name, stale[1], stale[0][:50]))
            bad += 1
            continue
        ok, out, rc = compile_run(mutated)
        if ok and rc != 0:
            fl = fails_of(out)
            print("[mut] %-44s CAUGHT by %d checks, e.g. %s" % (name, len(fl), fl[0] if fl else "?"))
        elif ok:
            print("[mut] %-44s SURVIVED —— 没有任何用例抓到%s" % (name, (" (%s)" % note) if note else ""))
            bad += 1
        else:
            print("[mut] %-44s COMPILE FAIL" % name)
            print(out[-800:])
            bad += 1

    print("mutation_m207_gate: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
