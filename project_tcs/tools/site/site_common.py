#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""site_common.py — 现场工具公共部分（路径、探针控制台加载、带禁区的触摸注入）

所有 site 工具都从仓库根直接运行，不依赖任何临时目录：
    python project_tcs/tools/site/<脚本>.py ...
环境变量：
    TCS_SITE_DIR   桥的日志/命令文件目录（默认 %TEMP%\\tcs_site）
    TCS_ELF        H743 ELF 路径（默认 project_tcs/build/tcs_main.elf，相对 project_tcs）
"""
import importlib.util
import os
import re
import struct
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent                      # project_tcs/
SITE_DIR = Path(os.environ.get("TCS_SITE_DIR") or (Path(os.environ.get("TEMP", ".")) / "tcs_site"))
LOG = SITE_DIR / "esp_out.log"                    # esp_bridge.py 的串口日志
CMD = SITE_DIR / "esp_cmd.txt"                    # 写一行命令进去，桥会取走并发给 ESP32

# ---------------------------------------------------------------------------
# 执行器禁区（S-G x3，2026-11-26；起因是 D7 事故）
#
# 2026-11-26 D7 第一次跑 estop_matrix：模式页"点按"那一行用 tap(632,388) 去点确认框的"取消"，
# 确认框已经不在了，这一下落在 TEC2"制冷"上——主控向 M207 发了一条真实的 TEC2 制冷命令
# （约 1 秒后被同一行的"按住 2 秒"急停关掉）。用户明确要求不做任何驱动 TEC 的操作：
# 这类工具必须**从结构上**做不到，而不是靠坐标碰巧对。
#
# 坐标来源：project_tcs/App/lvgl_ui/tui_p4_mode.c 的版面宏（TKEY_X / PKEY_X / ZCARD_Y+ZKEY_Y / FAN_X /
# SWITCH_X；2026-12-09 WP-ZONE 改版时按宏逐个算出），再用台架档的控件坐标登记（g_ui_rects，
# tools/site/ui_rects.py 导出）与真机帧逐页核对。模式页（页码 4）上会让执行器动作的控件矩形
# (x0, y0, x1, y1)，左闭右开：
#   手动页：TEC1 / TEC2 行的"制冷""制热"；两行水泵键"自动 / 开 / 关"（整行）；风扇；切换到自动模式
#   自动页：四张分区卡的 − ＋ 键（改的是模拟体温——自动逻辑按它开关冷热阀、会把 TEC 带起来）
# 页码（s_page = 4）分不出当前是手动页还是自动页，所以两种版面的键区**一律**列入禁区——宁可整条
# 工具不跑，也不让任何一下点击落到执行器键上（D7 的教训：坐标碰巧对不算护栏）。
# "暂停"键、"急停"键、阀键、水箱信息块不在此表：暂停 / 急停是关断方向 / 安全入口，必须可点；
# 阀只是主控内存里的模拟开关，不驱动实物；水箱信息块点了只是进曲线页。
# 2026-12-09 逐个核对过现有 site 工具的点击坐标（estop_matrix / tune_refresh_check / dlg_timing），
# 没有一个落在里面。改了模式页版面就必须先改这张表——否则护栏会把新的键区漏掉。
ACTUATOR_RECTS = (
    (560, 128, 688, 192), (864, 128, 992, 192),      # 手动页 TEC1 行：制冷、制热（TKEY_X(0) / TKEY_X(2)，宽 128）
    (560, 288, 688, 352), (864, 288, 992, 352),      # 手动页 TEC2 行：制冷、制热
    (232, 208, 544, 272), (232, 368, 544, 432),      # 手动页：泵1 / 泵2 的"自动 / 开 / 关"（PKEY_X(0)..PKEY_X(2)+88，外扩 8px）
    (32, 308, 992, 372),                             # 自动页：四张分区卡的 − ＋ 键（ZCARD_Y + ZKEY_Y 起，高 64）
    (32, 472, 744, 568),                             # 风扇（FAN_X..+FAN_W）、切换模式（SWITCH_X..+SWITCH_W；自动页 32..712）
)
# 2026-12-09（WP-ZONE）：模式页改为手动页四行（水箱 + 泵与阀）与自动页分区卡，"温控 | 水泵"标签页取消，
# 禁区按新版面重算（旧表：2026-11-27 U2 版面 + WP-PUMP 水泵标签页两行）。
MODE_PAGE = 4                                        # s_page：0 首页 1 调参 2 曲线 3 连接 4 模式（手动页 / 自动页同页码）

# ---------------------------------------------------------------------------
# 2026-12-10：两类键的**显式**放行口（默认不放行，现有调用方一个都不用改）。
# 用户要求"泵要能在手动页面里手动开关""急停后风扇自动开，但要能用开关关掉"，真机验收必须点这两类键。
# 放行要同时满足三条，缺一条照样 TapRefused：
#   1) 调用方在 allow 里点名 "pump"（手动页两行水泵键：自动 / 开 / 关——继电器与水泵，不是 TEC）
#      或 "fan"（底栏风扇键；"切换模式"在 x 280 起，不在放行范围里）；
#   2) 点落在下面的放行矩形里。放行矩形是从禁区里**抠出来**的：与任何一个禁区矩形都不相交
#      （泵2 行顶 4px 与自动页分区加减键带有重叠，抠掉不放行；页码分不出两种版面，重叠的那一条永远不点）；
#   3) manual() 说屏端此刻是手动温控模式（模式页在手动模式下才是手动版面；不给 manual = 不放行）。
# TEC 键（制冷 / 制热）、自动页分区加减键、切换模式键没有放行口：要放行只能改这张表，并过 test_tap_guard。
# "_overlaps" 只给 test_tap_guard 查"放行矩形与其它禁区不相交"用。
PUMP_ALLOW_RECTS = ((232, 208, 544, 272), (232, 372, 544, 432))   # 泵1 行整行；泵2 行从 y 372 起
FAN_ALLOW_RECT   = (32, 472, 264, 568)                             # FAN_X=32 宽 232 → 32..264；BAR_Y 472 高 96
ALLOW_KEYS       = ("pump", "fan")


class TapRefused(RuntimeError):
    """要注入的点击落在执行器禁区里——宁可整条工具不跑，也不发执行器命令。"""


def _inside(r, x, y):
    x0, y0, x1, y1 = r
    return x0 <= x < x1 and y0 <= y < y1


def _overlaps(a, b):
    ax0, ay0, ax1, ay1 = a
    bx0, by0, bx1, by1 = b
    return ax0 < bx1 and bx0 < ax1 and ay0 < by1 and by0 < ay1


def static_of(elf, func, want=None):
    """从 ELF 反汇编里取函数用到的静态变量地址（字面量池里的 .word）。
    为什么要这么绕：ELF 里有同名的静态变量 s_page（界面的页码在 tui.c，调参页的子页号在 tui_p1.c），按名字查 nm
    取到是哪一个全看链接顺序。2026-12-10 上机吃过亏：调参页停在子页 2、工具又"翻回第 1 页"翻到了第 2 页，
    本来要点某一行却点到了另一页的同一位置。want 给了就只在 nm 里叫这个名字的符号里挑；返回地址，
    找不到 / 分不清抛 RuntimeError（宁可这条工具不跑）。"""
    names = set()
    if want:
        out = subprocess.run(["arm-none-eabi-nm", str(elf)], capture_output=True, text=True, check=True).stdout
        names = {int(m.group(1), 16) for m in re.finditer(r"^([0-9a-fA-F]{8}) \w+ " + re.escape(want) + r"$", out, re.M)}
    dis = subprocess.run(["arm-none-eabi-objdump", "-d", "--disassemble=" + func, str(elf)],
                         capture_output=True, text=True, errors="replace", check=True).stdout
    lits = [int(h, 16) for h in re.findall(r"\.word\s+0x([0-9a-f]{8})", dis)]
    hit = [a for a in lits if 0x20000000 <= a < 0x20100000 and (not names or a in names)]
    if len(hit) != 1:
        raise RuntimeError("%s：字面量池里%s的 RAM 地址有 %d 个（%s），分不出静态变量的地址" % (
            func, want or "", len(hit), ["0x%08X" % a for a in hit]))
    return hit[0]


def _page_reader(mb):
    """从固件里现读界面页码（tui.c 的 s_page）。
    按"tui_current 用到的那一个"取，不按名字：ELF 里调参页的子页号也叫 s_page，哪天链接顺序一变、按名字取到了它，
    这里"页码 == 模式页"就永远不成立，模式页的禁区等于没有。测试里的假 mb 没有 ELF，才退回按名字取。"""
    if getattr(mb, "ELF", None):
        addr = static_of(mb.ELF, "tui_current")
    else:
        addr = mb.nm_addr("s_page")
    return lambda: mb.pr_read("b8", addr, 1)[0]


def manual_reader(mb):
    """给 tap_guarded(allow=..., manual=...) 用的判据：屏端镜像 g_tcs.mode == 0（手动温控模式）且屏端认为主控在线。
    g_tcs 是最近一帧主控快照的镜像（main.c 的 snap_apply）。读不出来、值不是 0/1、链路不在 → False（不放行）。"""
    try:
        st_base = mb.nm_addr("g_tcs") + 12        # 3 个 float 之后：tec1_on tec2_on fan_on mode alarm(2) m207 body esp_link
    except Exception:
        return lambda: False

    def rd():
        try:
            st = list(mb.pr_read("b8", st_base, 9))
        except Exception:
            return False
        if len(st) != 9 or st[3] > 1:
            return False
        return st[3] == 0 and st[8] == 1
    return rd


def _explicitly_allowed(hit, x, y, allow, manual):
    """先看"点在放行矩形里且调用方点了名"，再问屏端判据（一次探针读会让屏停 ~0.16 s：够不着放行口的点不去读）。"""
    if not allow or manual is None:
        return False
    named = ("pump" in allow and any(_inside(r, x, y) for r in PUMP_ALLOW_RECTS)) or \
            ("fan" in allow and hit == ACTUATOR_RECTS[7] and _inside(FAN_ALLOW_RECT, x, y))
    if not named:
        return False
    try:
        return bool(manual())
    except Exception:
        return False


def tap_guarded(mb, x, y, mode=1, page=None, allow=(), manual=None):
    """注入一次触摸——**唯一**的实现（tools/site 下不许再有第二份写 g_tap_inject 的代码）。

    page: 返回当前页码的可调用对象；None = 从固件 s_page 现读。
    模式页（页码 4）上落在 ACTUATOR_RECTS 里 → 抛 TapRefused，一个字节都不写。
    其它页不查：同样的坐标在首页是导航键（例如 (376,520) 是模式键、(608,520) 是连接键）。
    allow / manual：两类键的显式放行口（见 PUMP_ALLOW_RECTS 上方的说明）。默认不放行；
    用法 tap_guarded(mb, x, y, 1, allow=("pump",), manual=sc.manual_reader(mb))。
    写入顺序必须是 mode/x/y 先、序号最后——固件按"序号变化"取坐标（2026-11-24 踩过：
    先写序号会让固件读到上一次的坐标，点"切自动"却切换了风扇）。
    写入后回读校对，不一致直接抛错。
    """
    if page is None:
        page = _page_reader(mb)
    if page() == MODE_PAGE:
        for r in ACTUATOR_RECTS:
            if _inside(r, x, y) and not _explicitly_allowed(r, x, y, allow, manual):
                x0, y0, x1, y1 = r
                raise TapRefused(
                    "拒绝注入 (%d,%d)：落在模式页执行器控件 (x %d..%d, y %d..%d) 里" %
                    (x, y, x0, x1 - 1, y0, y1 - 1))
    a = mb.nm_addr("g_tap_inject")
    mb.pr_write(a + 4, struct.pack("<III", mode, x, y))
    back = mb.pr_read("b32", a + 4, 3)
    if list(back) != [mode, x, y]:
        raise RuntimeError("tap: 写后回读不一致：%r != [%d, %d, %d]" % (back, mode, x, y))
    seq = (mb.pr_read("b32", a, 1)[0] + 1) & 0xFFFFFFFF
    mb.pr_write(a, struct.pack("<I", seq))
    return seq


def enter_project():
    """mb_console.py 按"在 project_tcs 根目录"解析相对路径，先切过去。"""
    os.chdir(PROJECT)


def load_mb():
    """加载 tools/mb_console.py（probe 读写、符号地址、RTT 直读）。"""
    enter_project()
    spec = importlib.util.spec_from_file_location("mbc", str(PROJECT / "tools" / "mb_console.py"))
    mb = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mb)
    return mb
