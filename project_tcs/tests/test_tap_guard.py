#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""test_tap_guard.py — 现场工具"带禁区的点击"主机自检（S-G x3；纯 Python，不碰探针）

起因（2026-11-26 D7）：estop_matrix 在模式页上点确认框的"取消"，确认框已经不在了，
那一下落到 TEC2"制冷"上——主控向 M207 发了一条真实的 TEC2 制冷命令。
用户要求"这类工具必须从结构上做不到"。于是禁区逻辑收进 site_common.tap_guarded，
本文件用假探针证明它真的拦得住：

  1. 模式页（页码 4）上，八个执行器矩形（两行制冷/制热、两行水泵键、自动页分区加减键、风扇 + 切换模式）
     里的点全部被拒，
     且**一个字节都没写进探针**（被拒 ≠ 写了一半）；
  2. 急停键、返回键、首页导航键放行（它们是操作而不是执行器动作）；
  3. 其它页上同样的坐标放行（首页 (376,520) 是模式键，不是制冷）；
  4. 默认用法（不传 page）从固件 s_page 现读页码，也照样拦；
  5. 写入顺序仍然是 mode/x/y 先、序号最后，且写后回读一致（2026-11-24 的竞态教训）。
"""
import struct
import sys
from pathlib import Path

SITE = Path(__file__).resolve().parents[1] / "tools" / "site"
sys.path.insert(0, str(SITE))
import site_common as sc  # noqa: E402

G_TAP = 0x1000
S_PAGE = 0x2000


class FakeMB:
    """只实现 tap_guarded 用到的那几个探针操作。"""

    def __init__(self, page):
        self.page = page
        self.writes = []          # 全部 pr_write（被拒时必须是空的）
        self.taps = []            # 成功注入的 (x, y, mode, seq)

    def nm_addr(self, name):
        return {"g_tap_inject": G_TAP, "s_page": S_PAGE}[name]

    def pr_write(self, addr, data):
        self.writes.append((addr, bytes(data)))
        if addr == G_TAP + 4:
            self._triple = list(struct.unpack("<III", data))
        elif addr == G_TAP:
            self._seq = struct.unpack("<I", data)[0]
            self.taps.append((self._triple[1], self._triple[2], self._triple[0], self._seq))

    def pr_read(self, fmt, addr, k=1):
        if addr == S_PAGE:
            return [self.page]
        if addr == G_TAP + 4:
            return list(getattr(self, "_triple", [0, 0, 0]))
        if addr == G_TAP:
            return [getattr(self, "_seq", 0)]
        return [0] * k


fails = 0
checks = 0


def check(cond, msg):
    global fails, checks
    checks += 1
    if not cond:
        print("    FAIL: %s" % msg)
        fails += 1


def refused(mb, x, y, page):
    """在 page 页上点 (x,y) 必须被拒，且探针没有被写。"""
    global checks
    try:
        sc.tap_guarded(mb, x, y, 1, lambda: page)
    except sc.TapRefused:
        return True
    except Exception as e:                    # 别的异常不算"拦住了"
        print("    FAIL: (%d,%d) page=%d 抛的不是 TapRefused 而是 %r" % (x, y, page, e))
        checks += 1
        return False
    print("    FAIL: (%d,%d) page=%d 没被拒（禁区失效）" % (x, y, page))
    checks += 1
    return False


def allowed(mb, x, y, page):
    global checks
    before = len(mb.taps)
    try:
        sc.tap_guarded(mb, x, y, 2, lambda: page)
    except Exception as e:
        print("    FAIL: (%d,%d) page=%d 应放行却抛了 %r" % (x, y, page, e))
        checks += 1
        return False
    checks += 1
    return len(mb.taps) == before + 1


def main():
    print("test_tap_guard: 模式页执行器禁区（site_common.tap_guarded）")

    # 0) 矩形表本身
    check(len(sc.ACTUATOR_RECTS) == 8,
          "ACTUATOR_RECTS 应有 8 个矩形（两行制冷/制热 + 两行水泵键 + 自动页分区加减键 + 风扇与切换模式）")
    check(sc.MODE_PAGE == 4, "MODE_PAGE 应是 4（s_page：0 首页 … 4 模式；手动页 / 自动页同页码）")
    src = (SITE / "site_common.py").read_text(encoding="utf-8")
    check("tui_p4_mode.c" in src and "真机帧" in src, "矩形表旁应写明坐标来源（版面宏 + 真机帧核对）")
    # WP-ZONE 版面（tui_p4_mode.c）：TEC 键 560/712/864 起宽 128、行顶 128 / 288 高 64；泵键 240 起步进 104 宽 88；
    # 分区加减键在四张卡（x 32+248z）的 +12 与 +116、y 308 高 64；风扇 32 宽 232；切换 280 宽 464
    check(sc.ACTUATOR_RECTS[:4] == ((560, 128, 688, 192), (864, 128, 992, 192), (560, 288, 688, 352), (864, 288, 992, 352)),
          "TEC 行的禁区应与 TKEY_X / TROW_Y 对上")
    check(sc.ACTUATOR_RECTS[4:6] == ((232, 208, 544, 272), (232, 368, 544, 432)), "泵键行应与 PKEY_X / PROP_Y 对上")
    check(sc.ACTUATOR_RECTS[6] == (32, 308, 992, 372), "自动页分区加减键应与 ZCARD_Y + ZKEY_Y 对上")
    check(sc.ACTUATOR_RECTS[7] == (32, 472, 744, 568), "风扇 / 切换模式应与 FAN_X / SWITCH_X 对上")

    # 1) 八个矩形内的点全被拒，且一个字节都没写
    for (x0, y0, x1, y1) in sc.ACTUATOR_RECTS:
        pts = [(x0, y0), (x1 - 1, y0), (x0, y1 - 1), (x1 - 1, y1 - 1),
               ((x0 + x1) // 2, (y0 + y1) // 2)]
        for (x, y) in pts:
            mb = FakeMB(4)
            ok = refused(mb, x, y, 4)
            check(ok, "矩形 (%d,%d)-(%d,%d) 内的 (%d,%d) 应被拒" % (x0, y0, x1, y1, x, y))
            check(mb.writes == [], "被拒的点击不得写探针（(%d,%d) 写了 %d 次）" % (x, y, len(mb.writes)))

    # 2) 操作键放行：急停键 / 返回键 / 首页导航键（模式页上急停键与返回键都在）
    mb = FakeMB(4)
    check(allowed(mb, 790, 482, 4), "急停键 (790,482) 在模式页应放行")
    mb = FakeMB(4)
    check(allowed(mb, 84, 28, 4), "返回键 (84,28) 在模式页应放行")
    for (px, py) in ((144, 520), (260, 200), (608, 520), (376, 520)):
        mb = FakeMB(0)
        check(allowed(mb, px, py, 0), "首页导航键 (%d,%d) 应放行" % (px, py))

    # 3) 矩形边界语义：左闭右开。右下角外侧点放行、左上角点拒绝
    #    （下边界外侧取 TEC1 行"制冷"的正下方 (560,192)：TEC2 行的正下方落在自动页分区加减键的禁区里，
    #     不再是"外侧"。）
    x0, y0, x1, y1 = sc.ACTUATOR_RECTS[0]
    check(refused(FakeMB(4), x0, y0, 4), "矩形左上角 (%d,%d) 属禁区（左闭）" % (x0, y0))
    check(allowed(FakeMB(4), x1, y0, 4), "矩形右边界外侧 (%d,%d) 放行（右开）" % (x1, y0))
    bx0, by0, bx1, by1 = sc.ACTUATOR_RECTS[0]
    check(allowed(FakeMB(4), bx0, by1, 4), "矩形下边界外侧 (%d,%d) 放行（下开）" % (bx0, by1))
    # WP-ZONE：两行水泵键 + 自动页分区加减键区的四个角与中心同样被拒（页码分不出手动 / 自动页，一律拒）
    for (px0, py0, px1, py1) in sc.ACTUATOR_RECTS[4:7]:
        for (px, py) in ((px0, py0), (px1 - 1, py0), (px0, py1 - 1), (px1 - 1, py1 - 1),
                         ((px0 + px1) // 2, (py0 + py1) // 2), (px1 - 40, py0 + 10)):
            mb = FakeMB(4)
            check(refused(mb, px, py, 4), "泵键行 / 分区加减键区 (%d,%d)-(%d,%d) 内的 (%d,%d) 应被拒" % (px0, py0, px1, py1, px, py))
            check(mb.writes == [], "被拒的泵键 / 加减键点击不得写探针（(%d,%d) 写了 %d 次）" % (px, py, len(mb.writes)))
    # 不是执行器的键放行：TEC1"暂停"（关断方向）、阀键（模拟开关）、水箱信息块与体温读数（只进曲线页）。
    # TEC2"暂停"（y 288..352）与自动页分区加减键带（y 308..372）重叠，页码分不出两种版面——它也被拒。
    for (px, py) in ((776, 160), (692, 240), (900, 400), (100, 160), (700, 300), (432, 28)):
        check(allowed(FakeMB(4), px, py, 4), "非执行器键 (%d,%d) 在模式页应放行" % (px, py))
    # 自动页分区卡的每一对加减键的键心都被拒（四张卡 × 两键）
    for z in range(4):
        for kx in (12, 116):
            cx, cy = 32 + 248 * z + kx + 44, 308 + 32
            check(refused(FakeMB(4), cx, cy, 4), "分区 %d 的加减键键心 (%d,%d) 应被拒" % (z, cx, cy))

    # 4) 其它页：同样的执行器坐标放行（首页同位是导航键）
    for page in (0, 1, 2, 3):
        check(allowed(FakeMB(page), 560, 300, page), "页码 %d 上 (560,300) 应放行" % page)

    # 5) 默认用法（page=None）：从固件 s_page 现读，模式页照样拦
    mb = FakeMB(4)
    try:
        sc.tap_guarded(mb, 560, 300, 1)
        check(False, "不传 page 时模式页 (560,300) 应被拒")
    except sc.TapRefused:
        check(mb.writes == [], "不传 page 被拒时也不得写探针")
    check(allowed(FakeMB(0), 560, 300, 0), "不传 page 时首页 (560,300) 应放行")

    # 6) 写入顺序与回读：mode/x/y 先写，序号最后；tap 记录里的三元素必须是本次参数
    mb = FakeMB(0)
    seq = sc.tap_guarded(mb, 123, 456, 2, lambda: 0)
    check(len(mb.taps) == 1 and mb.taps[0][0:3] == (123, 456, 2),
          "注入参数应为 (x=123,y=456,mode=2)，实际 %r" % (mb.taps,))
    check(seq == 1, "序号应从 0 递增到 1（固件按序号变化取坐标），实际 %r" % (seq,))

    print("test_tap_guard: PASS=%d FAIL=%d" % (checks - fails, fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
