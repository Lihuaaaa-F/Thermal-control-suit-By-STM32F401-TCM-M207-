#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""m207_param_compare.py — 两只 M207 模块的实物参数逐项回读、比对 TEC1 / TEC2、再与注册表镜像对照（只读）

用户 2026-12-10：「检查 TEC1 和 TEC2 的输出参数，PID 等等应该一致的参数是否一致」。
只发带 "?" 的查询帧（TCn:PARAM?）和 status / p list 两条只读命令，**不写任何参数、不碰 TCSW**，任何状态下都安全。

输出：
  1. 表：16 项"应当一致"的参数 × (TC1, TC2, 是否一致)——PID、过温 / 欠温保护、过流 / 过压阈值、回读保护、量程、最大电压、冷热比、步进
  2. 状态量（不要求一致，如实列出）：两路的设定温度 TCADJTEMP、开关状态 TCSW
  3. 注册表镜像（p list 里 m207_t1_* / m207_t2_* 的值）与模块实际值的逐对对照，不一致的逐行列出
  4. json（--out）
用法：先起桥（esp_bridge.py），再
    python project_tcs/tools/site/m207_param_compare.py [--out 结果.json]
前提：主控是诊断档（m207 raw 只在诊断档）。
应答行的两种格式（m207_core.c）：TCADJTEMP 走缓存镜像那一行「M207: module TCADJTEMP ch=n = v」，
其余参数是「M207: reply ch=n PARAM=v」；TCSW 是轮询缓存参数、查询应答不打日志，所以从 status 行尾的 tecsw=XY 取。
"""
import argparse
import io
import json
import os
import re
import sys
import time

import site_common as sc

LOG, CMD = sc.LOG, sc.CMD

PARAMS = ["TCPIDP", "TCPIDTI", "TCPIDTD", "TCOTPHT", "TCOTPLT", "TCOTPHHYS", "TCOTPMODE",
          "TCOCPADJTHR", "TCOVPADJTHR", "TCRTOCPHT", "TCRTOCPLT", "TCMINTEMP", "TCMAXTEMP", "TCMAXV", "TCCOOLVRATIO",
          "TCSTEPTEMP"]
# 注册表 key 的尾巴（m207_t1_<尾巴>）→ M207 参数名
TAIL = {"kp": "TCPIDP", "ki": "TCPIDTI", "kd": "TCPIDTD", "otp_ht": "TCOTPHT", "otp_lt": "TCOTPLT", "otp_hy": "TCOTPHHYS",
        "otpm": "TCOTPMODE", "ocp": "TCOCPADJTHR", "ovp": "TCOVPADJTHR", "rtoch": "TCRTOCPHT", "rtocl": "TCRTOCPLT",
        "mint": "TCMINTEMP", "maxt": "TCMAXTEMP", "maxv": "TCMAXV", "vratio": "TCCOOLVRATIO", "step": "TCSTEPTEMP"}


def send(cmd, timeout, pattern):
    """发一条控制台命令，等日志里出现 pattern（正则）的那一行；返回 (匹配行 or None, 用时)"""
    start = os.path.getsize(LOG)
    io.open(CMD, "w", encoding="utf-8").write(cmd + "\n")
    t0 = time.time()
    rx = re.compile(pattern)
    while time.time() - t0 < timeout:
        with open(LOG, "rb") as f:
            f.seek(start)
            text = f.read().decode("utf-8", "replace").replace("\r", "")
        for line in text.splitlines():
            if rx.search(line):
                return line, time.time() - t0
        time.sleep(0.1)
    return None, timeout


def query(ch, param):
    line, _ = send("m207 raw TC%d:%s?" % (ch, param), 5.0,
                   r"M207: (module %s ch=%d = |reply ch=%d %s=)" % (param, ch, ch, param))
    if not line:
        return None
    m = re.search(r"ch=%d = (-?[0-9.]+)" % ch, line) or re.search(r"%s=(-?[0-9.]+)" % param, line)
    return float(m.group(1)) if m else None


def main():
    ap = argparse.ArgumentParser(description="两只 M207 模块参数回读比对（只读）")
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    if not LOG.exists():
        print("没有桥的日志 %s：先起 esp_bridge.py" % LOG)
        return 3
    res = {"time": time.strftime("%Y-%m-%d %H:%M:%S"), "TC1": {}, "TC2": {}, "registry": {}, "mismatch": []}
    print("#### M207 模块实物参数回读比对  %s" % res["time"])
    print("%-13s %12s %12s   %s" % ("param", "TC1", "TC2", "same?"))
    same_n = 0
    for p in PARAMS:
        v1, v2 = query(1, p), query(2, p)
        res["TC1"][p], res["TC2"][p] = v1, v2
        if v1 is None or v2 is None:
            same = "?"
        else:
            same = "same" if abs(v1 - v2) < 1e-9 else "**DIFF**"
            same_n += 1 if abs(v1 - v2) < 1e-9 else 0
        print("%-13s %12s %12s   %s" % (p, v1, v2, same))
    n_pair = sum(1 for p in PARAMS if res["TC1"][p] is not None and res["TC2"][p] is not None)
    print("TEC1 / TEC2：%d 项应当一致，可比 %d 项，一致 %d 项，不同 %d 项，没读回来 %d 项"
          % (len(PARAMS), n_pair, same_n, n_pair - same_n, len(PARAMS) - n_pair))

    # 状态量：设定温度（每路各自的，不要求一致）、开关状态（status 行尾，诊断档）
    adj = {ch: query(ch, "TCADJTEMP") for ch in (1, 2)}
    line, _ = send("status", 5.0, r"\btecsw=(\d)(\d)")
    m = re.search(r"\btecsw=(\d)(\d)", line or "")
    sw = (int(m.group(1)), int(m.group(2))) if m else None
    res["TCADJTEMP"], res["TCSW"] = adj, sw
    print("状态量（不要求一致）：设定温度 TC1=%s TC2=%s；开关 TCSW（模块回读，0=关）TEC1=%s TEC2=%s"
          % (adj[1], adj[2], sw[0] if sw else "?", sw[1] if sw else "?"))

    start = os.path.getsize(LOG)
    io.open(CMD, "w", encoding="utf-8").write("p list\n")
    time.sleep(3.0)
    with open(LOG, "rb") as f:
        f.seek(start)
        text = f.read().decode("utf-8", "replace").replace("\r", "")
    for line in text.splitlines():
        t = line.split()
        if len(t) >= 5 and re.match(r"^0x[0-9A-Fa-f]{4}$", t[0]):
            try:                                  # 行 = id key [单位] value min max：单位可能为空，所以取末三个
                res["registry"][t[1]] = (float(t[-3]), float(t[-2]), float(t[-1]))
            except ValueError:
                pass

    print("--- 注册表镜像（p list）vs 模块实际值（每路 16 项）：")
    bad = n = 0
    for ch in (1, 2):
        for p in PARAMS:
            tail = [k for k, v in TAIL.items() if v == p][0]
            key = "m207_t%d_%s" % (ch, tail)
            if ch == 1 and tail in ("kp", "ki", "kd"):
                key = "m207_" + tail                 # TC1 的 PID 三行没有 t1_ 这一段（历史命名）
            if key not in res["registry"]:
                continue
            rv, rmin, rmax = res["registry"][key]
            mv = res["TC%d" % ch].get(p)
            n += 1
            ok = mv is not None and abs(rv - mv) < 1e-6
            if not ok:
                bad += 1
                res["mismatch"].append({"key": key, "registry": rv, "module": mv, "range": [rmin, rmax]})
                extra = "  ← 模块实际值还在注册表允许范围之外" if (mv is not None and not (rmin <= mv <= rmax)) else ""
                print("  不一致 %-16s 注册表=%-8s 模块=%-8s 注册表范围 %s..%s%s" % (key, rv, mv, rmin, rmax, extra))
    print("对照 %d 对；不一致 %d 对。注册表里是它自己的默认值（这些行不落盘，上电也不从模块回读），"
          "模块里是它当前真正生效的值——网页「高级参数」显示的是前者。" % (n, bad))
    if a.out:
        json.dump(res, io.open(a.out, "w", encoding="utf-8"), ensure_ascii=False, indent=1)
        print("saved", a.out)
    return 0


if __name__ == "__main__":
    for f in (sys.stdout, sys.stderr):
        try:
            f.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    sys.exit(main())
