#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""fb_diff.py — 两张整屏帧逐像素比对（UI 改动的帧缓冲取证；只读图片，不碰设备）

用法（project_tcs/ 下）：python tools/fb_diff.py <基线帧.png> <新帧.png> [差异图.png] [x0,y0,x1,y1 ...]
  - 图片来自 tools/fb_dump.py（1024×600）。
  - 逗号四元组是"允许不同"的矩形（左闭右开、上闭下开）：本次新增 / 预期会变的控件、台架档右下角的
    FPS 叠层（904,560,1024,600，每帧数字不同）等。矩形内的差异单独计数，不进差异区域表。
  - 差异图 = 新帧，其中矩形外不同的像素涂品红、矩形内不同的涂黄。
输出：不同像素总数、矩形内不同数、矩形外差异区域的包围盒（16px 网格聚成连通块）。
退出码：矩形外一个像素都不同 = 0；否则 1（`--no-fail` 则恒为 0，只想看数字 / 出差异图时用）。

为什么要有它：2026-12-07 扩展字库被换成旧口径，覆盖率 / 度量 / 诊断字符集三项门禁全绿，
只有拿真机帧和基线逐像素比才看得出"字变粗了"（docs/results/WP_PUMP_结果.md §6.3）。
依赖 numpy、Pillow（与 fb_dump.py 相同）。
"""
import sys

import numpy as np
from PIL import Image


def boxes_of(xs, ys, cell=16):
    """差异像素 → 包围盒列表：先落到 cell×cell 的格子里，8 邻域连通的格子并成一块。"""
    cells = {}
    for x, y in zip(xs, ys):
        cells.setdefault((x // cell, y // cell), []).append((int(x), int(y)))
    keys = list(cells)
    idx = {k: i for i, k in enumerate(keys)}
    parent = list(range(len(keys)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    for (cx, cy) in keys:
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                n = (cx + dx, cy + dy)
                if n in idx:
                    a, b = find(idx[(cx, cy)]), find(idx[n])
                    if a != b:
                        parent[a] = b
    groups = {}
    for k in keys:
        groups.setdefault(find(idx[k]), []).extend(cells[k])
    out = []
    for pts in groups.values():
        px = [p[0] for p in pts]
        py = [p[1] for p in pts]
        out.append((min(px), min(py), max(px) + 1, max(py) + 1, len(pts)))
    return sorted(out)


def main():
    args = [a for a in sys.argv[1:] if a != "--no-fail"]
    no_fail = "--no-fail" in sys.argv[1:]
    if len(args) < 2:
        print(__doc__)
        return 2
    a = np.asarray(Image.open(args[0]).convert("RGB")).astype(np.int16)
    b = np.asarray(Image.open(args[1]).convert("RGB")).astype(np.int16)
    rest = args[2:]
    out = None
    masks = []
    for t in rest:
        if "," in t:
            v = [int(x) for x in t.split(",")]
            if len(v) != 4 or not (v[2] > v[0] and v[3] > v[1]):
                print("矩形写法应为 x0,y0,x1,y1（x1>x0、y1>y0）：%s" % t)
                return 2
            masks.append(tuple(v))
        else:
            out = t
    if a.shape != b.shape:
        print("两帧尺寸不同：%s vs %s" % (a.shape, b.shape))
        return 2
    diff = np.abs(a - b).max(axis=2) != 0
    H, W = diff.shape
    inm = np.zeros_like(diff)
    for (x0, y0, x1, y1) in masks:
        inm[max(0, y0):min(H, y1), max(0, x0):min(W, x1)] = True
    inside = int((diff & inm).sum())
    outside = diff & ~inm
    ys, xs = np.nonzero(outside)
    name = lambda p: p.replace("\\", "/").split("/")[-1]
    print("%s vs %s  (%dx%d)" % (name(args[0]), name(args[1]), W, H))
    print("  不同像素总数      : %d" % int(diff.sum()))
    print("  矩形内不同        : %d   （矩形 %d 个）" % (inside, len(masks)))
    print("  矩形外不同        : %d" % int(outside.sum()))
    bx = boxes_of(xs, ys)
    print("  矩形外差异区域    : %d 个" % len(bx))
    for (x0, y0, x1, y1, n) in bx:
        print("    x %4d..%4d  y %4d..%4d  %6d px" % (x0, x1 - 1, y0, y1 - 1, n))
    if out:
        img = b.astype(np.uint8).copy()
        img[outside] = (255, 0, 255)
        img[diff & inm] = (255, 200, 0)
        Image.fromarray(img).save(out)
        print("  差异图            : %s （品红=矩形外，黄=矩形内）" % out)
    if int(outside.sum()) and not no_fail:
        print("FB_DIFF: DIFFERENT（矩形外有 %d 个像素不同）" % int(outside.sum()))
        return 1
    print("FB_DIFF: SAME（矩形外 0 个不同像素）" if masks else "FB_DIFF: SAME（逐像素相同）")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main())
