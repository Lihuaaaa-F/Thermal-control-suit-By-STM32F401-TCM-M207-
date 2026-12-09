#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ui_inject.py — 台架档"冻结输入"的主机侧（WP-ZONE，2026-12-09；显示安全第 ⑤ 道的工具）

屏端台架档的 tui.c 里：g_ui_inj_on 非 0 时 input_refresh 不再重读链路 / 快照，画面完全由
g_ui_inj_ptr 指向的那份 ui_in_t 决定（只在屏上画，不向主控发任何命令；交付档没有这两个符号）。
台架上做不出的状态（模块在线、最长数值、冷热翻转、自动页）靠它摆出来再抓帧。

本文件把一份 ui_in_t 按主机编译出来的字段偏移（与屏端同一份 ui_model.h；C 的自然对齐在
x64 主机与 ARM32 上对这些类型一致）拼成字节，写进屏端，最后才置 g_ui_inj_on（顺序同 tap：
先内容、后开关）。字段清单从 ui_model.h 解析，不手抄。

用法（库）：
    import ui_inject
    ui_inject.freeze(mb, mode=1, m207_online=1, snap_age_ms=100, zone=[36.5, 37.1, 36.9, 36.5], valve=0x18)
    ui_inject.release(mb)                 # 回到真实输入
命令行（手动摆一个状态 / 解除）：
    python project_tcs/tools/site/ui_inject.py --set mode=1 m207_online=1 zone=36.5,37.1,36.9,36.5
    python project_tcs/tools/site/ui_inject.py --release
冻结期间不读真实快照：屏上"主控连接中断"之类的判断也按写进去的来。**不要**在冻结状态下点任何
会发命令的键——屏端以为链路是好的，命令照发（这些键本就在 tap_guarded 的禁区里）。
"""
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

import site_common as sc

HEADER = sc.PROJECT / "App" / "lvgl_ui" / "ui_model.h"
VARS64 = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
FMT = {"uint32_t": "<I", "uint16_t": "<H", "uint8_t": "<B", "float": "<f", "int": "<i"}


def _fields():
    """ui_in_t 的字段：[(名字, 类型, 元素个数)]，从 ui_model.h 解析。"""
    src = HEADER.read_text(encoding="utf-8")
    m = re.search(r"typedef struct \{(.*?)\}\s*ui_in_t;", src, re.S)
    if not m:
        raise SystemExit("ui_model.h 里找不到 ui_in_t")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    out = []
    for decl in body.split(";"):
        tok = decl.replace(",", " , ").split()          # 一行几个字段（uint8_t fan, tec1, tec2;）拆开
        if len(tok) < 2:
            continue
        typ = tok[0]
        for name in [t for t in tok[1:] if t != ","]:
            am = re.search(r"(\w+)\[(\d+)\]", name)
            if am:
                out.append((am.group(1), typ, int(am.group(2))))
            else:
                out.append((name, typ, 1))
    return out


def offsets():
    """{名字: (偏移, 类型, 元素个数)} + {"__sizeof__": ...}：主机编一个小程序问 offsetof（结果按头文件哈希缓存）。"""
    raw = HEADER.read_bytes()
    key = hashlib.sha256(raw).hexdigest()[:16]
    cache = sc.SITE_DIR / ("ui_in_offsets_%s.json" % key)
    if cache.is_file():
        return json.loads(cache.read_text(encoding="utf-8"))
    fields = _fields()
    csrc = ['#include <stdio.h>', '#include <stddef.h>', '#include "ui_model.h"', "int main(void) {",
            '    printf("__sizeof__ %%u 0\\n", (unsigned)sizeof(ui_in_t));']
    for name, typ, n in fields:
        csrc.append('    printf("%s %%u %%u %%u\\n", (unsigned)offsetof(ui_in_t, %s), (unsigned)sizeof(((ui_in_t *)0)->%s), %u);'
                    % (name, name, name, n))
    csrc += ["    return 0;", "}"]
    d = tempfile.mkdtemp(prefix="tcs_uinj_")
    c = os.path.join(d, "offs.c")
    with open(c, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(csrc) + "\n")
    inc = [sc.PROJECT/ "App" / "tcs", sc.PROJECT/ "App" / "proto", sc.PROJECT/ "App" / "comm",
           sc.PROJECT/ "App" / "lvgl_ui", sc.PROJECT/ "Core" / "Inc"]
    cmd = ("cl /nologo /W4 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST /DTCS_PROFILE=1 "
           + " ".join('/I"%s"' % p for p in inc) + ' "%s" /Fe:t.exe' % c)
    bat = os.path.join(d, "run.bat")
    with open(bat, "w", encoding="ascii", newline="\r\n") as f:
        f.write("@echo off\ncall \"%s\" >nul 2>&1\ncd /d \"%s\"\n%s\nif errorlevel 1 exit /b 1\nt.exe\nexit /b %%ERRORLEVEL%%\n"
                % (VARS64, d, cmd))
    cp = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, errors="replace", timeout=300)
    out, ok = {}, cp.returncode == 0
    for line in (cp.stdout or "").splitlines():
        p = line.split()
        if len(p) == 3 and all(x.isdigit() for x in p):
            out[p[0]] = [int(p[1]), int(p[2])]
            if p[0] != "__sizeof__":
                out[p[0]] = out[p[0]] + [next(n for nm, _, n in fields if nm == p[0])]
    if not ok or "__sizeof__" not in out or len(out) != len(fields) + 1:
        raise SystemExit("ui_in_t 的偏移求不出（cl 失败？）：\n" + (cp.stdout + cp.stderr)[-800:])
    types = {name: typ for name, typ, _ in fields}
    res = {"__sizeof__": out["__sizeof__"][0], "types": types,
           "fields": {k: v for k, v in out.items() if k != "__sizeof__"}}
    sc.SITE_DIR.mkdir(parents=True, exist_ok=True)
    cache.write_text(json.dumps(res), encoding="utf-8")
    return res


def image(**kw):
    """拼一份 ui_in_t 的字节。没写的字段是 0（= 主控从未连上、一切未知）。"""
    off = offsets()
    buf = bytearray(off["__sizeof__"])
    types = off["types"]
    for name, val in kw.items():
        if name not in off["fields"]:
            raise SystemExit("ui_in_t 里没有字段 %s（有：%s）" % (name, ", ".join(sorted(off["fields"]))))
        o, size, n = off["fields"][name]
        vals = list(val) if isinstance(val, (list, tuple)) else [val]
        if len(vals) != n:
            raise SystemExit("字段 %s 要 %d 个值，给了 %d 个" % (name, n, len(vals)))
        f = FMT[types[name]]
        if struct.calcsize(f) * n != size:
            raise SystemExit("字段 %s 的主机大小 %d 与屏端不一致" % (name, size))
        for i, v in enumerate(vals):
            struct.pack_into(f, buf, o + i * struct.calcsize(f), float(v) if f == "<f" else int(v))
    return bytes(buf)


def freeze(mb, **kw):
    """写一份输入并冻结。返回 (写入的地址, 字节数)。"""
    data = image(**kw)
    a_on = mb.nm_addr("g_ui_inj_on")
    a_ptr = mb.nm_addr("g_ui_inj_ptr")
    target = mb.pr_read("b32", a_ptr, 1)[0]
    if not target:
        raise SystemExit("g_ui_inj_ptr 是 0（屏端没走到 tui_init？）")
    mb.pr_write(target, data)
    back = bytes(mb.pr_read("b8", target, len(data)))
    if back != data:
        raise SystemExit("冻结输入写后回读不一致")
    mb.pr_write(a_on, struct.pack("<I", 1))
    return target, len(data)


def release(mb):
    """解除冻结：画面回到真实输入（下一拍重新读链路 / 快照）。"""
    mb.pr_write(mb.nm_addr("g_ui_inj_on"), struct.pack("<I", 0))


def _parse(tok):
    k, v = tok.split("=", 1)
    return k, [float(x) if "." in x else int(x, 0) for x in v.split(",")] if "," in v else (
        float(v) if "." in v else int(v, 0))


def main():
    args = sys.argv[1:]
    mb = sc.load_mb()
    if not args or args[0] not in ("--set", "--release"):
        print(__doc__)
        return 2
    if args[0] == "--release":
        release(mb)
        print("ui_inject: released")
        return 0
    kw = dict(_parse(a) for a in args[1:])
    addr, n = freeze(mb, **kw)
    print("ui_inject: frozen input written to 0x%08X (%d bytes): %s" % (addr, n, kw))
    return 0


if __name__ == "__main__":
    sys.exit(main())
