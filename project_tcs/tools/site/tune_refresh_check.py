#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tune_refresh_check.py — 调参页"外部改参后是否就地刷新"的真机检查（S 线 B04；WP-ZONE 2026-12-10 按新版面重写）

场景：停在调参页，用 ESP32 控制台改参数（相当于网页改参；需要 ESP32 诊断档，命令 `p set`）。
调参页 2026-12-09 起是两页各 4 行、只有加减键（滑条取消）：第 1 页四个分区目标温度（0x0B..0x0E），
第 2 页原来的四个参数。数值 32px、右对齐到 VAL_RIGHT = 720，单位 20px 跟在后面位置不动。
检查（版面见 App/lvgl_ui/tui_p1.c：行顶 56 + 104·i、行高 88；数值右缘 720；单位 x 724 起）：
  - 基线：每行数值的左缘 = 720 − 文字宽（文字宽按字库真实步进算，容差 ±3px——首个字形的左右边距）
  - 第 1 页：0x0D 36.5 → 38.0，数值等宽 → 左缘不动；画面上只有该行数值框内的像素变了
    （名字 / 范围提示 / 加减键 / 别的行一处都不许变——那就不是就地更新）
  - 第 2 页：tc2_set 26.0 → 9.9（4 位变 3 位）：数值左缘右移一个数字的宽（19–23px），单位右缘不动；
    body_hot → 38.0 / 37.0：左缘与按值算出来的一致
  - 还原后：各行左缘回到基线 ±3px
参数在脚本结束时还原成开始时读到的值。手动模式下改这些设定值不会驱动 TEC（分区目标只进内存比较）。
前提：屏停在调参页期间没有横幅（横幅会把四行整体下移 72px）；有的话先解除再来。
用法：TCS_ELF=build-bench/tcs_main.elf python project_tcs/tools/site/tune_refresh_check.py [--shots 目录]
"""
import argparse
import os
import re
import subprocess
import sys
import time
from collections import Counter

from PIL import Image

import site_common as sc

sys.path.insert(0, str(sc.PROJECT / "tools"))
import text_budget as tbx  # noqa: E402  字库真实步进（与门禁同一份算法）

# 调参页布局（App/lvgl_ui/tui_p1.c；改了版面这里要跟着改——tools/text_budget.py 会量那一页的文字）
ROW0_Y, ROW_H, ROW_GAP = 56, 88, 16
VAL_RIGHT, UNIT_X = 720, 724
VAL_X0 = 600                           # 数值扫描窗左界：范围提示最宽到约 577，数值最宽（"40.0"）从约 647 起
PAGES = (
    ((0x0B, 31.0, 40.0), (0x0C, 31.0, 40.0), (0x0D, 31.0, 40.0), (0x0E, 31.0, 40.0)),   # 第 1 页：分区目标
    ((0x01, 5.0, 45.0), (0x02, 5.0, 45.0), (0x03, 36.0, 40.0), (0x04, 35.0, 39.0)),      # 第 2 页：原四个
)
NEXT_KEY = (248, 520)                  # 底栏"下一页"键心


def row_top(row):
    return ROW0_Y + row * (ROW_H + ROW_GAP)


def _ink_cols(im, x0, x1, y0, y1):
    px = im.load()
    bg = Counter(px[x, y] for x in range(x0, x1) for y in range(y0, y1)).most_common(1)[0][0]
    return [x for x in range(x0, x1)
            if any(sum(abs(a - b) for a, b in zip(px[x, y], bg)) > 90 for y in range(y0, y1))]


def value_left(im, row):
    """该行 32px 数值的左缘（最左一列墨迹）。"""
    ink = _ink_cols(im, VAL_X0, VAL_RIGHT + 2, row_top(row) + 25, row_top(row) + 63)
    return ink[0] if ink else None


def unit_right(im, row):
    """单位（20px "°C"）的右缘：它跟着 VAL_RIGHT 走、不跟数值，位数变了也不该动。"""
    ink = _ink_cols(im, UNIT_X, 756, row_top(row) + 33, row_top(row) + 61)
    return ink[-1] if ink else None


def want_left(v):
    return VAL_RIGHT - tbx.tw("32", "%.1f" % v)


def changed_outside(im_a, im_b, row):
    """两帧之间，这一行里数值框以外（名字 / 范围 / 加减键）变了的像素数，加上别的行里变了的像素数。"""
    pa, pb = im_a.load(), im_b.load()

    def diff(x0, x1, y0, y1):
        return sum(1 for x in range(x0, x1) for y in range(y0, y1)
                   if sum(abs(p - q) for p, q in zip(pa[x, y], pb[x, y])) > 40)

    y0, y1 = row_top(row), row_top(row) + ROW_H
    vx0, vx1, vy0, vy1 = VAL_X0, VAL_RIGHT + 2, y0 + 25, y0 + 63
    n = (diff(32, vx0, y0, y1) + diff(vx1, 992, y0, y1)
         + diff(vx0, vx1, y0, vy0) + diff(vx0, vx1, vy1, y1))
    for r in range(4):
        if r != row:
            n += diff(32, 992, row_top(r), row_top(r) + ROW_H)
    return n


def parse_list(lines):
    out = {}
    for l in lines:
        m = re.match(r"^(0x[0-9A-Fa-f]{4})\s+(\S+)\s+\S*\s+(-?[\d.]+)", l)
        if m:
            out[int(m.group(1), 16)] = float(m.group(3))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shots", default=os.path.join(str(sc.SITE_DIR), "shots"))
    a = ap.parse_args()
    os.makedirs(a.shots, exist_ok=True)
    tbx.load_fonts()
    mb = sc.load_mb()
    A_PAGE = mb.nm_addr("s_page")

    def tap(x, y, mode=1):
        # S-G x3（2026-11-26）：注入点击统一走 site_common.tap_guarded——模式页上的执行器禁区同样生效
        return sc.tap_guarded(mb, x, y, mode, page)

    def page():
        return mb.pr_read("b8", A_PAGE, 1)[0]

    def esp(cmd):
        r = subprocess.run([sys.executable, os.path.join(str(sc.HERE), "esp_cmd.py"), cmd, "6"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        return (r.stdout or "").strip().splitlines()

    def shot(name):
        p = os.path.join(a.shots, name)
        subprocess.run([sys.executable, "tools/fb_dump.py", p], capture_output=True)
        return Image.open(p).convert("RGB")

    start = parse_list(esp("p list"))
    assert start, "读不到参数表（ESP32 是不是诊断档？p list 只在诊断档有）"
    for _ in range(3):                 # 先回首页（二级页左上角的"‹ 返回"）
        if page() == 0:
            break
        tap(84, 28)
        time.sleep(1.0)
    tap(144, 520)                      # 进调参页（进来是第 1 页：分区目标）
    time.sleep(1.2)
    assert page() == 1, "没进调参页"

    rows = []
    touched = []
    try:
        # ---- 第 1 页：分区目标，等宽改值 → 左缘不动，只有数值框里的像素变 ----
        im0 = shot("tune_z0_p1_before.png")
        l0 = [value_left(im0, r) for r in range(4)]
        exp0 = [want_left(start[pid]) for pid, _, _ in PAGES[0]]
        rows.append(("基线（第 1 页）：数值左缘 = 右缘 − 文字宽",
                     all(l is not None and abs(l - e) <= 3 for l, e in zip(l0, exp0)),
                     "实测 %s，按参数算 %s" % (l0, [round(e) for e in exp0])))
        pid = 0x0D
        cur = start[pid]
        v1 = 38.0 if abs(cur - 36.5) < 0.05 else 36.5
        esp("p set 0x%02X %.1f" % (pid, v1))
        touched.append(pid)
        time.sleep(2.0)
        im1 = shot("tune_z1_zone3.png")
        l1, out = value_left(im1, 2), changed_outside(im0, im1, 2)
        rows.append(("zone3 目标 %.1f→%.1f：就地改、左缘不动" % (cur, v1),
                     l1 is not None and abs(l1 - want_left(v1)) <= 3 and out == 0,
                     "左缘 %s → %s（按值算 %d）；数值框以外变了的像素 %d（应为 0）" % (l0[2], l1, want_left(v1), out)))
        esp("p set 0x%02X %.3f" % (pid, cur))
        touched.remove(pid)
        time.sleep(2.0)

        # ---- 翻到第 2 页 ----
        tap(*NEXT_KEY)
        time.sleep(1.5)
        im2 = shot("tune_z2_p2_before.png")
        l2 = [value_left(im2, r) for r in range(4)]
        u2 = [unit_right(im2, r) for r in range(4)]
        exp2 = [want_left(start[pid]) for pid, _, _ in PAGES[1]]
        rows.append(("基线（第 2 页）：数值左缘与单位右缘",
                     all(l is not None and abs(l - e) <= 3 for l, e in zip(l2, exp2)) and None not in u2,
                     "左缘 %s（按参数算 %s），单位右缘 %s" % (l2, [round(e) for e in exp2], u2)))

        # ① tc2_set：位数变化 → 左缘平移一个数字的宽，单位不动
        cur2 = start[0x02]
        v2 = 9.9 if cur2 >= 10.0 else 26.0
        esp("p set 0x02 %.1f" % v2)
        touched.append(0x02)
        time.sleep(2.0)
        im3 = shot("tune_z3_tc2.png")
        l3, u3, out3 = value_left(im3, 1), unit_right(im3, 1), changed_outside(im2, im3, 1)
        dl = None if None in (l2[1], l3) else l3 - l2[1]
        sign = -1 if v2 < 10.0 <= cur2 else 1          # 位数减：左缘右移
        rows.append(("tc2_set %.1f→%.1f（位数%s）" % (cur2, v2, "减" if sign < 0 else "增"),
                     dl is not None and sign * dl >= 19 and sign * dl <= 23
                     and u3 is not None and u2[1] is not None and abs(u3 - u2[1]) <= 1 and out3 == 0,
                     "数值左缘 %s → %s（平移 %s px，期望 %s 19–23）；单位右缘 %s → %s；框外变了 %d px"
                     % (l2[1], l3, dl, "右" if sign < 0 else "左", u2[1], u3, out3)))
        esp("p set 0x02 %.3f" % cur2)
        touched.remove(0x02)
        time.sleep(2.0)

        # ② body_hot：等宽改值 → 左缘 = 按值算的
        curb = start[0x03]
        vb = 38.0 if curb < 37.95 else 37.0
        esp("p set 0x03 %.1f" % vb)
        touched.append(0x03)
        time.sleep(2.0)
        im4 = shot("tune_z4_bodyhot.png")
        l4 = value_left(im4, 2)
        rows.append(("body_hot %.1f→%.1f" % (curb, vb), l4 is not None and abs(l4 - want_left(vb)) <= 3,
                     "左缘 %s（按值算 %d）" % (l4, want_left(vb))))
    finally:
        for pid in touched:
            esp("p set 0x%02X %.3f" % (pid, start[pid]))
        time.sleep(2.0)

    im5 = shot("tune_z5_restored.png")
    l5 = [value_left(im5, r) for r in range(4)]
    back = all(l is not None and j is not None and abs(l - j) <= 3 for l, j in zip(l5, l2))
    rows.append(("还原后左缘回原位（第 2 页）", back, "实测 %s，起始 %s" % (l5, l2)))
    now = parse_list(esp("p list"))
    rows.append(("参数还原",
                 all(abs(now.get(p, -1e9) - start[p]) < 0.001 for p in (0x0D, 0x02, 0x03)),
                 "zone3 %.3f→%.3f，tc2_set %.3f→%.3f，body_hot %.3f→%.3f" % (
                     start[0x0D], now.get(0x0D, float("nan")), start[0x02], now.get(0x02, float("nan")),
                     start[0x03], now.get(0x03, float("nan")))))
    tap(84, 28)                       # 回首页
    ok = True
    for name, r, detail in rows:
        ok &= r
        print("%-38s %-4s %s" % (name, "PASS" if r else "FAIL", detail))
    print("tune_refresh_check: %d/%d PASS" % (sum(1 for r in rows if r[1]), len(rows)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
