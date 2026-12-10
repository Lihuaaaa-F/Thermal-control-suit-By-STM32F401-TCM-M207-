#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mutation_pump_policy.py — 水泵延停规则（pump_policy.c + control.c 的 pumps_force_on）的判别性验证：变异必须被单测抓红

用户 2026-12-10："为什么急停恢复之后泵默认都是打开的？这个逻辑不对，没有 TEC 工作的时候泵不应该自己打开啊"。
原规则只看"上一拍泵在转而这一拍 TEC 没开"就起算 30s 延停，于是安全态强制开之后、手动"开"切回"自动"都会再转 30s。
新规则：延停只从 TEC 由开变关的那一步起算、计真实时间（强开 / 强关 / 安全态期间照走）。
两份用例：tests/test_pump_pure.c（策略本体）与 tests/test_control_esp32.c（接线：急停 / 重申 / 解除）。
变异被其中任何一份抓到即算 CAUGHT。与 mutation_m207_elec.py 同款做法（支持改多个源文件）。

用法（在 esp32/ 根目录）：python tests/mutation_pump_policy.py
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
LINK = os.path.join(ESP, "components", "tcs_link")
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"

POLICY = "pump_policy.c"
CONTROL = "control.c"

_EDGE = "    } else if (p->tec_prev) {"
_EXPDONE = "    } else if (p->lag_active && (uint32_t)(now_ms - p->lag_since_ms) >= PUMP_RUNON_MS) {"
_FORCE = "        s_pump[i].out = 1;\n        out_pump_ch((uint8_t)(i + 1), 1);"

# 每项：(名称, [(文件, 原文, 替换文), ...], 备注)。每段原文必须在指定文件里恰好出现一次。
MUTATIONS = [
    ("P01 只要“泵在转而 TEC 没开”就起算延停（改坏前的老规则）",
     [(POLICY, _EDGE, "    } else if (p->out) {")], "急停恢复后泵又转 30s"),
    ("P02 延停窗永不结束（TEC 关后泵一直转）",
     [(POLICY, _EXPDONE, "    } else if (0) {")], ""),
    ("P03 不记上一拍的 tec_on（永远看不到 TEC 由开变关）",
     [(POLICY, "    p->tec_prev = tec_on;", "    ;")], "TEC 关后没有延停"),
    ("P04 TEC 由开变关也不起算延停", [(POLICY, _EDGE, "    } else if (0) {")], ""),
    ("P05 自动档不看延停窗", [(POLICY, "        out = (uint8_t)(tec_on || p->lag_active);", "        out = tec_on;")], ""),
    ("P06 安全态不强制开泵（按规则走）",
     [(POLICY, "        /* 安全态优先级最高：两泵强制运行，手动模式不生效。*/\n        out = 1;",
       "        /* 安全态优先级最高：两泵强制运行，手动模式不生效。*/\n        out = (uint8_t)(tec_on || p->lag_active);")], ""),
    ("P07 安全态期间把延停计时清掉（急停切断了 TEC，解除后余下的一段不转了）",
     [(POLICY, "    p->tec_prev = tec_on;",
       "    p->tec_prev = tec_on;\n    if (safety_on) { p->lag_active = 0; p->lag_since_ms = 0; }")], ""),
    ("P08 pumps_force_on 把延停计时清掉（500ms 重申一次，计时永远走不完）",
     [(CONTROL, _FORCE,
       "        s_pump[i].out = 1;\n        s_pump[i].lag_active = 0;\n        s_pump[i].lag_since_ms = 0;\n"
       "        out_pump_ch((uint8_t)(i + 1), 1);")], ""),
]


def run_cl(work, policy, control, test, exe):
    bat = os.path.join(work, "cl_run.bat")
    inc = [os.path.join(ESP, "components", "tcs_m207", "include"),
           os.path.join(ESP, "components", "tcs_tmp117", "include"),
           os.path.join(ESP, "components", "tcs_fan", "include"),
           CORE,
           os.path.join(LINK, "include"),
           LINK,
           os.path.join(ESP, "components", "tcs_web", "include"),
           os.path.join(CORE, "include")]
    srcs = [test, policy, control,
            os.path.join(CORE, "control_manual.c"),
            os.path.join(CORE, "param_registry.c"),
            os.path.join(CORE, "post_pure.c"),
            os.path.join(LINK, "proto.c")]
    objs = " ".join('"%s"' % s for s in srcs)
    incs = " ".join('/I"%s"' % i for i in inc)
    lines = ["@echo off",
             'call "%s" >nul 2>&1' % VARS64,
             'cd /d "%s"' % work,
             "cl /nologo /W3 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST %s %s /Fe:%s"
             % (incs, objs, exe),
             "exit /b %ERRORLEVEL%"]
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True,
                        errors="replace", timeout=300)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr, -1
    rp = subprocess.run([os.path.join(work, exe)], capture_output=True,
                        text=True, errors="replace", timeout=300, cwd=work)
    return True, rp.stdout + rp.stderr, rp.returncode


def read(rel):
    with open(os.path.join(CORE, rel), encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n")


def write(d, rel, text):
    p = os.path.join(d, rel)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return p


def compile_run(texts):
    """两份用例各编一次、跑一次。返回 [(ok, out, rc), ...]。"""
    d = tempfile.mkdtemp(prefix="tcs_mp_")
    try:
        pol = write(d, POLICY, texts[POLICY])
        ctl = write(d, CONTROL, texts[CONTROL])
        return [run_cl(d, pol, ctl, os.path.join(HERE, t), e)
                for t, e in (("test_pump_pure.c", "test_pp.exe"), ("test_control_esp32.c", "test_pc.exe"))]
    finally:
        shutil.rmtree(d, ignore_errors=True)


def fails_of(out):
    return re.findall(r"^FAIL: (.+?)(?: \(line \d+\))?\s*$", out, flags=re.M)


def main():
    cur = {POLICY: read(POLICY), CONTROL: read(CONTROL)}
    res = compile_run(cur)
    for r, name in zip(res, ("test_pump_pure", "test_control_esp32")):
        ok, out, rc = r
        m = re.search(r"PASS=(\d+) FAIL=(\d+)", out)
        if not ok or rc != 0:
            print("[current] %s NOT GREEN (compile_ok=%s rc=%s)" % (name, ok, rc))
            print(out[-2000:])
            return 1
        print("[current] %s PASS=%s FAIL=%s" % (name, m.group(1), m.group(2)))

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
            print("[mut] %-48s SKIP: %s 里原文出现 %d 次（变异表过期）: %r" % (name, stale[0], stale[2], stale[1][:50]))
            bad += 1
            continue
        res = compile_run(texts)
        caught = []
        for r, tname in zip(res, ("pumppure", "control")):
            ok, out, rc = r
            if not ok:
                print("[mut] %-48s COMPILE FAIL (%s)" % (name, tname))
                print(out[-800:])
                bad += 1
                caught = None
                break
            if rc != 0:
                fl = fails_of(out)
                caught.append("%s: %d 条，如 %s" % (tname, len(fl), fl[0] if fl else "?"))
        if caught is None:
            continue
        if caught:
            print("[mut] %-48s CAUGHT by %s%s" % (name, "；".join(caught), ("（%s）" % note) if note else ""))
        else:
            print("[mut] %-48s SURVIVED —— 两份用例都没抓到%s" % (name, (" (%s)" % note) if note else ""))
            bad += 1

    print("mutation_pump_policy: %s" % ("ALL AS EXPECTED" if not bad else "HAS PROBLEMS (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
