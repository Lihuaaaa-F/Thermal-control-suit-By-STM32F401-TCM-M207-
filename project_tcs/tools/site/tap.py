#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tap.py — 用探针写 g_tap_inject 合成一次触摸（走与真手指相同的 LVGL 路径）

用法：python project_tcs/tools/site/tap.py X Y [mode] [--pump | --fan]
    mode 1 = 150ms 按压（默认）
    mode 2 = 持续按住，直到再发一次 mode 0（tap.py 0 0 0）
    --pump / --fan：模式页上放行"手动页两行水泵键" / "底栏风扇键"（2026-12-10；默认不放行，老用法不变）。
        放行还要过屏端判据（手动温控模式 + 主控在线，site_common.manual_reader）。
        制冷 / 制热 / 分区加减 / 切换模式没有放行口——带了开关也点不到。
注意（2026-11-24 踩过）：固件按"序号变化"取坐标，所以**必须最后写序号**。先写序号会让固件
读到上一次的坐标——当时点"切自动"却切换了风扇，查了半天是工具的竞态，不是固件问题。
写入序列与回读校对已在 site_common.tap_guarded 里（含模式页执行器禁区，S-G x3）。
前提：产物里有 g_tap_inject（诊断钩子；PROD 交付档不含）。
"""
import argparse
import sys

import site_common as sc


def main():
    ap = argparse.ArgumentParser(description="合成一次触摸（带执行器禁区）")
    ap.add_argument("x", type=int)
    ap.add_argument("y", type=int)
    ap.add_argument("mode", nargs="?", type=int, default=1)
    ap.add_argument("--pump", action="store_true", help="模式页上放行手动页水泵键（还要过屏端判据）")
    ap.add_argument("--fan", action="store_true", help="模式页上放行底栏风扇键（还要过屏端判据）")
    a = ap.parse_args()
    x, y, mode = a.x, a.y, a.mode
    mb = sc.load_mb()
    # 禁区在 tap_guarded 里：模式页（页码 4）上落在制冷/制热/风扇/切自动的矩形里会抛 TapRefused。
    # 两个调用分支分开写、不拼字典：check_site_tap_guard 的 R5 / R6 要求放行参数只出现在
    # "带屏端判据的那一次调用"里（2026-12-10）。
    note = ""
    if a.pump and a.fan:
        seq = sc.tap_guarded(mb, x, y, mode, allow=("pump", "fan"), manual=sc.manual_reader(mb))
        note = " 放行=pump,fan"
    elif a.pump:
        seq = sc.tap_guarded(mb, x, y, mode, allow=("pump",), manual=sc.manual_reader(mb))
        note = " 放行=pump"
    elif a.fan:
        seq = sc.tap_guarded(mb, x, y, mode, allow=("fan",), manual=sc.manual_reader(mb))
        note = " 放行=fan"
    else:
        seq = sc.tap_guarded(mb, x, y, mode)
    print("tap seq=%d mode=%d (%d,%d)%s" % (seq, mode, x, y, note))
    return 0


if __name__ == "__main__":
    sys.exit(main())
