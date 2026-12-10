#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tune_refresh_check.py — 调参页"外部改参后是否就地刷新"的真机检查（S 线 B04；WP-ZONE 2026-12-10 按新版面重写）

场景：停在调参页，用 ESP32 控制台改参数（相当于网页改参；需要 ESP32 诊断档，命令 `p set`）。
调参页 2026-12-09 起是两页各 4 行、只有加减键（滑条取消）：第 1 页四个分区目标温度（0x0B..0x0E），
第 2 页（2026-12-10 WP-UCON 起）制冷目标温度 / 制热目标温度（0x0F / 0x10）+ 体温过热 / 过冷阈值。
数值 32px、右对齐到 VAL_RIGHT = 720，单位 20px 跟在后面位置不动。
检查（版面见 App/lvgl_ui/tui_p1.c：行顶 56 + 104·i、行高 88；数值右缘 720；单位 x 724 起）：
  - 基线：每行数值的墨迹左缘 = 720 − 文字宽（文字宽按字库真实步进算），容差 ±7px——首字的左留白随字形变
    （数字 1 约 6px、4 约 1px），按步进算不出来
  - 第 1 页：0x0D 36.5 → 38.0，数值等宽 → 左缘不动；画面上只有该行数值框内的像素变了
    （名字 / 范围提示 / 加减键 / 别的行一处都不许变——那就不是就地更新）
  - 第 2 页：cool_tgt 1.0 → 12.0（3 位变 4 位）：数值墨迹左缘往左挪一个数字的宽（19–23px），单位右缘不动；
    heat_tgt 45.0 → 38.0、body_hot → 38.0 / 37.0：左缘与按值算出来的一致
  - 还原后：各行左缘回到基线 ±3px
参数在脚本结束时还原成开始时读到的值。手动 TEC 暂停时改这些设定值不会驱动任何输出（目标温度只在启动时写入模块）。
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
# 墨迹左缘与"文字框左缘"差着首字的左留白：这份字库每个字是等宽的 34px 位图格（ofs_x 负偏移），留白随字形变——
# 2026-12-10 真机量到数字 4 约 1px、数字 3 约 3px、数字 1 约 6px。按步进只能算出文字框左缘，所以容差取 ±7px
# （一个数字 21px 宽：数值错位、没右对齐照样看得出来）。
INK_TOL = 7
PAGES = (
    ((0x0B, 31.0, 40.0), (0x0C, 31.0, 40.0), (0x0D, 31.0, 40.0), (0x0E, 31.0, 40.0)),   # 第 1 页：分区目标
    # 第 2 页（2026-12-10 WP-UCON 起）：制冷目标 / 制热目标 + 体温过热 / 过冷阈值（原第 2 页的 tc1_set / tc2_set 撤下）
    ((0x0F, 1.0, 20.0), (0x10, 30.0, 45.0), (0x03, 36.0, 40.0), (0x04, 35.0, 39.0)),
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
        t = l.split()
        # 行 = id key [单位] value min max：单位可能为空（PID 那几行），所以数值取倒数第三个
        if len(t) >= 5 and re.match(r"^0x[0-9A-Fa-f]{4}$", t[0]):
            try:
                out[int(t[0], 16)] = float(t[-3])
            except ValueError:
                pass
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shots", default=os.path.join(str(sc.SITE_DIR), "shots"))
    a = ap.parse_args()
    os.makedirs(a.shots, exist_ok=True)
    tbx.load_fonts()
    mb = sc.load_mb()
    A_PAGE = mb.nm_addr("s_page")
    # 调参页的子页号是屏端的静态变量，跨进页保留——不是每次进页都从第 1 页开始（2026-12-10 上机踩到：
    # 上一轮抓帧停在第 2 页，这里以为进来是第 1 页，两段的测量全量在了另一页上）。所以每段开始前现读、按需翻。
    a_tune_page = sc.static_of(mb.ELF, "tui_tune_next_page", "s_page")

    def tune_page():
        return mb.pr_read("b32", a_tune_page, 1)[0]      # 0 = 第 1 页，1 = 第 2 页

    def need_page(want):
        """停到要的子页上（已经在就不动）；停不上直接抛，别在错的页上量。"""
        for _ in range(2):
            if tune_page() == want:
                return
            tap(*NEXT_KEY)
            time.sleep(1.5)
        if tune_page() != want:
            raise SystemExit("调参页没停在第 %d 页上（读到 %d），不量了" % (want + 1, tune_page() + 1))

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
    tap(144, 520)                      # 进调参页
    time.sleep(1.2)
    assert page() == 1, "没进调参页"
    need_page(0)                       # 第 1 页：分区目标

    rows = []
    touched = []
    try:
        # ---- 第 1 页：分区目标，等宽改值 → 左缘不动，只有数值框里的像素变 ----
        im0 = shot("tune_z0_p1_before.png")
        l0 = [value_left(im0, r) for r in range(4)]
        exp0 = [want_left(start[pid]) for pid, _, _ in PAGES[0]]
        rows.append(("基线（第 1 页）：数值左缘 = 右缘 − 文字宽",
                     all(l is not None and abs(l - e) <= INK_TOL for l, e in zip(l0, exp0)),
                     "实测 %s，按参数算 %s（容差 ±%d）" % (l0, [round(e) for e in exp0], INK_TOL)))
        pid = 0x0D
        cur = start[pid]
        v1 = 38.0 if abs(cur - 36.5) < 0.05 else 36.5
        esp("p set 0x%02X %.1f" % (pid, v1))
        touched.append(pid)
        time.sleep(2.0)
        im1 = shot("tune_z1_zone3.png")
        l1, out = value_left(im1, 2), changed_outside(im0, im1, 2)
        rows.append(("zone3 目标 %.1f→%.1f：就地改、左缘不动" % (cur, v1),
                     l1 is not None and abs(l1 - want_left(v1)) <= INK_TOL and out == 0,
                     "左缘 %s → %s（按值算 %d）；数值框以外变了的像素 %d（应为 0）" % (l0[2], l1, want_left(v1), out)))
        esp("p set 0x%02X %.3f" % (pid, cur))
        touched.remove(pid)
        time.sleep(2.0)

        # ---- 翻到第 2 页 ----
        need_page(1)
        time.sleep(0.5)
        im2 = shot("tune_z2_p2_before.png")
        l2 = [value_left(im2, r) for r in range(4)]
        u2 = [unit_right(im2, r) for r in range(4)]
        exp2 = [want_left(start[pid]) for pid, _, _ in PAGES[1]]
        rows.append(("基线（第 2 页）：数值左缘与单位右缘",
                     all(l is not None and abs(l - e) <= INK_TOL for l, e in zip(l2, exp2)) and None not in u2,
                     "左缘 %s（按参数算 %s），单位右缘 %s" % (l2, [round(e) for e in exp2], u2)))

        # ① 制冷目标温度（第 2 页第 1 行）：位数变化 → 左缘平移一个数字的宽，单位不动。
        #    手动 TEC 暂停时改它不驱动任何输出（只是下次启动写入模块的目标）。
        cur2 = start[0x0F]
        v2 = 12.0 if cur2 < 10.0 else 1.0
        esp("p set 0x0F %.1f" % v2)
        touched.append(0x0F)
        time.sleep(2.0)
        im3 = shot("tune_z3_cooltgt.png")
        l3, u3, out3 = value_left(im3, 0), unit_right(im3, 0), changed_outside(im2, im3, 0)
        dl = None if None in (l2[0], l3) else l3 - l2[0]
        # 位数增（1.0 → 12.0）：数值右对齐、往左长，墨迹左缘往左挪一个数字的宽（负的 19–23px）；位数减反过来。
        # 两个值的首字都是 1，首字留白相互抵消。原来把增减的符号写反了（2026-12-10 上机：平移 −21px 被判 FAIL）。
        grow = cur2 < 10.0 <= v2
        shift_ok = dl is not None and (-23 <= dl <= -19 if grow else 19 <= dl <= 23)
        rows.append(("cool_tgt %.1f→%.1f（位数%s）" % (cur2, v2, "增" if grow else "减"),
                     shift_ok and u3 is not None and u2[0] is not None and abs(u3 - u2[0]) <= 1 and out3 == 0,
                     "数值左缘 %s → %s（平移 %s px，期望往%s 19–23）；单位右缘 %s → %s；框外变了 %d px"
                     % (l2[0], l3, dl, "左" if grow else "右", u2[0], u3, out3)))
        esp("p set 0x0F %.3f" % cur2)
        touched.remove(0x0F)
        time.sleep(2.0)

        # ①b 制热目标温度（第 2 行）：等宽改值 → 左缘 = 按值算的
        curh = start[0x10]
        vh = 38.0 if curh > 40.0 else 45.0
        esp("p set 0x10 %.1f" % vh)
        touched.append(0x10)
        time.sleep(2.0)
        im4b = shot("tune_z4b_heattgt.png")
        l4b = value_left(im4b, 1)
        rows.append(("heat_tgt %.1f→%.1f" % (curh, vh), l4b is not None and abs(l4b - want_left(vh)) <= INK_TOL,
                     "左缘 %s（按值算 %d）" % (l4b, want_left(vh))))
        esp("p set 0x10 %.3f" % curh)
        touched.remove(0x10)
        time.sleep(2.0)

        # ② body_hot：等宽改值 → 左缘 = 按值算的
        curb = start[0x03]
        vb = 38.0 if curb < 37.95 else 37.0
        esp("p set 0x03 %.1f" % vb)
        touched.append(0x03)
        time.sleep(2.0)
        im4 = shot("tune_z4_bodyhot.png")
        l4 = value_left(im4, 2)
        rows.append(("body_hot %.1f→%.1f" % (curb, vb), l4 is not None and abs(l4 - want_left(vb)) <= INK_TOL,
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
                 all(abs(now.get(p, -1e9) - start[p]) < 0.001 for p in (0x0D, 0x0F, 0x10, 0x03)),
                 "zone3 %.3f→%.3f，cool_tgt %.3f→%.3f，heat_tgt %.3f→%.3f，body_hot %.3f→%.3f" % (
                     start[0x0D], now.get(0x0D, float("nan")), start[0x0F], now.get(0x0F, float("nan")),
                     start[0x10], now.get(0x10, float("nan")), start[0x03], now.get(0x03, float("nan")))))
    tap(84, 28)                       # 回首页
    ok = True
    for name, r, detail in rows:
        ok &= r
        print("%-38s %-4s %s" % (name, "PASS" if r else "FAIL", detail))
    print("tune_refresh_check: %d/%d PASS" % (sum(1 for r in rows if r[1]), len(rows)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
