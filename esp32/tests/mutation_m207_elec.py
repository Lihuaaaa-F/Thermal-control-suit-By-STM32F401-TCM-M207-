#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_m207_elec.py — M207 电学量轮询修复（2026-12-10）的判别性验证：变异必须被单测抓红

用户反馈"M207 返回 TEC 的数据经常未知"。真机桥日志坐实根因：TC2:TCACTCUR 在输出关着时约 15~25% 的
应答是 -0.001，原来按坏值丢掉 → 该值停更一个轮转周期 → 过陈旧判据画"功率未知"。修复的五条防线：
  - 0 附近的负电流按 0 收下（更负的仍是坏值）；
  - 没应答的那一条原样重问一次、只一次；迟到 / 成功的应答把重问取消；
  - 连续没应答退避 30s 再试，不再永久停发；模块回码拒绝才停发；
  - 坏值应答算"模块应了"，不累计失败、不退避；
  - 陈旧判据 10s。
用例 = tests/test_m207_elec.c。与 mutation_m207_gate.py 同款做法；这里多支持一种变异：改头文件
（m207_service.h 的陈旧判据）——改过的头文件放进临时目录、排在 include 路径最前。

用法（在 esp32/ 根目录）：python tests/mutation_m207_elec.py
编译器与 tests/run_m207_tests.sh 相同（MSVC cl + vcvars64）。退出码 0 = 全部按预期。
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ESP = os.path.dirname(HERE)
CORE = os.path.join(ESP, "components", "tcs_core")
M207 = os.path.join(ESP, "components", "tcs_m207")
M207INC = os.path.join(M207, "include")
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
TEST = os.path.join(HERE, "test_m207_elec.c")

CORE_C = "m207_core.c"
CORE_H = "m207_service.h"

_CLAMP = "    if (is_cur && v < 0.0f && v >= -M207_ELEC_I_ZERO_A) v = 0.0f;"
_REQ_RETRY = "    if (s_elec_retry == 0u) s_elec_retry = 1u;"
_REJ_ONLY = '    if (strcmp(why, "rejected") == 0) {'
_BACKOFF = "        s_elec_next_tick = s_tick + M207_ELEC_BACKOFF_TICKS;"
_BADVAL = "            if (s_elec_wait) m207_elec_bad_value();"

# 每项：(名称, [(文件, 原文, 替换文), ...], 备注)。每段原文必须在指定文件里恰好出现一次。
MUTATIONS = [
    ("E01 0 附近的负电流仍按坏值丢", [(CORE_C, _CLAMP, "    ;")], "用例 5 / 9"),
    ("E02 负电流一概按 0 收（坏值也收）",
     [(CORE_C, _CLAMP, "    if (is_cur && v < 0.0f) v = 0.0f;")], "用例 5"),
    ("E03 没应答不重问", [(CORE_C, _REQ_RETRY, "    ;")], "用例 10"),
    ("E04 重问没拿到还接着重问（在一条上打转）",
     [(CORE_C, "        s_elec_retry = 2u;", "        s_elec_retry = 1u;")], "用例 10"),
    ("E05 成功的应答不取消排下的重问",
     [(CORE_C, "        s_elec_fail = 0;\n        s_elec_retry = 0;\n        return;",
       "        s_elec_fail = 0;\n        return;")], "用例 10"),
    ("E06 没应答 3 次又回到永久停发", [(CORE_C, _REJ_ONLY, "    if (1) {")], "用例 4"),
    ("E07 模块回码拒绝也不停发", [(CORE_C, _REJ_ONLY, "    if (0) {")], "用例 3"),
    ("E08 连续没应答不退避", [(CORE_C, _BACKOFF, "        ;")], "用例 4"),
    ("E09 退避期没等满", [(CORE_C, _BACKOFF, "        s_elec_next_tick = s_tick + 200u;")], "用例 4"),
    ("E10 坏值应答仍等超时、记失败", [(CORE_C, _BADVAL, "            ;")], "用例 5"),
    ("E11 陈旧判据退回 5s", [(CORE_H, "#define M207_ELEC_STALE_MS   10000u", "#define M207_ELEC_STALE_MS    5000u")],
     "用例 6 / 10"),
    ("E12 陈旧判据放宽到永不过期", [(CORE_H, "#define M207_ELEC_STALE_MS   10000u", "#define M207_ELEC_STALE_MS   0xFFFFFFFFu")],
     "用例 6"),
]


def run_cl(work, src, inc_first):
    bat = os.path.join(work, "cl_run.bat")
    inc = [inc_first, M207INC,
           os.path.join(ESP, "components", "tcs_tmp117", "include"),
           CORE,
           os.path.join(ESP, "components", "tcs_link", "include"),
           os.path.join(ESP, "components", "tcs_link"),
           os.path.join(ESP, "components", "tcs_web", "include"),
           os.path.join(CORE, "include")]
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
             "cl /nologo /W3 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST "
             "%s %s /Fe:test_elec.exe" % (incs, objs),
             "exit /b %ERRORLEVEL%"]
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True,
                        errors="replace", timeout=300)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    rp = subprocess.run([os.path.join(work, "test_elec.exe")], capture_output=True,
                        text=True, errors="replace", timeout=300, cwd=work)
    return True, rp.stdout + rp.stderr, rp.returncode


def read(rel):
    with open(os.path.join(M207, rel) if rel.endswith(".c") else os.path.join(M207INC, rel),
              encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n")


def compile_run(core_text, header_text):
    d = tempfile.mkdtemp(prefix="tcs_me_")
    try:
        c = os.path.join(d, "m207_core.c")
        with open(c, "w", encoding="utf-8", newline="\n") as f:
            f.write(core_text)
        inc = M207INC
        if header_text is not None:
            inc = os.path.join(d, "include")
            os.mkdir(inc)
            with open(os.path.join(inc, CORE_H), "w", encoding="utf-8", newline="\n") as f:
                f.write(header_text)
        return run_cl(d, c, inc)
    finally:
        shutil.rmtree(d, ignore_errors=True)


def fails_of(out):
    return re.findall(r"^FAIL: (.+?) \(line", out, flags=re.M)


def main():
    cur = {CORE_C: read(CORE_C), CORE_H: read(CORE_H)}
    ok, out, rc = compile_run(cur[CORE_C], None)
    m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
    if not ok or rc != 0:
        print("[current] NOT GREEN (compile_ok=%s rc=%s)" % (ok, rc))
        print(out[-2000:])
        return 1
    print("[current] PASS=%s FAIL=%s" % (m.group(1), m.group(2)))

    bad = 0
    for name, edits, note in MUTATIONS:
        texts = dict(cur)
        stale = None
        for rel, a, b in edits:
            n = texts[rel].count(a)
            if n != 1:
                stale = (rel, a, n)
                break
            texts[rel] = texts[rel].replace(a, b)
        if stale:
            print("[mut] %-44s SKIP: %s 里原文出现 %d 次（变异表过期）: %r" % (name, stale[0], stale[2], stale[1][:50]))
            bad += 1
            continue
        ok, out, rc = compile_run(texts[CORE_C], texts[CORE_H] if texts[CORE_H] != cur[CORE_H] else None)
        if ok and rc != 0:
            fl = fails_of(out)
            print("[mut] %-44s CAUGHT by %d checks, e.g. %s" % (name, len(fl), fl[0] if fl else "?"))
        elif ok:
            print("[mut] %-44s SURVIVED —— 没有任何用例抓到（应被%s抓到）" % (name, note))
            bad += 1
        else:
            print("[mut] %-44s COMPILE FAIL" % name)
            print(out[-800:])
            bad += 1

    print("mutation_m207_elec: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
