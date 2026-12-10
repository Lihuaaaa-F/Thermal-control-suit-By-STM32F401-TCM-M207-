#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""check_site_tap_guard.py — 现场工具点击禁区的静态门禁（S-G x3；起因 D7 事故）

带的判据（都对 project_tcs/tools/site/*.py 做文本扫描）：
  R1 只有 site_common.py 可以出现 g_tap_inject（唯一的注入实现）。例外是两个"审计"工具，
     它们只是把这个名字当成"交付档里不许存在的符号"来核对（verify_prod_clean.py /
     test_mb_fwcheck.py），不写探针——例外必须列在下方并写明理由。
  R2 执行器矩形表只能有一份：除 site_common.py 外出现 ACTUATOR_RECTS 即红
     （D7 事故的形态就是"某个工具自己带了一份禁区判断"，各写各的）。
  R3 会注入点击的四个工具必须调用 tap_guarded——只删掉禁区调用、留下别的路径，会被这条抓住。
  R4（2026-12-10）放行矩形（PUMP_ALLOW_RECTS / FAN_ALLOW_RECT）也只能有一份：除 site_common.py 外出现即红。
  R5（2026-12-10）放行参数 allow 只许出现在"同时给了屏端判据 manual="的 tap_guarded 调用里
     ——只点名不给判据，等于把"是不是手动版面"交给坐标碰巧对（D7 的教训）；先拼进字典 / 变量再传一样红。
  R6（2026-12-10）tap_guarded 调用不得用 ** 展开（展开进去的实参这条门禁看不见）。

自带判别性自测：python project_tcs/tests/check_site_tap_guard.py --selftest
用法：python project_tcs/tests/check_site_tap_guard.py [--dir <site 目录>]
  --dir 是给"判别性验证"用的：指向改坏/旧的目录跑一遍，门禁必须变红。
"""
import argparse
import io
import re
import sys
from pathlib import Path

DEFAULT_DIR = Path(__file__).resolve().parents[1] / "tools" / "site"

# R1 判据只看"取符号地址 / 写探针"这两种代码上下文——注释与文档里提到钩子名不算
# （例如 tap.py 的说明文字一定会写它；把说明文字也判红只会逼人去删有用的注释）。
R1_PAT = re.compile(r'(?:nm_addr\s*\(\s*["\']g_tap_inject["\'])|(?:pr_write\s*\([^\n]*g_tap_inject)')
# R1 例外（只读审计，不注入）
R1_ALLOW = {
    "site_common.py": "唯一实现：写 g_tap_inject 的代码在这里",
    "verify_prod_clean.py": "把名字当\"交付档禁止出现的符号\"来核对，只读 ELF 符号表",
    "test_mb_fwcheck.py": "同一件事的自测：交付档里找到 g_tap_inject 就是 FAIL",
}
# R2 例外（WP-ZONE，2026-12-09）：只读引用 site_common.ACTUATOR_RECTS 做核对的工具。引用必须是
# "sc.ACTUATOR_RECTS" 这一种写法——出现别的写法（自己定义一份、从别处 import）照样判红。
R2_ALLOW = {
    "ui_rects.py": "把屏上登记出来的可点键与禁区表对上（只读引用，不自带表）",
}
# R3：已知会注入点击的工具，必须经由 tap_guarded
TAP_TOOLS = ("estop_matrix.py", "tune_refresh_check.py", "tap.py", "dlg_timing.py")
# R4（2026-12-10）：放行矩形 / 放行口的名字只许出现在 site_common.py——与 R2 同一个道理，
# 别的工具不得自己带一份"哪里可以点"。
ALLOW_NAMES = ("PUMP_ALLOW_RECTS", "FAN_ALLOW_RECT", "ALLOW_KEYS")
# R5（2026-12-10）：放行参数 allow 只许出现在"同时给了屏端判据 manual="的 tap_guarded 调用里。
#     先拼进字典 / 变量再传，一样红：把合规的调用文本从源码里抠掉以后，剩下的地方不许再出现
#     allow= / "allow": / allow:（注释里提到不算——门禁看的是代码，现场工具的注释里也别这么写）。
R5_ALLOW_PAT = re.compile(r"\ballow\s*=")
R5_MANUAL_PAT = re.compile(r"\bmanual\s*=")
R5_KW_PAT = re.compile(r"\ballow\s*=(?!=)|\ballow\s*:(?!:)|[\"']allow[\"']\s*:")
# R6（2026-12-10）：tap_guarded 调用不得用 ** 展开（展开进去的实参这条门禁看不见）
R6_PAT = re.compile(r"\*\*")


def call_texts(src):
    """切出每个 tap_guarded(...) 调用的完整文本（括号配平为止，可以跨行写）。"""
    out = []
    i = 0
    while True:
        j = src.find("tap_guarded(", i)
        if j < 0:
            return out
        k = j + len("tap_guarded(")
        depth = 1
        while k < len(src) and depth:
            c = src[k]
            if c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
            k += 1
        out.append(src[j:k])
        i = k


def scan(d):
    findings = []
    for p in sorted(Path(d).glob("*.py")):
        src = io.open(p, encoding="utf-8", errors="replace").read()
        if R1_PAT.search(src) and p.name not in R1_ALLOW:
            findings.append("R1 %s 直接取 g_tap_inject / 写探针（唯一的注入实现应在 site_common.tap_guarded）"
                            % p.name)
        if p.name != "site_common.py" and re.search(r"\bACTUATOR_RECTS\b", src):
            stray = re.sub(r"\bsc\.ACTUATOR_RECTS\b", "", src)     # 允许的只读引用去掉，剩下的都是违规
            if p.name not in R2_ALLOW or re.search(r"\bACTUATOR_RECTS\b", stray):
                findings.append("R2 %s 自带执行器矩形表（禁区只能有一份实现，在 site_common.py；"
                                "只读引用只能是 sc.ACTUATOR_RECTS）" % p.name)
        if p.name in TAP_TOOLS and "tap_guarded" not in src:
            findings.append("R3 %s 会注入点击，但没有调用 site_common.tap_guarded（可能绕过了禁区）"
                            % p.name)
        if p.name != "site_common.py":
            for n in ALLOW_NAMES:
                if re.search(r"\b%s\b" % n, src):
                    findings.append("R4 %s 出现放行矩形 / 放行口名字 %s（只能有一份，在 site_common.py）"
                                    % (p.name, n))
            rest = src
            for t in call_texts(src):
                if R5_ALLOW_PAT.search(t) and not R5_MANUAL_PAT.search(t):
                    findings.append("R5 %s 用了放行口（allow=）却没给屏端判据（manual=）：%s"
                                    % (p.name, " ".join(t.split())[:90]))
                if R6_PAT.search(t):
                    findings.append("R6 %s 的 tap_guarded 调用用了 ** 展开（实参门禁看不见）：%s"
                                    % (p.name, " ".join(t.split())[:90]))
                rest = rest.replace(t, "tap_guarded()")
            m = R5_KW_PAT.search(rest)
            if m:
                findings.append("R5 %s 在 tap_guarded 调用之外带放行参数 allow（先拼进字典 / 变量再传）：%s"
                                % (p.name, rest[max(0, m.start() - 30):m.end() + 30].replace("\n", " ")))
    return findings


def selftest():
    """判别性自测（2026-12-10，随 R4 / R5 一起加）：拿改坏的样本目录跑 scan，该红的必须红、干净的必须绿。
    样本写在临时目录里，不碰 tools/site。"""
    import tempfile
    cases = [
        # (文件名, 源码, 期望命中的规则前缀列表)
        ("bad_rects.py", "PUMP_ALLOW_RECTS = ((0, 0, 1, 1),)\n", ["R4"]),
        ("bad_fan.py", "print(FAN_ALLOW_RECT)\n", ["R4"]),
        ("bad_allow_only.py", "sc.tap_guarded(mb, x, y, 1, allow=('pump',))\n", ["R5"]),
        ("bad_allow_multiline.py", "sc.tap_guarded(mb, x, y, 1,\n               allow=('fan',))\n", ["R5"]),
        ("bad_allow_local.py", "kw = dict(allow=('pump',))\nsc.tap_guarded(mb, x, y, 1, **kw)\n", ["R5", "R6"]),
        ("bad_allow_var.py", "allow = ('pump',)\nsc.tap_guarded(mb, x, y, 1, allow=allow, manual=m)\n", ["R5"]),
        ("bad_allow_key.py", "kw = {'allow': ('fan',), 'manual': m}\nsc.tap_guarded(mb, x, y, 1, **kw)\n", ["R5", "R6"]),
        ("bad_kwargs.py", "opts = {'manual': m}\nsc.tap_guarded(mb, x, y, 1, **opts)\n", ["R6"]),
        ("good_pump.py", "seq = sc.tap_guarded(mb, x, y, mode, allow=('pump',), manual=sc.manual_reader(mb))\n", []),
        ("good_plain.py", "seq = sc.tap_guarded(mb, x, y, mode)\n", []),
        ("good_two_calls.py",
         "if a.pump:\n"
         "    seq = sc.tap_guarded(mb, x, y, mode, allow=('pump',), manual=sc.manual_reader(mb))\n"
         "else:\n"
         "    seq = sc.tap_guarded(mb, x, y, mode)\n"
         "print('tap 放行=pump')\n", []),
        ("bad_read_only.py", "print(len(sc.ACTUATOR_RECTS))\n", ["R2"]),     # 顺带：白名单之外的只读引用仍然红
    ]
    bad = 0
    with tempfile.TemporaryDirectory() as td:
        for (name, src, want) in cases:
            io.open(Path(td) / name, "w", encoding="utf-8").write(src)
            got = sorted({f.split(" ", 1)[0] for f in scan(td)})
            if got != sorted(want):
                print("[tap_guard_gate][selftest] FAIL %s：期望规则 %r，实际 %r" % (name, want, got))
                bad += 1
            (Path(td) / name).unlink()
    print("[tap_guard_gate][selftest] %s（%d 个样本）" % ("PASS" if not bad else "FAIL", len(cases)))
    return 1 if bad else 0


def main(argv):
    if argv == ["--selftest"]:
        return selftest()
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=str(DEFAULT_DIR))
    a = ap.parse_args(argv)
    d = Path(a.dir)
    if not d.is_dir():
        print("[tap_guard_gate] FAIL 目录不存在：%s" % d)
        return 1
    findings = scan(d)
    for f in findings:
        print("[tap_guard_gate] FAIL " + f)
    n = len(list(d.glob("*.py")))
    print("[tap_guard_gate] %s（%d 个 site 工具，%d 处违规）"
          % ("PASS" if not findings else "FAIL", n, len(findings)))
    return 0 if not findings else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
