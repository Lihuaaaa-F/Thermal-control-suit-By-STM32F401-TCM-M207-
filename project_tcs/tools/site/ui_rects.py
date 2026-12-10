#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ui_rects.py — 台架档"控件坐标导出"的主机侧（WP-ZONE，2026-12-09；显示安全第 ③ 道）

屏端台架档在 ui_goto 时清零登记表，每建一个控件就把它的屏幕矩形登记进 g_ui_rects
（每条 x, y, w, h, kind：1 可点键、2 卡片、3 状态块）。本工具逐页走一遍，把登记表读出来查：
  ① 全在屏内（0..1024 × 0..600）；
  ② 可点键高 ≥ 64（例外只有两处 40 高的旧键：左上角"‹ 返回"、手动页标题行的体温读数）；
  ③ 互不嵌套的两个可点键，水平或垂直方向至少有一个方向间距 ≥ 16（嵌套的——行卡片套着自己的加减键——不算）；
  ④ 模式页（手动页 / 自动页）上每一个可点键，要么整块落在 site_common 那份执行器禁区表里
     （tap_guarded 拒得掉），要么在下面这份白名单里（返回 / 暂停 / 阀键 / 水箱信息块 / 体温读数 / 急停）。
     这一条是把"禁区表"和"屏上真实的键"对上——版面改了而禁区表没改，这里红。
自动页在台架上要靠冻结输入摆出来（ui_inject：mode=1、主控在线），不会向主控发任何命令。

用法：TCS_ELF=build-bench/tcs_main.elf python project_tcs/tools/site/ui_rects.py [--json 输出.json]
"""
import argparse
import json
import struct
import sys
import time

import site_common as sc
import ui_inject

CMD_HOME, CMD_TUNE, CMD_CHART, CMD_CONN, CMD_MODE, CMD_TUNE_PAGE = 13, 3, 4, 5, 17, 11
# 模式页上不是执行器、所以不在禁区里的可点键：(x, y, w, h)
MODE_ALLOW = (
    (24, 8, 120, 40),                                    # 返回
    (336, 8, 192, 40),                                   # 手动页标题行的体温读数（进曲线页）
    (32, 128, 504, 64), (32, 288, 504, 64),              # 手动页水箱信息块（进曲线页）
    (32, 128, 464, 64), (528, 128, 464, 64),             # 自动页水箱信息块
    (712, 128, 128, 64), (712, 288, 128, 64),            # 两路 TEC 的"暂停"（关断方向）
) + tuple((656 + 88 * z, y, 72, 64) for y in (208, 368) for z in range(4))   # 阀键（模拟开关）
ESTOP = (768, 464, 216, 112)
SHORT_KEYS = ((24, 8, 120, 40), (336, 8, 192, 40))       # 40 高的两处旧键
# 调参页"返回"与第 1 行卡片之间只有 8px：行顶 56 是 v1.4 UI 规范 R 节定死的版面（四行 88 + 间距 16 + 底栏，
# 上下都挪不出 8px）；点行卡片只是选中这一行，没有执行器动作。规范里没有"可点键间距 ≥ 16"的硬规定，那条是本工具
# 自定的判据——版面照规范建的就登记在这里放行，要改间距得先改规范。
NEAR_PAIRS = (((24, 8, 120, 40), (32, 56, 960, 88)),)
# 每页可点键的个数（ui_button 建出来的都算：首页 2 张水箱卡 + 风扇卡 + 底栏 4 个；调参页 4 张行卡 + 8 个加减键 +
# 底栏 3 个 + 返回；曲线 / 连接页只有返回；手动页 返回 + 体温读数 + 2 个信息块 + 6 个 TEC 键 + 6 个泵键 + 8 个阀键 +
# 风扇 + 切换 + 急停；自动页 返回 + 2 个信息块 + 8 个加减键 + 切换 + 急停）
WANT_KEYS = {"home": 7, "tune_p1": 16, "tune_p2": 16, "chart": 1, "conn": 1, "mode_manual": 27, "mode_auto": 13}

LINK_UP = dict(m207_online=1, body_ok=1, sensor_open=0, snap_age_ms=100, snap_seq=5, alarm=0,
               tec_known=3, dir1=1, dir2=2, tec_valid=3, tec_v1=-12.1, tec_i1=3.2, tec_v2=-11.8, tec_i2=2.9,
               tc1_act=15.2, tc2_act=44.8, body=36.6, zone=[36.5, 37.1, 36.9, 36.5], zone_tgt=[36.5] * 4,
               valve=0x18, pump_on=1, pump_mode=0, tank_hot=2, fan=1)


def inside(a, b):
    return b[0] <= a[0] and b[1] <= a[1] and a[0] + a[2] <= b[0] + b[2] and a[1] + a[3] <= b[1] + b[3]


def gap(a, b):
    """两个矩形的水平间距与垂直间距（重叠的那个方向记 0）。"""
    dx = max(a[0] - (b[0] + b[2]), b[0] - (a[0] + a[2]), 0)
    dy = max(a[1] - (b[1] + b[3]), b[1] - (a[1] + a[3]), 0)
    return dx, dy


def check(label, rects):
    bad = []
    for (x, y, w, h, k) in rects:
        if x < 0 or y < 0 or x + w > 1024 or y + h > 600:
            bad.append("出屏：(x %d, y %d, %d×%d, kind %d)" % (x, y, w, h, k))
    keys = [r for r in rects if r[4] == 1]
    # 登记表每条是 (x, y, w, h, kind) 五元组；下面的例外表 / 白名单 / 急停是四元组——比对一律取前四个。
    # 原来拿五元组直接 in 四元组表，永远对不上：40 高的两处旧键、白名单里的键、急停键全被报成问题
    #（2026-12-10 第一次上真机跑才发现——22 条里有 15 条是这么来的，把"自动页第二块水箱信息块画错了行"那条真问题淹没了）。
    def r4(r):
        return tuple(r[:4])

    for r in keys:
        if r[3] < 64 and r4(r) not in SHORT_KEYS:
            bad.append("可点键高 %d < 64：(x %d, y %d, %d×%d)" % (r[3], r[0], r[1], r[2], r[3]))
    for i in range(len(keys)):
        for j in range(i + 1, len(keys)):
            a, b = keys[i], keys[j]
            if inside(a, b) or inside(b, a):
                continue
            dx, dy = gap(a, b)
            pair = (r4(a), r4(b))
            if dx < 16 and dy < 16 and pair not in NEAR_PAIRS and pair[::-1] not in NEAR_PAIRS:
                bad.append("两个可点键间距不足 16：(x %d, y %d, %d×%d) 与 (x %d, y %d, %d×%d)（水平 %d、垂直 %d）"
                           % (a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], dx, dy))
    n = WANT_KEYS.get(label)
    if n is not None and len(keys) != n:
        bad.append("可点键个数 %d，应为 %d（版面变了？本文件的 WANT_KEYS 与禁区表要跟着改）" % (len(keys), n))
    if label.startswith("mode"):
        for r in keys:
            if any(inside(r, a) for a in sc.ACTUATOR_RECTS):
                continue
            if r4(r) in MODE_ALLOW or r4(r) == ESTOP:
                continue
            bad.append("模式页上这个可点键既不在禁区里、也不在白名单里：(x %d, y %d, %d×%d)" % r[:4])
        if not any(r4(r) == ESTOP for r in keys):
            bad.append("模式页上找不到急停键 %r" % (ESTOP,))
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=None)
    a = ap.parse_args()
    mb = sc.load_mb()
    A = {n: mb.nm_addr(n) for n in ("g_ui_cmd", "g_ui_rect_n", "g_ui_rects")}

    def cmd(n):
        mb.pr_write(A["g_ui_cmd"], struct.pack("<I", n))
        time.sleep(1.6)

    def read_rects():
        n = mb.pr_read("b32", A["g_ui_rect_n"], 1)[0]
        if n > 96:
            raise SystemExit("g_ui_rect_n = %d：超过登记表容量，屏端版面有问题" % n)
        raw = mb.pr_read("b32", A["g_ui_rects"], n * 5) if n else []
        return [tuple(raw[i:i + 5]) for i in range(0, len(raw), 5)]

    out, bad = {}, []
    # 调参页的子页号跨进页保留（不是每次进页都从第 1 页开始）：进页后现读，不是要的那页才翻。取法同 frame_matrix。
    a_tune_page = sc.static_of(mb.ELF, "tui_tune_next_page", "s_page")

    def tune_page():
        return mb.pr_read("b32", a_tune_page, 1)[0]

    try:
        ui_inject.release(mb)
        plan = []
        cmd(CMD_HOME)
        plan += [("home", [CMD_HOME], None)]
        plan += [("tune_p1", [CMD_TUNE], None), ("tune_p2", [CMD_TUNE], None)]
        plan += [("chart", [CMD_CHART], None), ("conn", [CMD_CONN], None)]
        plan += [("mode_manual", [CMD_HOME, CMD_MODE], dict(LINK_UP, mode=0))]
        plan += [("mode_auto", [CMD_HOME, CMD_MODE], dict(LINK_UP, mode=1))]
        for label, cmds, freeze in plan:
            if freeze is not None:
                ui_inject.freeze(mb, **freeze)
            for c in cmds:
                cmd(c)
            if label.startswith("tune_"):
                want = 0 if label == "tune_p1" else 1
                if tune_page() != want:
                    cmd(CMD_TUNE_PAGE)
                if tune_page() != want:
                    raise SystemExit("调参页没停在要查的子页上（要 %d，读到 %d）" % (want + 1, tune_page() + 1))
            rects = read_rects()
            out[label] = rects
            probs = check(label, rects)
            bad += ["%s：%s" % (label, p) for p in probs]
            print("[ui_rects] %-12s 控件 %2d（可点键 %2d）  %s" % (
                label, len(rects), sum(1 for r in rects if r[4] == 1), "ok" if not probs else "%d 个问题" % len(probs)))
            for p in probs:
                print("    " + p)
    finally:
        ui_inject.release(mb)
        cmd(CMD_HOME)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(out, f, ensure_ascii=False, indent=1)
        print("[ui_rects] 登记表已写到 %s" % a.json)
    if bad:
        print("[ui_rects] FAIL（%d 处）" % len(bad))
        return 1
    print("[ui_rects] PASS（%d 页）" % len(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
