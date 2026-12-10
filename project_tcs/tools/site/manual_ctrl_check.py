#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""manual_ctrl_check.py — 手动模式可控性的真机验收（WP-UCON，用户 2026-12-10 六条要求；全程在 TEC 禁开闸下）

验的东西（每条都读主控 / 屏端里的真实状态，不看屏上画得像不像）：
  S0  前置        诊断档、禁开闸落着（status 行尾 tecgate=1）、模块在线、手动模式、页码读数可信
  S1  参数表      0x0F 制冷目标 = 1.0、0x10 制热目标 = 45.0（新参数，范围 1..20 / 30..45）
  S2  范围钳制    越界写入被钳到端点（rc=1）
  S3  目标进 M207 手动开 TEC 的启动沿把参数写进模块的设定温度（TCADJTEMP）；闸把“开”拦下（blk +1），直接问模块开关是 0
  S4  屏 → 主控   调参页第 2 页的 − ＋ 键改的就是这两个参数
  S5  风扇键·屏端 手动模式下点主页风扇卡：点击进了界面，屏端不拦
  S6  自动模式    点主页风扇卡：屏上出提示、不发命令、主控风扇不变
  S7  急停        急停后风扇自动开；屏端在急停里不拦风扇键；解除后风扇回到急停前的状态
  S8  泵          手动页两行泵键：开 / 关 / 自动（主控回读；刚开过的泵点“自动”后还要延停 30 秒才停）
  S8b 阀 → 泵     手动页阀键是模拟开关，阀开后这一路的泵跟着转
  S9  急停下的泵  进急停那一拍两泵强制开；用户点过的那一路按用户的走；“自动”交还给规则（强制运行）
  S10 TEC 红线    安全态里手动 TEC 参数仍然写不进去（-4）
  S11 收尾        两路 TEC 暂停、TCSW 全 0、参数回默认、落盘、回首页

**台架档点不到的那一段（2026-12-10 首轮上机查清）：**
屏上的风扇键 → 主控那条命令（cmd 5）只有交付档会发（台架档切的是本地风扇）。本工具只能跑在台架档上
（交付档没有注入点击的钩子），所以风扇键在真机上只能验到屏端这一半：点击进了界面、屏端的拦截判据放行 / 拦下。
主控那一半（cmd 5 在普通手动 / 急停 / 自动模式下的行为：急停后能用开关把风扇关掉、锁存期间保持关、解除后仍是关）
由主机用例盯着（esp32/tests/test_control_esp32.c 的 UC 段 + 变异 UC01–UC11），真机上要交付档 + 真手指，
或经网页发同一条命令——留给用户的 TEC 实测一起做。本工具把这几条如实记成 [SKIP]，不记 PASS。

安全（用户不在现场，全程不许 TEC 出力）：
  - 不点任何 TEC 键：制冷 / 制热在 tap_guarded 的禁区里，没有放行口。本工具只点首页风扇卡、手动页水泵键与阀键、
    手动页底栏风扇键、调参页加减键，其余翻页走台架档的走查命令。
  - “手动开 TEC”只用控制台 p set 0x09 / 0x0A（与屏键写的是同一个参数），且每一段之前都核一遍 tecgate=1，
    不是就中止——绝不发 tecgate 0。闸在 M207 服务入口把“开”丢掉。判据两条：blk 正好 +1（这一帧开被丢掉了），
    再用 m207 raw TCn:TCSW? 直接问模块（只读查询，闸放行；应答回写 g_tcs.tecN_on）——开关是 0。
  - tecsw（g_tcs.tecN_on）是命令与回显混用的字段：下命令那一刻它是命令值，只有模块的 TCSW 应答才把它改成回显值
    （平时没有谁周期性地回读 TCSW）。所以不能拿下命令之后立刻读到的 tecsw 当“模块回读”——首轮上机在这里误判过
    （6 条“出了力”全是这个原因）。
  - 禁开闸下“开”被拦掉之后，一问到模块的回读是关，内核就把方向参数自己清回暂停（control_manual_poll）——
    所以“TEC 运行中改目标 → 当拍改写模块设定”这条路径在本工具里验不到（要 TEC 真出力），留给用户的 TEC 实测。

用法：
    先起桥：python project_tcs/tools/site/esp_bridge.py（后台常驻；ESP_PORT=COM7）
    TCS_ELF=build-matrix/BENCH/tcs_main.elf python project_tcs/tools/site/manual_ctrl_check.py > <证据目录>/manual_ctrl_check.log 2>&1
前提：屏 = 台架档（有 g_tap_inject / g_ui_cmd / s_page），主控 = 诊断档，两端协议一致（屏端 g_tcs.esp_link_ok == 1）。
每一步点击之前都先读页码，页码不对就中止（不把点击落到别的页面上）。

工具自身的两件事（都会记进汇总）：
  - 注入的点击偶尔没进界面（屏的主循环被别的事卡过了 150ms 的合成按压窗口）。每次点击之后都看屏端报没报“按下”、
    再看主控状态；没生效就重点一次，第一次的诊断（界面收没收到、提示条、主控收到的屏命令）照实打印。
  - 探针偶发握不上手（CMSIS-DAP 应答错位），坏的时候屏被停在停机态；满 3 秒主控就按“断链 = 急停”落锁存——
    那是用户 2026-11-26 定的规则，不是被测行为。探针重试成功之后本工具重新核对主控状态，不在脚本自己的急停段里
    就 ack 掉再继续，并记一笔。
"""
import io
import os
import re
import struct
import sys
import time

import site_common as sc

LOG, CMD = sc.LOG, sc.CMD
NOISE = ("SNAP: [SNAPP]", "TMP117: [TMP117P]", "M207: [M207P]")
ID = dict(mode=0x06, tec1=0x09, tec2=0x0A, cool=0x0F, heat=0x10)
# 屏上坐标（来源：各页版面宏 + 台架档控件登记 ui_rects.py）
HOME_FAN = (640, 400)                       # 首页风扇卡 (532,352,460,96) 的文字区
PUMP = {(1, "auto"): (284, 240), (1, "on"): (388, 240), (1, "off"): (492, 240),
        (2, "auto"): (284, 400), (2, "on"): (388, 400), (2, "off"): (492, 400)}   # 手动页两行“自动 / 开 / 关”
PUMP_CMD = {(1, "auto"): 12, (1, "on"): 13, (1, "off"): 14, (2, "auto"): 15, (2, "on"): 16, (2, "off"): 17}
MODE_FAN = (148, 520)                       # 手动页底栏风扇键 (32..264, 472..568)
VALVE_P1_Z1 = (692, 240)                    # 手动页阀键：泵 1 · 腋下 (656..728, 208..272)，模拟开关
TUNE = {"p_row0": (920, 100), "m_row0": (808, 100), "p_row1": (920, 204), "m_row1": (808, 204)}   # 调参页 − ＋
CMD_HOME, CMD_TUNE, CMD_MODE, CMD_TUNE_PAGE = 13, 3, 17, 11
PARAM_REJECT_SAFE = -4                      # param_registry.h：安全态 / 急停 / 超温未解除
GPIOB_ODR = 0x58020414                      # H743 GPIOB 输出数据寄存器；bit14 = PB14（台架档本地闭环在驱动的 v1 风扇脚）

results, skips, notes = [], [], []
mb = None
A = {}
SCREEN = [0, 0, 0]      # 点击之前的计数：界面报过的“按下”、整页重建、提示条
health = [0]            # 上次看到的探针重试计数
IN_ESTOP = [False]      # 此刻是不是脚本自己按的急停（探针出错后的锁存恢复要看它）


def chk(cond, name, detail=""):
    results.append((name, bool(cond), detail))
    print("[CHK] %-60s %s%s" % (name, "PASS" if cond else "FAIL", ("  | " + detail) if detail else ""), flush=True)
    return bool(cond)


def skip(name, why):
    skips.append((name, why))
    print("[SKIP] %s\n        原因：%s" % (name, why), flush=True)


def note(msg):
    notes.append(msg)
    print("  [工具] %s" % msg, flush=True)


# ---------------- 主控控制台（经桥） ----------------
def con(cmd, timeout=5.0, pat=None):
    """发一条控制台命令，返回命令之后的那段日志原文（含周期行）。pat 给了就等到它出现。"""
    start = os.path.getsize(LOG)
    io.open(CMD, "w", encoding="utf-8").write(cmd + "\n")
    marker = ">>> " + cmd
    t0 = time.time()
    text = ""
    while time.time() - t0 < timeout:
        with open(LOG, "rb") as f:
            f.seek(start)
            text = f.read().decode("utf-8", "replace").replace("\r", "")
        i = text.find(marker)
        if i >= 0:
            body = text[i + len(marker):]
            if pat is not None:
                if re.search(pat, body):
                    return body
            elif "\ntcs " in body or body.endswith("\ntcs"):
                return body
        time.sleep(0.1)
    return text[text.find(marker) + len(marker):] if marker in text else ""


def show(cmd, body, n=4):
    lines = [l.strip() for l in body.splitlines() if l.strip() and l.strip() != "tcs" and not l.startswith("tcs ")
             and not any(k in l for k in NOISE) and not l.startswith(">>> ")]
    print("  >>> %s" % cmd)
    for l in lines[:n]:
        print("      " + l[:170])


def status(quiet=False):
    b = con("status")
    if not quiet:
        show("status", b, 2)

    def g(p, cast=int):
        m = re.search(p, b)
        return cast(m.group(1)) if m else None
    p1 = re.search(r"\bp1=(\d)/(\w+)", b)
    p2 = re.search(r"\bp2=(\d)/(\w+)", b)
    return dict(fan=g(r"\bfan=(\d+)%"), mode=g(r"\bmode=(\d)"), m207=g(r"\bm207=(\d)"),
                alarm=g(r"\balarm=0x([0-9A-Fa-f]+)", lambda s: int(s, 16)), state=g(r"\bstate=(-?\d)"),
                latch=g(r"\blatch=0x([0-9A-Fa-f]+)", lambda s: int(s, 16)),
                gate=g(r"\btecgate=(\d)"), blk=g(r"\bblk=(\d+)"),
                sw=g(r"\btecsw=(\d\d)", lambda s: (int(s[0]), int(s[1]))),
                p1=(int(p1.group(1)), p1.group(2)) if p1 else None,
                p2=(int(p2.group(1)), p2.group(2)) if p2 else None,
                raw=b)


def wait_status(expect, timeout=4.0):
    t0 = time.time()
    s = status(quiet=True)
    while not expect(s) and time.time() - t0 < timeout:
        time.sleep(0.35)
        s = status(quiet=True)
    return s


def wait_fan(val, timeout=3.0):
    return wait_status(lambda s: s["fan"] == val, timeout)


def log_since(pos):
    with open(LOG, "rb") as f:
        f.seek(pos)
        return f.read().decode("utf-8", "replace")


def h743_cmds_since(pos):
    """主控日志里（pos 之后）收到的屏命令：[(命令码, 结果)]。结果取 state=…（受理）/ rejected / CLAMP / unknown。"""
    out = []
    for m in re.finditer(r"TCS: H743 CMD (\d+) (-> state=|rejected|unknown|at the range end)", log_since(pos)):
        out.append((int(m.group(1)), {"-> state=": "ok", "rejected": "rejected", "unknown": "unknown",
                                      "at the range end": "clamp"}[m.group(2)]))
    return out


def fmt_cmds(cmds):
    return "、".join("CMD %d%s" % (c, "" if r == "ok" else "(" + r + ")") for c, r in cmds) or "无"


def plist():
    b = con("p list", 6.0)
    out = {}
    for l in b.splitlines():
        t = l.split()
        if len(t) >= 5 and re.match(r"^0x[0-9A-Fa-f]{4}$", t[0]):
            try:
                out[int(t[0], 16)] = (t[1], float(t[-3]), float(t[-2]), float(t[-1]))
            except ValueError:
                pass
    return out


def pset(i, v):
    b = con("p set 0x%02X %s" % (i, v))
    show("p set 0x%02X %s" % (i, v), b, 1)
    m = re.search(r"= (-?[\d.]+) -> rc=(-?\d+)", b)
    return (float(m.group(1)), int(m.group(2))) if m else (None, None)


def mq(ch, param):
    """只读查询模块参数（TCn:PARAM?）。应答行有两种：TCADJTEMP 走缓存镜像那一行（module TCADJTEMP ch=n = v），
    其余是 reply ch=n PARAM=v。"""
    b = con("m207 raw TC%d:%s?" % (ch, param), 6.0,
            r"(module %s ch=%d = |reply ch=%d %s=)" % (param, ch, ch, param))
    m = (re.search(r"module %s ch=%d = (-?[\d.]+)" % (param, ch), b)
         or re.search(r"reply ch=%d %s=(-?[\d.]+)" % (ch, param), b))
    return float(m.group(1)) if m else None


def gate_check():
    s = status(quiet=True)
    if s["gate"] != 1:
        raise SystemExit("中止：禁开闸状态变了（tecgate=%s）" % s["gate"])
    return s


# ---------------- 屏（经探针） ----------------
def static_of(func, want=None):
    """从 ELF 反汇编里取函数用到的静态变量地址（字面量池里的 .word）；实现和缘由见 site_common.static_of。"""
    return sc.static_of(mb.ELF, func, want)


def probe():
    global mb, A
    if mb is None:
        mb = sc.load_mb()
        A.update({n: mb.nm_addr(n) for n in ("g_ui_cmd", "g_tcs", "g_indev_pressed_reads", "g_ui_stat")})
        A["s_page"] = static_of("tui_current")                 # 界面的页码（tui.c 的 s_page）
        A["s_tune_page"] = static_of("tui_tune_next_page", "s_page")   # 调参页的子页号（tui_p1.c 的 s_page）
    return mb


def page():
    return mb.pr_read("b8", A["s_page"], 1)[0]


def tune_subpage():
    """调参页现在的子页：0 = 第 1 页（分区目标那四行），1 = 第 2 页（制冷 / 制热目标那四行）。"""
    return mb.pr_read("b32", A["s_tune_page"], 1)[0]


def pressed_reads():
    return mb.pr_read("b32", A["g_indev_pressed_reads"], 1)[0]


def check_probe_health():
    """探针握手失败后重试成功过 → 屏刚才可能被停了不止 3 秒，重新核对主控状态。"""
    n = getattr(mb, "PROBE_RETRIED", 0)
    if n == health[0]:
        return
    health[0] = n
    print("  [工具] 探针握手失败后重试成功（累计 %d 次）→ 核对主控状态" % n, flush=True)
    if IN_ESTOP[0]:
        return
    s = status(quiet=True)
    if s["state"] != 3:
        return
    note("屏被探针停在停机态超过 3 秒，主控按“断链 = 急停”落了锁存（latch=0x%02X）——不是被测行为，ack 后继续"
         % (s["latch"] or 0))
    for _ in range(3):
        con("ack")
        time.sleep(2.2)
        s = status(quiet=True)
        if s["state"] != 3:
            break


def walk(n, wait=1.8):
    check_probe_health()
    mb.pr_write(A["g_ui_cmd"], struct.pack("<I", n))
    time.sleep(wait)


def tap(x, y, want_page):
    if page() != want_page:
        raise SystemExit("中止：要点的页是 %d，屏上现在是 %d（不把点击落到别的页面上）" % (want_page, page()))
    return sc.tap_guarded(mb, x, y, 1, page)


def tap_pump(x, y):
    if page() != 4:
        raise SystemExit("中止：泵键在手动页（页码 4），屏上现在是 %d" % page())
    return sc.tap_guarded(mb, x, y, 1, page, allow=("pump",), manual=sc.manual_reader(mb))


def tap_mode_fan(x, y):
    if page() != 4:
        raise SystemExit("中止：风扇键在手动页（页码 4），屏上现在是 %d" % page())
    return sc.tap_guarded(mb, x, y, 1, page, allow=("fan",), manual=sc.manual_reader(mb))


def ui_head():
    """g_ui_stat[0..4]：整页重建次数、状态重画次数、…、提示条累计次数。"""
    return list(mb.pr_read("b32", A["g_ui_stat"], 5))


def screen_diag():
    return "%s；整页重建+%d、提示条+%d" % (
        "界面收到了点击" if pressed_reads() > SCREEN[0] else "界面没报按下（这次点击没进界面）",
        ui_head()[0] - SCREEN[1], ui_head()[4] - SCREEN[2])


def screen_mark():
    """记下点击之前的屏端计数，供 screen_diag 用。"""
    check_probe_health()
    SCREEN[0] = pressed_reads()
    h = ui_head()
    SCREEN[1], SCREEN[2] = h[0], h[4]


def screen_fan_tap(tapfn):
    """在台架档上点一次风扇键，看屏端这一半：界面报没报“按下”、提示条出没出。返回 (界面收到了, 提示条增量)。"""
    screen_mark()
    tapfn()
    time.sleep(0.45)
    seen = pressed_reads() > SCREEN[0]
    time.sleep(0.9)
    return seen, ui_head()[4] - SCREEN[2]


def tap_checked(inject, expect, what):
    """注入一次点击（泵键 / 阀键 / 加减键这类会发命令的键）并等它生效；没生效重点一次。
    expect() 返回 False 表示“还没生效”，别的内容表示生效。返回 (生效没有, 说明, 主控收到的屏命令)。
    屏命令来自主控日志里的“TCS: H743 CMD n”——它证明命令是从屏的链路进来的，不是别处改的。"""
    pos0 = os.path.getsize(LOG)
    screen_mark()
    inject()
    time.sleep(0.45)
    if expect() is not False:
        cmds = h743_cmds_since(pos0)
        return True, "一次生效", cmds
    time.sleep(0.5)
    diag = screen_diag()
    first = "%s；主控收到的屏命令 %s" % (diag, fmt_cmds(h743_cmds_since(pos0)))
    note("第一次点击没生效（%s）——等 1.5 秒再点一次" % what)
    print("        第一次的诊断：%s" % first, flush=True)
    time.sleep(1.5)
    pos0 = os.path.getsize(LOG)
    screen_mark()
    inject()
    time.sleep(0.45)
    ok = expect() is not False
    cmds = h743_cmds_since(pos0)
    return ok, ("第二次才生效（第一次：%s）" if ok else "两次都没生效（第一次：%s）") % first, cmds


def pump_key(ch, mode, want=None):
    """点手动页的一只泵键，等主控回读到该设置。want 缺省：开 → 运行且设置 = 开；关 → 停且设置 = 关；
    自动 → 只看设置 = 自动（刚开过的泵按规则还要延停 30 秒才停，运行位不作为判据）。
    返回 (ok, 说明)。说明里带主控收到的屏命令，且必须是这一只键对应的那一条。"""
    if want is None:
        want = (1, "on") if mode == "on" else ((0, "off") if mode == "off" else (None, "auto"))
    hit = (lambda st: st if st["p%d" % ch] == want else False) if want[0] is not None else \
          (lambda st: st if st["p%d" % ch][1] == "auto" else False)
    ok, why, cmds = tap_checked(lambda: tap_pump(*PUMP[(ch, mode)]),
                                lambda: hit(wait_status(lambda st: hit(st) is not False, 2.5)), "泵%d“%s”" % (ch, mode))
    need = PUMP_CMD[(ch, mode)]
    got = [r for c, r in cmds if c == need]
    if ok and got != ["ok"]:
        ok, why = False, why + "；主控没有记录到这一只键的命令（CMD %d）" % need
    return ok, "%s；主控收到屏命令 %s" % (why, fmt_cmds(cmds))


def valve_key(z0):
    """点手动页的阀键（泵 1 · 腋下），等主控里这只阀变成 z0 指定的状态。返回 (ok, 说明)。"""
    def valve_is(v):
        m = re.search(r"valve=P1:(\d{4})", con("zone", 4.0))
        return m is not None and m.group(1)[0] == v
    ok, why, cmds = tap_checked(lambda: tap(*VALVE_P1_Z1, 4), lambda: valve_is(z0) or False, "阀键（泵 1 · 腋下）")
    return ok, "%s；主控收到屏命令 %s" % (why, fmt_cmds(cmds))


def summary():
    n_pass = sum(1 for r in results if r[1])
    print("\n#### 汇总：%d 项，PASS=%d FAIL=%d SKIP=%d  %s" % (len(results), n_pass, len(results) - n_pass, len(skips),
                                                           time.strftime("%H:%M:%S")))
    for (name, ok, detail) in results:
        if not ok:
            print("  FAIL: %s  | %s" % (name, detail))
    for name, why in skips:
        print("  SKIP: %s  | %s" % (name, why))
    if notes:
        print("  工具事件（%d 条，不计入 PASS / FAIL）：" % len(notes))
        for n in notes:
            print("    - %s" % n)
    return 0 if n_pass == len(results) else 1


def run():
    # ================= S0 前置 =================
    print("#### manual_ctrl_check（WP-UCON 手动模式可控性真机验收）", time.strftime("%Y-%m-%d %H:%M:%S"))
    if not LOG.exists():
        raise SystemExit("没有桥的日志 %s：先起 esp_bridge.py" % LOG)
    s = status()
    for _ in range(6):                     # 刚起桥 / 刚烧完：控制台可能还没就绪，等到 status 能解析为止
        if s["state"] is not None:
            break
        time.sleep(1.5)
        s = status()
    if s["gate"] is None:
        raise SystemExit("中止：status 里没有 tecgate=——主控不是诊断档。本工具只在诊断档（禁开闸）下运行。")
    chk(s["gate"] == 1, "S0 诊断档 + 禁开闸落着（tecgate=1）", "blk=%s" % s["blk"])
    if s["gate"] != 1:
        raise SystemExit("中止：禁开闸是放开的（tecgate=%s）。先查清是谁放开的，本工具不放闸。" % s["gate"])
    if s["sw"] is None:
        raise SystemExit("中止：status 行尾没有 tecsw=（主控不是本轮构建的诊断档），无法证明 TEC 没出力，不往下做。")
    chk(s["sw"] == (0, 0), "S0 起点：两路 TEC 开关都是关", "tecsw=%s" % (s["sw"],))
    chk(s["m207"] == 1, "S0 M207 模块在线", "m207=%s" % s["m207"])
    # 配对烧录之后常带着急停锁存启动（屏先停 / 主控应用先停的空档）；屏端记下的急停要等链路通了才送达，
    # 所以 ack 可能要做两次：每次之间等够 2 秒再看。
    for _ in range(4):
        if s["state"] != 3:
            break
        print("  主控在安全态（latch=0x%02X alarm=0x%04X）：发一次 ack" % (s["latch"] or 0, s["alarm"] or 0))
        con("ack", 5.0)
        time.sleep(2.2)
        s = status()
    chk(s["state"] != 3, "S0 主控不在安全态", "state=%s latch=0x%02X alarm=0x%04X" % (s["state"], s["latch"] or 0, s["alarm"] or 0))
    if s["mode"] != 0:
        con("mode 0")
        time.sleep(0.8)
        s = status()
    chk(s["mode"] == 0, "S0 手动模式", "mode=%s" % s["mode"])
    probe()
    st = list(mb.pr_read("b8", A["g_tcs"] + 12, 9))
    chk(st[8] == 1 and st[3] == 0, "S0 屏端镜像：主控在线、手动模式", "mode=%d esp_link_ok=%d fan_on=%d" % (st[3], st[8], st[2]))
    fw = mb.pr_read("b32", A["g_tcs"] + 24, 1)[0]
    chk(fw == 0x00010600, "S0 屏端固件 1.6.0", "fw_ver=0x%08X" % fw)
    odr = mb.pr_read("b32", GPIOB_ODR, 1)[0]
    print("  [INFO] 屏端 PB14（v1 风扇脚，台架档本地闭环在驱动它）现在是 %s——台架档下主控报的风扇开关不代表风扇实物"
          % ("低（开）" if not (odr >> 14) & 1 else "高（关）"))
    if not (s["state"] != 3 and s["mode"] == 0 and st[8] == 1 and st[3] == 0):
        raise SystemExit("中止：前置条件不满足")
    # 页码读数可信：s_page 这个名字在 ELF 里有两个同名静态变量，nm 取到的是不是界面那一个，用走查命令对一遍
    walk(CMD_HOME)
    p_home = page()
    walk(CMD_MODE)
    p_mode = page()
    walk(CMD_HOME)
    chk(p_home == 0 and p_mode == 4, "S0 页码读数可信（回首页读 0、进手动页读 4）", "读到 %d / %d" % (p_home, p_mode))

    # ================= S1 参数表 =================
    pl = plist()
    c, h = pl.get(ID["cool"]), pl.get(ID["heat"])
    chk(c is not None and c[0] == "cool_tgt" and (c[2], c[3]) == (1.0, 20.0), "S1 注册表里有 0x0F 制冷目标（1.0..20.0）",
        "%s" % (c,))
    chk(h is not None and h[0] == "heat_tgt" and (h[2], h[3]) == (30.0, 45.0), "S1 注册表里有 0x10 制热目标（30.0..45.0）",
        "%s" % (h,))
    chk(c is not None and h is not None and (c[1], h[1]) == (1.0, 45.0), "S1 默认值 1.0 / 45.0", "cool=%s heat=%s" % (
        c[1] if c else None, h[1] if h else None))

    # ================= S2 范围钳制 =================
    gate_check()
    v, rc = pset(ID["cool"], 30)
    chk(v == 20.0 and rc == 1, "S2 制冷目标写 30 → 钳到 20.0（rc=1）", "v=%s rc=%s" % (v, rc))
    v, rc = pset(ID["cool"], 0)
    chk(v == 1.0 and rc == 1, "S2 制冷目标写 0 → 钳到 1.0（rc=1）", "v=%s rc=%s" % (v, rc))
    v, rc = pset(ID["heat"], 50)
    chk(v == 45.0 and rc == 1, "S2 制热目标写 50 → 钳到 45.0（rc=1）", "v=%s rc=%s" % (v, rc))
    v, rc = pset(ID["heat"], 20)
    chk(v == 30.0 and rc == 1, "S2 制热目标写 20 → 钳到 30.0（rc=1）", "v=%s rc=%s" % (v, rc))
    pset(ID["cool"], 1)
    pset(ID["heat"], 45)

    # ================= S3 目标进 M207（禁开闸下：只验启动沿写设定温度；“开”被闸拦下） =================
    s = gate_check()
    blk_all0 = s["blk"]
    sw0 = s["sw"]
    chk(sw0 == (0, 0), "S3 起点：两路 TEC 开关都是关", "tecsw=%s" % (sw0,))

    def start_edge(ch, pid_dir, tgt_param, tgt_val, want):
        """设目标参数 → 写方向参数（= 屏上点制冷 / 制热）→ 查模块的设定温度 → 直接问模块这一路的开关状态。"""
        pset(ID[tgt_param], tgt_val)
        pset(ID[pid_dir], 0)
        time.sleep(0.6)
        blk0 = gate_check()["blk"]
        v, rc = pset(ID[pid_dir], want)
        adj = mq(ch, "TCADJTEMP")
        chk(rc == 0 and adj == tgt_val, "S3 TEC%d %s：模块设定温度 = %s（参数 0x%02X）" % (
            ch, "制冷" if want == 1 else "制热", tgt_val, ID[tgt_param]), "TCADJTEMP=%s rc=%s" % (adj, rc))
        intent = status(quiet=True)["sw"]
        con("m207 raw TC%d:TCSW?" % ch, 5.0)          # 只读查询，闸放行；模块的应答回写 g_tcs.tecN_on
        s = wait_status(lambda st: st["sw"][ch - 1] == 0, 4.0)
        chk(s["blk"] == blk0 + 1 and intent == (0, 0)[:ch - 1] + (1,) + (0, 0)[ch:],
            "S3 TEC%d %s：没有出力——闸拦下了这一次“开”（blk 正好 +1）" % (ch, "制冷" if want == 1 else "制热"),
            "blk %d→%d；控制侧记下的意图 tecsw=%s" % (blk0, s["blk"], intent))
        chk(s["sw"] == (0, 0), "S3 TEC%d %s：直接问模块——两路开关都是 0" % (ch, "制冷" if want == 1 else "制热"),
            "模块应答回写后 tecsw=%s" % (s["sw"],))
        d = plist()[ID[pid_dir]][1]
        chk(d == 0.0, "S3 TEC%d %s：内核据模块回读（是关）把方向参数自己清回暂停" % (ch, "制冷" if want == 1 else "制热"),
            "tec%d_manual=%s" % (ch, d))
        pset(ID[pid_dir], 0)                          # 上一条成立时这句已是空操作
        time.sleep(0.3)

    start_edge(1, "tec1", "cool", 1.0, 1)
    start_edge(1, "tec1", "cool", 5.0, 1)
    start_edge(1, "tec1", "heat", 45.0, 2)
    start_edge(1, "tec1", "heat", 40.0, 2)
    start_edge(2, "tec2", "cool", 5.0, 1)
    start_edge(2, "tec2", "heat", 40.0, 2)
    pset(ID["cool"], 1)
    pset(ID["heat"], 45)
    time.sleep(1.0)
    s = status()
    chk(s["blk"] == blk_all0 + 6, "S3 禁开闸拦下了全部 6 次“开”的请求（一次不多一次不少）", "blk %s → %s" % (blk_all0, s["blk"]))
    pl = plist()
    d1 = pl.get(ID["tec1"], (None, None))[1]
    d2 = pl.get(ID["tec2"], (None, None))[1]
    chk(d1 == 0.0 and d2 == 0.0, "S3 两路方向参数都回到暂停", "tec1_manual=%s tec2_manual=%s" % (d1, d2))
    chk(s["sw"] == (0, 0), "S3 收尾：两路 TEC 开关回读都是 0", "tecsw=%s" % (s["sw"],))
    adj = (mq(1, "TCADJTEMP"), mq(2, "TCADJTEMP"))
    print("  [INFO] 收尾时模块设定温度 TC1=%s TC2=%s（下次启动时还会按参数重写）" % adj)

    # ================= S4 屏 → 主控：调参页第 2 页 =================
    # 子页号是静态变量，上次停在哪一页这次进来看到的就是哪一页：只在不是第 2 页时才翻。
    # 第三轮上机吃过亏：无条件翻一次，结果翻回了第 1 页，± 键点到了分区目标上（还跟着落了盘）。
    walk(CMD_TUNE)
    if tune_subpage() != 1:
        walk(CMD_TUNE_PAGE)
    sp = tune_subpage()
    chk(page() == 1 and sp == 1, "S4 进了调参页的第 2 页（子页号 = %d）" % sp)
    if page() != 1 or sp != 1:
        raise SystemExit("中止：调参页没停在第 2 页（页码 %d，子页号 %d），不点" % (page(), sp))
    pos4 = os.path.getsize(LOG)
    for key, pid, want in (("p_row0", "cool", 1.1), ("m_row0", "cool", 1.0), ("m_row1", "heat", 44.9), ("p_row1", "heat", 45.0)):
        ok, why, cmds = tap_checked(
            lambda key=key: tap(*TUNE[key], 1),
            lambda pid=pid, want=want: (lambda v: v if abs(v - want) < 1e-6 else False)(plist()[ID[pid]][1]),
            "调参页 %s" % key)
        chk(ok, "S4 调参页第 2 页 %s：参数 0x%02X 变成 %.1f（主控收到）" % (key, ID[pid], want), why)
    # 点的确实是第 2 页那两行：整段里主控只收到写 0x0F / 0x10 的帧（点到别的行会写别的参数——第三轮上机的教训）
    ids = [int(h, 16) for h in re.findall(r"TCS: H743 SET id=0x([0-9a-fA-F]{2}) ", log_since(pos4))]
    chk(ids and set(ids) <= {ID["cool"], ID["heat"]}, "S4 整段主控只收到写 0x0F / 0x10 的帧（没点到别的参数）",
        "主控收到的 SET：%s" % "、".join("0x%02X" % i for i in ids))
    # 已在上限：屏端不发帧（值没法再高），主控日志里不该多出写 0x10 的 SET
    pos0 = os.path.getsize(LOG)
    check_probe_health()
    tap(*TUNE["p_row1"], 1)
    time.sleep(1.2)
    sets = re.findall(r"TCS: H743 SET id=0x10 ", log_since(pos0))
    chk(len(sets) == 0 and plist()[ID["heat"]][1] == 45.0, "S4 第 2 行 ＋（已在上限 45.0）：屏端不发帧，值保持 45.0",
        "主控日志里多了 %d 条 SET 0x10" % len(sets))

    # ================= S5 风扇键（屏端这一半）=================
    walk(CMD_HOME)
    fan0 = status(quiet=True)["fan"]
    for i in (1, 2):
        seen, dtoast = screen_fan_tap(lambda: tap(*HOME_FAN, 0))
        s = status(quiet=True)
        chk(seen and dtoast == 0 and s["fan"] == fan0,
            "S5 手动模式下点主页风扇卡（第 %d 次）：点击进了界面，屏端没拦" % i,
            "界面报按下=%s 提示条+%d 主控风扇 %s%%→%s%%" % (seen, dtoast, fan0, s["fan"]))
    skip("S5 主页风扇卡 → 主控 → 风扇真的开 / 关", NOT_ON_BENCH)

    # ================= S6 自动模式：风扇键被屏端拦下 =================
    zb = con("zone")
    show("zone", zb, 1)
    zm = re.search(r"t=([\d./-]+) tgt=([\d./-]+) valve=P1:(\d{4}) P2:(\d{4})", zb)
    zone_ok = False
    if zm:
        ts = [float(v) for v in zm.group(1).split("/")]
        tg = [float(v) for v in zm.group(2).split("/")]
        zone_ok = (len(ts) == 4 and len(tg) == 4 and zm.group(3) == "0000" and zm.group(4) == "0000"
                   and all(g - 1.0 < t < g + 1.5 for t, g in zip(ts, tg)))
    if not zone_ok:
        skip("S6 自动模式下的风扇键", "四个分区的模拟体温不在各自目标的保持带内或有阀开着，进自动模式会让阀和泵动作——无人值守时不做")
    else:
        con("mode 1")
        time.sleep(1.5)
        s = status()
        chk(s["mode"] == 1 and s["state"] == 0, "S6 切到自动模式（无冷热需求，状态机 IDLE）",
            "mode=%s state=%s fan=%s%%" % (s["mode"], s["state"], s["fan"]))
        pos0 = os.path.getsize(LOG)
        seen, dtoast = screen_fan_tap(lambda: tap(*HOME_FAN, 0))
        s2 = status(quiet=True)
        # 注入的点击偶尔没被界面当成一次点击（界面报了按下、却没有点击事件；约 3%，结果文档 §4 第 10 条）：与泵键 /
        # 加减键同一个口径——第一次没出提示条就记下诊断，等 1.5 秒再点一次。两次里有一次出提示条、且全程主控没收到命令才算过。
        if not (seen and dtoast == 1 and s2["fan"] == s["fan"]):
            note("S6 第一次点击没出提示条（界面报按下=%s 提示条+%d）——等 1.5 秒再点一次" % (seen, dtoast))
            print("        第一次的诊断：%s；主控收到的屏命令 %s" % (
                screen_diag(), fmt_cmds(h743_cmds_since(pos0))), flush=True)
            time.sleep(1.5)
            seen, dtoast = screen_fan_tap(lambda: tap(*HOME_FAN, 0))
            s2 = status(quiet=True)
        cmds = h743_cmds_since(pos0)
        chk(seen and dtoast == 1 and s2["fan"] == s["fan"] and s2["mode"] == 1 and not cmds,
            "S6 自动模式下点主页风扇卡：屏上出提示、不发命令、主控风扇不变",
            "界面报按下=%s 提示条+%d 风扇 %s%%→%s%% 主控收到屏命令 %s" % (
                seen, dtoast, s["fan"], s2["fan"], fmt_cmds(cmds)))
        chk(s2["sw"] == (0, 0), "S6 自动模式下两路 TEC 开关仍是关（闸）", "tecsw=%s" % (s2["sw"],))
        con("mode 0")
        time.sleep(1.2)
        s = status()
        chk(s["mode"] == 0, "S6 切回手动模式", "mode=%s" % s["mode"])

    # ================= S7 急停：风扇自动开；屏端不拦风扇键；解除后回到急停前的状态 =================
    gate_check()
    s = status(quiet=True)
    if s["fan"] != 0:
        con("fan 0")
        s = wait_fan(0)
    chk(s["fan"] == 0, "S7 起点：风扇是关着的", "fan=%s%%" % s["fan"])
    IN_ESTOP[0] = True
    con("estop")
    time.sleep(1.0)
    s = status()
    chk(s["state"] == 3 and s["fan"] == 100, "S7 急停：安全态、风扇自动开", "state=%s fan=%s%% alarm=0x%04X latch=0x%02X" % (
        s["state"], s["fan"], s["alarm"] or 0, s["latch"] or 0))
    for i in (1, 2):
        seen, dtoast = screen_fan_tap(lambda: tap(*HOME_FAN, 0))
        chk(seen and dtoast == 0, "S7 急停中点主页风扇卡（第 %d 次）：屏端不拦（点击进了界面、不出提示条）" % i,
            "界面报按下=%s 提示条+%d" % (seen, dtoast))
    skip("S7 急停中用主页风扇卡把风扇关掉 / 锁存期间保持关 / 解除后仍是关", NOT_ON_BENCH)
    time.sleep(2.6)
    s = status()
    chk(s["state"] == 3 and s["fan"] == 100, "S7 急停期间（≥ 4 次重申）风扇保持自动开（本段没有能关它的命令）",
        "state=%s fan=%s%%" % (s["state"], s["fan"]))
    chk(s["sw"] == (0, 0), "S7 急停期间两路 TEC 开关都是 0", "tecsw=%s" % (s["sw"],))
    con("ack")
    time.sleep(1.4)
    s = status()
    IN_ESTOP[0] = False
    chk(s["state"] != 3 and (s["alarm"] or 0) & 0x0004 == 0, "S7 确认解除：离开安全态", "state=%s alarm=0x%04X" % (
        s["state"], s["alarm"] or 0))
    chk(s["fan"] == 0 and s["mode"] == 0, "S7 解除后：风扇回到急停前的状态（关），仍是手动模式",
        "fan=%s%% mode=%s" % (s["fan"], s["mode"]))
    # 急停前用户把风扇开着 → 解除后仍开（主控记住的是急停前用户的选择）
    con("fan 100")
    s = wait_fan(100)
    IN_ESTOP[0] = True
    con("estop")
    time.sleep(1.0)
    s2 = status(quiet=True)
    con("ack")
    time.sleep(1.4)
    s3 = status(quiet=True)
    IN_ESTOP[0] = False
    chk(s["fan"] == 100 and s2["state"] == 3 and s3["state"] != 3 and s3["fan"] == 100,
        "S7 急停前风扇是开着的 → 解除后风扇仍是开的（以急停前的为准）",
        "急停前 %s%% / 急停中 state=%s fan=%s%% / 解除后 state=%s fan=%s%%" % (
            s["fan"], s2["state"], s2["fan"], s3["state"], s3["fan"]))
    con("fan 0")
    wait_fan(0)

    # ================= S8 泵：手动页两行泵键（普通手动状态）=================
    con("pump all auto 0")
    time.sleep(1.0)
    walk(CMD_HOME)
    walk(CMD_MODE)
    if page() != 4 or not sc.manual_reader(mb)():
        raise SystemExit("中止：手动页没进去，或屏端不在手动版面（页码 %d）" % page())
    for (ch, mode) in ((1, "off"), (1, "on"), (1, "auto"), (2, "on"), (2, "off"), (2, "auto")):
        ok, why = pump_key(ch, mode)
        chk(ok, "S8 泵%d“%s”：主控回读 %s" % (ch, mode, "运行、设置 = 开" if mode == "on" else (
            "停、设置 = 关" if mode == "off" else "设置 = 自动")), "%s；%s" % (status(quiet=True)["p%d" % ch], why))

    # ================= S8b 阀 → 泵（模拟开关）=================
    ok, why = valve_key("1")
    s = status(quiet=True)
    chk(ok and s["p1"][0] == 1 and s["p1"][1] == "auto", "S8b 点手动页阀键（泵 1 · 腋下）：阀开了，泵 1 跟着转（设置仍是自动）",
        "p1=%s；%s" % (s["p1"], why))
    ok, why = valve_key("0")
    chk(ok, "S8b 再点一次：阀关了", why)

    # ================= S9 急停下的泵与风扇键（在手动页上）=================
    gate_check()
    if page() != 4:
        raise SystemExit("中止：不在手动页（页码 %d）" % page())
    con("estop")
    IN_ESTOP[0] = True
    time.sleep(1.0)
    s = status()
    chk(s["state"] == 3 and s["p1"][0] == 1 and s["p2"][0] == 1, "S9 急停：两泵强制运行", "p1=%s p2=%s fan=%s%%" % (
        s["p1"], s["p2"], s["fan"]))
    ok, why = pump_key(1, "off")
    s = status(quiet=True)
    chk(ok and s["p1"] == (0, "off"), "S9 急停中点泵1“关”：泵1 停（用户的要求）", "p1=%s p2=%s；%s" % (s["p1"], s["p2"], why))
    time.sleep(2.6)
    s = status(quiet=True)
    chk(s["state"] == 3 and s["p1"][0] == 0 and s["p2"][0] == 1, "S9 2.6 秒后：泵1 仍停、泵2 仍被强制开", "p1=%s p2=%s" % (
        s["p1"], s["p2"]))
    ok, why = pump_key(2, "off")
    s = status(quiet=True)
    chk(ok and s["p1"][0] == 0 and s["p2"][0] == 0, "S9 急停中点泵2“关”：两泵都按用户的停", "p1=%s p2=%s；%s" % (
        s["p1"], s["p2"], why))
    ok, why = pump_key(1, "auto", want=(1, "auto"))
    s = status(quiet=True)
    chk(ok and s["p1"] == (1, "auto"), "S9 急停中点泵1“自动”：交还给规则 = 强制运行", "p1=%s；%s" % (s["p1"], why))
    chk(s["fan"] == 100, "S9 急停中风扇自动开着", "fan=%s%%" % s["fan"])
    seen, dtoast = screen_fan_tap(lambda: tap_mode_fan(*MODE_FAN))
    chk(seen and dtoast == 0, "S9 急停中点手动页底栏风扇键：屏端不拦（点击进了界面、不出提示条）",
        "界面报按下=%s 提示条+%d" % (seen, dtoast))
    skip("S9 急停中用手动页风扇键把风扇关掉 / 解除后仍是关", NOT_ON_BENCH)
    con("ack")
    time.sleep(1.4)
    s = status()
    IN_ESTOP[0] = False
    chk(s["state"] != 3, "S9 确认解除：离开安全态", "state=%s alarm=0x%04X" % (s["state"], s["alarm"] or 0))
    chk(s["p2"] == (0, "off"), "S9 解除后泵2 仍是用户设的“关”", "p2=%s" % (s["p2"],))
    chk(s["fan"] == 0, "S9 解除后风扇回到急停前的状态（关）", "fan=%s%%" % s["fan"])
    ok, why = pump_key(2, "auto")
    chk(ok, "S9 泵2 回到自动", why)

    # ================= S10 TEC 红线：安全态里手动 TEC 参数仍写不进去 =================
    con("estop")
    IN_ESTOP[0] = True
    time.sleep(0.8)
    v, rc = pset(ID["tec1"], 1)
    chk(rc == PARAM_REJECT_SAFE and v == 0.0, "S10 安全态里写 TEC1 方向 = 制冷 → 被拒（-4 安全态），值仍是 0", "v=%s rc=%s" % (v, rc))
    chk(status(quiet=True)["sw"] == (0, 0), "S10 安全态里两路 TEC 开关都是 0", "tecsw=%s" % (status(quiet=True)["sw"],))
    con("ack")
    time.sleep(1.4)
    s = status()
    IN_ESTOP[0] = False
    chk(s["state"] != 3, "S10 确认解除", "state=%s alarm=0x%04X" % (s["state"], s["alarm"] or 0))

    # ================= S11 收尾 =================
    pset(ID["tec1"], 0)
    pset(ID["tec2"], 0)
    pset(ID["cool"], 1)
    pset(ID["heat"], 45)
    con("pump all auto 0")
    s = status(quiet=True)
    if s["fan"] != 0:
        con("fan 0")
        wait_fan(0)
    walk(CMD_HOME, 1.2)
    time.sleep(0.5)
    pl = plist()
    s = status()
    show("p save", con("p save"), 1)
    chk(pl[ID["tec1"]][1] == 0.0 and pl[ID["tec2"]][1] == 0.0, "S11 两路 TEC 方向 = 暂停")
    chk(pl[ID["cool"]][1] == 1.0 and pl[ID["heat"]][1] == 45.0, "S11 目标温度回到 1.0 / 45.0")
    chk(s["mode"] == 0 and s["state"] != 3 and (s["alarm"] or 0) == 0, "S11 手动模式、无报警、不在安全态",
        "mode=%s state=%s alarm=0x%04X" % (s["mode"], s["state"], s["alarm"] or 0))
    chk(s["p1"][1] == "auto" and s["p2"][1] == "auto", "S11 两泵设置 = 自动", "p1=%s p2=%s" % (s["p1"], s["p2"]))
    chk(s["sw"] == (0, 0), "S11 两路 TEC 开关 = 0", "tecsw=%s" % (s["sw"],))
    chk(s["gate"] == 1, "S11 禁开闸全程没动过（tecgate=1）", "blk=%s" % s["blk"])
    chk(page() == 0, "S11 屏回到首页")
    zb = con("zone")
    m = re.search(r"valve=P1:(\d{4}) P2:(\d{4})", zb)
    chk(m is not None and m.group(1) == "0000" and m.group(2) == "0000", "S11 八只阀全关", " ".join(zb.split())[:130])


NOT_ON_BENCH = ("台架档的风扇键不发命令（交付档才发 cmd 5），交付档没有注入点击的钩子——只能交付档 + 真手指，"
                "或经网页发同一条命令；主控这一半现由主机用例（test_control_esp32.c 的 UC 段）盯着")


def main():
    try:
        run()
    except SystemExit as e:
        skips.append(("（脚本中止）", str(e)))
        print("\n[中止] %s" % e, flush=True)
    except Exception as e:      # noqa: BLE001
        import traceback
        traceback.print_exc()
        skips.append(("（脚本异常中止）", "%s: %s" % (type(e).__name__, str(e)[:200])))
    finally:
        if IN_ESTOP[0]:
            # 异常退出时不把设备留在脚本自己按的急停里
            try:
                con("ack")
            except Exception:       # noqa: BLE001
                pass
    return summary()


if __name__ == "__main__":
    for f in (sys.stdout, sys.stderr):
        try:
            f.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    sys.exit(main())
