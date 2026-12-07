#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""regen_ext_fonts.py — 把固件 UI 新增文案补进 ext24（LVGL 24px 扩展字库）

本脚本负责两件事：
  1. 扫 UI 字面量，把链上缺的字符补进 `App/lvgl_ui/fonts/tcs_font_lv_ext_cp.txt`（码表）；
  2. 按**现行点阵口径**重生成四张 24/32px 表：接着调用 tools/regen_font_cells.py
     （U4，2026-11-27：26×28 / 34×38 加高格、4bpp 抗锯齿）与 tools/font_metrics_patch.py。
中间按旧口径（msyh.ttc / anchor=mm / 24×24 / 1bpp）写出的 ext 表只是过渡产物，会被第 2 步覆盖。

用法：python tools/regen_ext_fonts.py [--dry]
"""
import re
import subprocess
import sys
from pathlib import Path

FIRMWARE = Path(__file__).resolve().parent.parent
SIM = FIRMWARE.parent.parent / "tcs_lvgl"   # D:/Espressif/ws/tcs_lvgl
sys.path.insert(0, str(SIM / "tools"))

from PIL import Image, ImageDraw, ImageFont          # noqa: E402
from tcs_font_to_lv import emit_lv_font              # noqa: E402

UI = FIRMWARE / "App/lvgl_ui"
# 参数表也要扫：参数的中文显示名与单位会上屏（调参页；连接页的模块名）。两端各有一份注册表。
# 2026-11-24（审查条目 M03-F-09）：此前只扫界面目录，参数表里有 13 个字不在字库里
# （压 口 地 大 微 保 流 片 终 路 输），而门禁报的是"缺 0 个"。
REGISTRY = (FIRMWARE / "App" / "tcs" / "param_registry.c",
            FIRMWARE.parent / "esp32" / "components" / "tcs_core" / "param_registry.c")
FONTS = UI / "fonts"
FONT_PATH = Path("C:/Windows/Fonts/msyh.ttc")
SIZE = 24


def strip_comments(t: str) -> str:
    t = re.sub(r"/\*.*?\*/", "", t, flags=re.S)
    t = re.sub(r"//[^\n]*", "", t)
    return t


LIT = re.compile(r'"((?:[^"\\]|\\.)*)"')


def load_cp(p: Path):
    return {int(l.strip(), 16) for l in p.read_text().splitlines() if l.strip()}


def scan_need():
    need = set()
    for f in sorted(UI.glob("*.c")) + [p for p in REGISTRY if p.exists()]:
        txt = strip_comments(f.read_text(encoding="utf-8", errors="ignore"))
        for m in LIT.finditer(txt):
            need |= set(m.group(1))
    return need


def render(cp: int, font) -> bytes:
    img = Image.new("L", (SIZE, SIZE), 0)
    d = ImageDraw.Draw(img)
    d.text((SIZE // 2, SIZE // 2), chr(cp), font=font, fill=255, anchor="mm")
    out = bytearray()
    for y in range(SIZE):
        row = 0
        for x in range(SIZE):
            if img.getpixel((x, y)) >= 128:
                row |= 1 << (15 - x) if False else 0
        # 逐像素写：每行 24bit = 3 字节，MSB 在左
        b0 = b1 = b2 = 0
        for x in range(24):
            if img.getpixel((x, y)) >= 128:
                if x < 8:
                    b0 |= 1 << (7 - x)
                elif x < 16:
                    b1 |= 1 << (15 - x)
                else:
                    b2 |= 1 << (23 - x)
        out += bytes((b0, b1, b2))
    return bytes(out)


def main():
    dry = "--dry" in sys.argv
    have = set()
    for f in ("tcs_font_lv24_cp.txt", "tcs_font_lv_ext_cp.txt",
              "tcs_font_lv32_cp.txt", "tcs_font_lv_ext32_cp.txt"):
        have |= load_cp(FONTS / f)
    need = {ord(c) for c in scan_need()}
    missing = sorted(c for c in need
                     if c > 0x20 and c not in have and not (0x7F <= c <= 0x9F))
    print(f"UI 需要 {len(need)} 字，链上已有 {len(have)}，缺 {len(missing)}")
    if missing:
        print("缺字：", "".join(chr(c) for c in missing))
    if dry or not missing:
        return 0

    cps = sorted(load_cp(FONTS / "tcs_font_lv_ext_cp.txt") | set(missing))
    f = ImageFont.truetype(str(FONT_PATH), SIZE)
    glyphs = [render(cp, f) for cp in cps]
    blank = [hex(c) for c, g in zip(cps, glyphs) if not any(g)]
    if blank:
        print("[WARN] 空字形：", blank)
    emit_lv_font(FONTS, "tcs_font_lv_ext", cps, glyphs, SIZE, SIZE, 0, "tcs_font_lv32",
                 "扩展字库 24px（固件 UI 新增字符；msyh 全盒，口径同 gen_font_cn.py）",
                 None, ", ".join("0x%04X" % (c - cps[0]) for c in cps), cps[0],
                 len(cps) * len(glyphs[0]))
    (FONTS / "tcs_font_lv_ext_cp.txt").write_text(
        "\n".join("%04X" % c for c in cps) + "\n", encoding="utf-8")
    print(f"[regen] ext24 码表：{len(cps)} 字（新增 {len(missing)}）")
    # U4（2026-11-27）起，现行点阵口径是 tools/regen_font_cells.py（26×28 格、4bpp 抗锯齿、
    # line_height 28）；上面 emit_lv_font 写出的 24×24 / 1bpp 表是 U4 之前的旧口径，不能留在仓库里。
    # 2026-12-07 踩过：只跑到这里就停，整张 ext 表被旧口径覆盖，屏上扩展字的笔画全变了样
    # （真机帧与 S 线基线逐像素比对才看出来；font_audit 当时不查点阵口径）。
    # 所以这里接着用现行口径重生成四张表（没改码表的表逐字节不变），再打度量补丁。
    r = subprocess.run([sys.executable, str(FIRMWARE / "tools" / "regen_font_cells.py")],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    sys.stdout.write(r.stdout)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        raise SystemExit("[regen] regen_font_cells.py 失败（rc=%d），字表处于混合口径，不要提交" % r.returncode)
    # U 线 S1：新生成的是全角等宽表，接着跑度量补丁，否则其中的 ASCII/符号会被撑开。
    # 补丁失败必须让本脚本也失败：不然会留下一张没打补丁的字表，还报"重生成成功"。
    r = subprocess.run([sys.executable, str(FIRMWARE / "tools" / "font_metrics_patch.py")],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    sys.stdout.write(r.stdout)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        raise SystemExit("[regen] 度量补丁失败（rc=%d），ext24 已生成但未收窄，不要提交" % r.returncode)
    sync_charset(cps)
    return 0


def sync_charset(cps):
    """诊断页 TL-18 的 CP24EXT 清单必须等于 ext24 字库的码点清单，否则"逐字查字形"漏查新字。
    （U 线 2026-11-24：此前这份清单靠手工同步，ext24 从 99 字加到 138 字后没人更新。）"""
    hdr = UI / "tui_charset_data.h"
    t = hdr.read_text(encoding="utf-8")
    m = re.search(r"static const uint16_t TUI_CP24EXT\[\] = \{.*?\n\};\n#define TUI_CP24EXT_N\s+\d+",
                  t, flags=re.S)
    if not m:
        print("[WARN] tui_charset_data.h 里找不到 TUI_CP24EXT，未同步")
        return
    rows = [", ".join("0x%04X" % c for c in cps[i:i + 12]) for i in range(0, len(cps), 12)]
    block = "static const uint16_t TUI_CP24EXT[] = {\n  " + ",\n  ".join(rows) + "\n};\n"
    block += "#define TUI_CP24EXT_N  %d" % len(cps)
    hdr.write_text(t[:m.start()] + block + t[m.end():], encoding="utf-8", newline="\n")
    print(f"[regen] 诊断字符集 CP24EXT 同步：{len(cps)} 字")


if __name__ == "__main__":
    sys.exit(main())
