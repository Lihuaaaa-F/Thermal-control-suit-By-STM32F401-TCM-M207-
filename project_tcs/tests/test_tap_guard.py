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
  5. 写入顺序仍然是 mode/x/y 先、序号最后，且写后回读一致（2026-11-24 的竞态教训）；
  6. （2026-12-10）显式放行口：只有调用方点名（allow 里带 "pump" / "fan"）**且**屏端判据说"手动温控模式 + 主控在线"
     **且**点落在放行矩形里，才放行手动页水泵键 / 底栏风扇键；放行矩形与其它禁区不相交，制冷 / 制热 /
     分区加减 / 切换模式没有任何放行口；判据是惰性的（够不着放行口的点不读探针）。
"""
import struct
import sys
from pathlib import Path

SITE = Path(__file__).resolve().parents[1] / "tools" / "site"
sys.path.insert(0, str(SITE))
import site_common as sc  # noqa: E402

G_TAP = 0x1000
S_PAGE = 0x2000
G_TCS = 0x3000                        # 屏端镜像 g_tcs（tcs_state_t：3 个 float 后是 tec1_on … esp_link_ok）


class FakeMB:
    """只实现 tap_guarded / manual_reader 用到的那几个探针操作。"""

    def __init__(self, page, mode=None, link=1):
        self.page = page
        self.writes = []          # 全部 pr_write（被拒时必须是空的）
        self.taps = []            # 成功注入的 (x, y, mode, seq)
        self.reads = 0            # 读 g_tcs 的次数（判据必须是惰性的）
        self.mode = mode          # None = 固件里没有 g_tcs 符号（nm_addr 抛 KeyError）
        self.link = link

    def nm_addr(self, name):
        if name == "g_tcs":
            if self.mode is None:
                raise KeyError(name)
            return G_TCS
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
        if addr == G_TCS + 12:
            self.reads += 1
            return [0, 0, 0, self.mode, 0, 0, 1, 1, self.link][:k]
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

    # 7) 2026-12-10：显式放行口（手动页水泵键 / 底栏风扇键）。
    #    背景：用户要求"泵要能在手动页面里手动开关""急停后风扇自动开，但要能用开关关掉"，真机验收要点这两类键。
    #    放行 = 调用方点名 + 屏端判据成立 + 点在放行矩形里；三者缺一仍拒且不写探针。
    def contains(big, small):
        return big[0] <= small[0] and small[2] <= big[2] and big[1] <= small[1] and small[3] <= big[3]

    def overlaps(a, b):
        return sc._overlaps(a, b)

    def go(mb, x, y, page, **kw):
        """带放行参数的一次注入；返回 True = 注入了一拍。"""
        try:
            sc.tap_guarded(mb, x, y, 1, lambda: page, **kw)
        except Exception as e:
            print("    FAIL: (%d,%d) %r 应放行却抛了 %r" % (x, y, kw, e))
            return False
        return len(mb.taps) == 1

    def no(mb, x, y, page, **kw):
        """带放行参数也必须被拒，且不写探针。"""
        try:
            sc.tap_guarded(mb, x, y, 1, lambda: page, **kw)
        except sc.TapRefused:
            return mb.writes == []
        except Exception as e:
            print("    FAIL: (%d,%d) %r 抛的不是 TapRefused 而是 %r" % (x, y, kw, e))
            return False
        print("    FAIL: (%d,%d) %r 没被拒（放行口漏了）" % (x, y, kw))
        return False

    yes = lambda: True
    BOTH = {"allow": ("pump", "fan"), "manual": yes}
    pump_keys = [(240 + 104 * k + 44, 208 + 32) for k in range(3)] + \
                [(240 + 104 * k + 44, 368 + 32) for k in range(3)]      # 两行"自动 / 开 / 关"的键心
    fan_key = (32 + 116, 472 + 48)

    # 7a 结构：放行矩形是从禁区里抠出来的——落在对应禁区矩形内，且与其它任何一个禁区矩形不相交
    for r in sc.PUMP_ALLOW_RECTS:
        owners = [f for f in sc.ACTUATOR_RECTS if contains(f, r)]
        check(len(owners) == 1 and owners[0] in sc.ACTUATOR_RECTS[4:6],
              "泵键放行矩形 %r 应恰好落在两行泵键禁区之一里，实际 %r" % (r, owners))
        check(all(not overlaps(r, f) for f in sc.ACTUATOR_RECTS if f not in owners),
              "泵键放行矩形 %r 不得与其它禁区相交" % (r,))
    owners = [f for f in sc.ACTUATOR_RECTS if contains(f, sc.FAN_ALLOW_RECT)]
    check(owners == [sc.ACTUATOR_RECTS[7]], "风扇放行矩形应落在底栏禁区里，实际 %r" % (owners,))
    check(not any(overlaps(sc.FAN_ALLOW_RECT, f) for f in sc.ACTUATOR_RECTS[:7]),
          "风扇放行矩形不得与其它禁区相交")
    switch = (sc.FAN_ALLOW_RECT[2], 472, sc.ACTUATOR_RECTS[7][2], 568)       # 底栏禁区里风扇键右边那块 = 切换模式
    check(not any(overlaps(r, switch) for r in sc.PUMP_ALLOW_RECTS + (sc.FAN_ALLOW_RECT,)),
          "切换模式键区 %r 不得有任何放行矩形" % (switch,))
    check(sc.PUMP_ALLOW_RECTS[1][1] == sc.ACTUATOR_RECTS[6][3],
          "泵2 行的放行矩形应从分区加减键带的下沿起（两者重叠的 4px 永远不放行）")
    check(sc.ALLOW_KEYS == ("pump", "fan"), "放行口只有 pump / fan 两个")

    # 7b 默认不放行：不点名 / 不给判据 / 判据说自动模式 / 判据抛异常——键心一律被拒
    for (px, py) in pump_keys + [fan_key]:
        for kw in ({}, {"allow": ("pump", "fan")}, {"manual": yes},
                   {"allow": ("pump", "fan"), "manual": lambda: False},
                   {"allow": ("pump", "fan"), "manual": lambda: 1 / 0},
                   {"allow": ("tec", "zone"), "manual": yes}):
            mb = FakeMB(4)
            check(no(mb, px, py, 4, **kw), "泵键 / 风扇键 (%d,%d) 在 %r 下应被拒且不写探针" % (px, py, kw))

    # 7c 放行：点名 + 判据成立，键心一拍注入；点错名（泵键点名 fan、风扇键点名 pump）仍拒
    for (px, py) in pump_keys:
        check(go(FakeMB(4, 0), px, py, 4, allow=("pump",), manual=yes), "手动模式下泵键 (%d,%d) 应放行" % (px, py))
        check(no(FakeMB(4, 0), px, py, 4, allow=("fan",), manual=yes), "泵键 (%d,%d) 只点名 fan 时应被拒" % (px, py))
    check(go(FakeMB(4, 0), fan_key[0], fan_key[1], 4, allow=("fan",), manual=yes), "手动模式下底栏风扇键应放行")
    check(no(FakeMB(4, 0), fan_key[0], fan_key[1], 4, allow=("pump",), manual=yes), "风扇键只点名 pump 时应被拒")
    mb = FakeMB(4, 0)
    check(go(mb, pump_keys[0][0], pump_keys[0][1], 4, allow=("pump", "fan"), manual=yes) and len(mb.taps) == 1,
          "两个都点名时泵键放行一拍")
    # 放行的注入仍是 mode/x/y 先、序号最后
    mb = FakeMB(4, 0)
    try:
        sc.tap_guarded(mb, pump_keys[0][0], pump_keys[0][1], 2, lambda: 4, allow=("pump",), manual=yes)
    except sc.TapRefused as e:
        check(False, "手动模式下泵键应放行（注入顺序用例的前置）：%r" % (e,))
    check(len(mb.taps) == 1 and mb.taps[0][0:3] == (pump_keys[0][0], pump_keys[0][1], 2) and mb.taps[0][3] == 1,
          "放行的注入参数应为 (x,y,mode=2) 且序号递增，实际 %r" % (mb.taps,))

    # 7d 放行口够不着的：TEC 键、泵2 行顶 4px 重叠带、分区加减键、切换模式键——两个都点名也不行
    zone_keys = [(32 + 248 * z + kx + 44, 340) for z in range(4) for kx in (12, 116)]
    untouchable = [(624, 160), (928, 160), (624, 320), (928, 320),               # 制冷 / 制热
                   (284, 368), (540, 371),                                        # 泵2 行顶与分区加减键带重叠的 4px
                   (264, 500), (300, 520), (500, 567), (743, 520)] + zone_keys   # 切换模式（含风扇键右沿外侧 1px）
    for (px, py) in untouchable:
        check(no(FakeMB(4, 0), px, py, 4, **BOTH), "(%d,%d) 没有放行口，点名也不得放行" % (px, py))
    # 风扇放行矩形的边界：左闭右开
    fx0, fy0, fx1, fy1 = sc.FAN_ALLOW_RECT
    check(go(FakeMB(4, 0), fx0, fy0, 4, allow=("fan",), manual=yes), "风扇放行矩形左上角放行（左闭）")
    check(no(FakeMB(4, 0), fx1, 500, 4, **BOTH), "风扇放行矩形右边界 (%d,500) 是切换模式，不放行（右开）" % fx1)

    # 7e 判据是惰性的：点不在禁区里 / 在别的页 / 在没有放行口的禁区里，都不读屏端状态（一次读屏停 ~0.16 s）
    for (pg, px, py) in ((4, 776, 160), (4, 790, 482), (0, 376, 520), (1, 624, 160), (4, 624, 160), (4, 300, 520)):
        mb = FakeMB(pg, 0)
        try:
            sc.tap_guarded(mb, px, py, 1, lambda: pg, **BOTH)
        except sc.TapRefused:
            pass
        check(mb.reads == 0, "(%d,%d) 页 %d 不够着放行口，不得读屏端状态（读了 %d 次）" % (px, py, pg, mb.reads))
    mb = FakeMB(4, 0)
    go(mb, pump_keys[0][0], pump_keys[0][1], 4, allow=("pump",), manual=yes)
    check(mb.reads == 0, "调用方自带判据时 tap_guarded 不另外读屏")
    mb = FakeMB(4, 0)
    check(go(mb, pump_keys[0][0], pump_keys[0][1], 4, allow=("pump",), manual=sc.manual_reader(mb)) and mb.reads == 1,
          "用 manual_reader 时放行一次泵键应恰好读一次屏端状态")

    # 7f manual_reader：读屏端镜像 g_tcs（偏移 12 起 9 字节），只有"手动 + 主控在线"才 True
    check(sc.manual_reader(FakeMB(4, 0, 1))(), "手动模式 + 主控在线 → 放行判据成立")
    check(not sc.manual_reader(FakeMB(4, 1, 1))(), "自动模式 → 判据不成立（模式页是自动版面）")
    check(not sc.manual_reader(FakeMB(4, 0, 0))(), "屏端认为主控不在线 → 判据不成立")
    for bad in (2, 255):
        check(not sc.manual_reader(FakeMB(4, bad, 1))(), "镜像里的 mode=%d 不是 0/1 → 判据不成立" % bad)
    check(not sc.manual_reader(FakeMB(4, None, 1))(), "固件里没有 g_tcs 符号 → 判据不成立（不抛）")

    # 7g 其它页不受放行口影响：首页风扇卡 / 导航键照旧放行，且不读屏端状态
    for (px, py) in ((144, 520), (376, 520), (608, 520), (624, 160)):
        mb = FakeMB(0, 1, 0)                                    # 自动模式 + 不在线：与放行口无关
        check(go(mb, px, py, 0, **BOTH) and mb.reads == 0, "首页 (%d,%d) 应照旧放行且不读屏端状态" % (px, py))

    print("test_tap_guard: PASS=%d FAIL=%d" % (checks - fails, fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
