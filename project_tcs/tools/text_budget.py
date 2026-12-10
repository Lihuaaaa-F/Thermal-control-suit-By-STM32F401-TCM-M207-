#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""text_budget.py — 文字宽度预算门禁（WP-ZONE，2026-12-09；显示安全第 ② 道）

做什么：按字库里每个字的真实步进（glyph_dsc 的 adv_w）算出每一处上屏文字在**最长内容**下的宽度，
与它所在容器的可用宽度比。上屏字符串改动、字库改动、版面改动都要过这一道。

三件事，缺一件就红：
  ① 每一处带文字的绘图调用（ui_text24 / ui_text32 / ui_aux20 / ui_lab_set / ui_button / ui_pill_set /
     ui_toast … 及各页自己的小封装）都必须被下面的预算表覆盖——新增一处文字而没登记，红；
  ② 预算表里每一行都必须对上一处真实调用——调用删了而表没删（表过期），红；
  ③ 每一行里最长内容 ≤ 它那一行的可用宽度。
文字清单不手抄：文字来源函数的返回字面量、横幅的标题 / 说明直接从 ui_model.c 解析，调参页的参数名 /
范围 / 单位直接从 param_registry.c 解析；版面常数（含带参宏）从各页的 #define 解析——版面改了，预算跟着变。

文字宽度 = 各字 adv_w 之和（LVGL 位图字库 4bpp，步进是整像素；与屏上 ui_text_w 同口径）。
数字类文字取「最宽的数字」拼出最长的一串（保守上界），位数由行里写明。
容器的可用宽度：按键 / 状态块 = 宽 − 2×8px；自由文字 = 到右边邻居的距离减去间距（行里写明邻居是谁）；
胶囊 = 它所在槽位减去左边的文字。
带运行时兜底的文字（clip）：放不下时屏上会换成一句短的——门禁核对那句短的放得下、兜底代码还在。

用法（在 project_tcs/ 下）：python tools/text_budget.py [--verbose] [--self-test]
"""
import contextlib
import io
import os
import re
import sys

sys.stdout.reconfigure(encoding="utf-8")
sys.stderr.reconfigure(encoding="utf-8")
HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)
UI = os.path.join(PROJ, "App", "lvgl_ui")
FONTS = os.path.join(UI, "fonts")
REG = os.path.join(PROJ, "App", "tcs", "param_registry.c")
MODEL = os.path.join(UI, "ui_model.c")

SCREEN_W = 1024
BTN_EDGE = 8                        # 按键 / 状态块里文字离两边的最小距离
STRIP_SLOT = 340                    # 顶栏状态条占 660..1000（tui.c 里 BN_W 的注释口径）
STRIP_GAP = 12                      # 状态条两枚胶囊之间的间距
TOAST_AVAIL = SCREEN_W - 48 - 16    # 提示条宽 = 文字 + 48，两侧再各留 8

PAGES = ["tui.c", "tui_p0.c", "tui_p1.c", "tui_p2.c", "tui_p3.c", "tui_p4_mode.c"]
# 各页自己的小封装：名字 → [(文字实参下标, 字体链或 None=取字体实参, 字体实参下标, 类别)]
HELPERS = {
    "tui.c": {"build_dialog": [(1, "32", None, "free"), (2, "24", None, "free"), (3, "24", None, "btn")]},
    "tui_p0.c": {"value_label": [(5, None, 4, "free")]},
    "tui_p2.c": {"legend": [(3, "24", None, "free")], "right_label": [(2, "24", None, "free")]},
    "tui_p3.c": {"info_row": [(2, "24", None, "free"), (3, "32", None, "free")]},
    "tui_p4_mode.c": {"lab_bg": [(5, None, 4, "free")], "CARD_LAB": [(5, None, 4, "free")],
                      "PAGE_LAB": [(5, None, 4, "free")]},
}
# 绘图原语：名字 → (文字实参下标, 字体链或 None, 字体实参下标, 类别)
PRIMS = {
    "ui_text24": (3, "24", None, "free"), "ui_text32": (3, "32", None, "free"),
    "ui_text48": (3, "48", None, "free"), "ui_text96": (3, "96", None, "free"),
    "ui_aux20": (3, "20", None, "free"),
    "ui_lab": (5, None, 3, "free"), "ui_text_center": (3, None, 1, "free"),
    "ui_button": (5, None, 7, "btn"), "ui_button_repeat": (5, None, 7, "btn"),
    "ui_chip": (5, "24", 6, "btn"), "ui_button_set_text": (1, None, None, "btn"),
    "ui_chip_set": (1, "24", None, "btn"),
    "ui_lab_set": (1, None, None, "free"), "ui_pill_set": (1, "24", None, "pill"),
    "ui_toast": (0, "24", None, "toast"),
}
SET_PRIMS = ("ui_button_set_text", "ui_chip_set", "ui_lab_set", "ui_pill_set")
BTN_MAKE = ("ui_button", "ui_button_repeat", "ui_chip")
FONT_FILES = {
    "24": ["tcs_font_lv_ext.c", "tcs_font_lv24.c"], "32": ["tcs_font_lv_ext32.c", "tcs_font_lv32.c"],
    "48": ["tcs_font_lv48.c"], "96": ["tcs_font_lv96.c"], "20": ["tcs_font_lv20.c"],
}
FONT_SYMBOL = {"tcs_font_lv24": "24", "tcs_font_lv_ext": "24", "tcs_font_lv32": "32", "tcs_font_lv_ext32": "32",
               "tcs_font_lv48": "48", "tcs_font_lv96": "96", "tcs_font_lv20": "20"}
STRIP_GUARD = "主控断开"              # 状态条放不下分钟数时屏上留的这一句（tui.c strip_update）


# ================= 源码处理 =================

def read(path):
    return open(path, encoding="utf-8", errors="replace").read()


def mask_comments(src):
    """注释换成等长空白（保留换行），字符串 / 字符字面量原样保留——下标与原文对齐。"""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = src.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join(ch if ch == "\n" else " " for ch in src[i:j]))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(src[i:j + 1])
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def split_args(masked, start):
    """start = 左括号后面；返回实参列表（括号 / 引号里的逗号不算）或 None。"""
    args, cur, depth, q, i = [], [], 1, None, start
    while i < len(masked):
        ch = masked[i]
        if q:
            cur.append(ch)
            if ch == q:
                q = None
        elif ch in "\"'":
            q = ch
            cur.append(ch)
        elif ch in "([{":
            depth += 1
            cur.append(ch)
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                args.append("".join(cur))
                return args
            cur.append(ch)
        elif ch == "," and depth == 1:
            args.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
        i += 1
    return None


def func_ranges(masked):
    """[(函数名, 起始行, 结束行)]：只认顶格的多行函数头（本仓库的写法：头以 ) 结尾、下一行单独一个 {）。"""
    lines = masked.split("\n")
    res, i = [], 0
    while i < len(lines):
        l = lines[i]
        if l and not l[0].isspace() and l[0] not in "#/*}" and "(" in l and not l.rstrip().endswith(";"):
            j, ok = i, True
            while not lines[j].rstrip().endswith(")"):
                # 函数头最多占几行；中间出现 ; { } 或下一行顶格，说明这不是函数头
                if any(ch in lines[j] for ch in ";{}") or j + 1 >= len(lines) or not lines[j + 1][:1].isspace():
                    ok = False
                    break
                j += 1
            if ok and j + 1 < len(lines) and lines[j + 1].strip() == "{":
                m = re.match(r"[\w \t\*]*?\b(\w+)\s*\(", l)
                k = j + 1
                while k < len(lines) and lines[k] != "}":
                    k += 1
                res.append((m.group(1), i, k))
                i = k + 1
                continue
        i += 1
    return res


def find_calls(masked, names):
    res = []
    for m in re.finditer(r"\b(%s)\s*\(" % "|".join(sorted(names, key=len, reverse=True)), masked):
        ls = masked.rfind("\n", 0, m.start()) + 1
        if not masked[ls].isspace():
            continue                                   # 顶格 = 函数 / 宏的定义，不是调用（调用都在函数体里，有缩进）
        args = split_args(masked, m.end())
        if args is None:
            continue
        pre = masked[max(0, m.start() - 160):m.start()]
        lm = re.search(r"(\*?[A-Za-z_]\w*(?:(?:->|\.)\w+|\[[^\]]*\])*)\s*=\s*$", pre)
        res.append(dict(name=m.group(1), line=masked.count("\n", 0, m.start()) + 1,
                        args=[" ".join(a.split()) for a in args], lvalue=lm.group(1) if lm else None))
    return res


def lits(s):
    return [m.group(1) for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', s)]


def func_body_lits(masked, name):
    for fname, a, b in func_ranges(masked):
        if fname == name:
            return lits("\n".join(masked.split("\n")[a:b + 1]))
    raise SystemExit("ui_model.c 里找不到函数 %s（预算表的文字来源变了）" % name)


def string_array(page, name):
    m = re.search(r"static const char \*const %s\[\d+\]\s*=\s*\{([^}]*)\}" % name, read(os.path.join(UI, page)))
    if not m:
        raise SystemExit("%s 里找不到字符串数组 %s（预算表的文字来源变了）" % (page, name))
    return lits(m.group(1))


# ================= 字库 =================

ADV = {}     # 字体链 → {码点: adv_w（1/16 px）}


def load_fonts():
    for chain, files in FONT_FILES.items():
        w = {}
        for f in files:
            m = re.search(r"lv_font_fmt_txt_glyph_dsc_t glyph_dsc\[\]\s*=\s*\{(.*?)\n\};",
                          read(os.path.join(FONTS, f)), re.S)
            if not m:
                raise SystemExit("字库解析失败：" + f)
            # 字形行尾的注释：24 / 32px 链是「/* U+XXXX */」，48 / 96 / 20px 是「/* U+002D '-' w=23 ... */」
            for e in re.finditer(r"\{(.*?)\}\s*,?\s*(?:/\*\s*U\+([0-9A-Fa-f]+)\b[^*]*\*/)?", m.group(1), re.S):
                if e.group(2):                          # 没有 U+ 注释的是 id 0 的保留项
                    d = dict((k, int(v)) for k, v in re.findall(r"\.(\w+)\s*=\s*(-?\d+)", e.group(1)))
                    w.setdefault(int(e.group(2), 16), d["adv_w"])
        ADV[chain] = w


def gw(chain, cp):
    """单字步进（px）。LVGL 的口径：4bpp 位图字库的 adv_w 以 1/16 px 记，按 (adv_w + 8) >> 4 取整。"""
    a = ADV[chain].get(cp)
    if a is None:
        raise KeyError("缺字 U+%04X %r（%spx 链）" % (cp, chr(cp), chain))
    return (a + 8) >> 4


def tw(chain, s):
    return sum(gw(chain, ord(c)) for c in s)


def num(chain, fmt, int_digits, signed=False):
    """数字类文字的最长一串：用最宽的数字拼（保守上界）。fmt 里的 %d / %u / %.1f / %.2f 被替换。"""
    d = max("0123456789", key=lambda x: gw(chain, ord(x)))

    def build(sign):
        s = fmt.replace("%.2f", sign + d * int_digits + "." + d * 2)
        s = s.replace("%.1f", sign + d * int_digits + "." + d)
        return re.sub(r"%[du]", sign + d * int_digits, s)
    return max([build("")] + ([build("-")] if signed else []), key=lambda x: tw(chain, x))


def widest(chain, cands):
    best, bw = "", -1
    for s in cands:
        w = tw(chain, s)
        if w > bw:
            best, bw = s, w
    return best, bw


# ================= 版面常数 =================

FMC = {}    # 带参宏：名字 → (形参列表, 宏体)


def load_macros():
    mc = {}
    files = [os.path.join(UI, x) for x in PAGES + ["tui.h", "ui_common.h"]] + [os.path.join(PROJ, "App", "tcs", "control.h")]
    for f in files:
        src = mask_comments(read(f))
        for m in re.finditer(r"^#define\s+(\w+)\(([^)]*)\)\s+([^\n]+)$", src, re.M):
            FMC[m.group(1)] = ([p.strip() for p in m.group(2).split(",")], m.group(3).strip())
        for m in re.finditer(r"^#define\s+(\w+)\s+([^\n]+)$", src, re.M):
            mc[m.group(1)] = m.group(2).strip()
    return mc


def _split_top(expr, sep):
    """按顶层分隔符切成两半（引号 / 括号里的不算）；找不到返回 None。"""
    depth, q, i = 0, None, 0
    while i < len(expr):
        c = expr[i]
        if q:
            if c == q:
                q = None
        elif c in "\"'":
            q = c
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c == sep and depth == 0:
            return expr[:i], expr[i + 1:]
        i += 1
    return None


def ev(expr, mc):
    """求一个版面表达式：宏（含带参宏）递归展开；三元取两边较小者（两种版面都要放得下）。"""
    expr = expr.strip()
    t = _split_top(expr, "?")
    if t:
        c = _split_top(t[1], ":")
        if c:
            return min(ev(c[0], mc), ev(c[1], mc))
    for _ in range(48):
        m = re.search(r"\b(\w+)\(([^()]*)\)", expr)
        if m and m.group(1) in FMC:                      # 最内层的带参宏先展开
            params, body = FMC[m.group(1)]
            args = [a.strip() for a in m.group(2).split(",")]
            if len(args) != len(params):
                raise KeyError("带参宏 %s 的实参个数不对（%s）" % (m.group(1), expr))
            for pn, a in zip(params, args):
                body = re.sub(r"\b%s\b" % pn, "(%s)" % a, body)
            expr = expr[:m.start()] + body + expr[m.end():]
            continue
        expr = re.sub(r"\((?:int|float|unsigned)\)", "", expr)
        expr = re.sub(r"(\d)[fF]\b", r"\1", expr)    # C 的浮点后缀：48.0f → 48.0
        ids = set(re.findall(r"[A-Za-z_]\w*", expr)) - set(FMC)
        if not ids:
            break
        for name in ids:
            if name not in mc:
                raise KeyError("版面表达式里有不认识的标识符 %s（%s）" % (name, expr))
            expr = re.sub(r"\b%s\b" % name, "(%s)" % mc[name], expr)
    return int(eval(expr, {"__builtins__": {}}, {}))    # noqa: S307 — 只剩数字与四则运算


def registry():
    """id → (name, unit, min, max)：调参页的名字 / 范围 / 单位直接取自注册表。"""
    out = {}
    for m in re.finditer(r'\{\s*(0x[0-9A-Fa-f]+),\s*"[^"]*",\s*"([^"]*)",\s*"([^"]*)",\s*PARAM_TYPE_\w+,\s*(.*?)\},',
                         mask_comments(read(REG)), re.S):
        tail = re.findall(r"(-?\d+(?:\.\d+)?)f?", re.sub(r"PF_\w+", "", m.group(4)))
        out[int(m.group(1), 16)] = (m.group(2), m.group(3), float(tail[0]), float(tail[1]))
    return out


# ================= 预算表 =================

class Row(object):
    """一行预算：对上 page 里 prim 的某些调用（arg / target 为 None = 不限）。
    cands = LITS（取调用点的字面量）或一组候选文字；avail = 可用宽度（px）或 AUTO（容器随文字走）或
    None（按键：宽度取自创建那一次调用）。font：就地刷新的文字认不出字体时在这里指定。
    clip：屏上有兜底时放不下会换成的那一句（None = 没有兜底）。"""

    def __init__(self, page, prim, arg, target, cands, avail, font=None, note="", clip=None):
        self.page, self.prim, self.arg = page, prim, arg
        self.target = None if target is None else (target if isinstance(target, tuple) else (target,))
        self.cands, self.avail, self.font, self.note, self.clip = cands, avail, font, note, clip
        self.used = 0


LITS = object()
AUTO = object()


def build_rows(mc):
    M = lambda e: ev(e, mc)                       # noqa: E731
    PILL = lambda t: tw("24", t) + 2 * M("UI_PILL_DOT_R") + M("UI_PILL_GAP") + 2 * M("UI_PILL_PAD")  # noqa: E731
    model = mask_comments(read(MODEL))
    reg = registry()
    R = []
    add = lambda *a, **k: R.append(Row(*a, **k))  # noqa: E731
    src = {p: mask_comments(read(os.path.join(UI, p))) for p in PAGES}

    # ---- 文字来源（都从 ui_model.c 解析）----
    TANK = sorted(set(func_body_lits(model, "ui_tank_name")))
    CURVE = sorted(set(func_body_lits(model, "ui_curve_tank_name")))   # 曲线图例：贴身水箱 / 环境水箱（固定，2026-12-10 晚）
    PUMP = sorted(set(func_body_lits(model, "ui_pump_name")))
    ZONE = [s for s in func_body_lits(model, "ui_zone_name") if s]
    DIR = sorted(set(func_body_lits(model, "ui_mode_dir_text")))
    PSTATE = sorted(set(func_body_lits(model, "ui_pump_state_text")))
    SCTRL = [s for s in func_body_lits(model, "ui_status_ctrl") if "%" not in s]
    SMOD = [s for s in func_body_lits(model, "ui_status_module") if "%" not in s]
    VCHIP = sorted(set(func_body_lits(model, "ui_valve_chip")))
    MODEL_MSG = sorted(set(re.findall(r'return\s+"((?:[^"\\]|\\.)*)"', model)))   # 各种 tap_block / cmd_hint / tap_hint
    TEMP = ["--.-", num("24", "%.1f", 3, signed=True)]        # 水温 / 体温：%.1f 或 --.-

    # ============ tui.c：顶栏状态条 ============
    # 主控胶囊「主控断开 N 分」断了 10 分钟以上就宽过状态条的槽位（660..1000）、顶到横幅框——
    # strip_update 量宽放不下时只留「主控断开」（STRIP_GUARD），多久了横幅第二行写着。
    if 'snprintf(a, sizeof a, "%s"' % STRIP_GUARD not in src["tui.c"]:
        raise SystemExit("tui.c 的 strip_update 里找不到状态条兜底（snprintf(a, sizeof a, \"%s\")）" % STRIP_GUARD)
    if M("UI_STRIP_SLOT_W") != STRIP_SLOT or M("UI_STRIP_GAP_PX") != STRIP_GAP:
        raise SystemExit("tui.c 的 UI_STRIP_SLOT_W / UI_STRIP_GAP_PX 与本文件的 STRIP_SLOT / STRIP_GAP 不一致")
    CTRL = SCTRL + [num("24", "主控断开 %us", 2), num("24", "主控断开 %u分", 4)]
    mod_max = max(PILL(s) for s in SMOD)
    add("tui.c", "ui_pill_set", None, "s_pmod", SMOD, STRIP_SLOT - STRIP_GAP - max(PILL(s) for s in CTRL[:len(SCTRL)] + [STRIP_GUARD, num("24", "主控断开 %us", 2), num("24", "主控断开 %u分", 1)]),
        note="顶栏状态条：模块胶囊 + 12 + 主控胶囊（放得下的那些里最宽的）≤ 340")
    add("tui.c", "ui_pill_set", None, "s_pctrl", CTRL, STRIP_SLOT - STRIP_GAP - mod_max, clip=STRIP_GUARD,
        note="顶栏状态条：主控胶囊 + 12 + 模块胶囊 ≤ 340；放不下时屏上只留「主控断开」")

    # ============ tui.c：横幅 ============
    BT, BD, BF = set(), set(), set()
    for c in find_calls(model, ["set_banner"]):
        BT.update(lits(c["args"][3]))
        BD.update(lits(c["args"][4]))
    BT.update(re.findall(r'auto_title\s*=\s*"((?:[^"\\]|\\.)*)"', model))
    for m in re.finditer(r'snprintf\(\s*detail\s*,\s*sizeof\s+\w+\s*,\s*"((?:[^"\\]|\\.)*)"', model):
        if m.group(1) != "%s":                          # "%s" 是 banner_sync 抄一份，不是新文案
            (BF if "%" in m.group(1) else BD).add(m.group(1))
    NUM_DETAIL = [("连上后立即送达 · 数据停在 %us 前", 2), ("数据停在 %us 前 · 自动重连中", 2),
                  ("数据停在 %u 分钟前 · 自动重连中", 1)]   # 分钟数只有 1 位时状态条还放得下分钟数，横幅得让着横幅框
    if set(f for f, _ in NUM_DETAIL) != BF:
        raise SystemExit("横幅说明的格式串变了，预算表要跟着改：代码里 %s，表里 %s" % (sorted(BF), [f for f, _ in NUM_DETAIL]))
    TITLES = sorted(BT) + ["两路水泵被强制关闭"] + [n + "被强制关闭" for n in PUMP]
    chip = tw("24", num("24", "还有%d条", 2)) + 16
    add("tui.c", "ui_text24", "b->title", None, TITLES, M("BN_W") - 50 - (chip + 12),
        note="横幅第一行：右边给「还有 N 条」的框留位")
    box_avail = M("BN_W") - 50 - 12
    add("tui.c", "ui_text24", "b->detail", None, sorted(BD) + [num("24", f, n) for f, n in NUM_DETAIL], box_avail,
        note="横幅第二行：到横幅框右缘留 12")
    # 「数据停在 N 分钟前」到 2 位分钟数起，状态条一定已经换成「主控断开」（上面那行的兜底）——
    # 那之后右边能用到状态条左缘：屏宽 − 12 − 模块胶囊 − 12 − 「主控断开」胶囊，再留 12
    if PILL(num("24", "主控断开 %u分", 2)) + STRIP_GAP + mod_max <= STRIP_SLOT:
        raise SystemExit("前提变了：2 位分钟数的状态条放得下槽位，横幅那一行不能再往右用")
    strip_left = SCREEN_W - STRIP_GAP - mod_max - STRIP_GAP - PILL(STRIP_GUARD)
    long_avail = strip_left - 12 - (M("BN_X") + 50)
    add("tui.c", "ui_text24", "b->detail", None, [num("24", "数据停在 %u 分钟前 · 自动重连中", 7)],   # 7 位分钟 = 19 年
        long_avail, note="横幅第二行（断链 ≥ 10 分钟）：那时状态条是「主控断开」，右边到状态条左缘留 12")
    add("tui.c", "ui_lab_set", None, "s_bn_detail", sorted(BD) + [num("24", f, n) for f, n in NUM_DETAIL], box_avail,
        note="同上（就地刷新）")
    add("tui.c", "ui_lab_set", None, "s_bn_detail", [num("24", "数据停在 %u 分钟前 · 自动重连中", 7)], long_avail,
        note="同上（就地刷新）")
    add("tui.c", "ui_text24", "cnt", None, [num("24", "还有%d条", 2)], AUTO, note="框宽随文字")

    # ============ tui.c：弹窗 / 提示条 ============
    add("tui.c", "build_dialog", "#0", None, LITS, 768 - 296 - 40, note="弹窗标题（卡片 256..768，文字从 296 起）")
    add("tui.c", "build_dialog", "#1", None, LITS, 768 - 296 - 40, note="弹窗正文")
    add("tui.c", "build_dialog", "#2", None, LITS, 192 - 2 * BTN_EDGE, note="确认键 192 宽")
    add("tui.c", "ui_lab_set", None, "s_toast_label", MODEL_MSG, TOAST_AVAIL, note="提示条在屏内（两侧各 8）")
    for page in PAGES:
        s = src[page]
        for a in sorted(set(re.findall(r"\bui_toast\(\s*(\w+)\s*\)", s))):
            if a.startswith("HINT_"):
                cands = sorted(set(re.findall(r'^#define\s+HINT_\w+\s+"((?:[^"\\]|\\.)*)"', s, re.M)))
            else:
                cands = MODEL_MSG
            if not cands:
                raise SystemExit("%s：提示条实参 %s 的文字来源认不出" % (page, a))
            add(page, "ui_toast", a, None, cands, TOAST_AVAIL, note="提示条：文字来自 ui_model.c / 本页宏")

    # ============ 主页 tui_p0.c ============
    pw_stop, pw_lost = PILL("停止"), PILL("失联")
    card_in = M("CARD_W") - 2 * M("CARD_PAD")
    title32 = max(tw("32", s) for s in TANK)
    add("tui_p0.c", "ui_pill_set", None, "H.tec[i]", LITS, card_in - title32 - 16, note="水箱卡 TEC 胶囊：左邻 32px 卡标题 + 16")
    add("tui_p0.c", "ui_pill_set", None, "H.pump[i]", LITS, card_in - title32 - 16, note="水箱卡泵胶囊：与 TEC 胶囊同一条右缘")
    add("tui_p0.c", "ui_pill_set", None, "H.mode", LITS, 400, note="顶栏模式胶囊：右边是空着的")
    body_big = max(tw("48", s) for s in TEMP)
    body_avail = (M("CARD_W") - M("CARD_PAD") - pw_lost) - (M("CARD_PAD") + 96) - 8 - 6 - tw("20", "°C")
    add("tui_p0.c", "ui_pill_set", None, "H.body_badge", LITS, body_avail,
        note="体温卡「失联」胶囊：左邻 48px 体温值 + 6 + 单位，留 8")
    for tgt in ("H.tc[0].title", "H.tc[1].title"):
        add("tui_p0.c", "ui_lab_set", None, tgt, TANK, (M("CARD_W") - M("CARD_PAD") - pw_stop) - M("CARD_PAD") - 16,
            font="32", note="卡标题：到 TEC 胶囊左缘留 16")
    av_96 = (M("CARD_W") - M("CARD_PAD") - pw_stop) - M("CARD_PAD") - 8 - 8 - tw("32", "°C")
    av_32 = (M("CARD_W") - M("CARD_PAD") - pw_stop) - (M("CARD_PAD") + 56) - 8 - 4 - tw("24", "°C")
    add("tui_p0.c", "ui_lab_set", None, "t->val", TEMP, av_96, font="96", note="96px 水温：右边 8 + 单位，到泵胶囊左缘留 8")
    add("tui_p0.c", "value_label", None, "t->val", LITS, av_96, note="建页占位 --.-：同上")
    add("tui_p0.c", "ui_lab_set", None, "t->set_val", [num("32", "%.1f", 2)], av_32,
        font="32", note="32px 设定温度（范围 5.0–45.0）：右边 4 + 单位，到泵胶囊左缘留 8")
    add("tui_p0.c", "value_label", None, "t->set_val", LITS, av_32, note="建页占位 --.-：同上")
    add("tui_p0.c", "ui_lab_set", None, "H.body_val", TEMP, body_avail, font="48", note="48px 体温：右边 6 + 单位，到「失联」胶囊左缘留 8")
    add("tui_p0.c", "value_label", None, "H.body_val", LITS, body_avail, note="建页占位 --.-：同上")
    add("tui_p0.c", "ui_button_set_text", None, "H.b_mode", func_body_lits(model, "ui_mode_key"), None, note="首页模式键 208 宽")
    add("tui_p0.c", "ui_button", None, "H.b_mode", ["模式"], None, note="首页模式键 208 宽：建页占位写「模式」（主控从没连上时没有可信的模式可写）")
    add("tui_p0.c", "ui_lab_set", None, "H.fan_state", LITS, M("FAN_TRACK_X") - 16 - (M("CARD2_X") + M("CARD_PAD")),
        note="风扇卡状态：到拨杆轨道左缘留 16")
    add("tui_p0.c", "ui_lab_set", None, "H.fan_word", LITS, 64 - 2 * BTN_EDGE, note="拨杆里的字（拨杆 64 宽）")
    add("tui_p0.c", "ui_text24", '"设定"', None, LITS, 56 - 8, note="「设定」到设定温度数值（+56）")
    add("tui_p0.c", "ui_text24", '"体温"', None, LITS, 96 - 16, note="到体温数值（+96）")
    add("tui_p0.c", "ui_text24", '"风扇"', None, LITS, M("FAN_TRACK_X") - (M("CARD2_X") + M("CARD_PAD")) - 16,
        note="到拨杆轨道左缘留 16")
    add("tui_p0.c", "ui_text32", '"°C"', None, LITS, AUTO, note="单位：跟在数值后面（place_unit）")
    add("tui_p0.c", "ui_text24", '"°C"', None, LITS, AUTO, note="单位：跟在设定温度后面")
    add("tui_p0.c", "ui_aux20", '"°C"', None, LITS, AUTO, note="单位：跟在体温后面")

    # ============ 调参页 tui_p1.c ============
    # 2026-12-10（用户要求）：第 2 页换成 制冷目标温度 / 制热目标温度（0x0F / 0x10）+ 体温过热 / 过冷阈值；
    # 原来的 TEC1 / TEC2 水箱设定温度（0x01 / 0x02）不再是控制目标，从这一页撤下。
    ids = [0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x03, 0x04]
    # 第 2 页这四个不手抄：与 tui_p1.c 的 s_ids 第 2 行对一遍——换了一行参数而这里没跟上 → 红
    _rows = re.findall(r"\{([^{}]*)\}", mask_comments(src["tui_p1.c"]).split("s_ids[PAGE_N][4]")[1].split("};")[0])
    _defs = dict((n, int(v, 16)) for n, v in re.findall(r"#define\s+PARAM_ID_(\w+)\s+(0x[0-9A-Fa-f]+)",
                                                          mask_comments(read(os.path.join(PROJ, "App", "tcs", "param_registry.h")))))
    _page2 = [_defs[n] for n in re.findall(r"PARAM_ID_(\w+)", _rows[1])]
    if _page2 != ids[4:]:
        print("[text_budget] 调参页第 2 页的参数是 %s（tui_p1.c 的 s_ids），预算表里写的是 %s——换参数要同步 tools/text_budget.py 的 ids"
              % (["0x%02X" % i for i in _page2], ["0x%02X" % i for i in ids[4:]]))
        sys.exit(1)
    names = [reg[i][0] for i in ids]
    units = sorted(set(reg[i][1] for i in ids))
    ranges = ["范围 %s-%s%s" % ("%.1f" % reg[i][2], "%.1f" % reg[i][3], reg[i][1]) for i in ids]
    val_w = max(tw("32", num("32", "%.1f", 2)) for i in ids)
    add("tui_p1.c", "ui_text24", "p->name", None, names, M("RANGE_X") - M("NAME_X") - 24, note="参数名：到范围提示留 24")
    add("tui_p1.c", "ui_text24", "range", None, ranges, M("VAL_RIGHT") - val_w - 24 - M("RANGE_X"),
        note="范围提示：到数值（右对齐到 VAL_RIGHT）留 24")
    add("tui_p1.c", "ui_lab_set", None, "r->val", [num("32", "%.1f", 2)], M("VAL_RIGHT") - (M("RANGE_X") + max(tw("24", s) for s in ranges) + 24),
        note="32px 数值右对齐：左邻范围提示留 24（右邻单位见那一行）")
    add("tui_p1.c", "ui_aux20", "p->unit", None, units, M("KEY_XM") - (M("VAL_RIGHT") + M("UNIT_GAP")) - BTN_EDGE,
        note="单位：到本行 − 键左缘留 8")
    add("tui_p1.c", "ui_text24", "pn", None, ["1/2", "2/2"], 896 - 360 - 24, note="页码：到大 + 键留 24")
    HINT = sorted(set(re.findall(r'^#define\s+HINT_\w+\s+"((?:[^"\\]|\\.)*)"', src["tui_p1.c"], re.M)))
    add("tui_p1.c", "ui_text24", "HINT_ON", None, HINT, (SCREEN_W - STRIP_SLOT) - 280, note="顶栏用法提示：到状态条槽位左缘")
    add("tui_p1.c", "ui_lab_set", None, "s_hint", HINT, (SCREEN_W - STRIP_SLOT) - 280, note="同上（主控断了换一句）")
    add("tui_p1.c", "ui_text32", '"调参"', None, LITS, 280 - 176 - 16, note="标题：到用法提示留 16")

    # ============ 曲线页 tui_p2.c ============
    if len(set(tw("24", s) for s in TANK)) != 1:
        raise SystemExit("两个水箱名在 24px 字库里不等宽——改名时版面会跳")
    # 2026-12-10 晚（用户定）：曲线图例按物理水箱分、名字固定（ui_curve_tank_name），不再每拍跟 TEC 方向改名
    if len(set(tw("24", s) for s in CURVE)) != 1:
        raise SystemExit("曲线图例的两个名字在 24px 字库里不等宽——第二条线的当前值与第一条对不齐")
    add("tui_p2.c", "legend", "#0", None, CURVE + ["体温"], 300 - 20 - 20 - 24,
        note="图例名：前两条固定叫贴身水箱 / 环境水箱（ui_curve_tank_name），第三条「体温」；下一个图例在 +300")
    for tgt in ("s_v1", "s_v2", "s_v3"):
        add("tui_p2.c", "ui_lab_set", None, tgt, TEMP, 300 - (20 + max(tw("24", s) for s in CURVE) + 8) - 24, font="20",
            note="图例当前值：到下一个图例留 24")
    add("tui_p2.c", "ui_aux20", "t", None, [num("20", "%d", 2)], AUTO, note="纵轴刻度：右对齐到 PLOT_X − 12")
    thresh = M("ALM_OVERTEMP_HARD_C")               # App/tcs/control.h：固件的硬切断阈值
    lab3_right = M("PLOT_X") + 600 + 20 + tw("24", "体温") + 8 + max(tw("20", s) for s in TEMP)
    add("tui_p2.c", "ui_text24", "lab", None, ["%d°C 阈值" % thresh], M("PLOT_X") + M("PLOT_W") - lab3_right - 24,
        note="阈值标注：右对齐到图右缘；左邻第三个图例的当前值")
    add("tui_p2.c", "ui_text24", "over", None, ["超过 %d°C" % thresh], 400, note="「超过阈值」：右对齐，左边是图区")
    NOW = ["现在", num("24", "%us 前", 2), num("24", "%u 分钟前", 5)]
    now_avail = M("PLOT_W") - tw("24", "30 分钟前") - 24
    add("tui_p2.c", "right_label", "#0", None, NOW, now_avail, note="图右下角：右对齐；左邻「30 分钟前」留 24")
    add("tui_p2.c", "ui_text24", '"现在"', None, LITS, now_avail, note="建页时的「现在」：同一处")
    add("tui_p2.c", "ui_text24", '"30 分钟前"', None, LITS, M("PLOT_W") - max(tw("24", s) for s in NOW) - 24,
        note="左邻图右下角那几个字")
    add("tui_p2.c", "ui_text24", '"近 30 分钟"', None, LITS, (SCREEN_W - STRIP_SLOT) - 320 - 16, note="到状态条槽位左缘留 16")
    add("tui_p2.c", "ui_text32", '"温控曲线"', None, LITS, 320 - 176 - 16, note="标题：到「近 30 分钟」留 16")

    # ============ 连接页 tui_p3.c ============
    add("tui_p3.c", "info_row", "#0", None, LITS, M("COL_VX") - M("COL_LX") - 24, note="左列标签：到右列数值留 24")
    p3 = (("热点名称", ["TCS-E189"]), ("热点密码", ["12345678"]), ("控制页", ["http://192.168.4.1"]),
          ("屏幕固件", ["9.99.99"]), ("主控固件", ["9.99.99"]))
    for lab, vals in p3:
        add("tui_p3.c", "info_row", "#1:" + lab, None, vals + ["--"], SCREEN_W - 24 - M("COL_VX"),
            note="右列数值（32px；按默认热点名 / 密码 / 网址 / 版本号里最长的）")
    add("tui_p3.c", "ui_text24", "cap", None, ["手机扫码连接热点", "手机扫码打开控制页"], M("QR_BOX") - 16,
        note="二维码下方的说明：在二维码宽度内居中")
    add("tui_p3.c", "ui_text24", '"二维码生成失败"', None, LITS, M("QR_BOX") - 64 - 16, note="白底框内：从 +64 起到框右缘留 16")
    add("tui_p3.c", "ui_text24", '"连上热点后，用手机浏览器打开控制页"', None, LITS, SCREEN_W - 24 - M("COL_LX"), note="到屏右缘留 24")
    add("tui_p3.c", "ui_text32", '"连接"', None, LITS, (SCREEN_W - STRIP_SLOT) - 176 - 16, note="标题：到状态条槽位左缘留 16")

    # ============ 模式页 tui_p4_mode.c ============
    info_in = min(M("MAN_INFO_W"), M("AUTO_INFO_W")) - 2 * M("PAD")      # 两种版面取较窄的那种
    TVAL = ["TEC%d %s°C" % (n, s) for n in (1, 2) for s in TEMP]
    add("tui_p4_mode.c", "ui_lab_set", None, "t->name", TANK, M("NAME_W") - 8, note="水箱名：占 NAME_W，到水温留 8")
    add("tui_p4_mode.c", "ui_lab_set", None, "t->val", TVAL, info_in - M("NAME_W") - 8 - max(tw("24", s) for s in DIR),
        note="水温：右边 8 + TEC 状态，到信息块右缘留 16")
    add("tui_p4_mode.c", "ui_lab_set", None, "t->status", DIR, info_in - M("NAME_W") - 8 - max(tw("24", s) for s in TVAL),
        note="TEC 状态：跟在水温后面，到信息块右缘留 16")
    # 电压 / 电流按两位整数封顶（≤ 99.99 V、≤ 99.99 A：TEC 电源是 12 / 24 V，远到不了；再长的数会压进右内边距，不出块）
    POWER = ["功率未知", num("24", "%.1f W", 3) + " " + "99.99 V · 99.99 A"]
    add("tui_p4_mode.c", "ui_lab_set", None, "t->power", POWER,
        min(M("MAN_INFO_W"), M("AUTO_INFO_W") - 8 - max(tw("24", s) for s in PSTATE)) - 2 * M("PAD"),
        note="第二行功率：自动页右边还有 8 + 泵状态（手动页只有它自己，更宽）")
    add("tui_p4_mode.c", "ui_lab_set", None, "t->pump", PSTATE, (M("AUTO_INFO_W") - 2 * M("PAD")) - 8 - max(tw("24", s) for s in POWER),
        note="自动页泵状态：跟在功率后面，到信息块右缘留 16")
    add("tui_p4_mode.c", "ui_lab_set", None, "r->name", PUMP, M("PSTATE_X") - M("PLABEL_X") - 8, note="泵名：到泵状态留 8")
    add("tui_p4_mode.c", "ui_lab_set", None, "r->state", PSTATE, M("PKEY_X(0)") - M("PSTATE_X") - 16, note="泵状态：到三个泵键留 16")
    for tgt in ("q->cold", "q->hot"):
        add("tui_p4_mode.c", "ui_chip_set", None, tgt, VCHIP, None, note="阀状态块：取创建时的 ZKEY_W")
    add("tui_p4_mode.c", "ui_lab_set", None, "q->tgt", [num("20", "%.1f", 2)], M("ZCARD_W") - M("ZTGT_X") - M("ZPAD"),
        font="20", note="目标温度（20px）：右缘 = 卡宽 − 12")
    zval_avail = M("ZCARD_W") - 2 * M("ZPAD") - 8 - tw("24", "°C")
    add("tui_p4_mode.c", "ui_lab_set", None, "q->val", ["--.-", "42.0"], zval_avail, font="48", note="48px 分区体温：右边 8 + °C")
    add("tui_p4_mode.c", "CARD_LAB", None, "q->val", LITS, zval_avail, note="建页占位 --.-：同上")
    add("tui_p4_mode.c", "ui_text24", '"目标"', None, LITS, M("ZTGT_X") - M("ZTGT_LAB_X") - 8, note="「目标」到目标数值留 8")
    add("tui_p4_mode.c", "ui_text24", "ui_zone_name(z)", None, ZONE, M("ZTGT_LAB_X") - M("ZPAD") - 8, note="分区名：到「目标」留 8")
    add("tui_p4_mode.c", "ui_text24", '"°C"', None, LITS, AUTO, note="单位：跟在分区体温后面")
    add("tui_p4_mode.c", "ui_button", "s_pump_name[k]", None, string_array("tui_p4_mode.c", "s_pump_name"), None, note="泵键 88 宽")
    add("tui_p4_mode.c", "ui_button", "s_key_name[k]", None, string_array("tui_p4_mode.c", "s_key_name"), None, note="TEC 键 128 宽")
    add("tui_p4_mode.c", "ui_button", "ui_zone_name(z)", None, ZONE, None, note="阀键 72 宽")
    add("tui_p4_mode.c", "ui_text24", '"分区阀"', None, LITS, M("VKEY_X(0)") - M("VLABEL_X") - 16, note="「分区阀」到第一个阀键留 16")
    add("tui_p4_mode.c", "ui_text32", 'H.manual ? "手动模式" : "自动模式"', None, LITS, M("BODY_X") - 176 - 16,
        note="标题：到体温读数 / 说明留 16")
    add("tui_p4_mode.c", "ui_text24", '"分区体温为模拟值"', None, LITS, (SCREEN_W - STRIP_SLOT) - M("BODY_X") - 16,
        note="到状态条槽位左缘留 16")
    add("tui_p4_mode.c", "ui_button_set_text", None, "H.body", ["体温 --.-"] + ["体温 %s°C" % s for s in TEMP], None,
        note="标题行的体温读数键 192 宽")
    return R


# ================= 扫描 =================

def scan():
    sites = []
    for page in PAGES:
        masked = mask_comments(read(os.path.join(UI, page)))
        fr = func_ranges(masked)
        helpers = HELPERS.get(page, {})
        for c in find_calls(masked, list(PRIMS) + list(helpers)):
            name, args = c["name"], c["args"]
            enclosing = next((f for f, a, b in fr if a <= c["line"] - 1 <= b), "")
            if name in helpers:
                subs = helpers[name]
            elif name in PRIMS:
                if enclosing in helpers:
                    continue                       # 小封装函数体内部那一次不算（调用点在调用小封装的地方）
                subs = [PRIMS[name]]
            else:
                continue
            for k, (ix, chain, fix, kind) in enumerate(subs):
                if ix >= len(args):
                    raise SystemExit("%s:%d %s 实参不够" % (page, c["line"], name))
                arg = args[ix]
                if fix is not None and chain is None:
                    fm = re.search(r"&(\w+)", args[fix] if fix < len(args) else "")
                    chain = FONT_SYMBOL.get(fm.group(1)) if fm else None
                ls = lits(arg)
                s = dict(page=page, line=c["line"], prim=name, arg=arg, kind=kind, chain=chain,
                         cands=ls if (ls and "(" not in arg) else None, lvalue=c["lvalue"])
                s["key_arg"] = "#%d" % k if name in helpers else arg
                if name == "info_row" and k == 1:
                    s["key_arg"] = "#1:" + (args[2].strip('"') if len(args) > 2 else "?")
                s["tkey"] = (args[0].lstrip("&").replace(" ", "") if name in SET_PRIMS else c["lvalue"]) or ""
                if name in BTN_MAKE and len(args) > 3:
                    s["w"] = args[3]
                sites.append(s)
    by_lvalue = {}
    for s in sites:
        if s["lvalue"]:
            by_lvalue.setdefault((s["page"], s["lvalue"]), []).append(s)
    for s in sites:
        s["from"] = by_lvalue.get((s["page"], s["tkey"]), []) if s["prim"] in SET_PRIMS else []
    return sites


def run(verbose=False):
    load_fonts()
    mc = load_macros()
    rows = build_rows(mc)
    sites = scan()
    fails, checked, tight, clipped = [], 0, [], []
    for s in sites:
        s["rows"] = [r for r in rows if r.page == s["page"] and r.prim == s["prim"]
                     and (r.arg is None or r.arg == s["key_arg"]) and (r.target is None or s["tkey"] in r.target)]
        for r in s["rows"]:
            r.used += 1
    for r in rows:
        if not r.used:
            fails.append("预算表过期：%s %s(%s → %s) 对不上任何调用" % (r.page, r.prim, r.arg, r.target))
    pill_extra = 2 * ev("UI_PILL_DOT_R", mc) + ev("UI_PILL_GAP", mc) + 2 * ev("UI_PILL_PAD", mc)
    for s in sites:
        rs = s["rows"]
        if s["cands"] == [""]:
            continue                                   # 占位空串：文字在别处上（见对应的 ui_lab_set 行）
        where = "%s:%d %s(%s)%s" % (s["page"], s["line"], s["prim"], s["key_arg"],
                                   " → " + s["tkey"] if s["prim"] in SET_PRIMS else "")
        if not rs:
            if s["cands"] and s["kind"] in ("btn", "toast"):
                checks = [(s["cands"], None)]         # 字面量按键 / 字面量提示条：不用登记，按字面量查
            else:
                fails.append("%s：没有登记这处文字（预算表里加一行）" % where)
                continue
        else:
            # 调用点是字面量时，这句字面量必须出现在某一行的清单里（不要求那一行是 LITS）
            if s["cands"] and not any(s["cands"] and r.cands is LITS for r in rs) \
                    and not all(any(c in (r.cands if r.cands is not LITS else ()) for r in rs) for c in s["cands"]):
                fails.append("%s：这句字面量不在任何一行预算的清单里" % where)
                continue
            checks = [((s["cands"] if r.cands is LITS else r.cands), r) for r in rs if r.cands is not LITS or s["cands"]]
        for cands, r in checks:
            chain = (r.font if r and r.font else None) or s["chain"] \
                or next((f["chain"] for f in s["from"] if f.get("chain")), None)
            if chain is None:
                fails.append("%s：认不出字体" % where)
                continue
            try:
                best, bw = widest(chain, cands)
            except KeyError as ex:
                fails.append("%s：%s" % (where, ex))
                continue
            if s["kind"] == "btn":
                ws = []
                for w in ([s["w"]] if s.get("w") else []) + [f["w"] for f in s["from"] if f.get("w")]:
                    try:
                        ws.append(ev(w, mc))
                    except KeyError as ex:
                        fails.append("%s：%s" % (where, ex))
                if ws:
                    avail, why = min(ws) - 2 * BTN_EDGE, "键宽 %d，两边各留 %d" % (min(ws), BTN_EDGE)
                elif r is not None and isinstance(r.avail, int):
                    avail, why = r.avail, r.note
                else:
                    fails.append("%s：按键宽度求不出" % where)
                    continue
            elif s["kind"] == "pill":
                bw += pill_extra
                if r is None or not isinstance(r.avail, int):
                    fails.append("%s：胶囊没给槽位宽度" % where)
                    continue
                avail, why = r.avail, r.note
            else:
                if r is not None and isinstance(r.avail, int):
                    avail, why = r.avail, r.note
                elif s["kind"] == "toast" and r is None:
                    avail, why = TOAST_AVAIL, "提示条在屏内"
                elif r is not None and r.avail is AUTO:
                    continue                           # 容器随文字走
                else:
                    fails.append("%s：没有登记这处文字的可用宽度" % where)
                    continue
            checked += 1
            if bw > avail and r is not None and r.clip:
                cb, cw = widest(chain, [r.clip])
                clipped.append("%s：「%s」%dpx 放不下时屏上换成「%s」（%dpx / 可用 %dpx）" % (where, best, bw, cb, cw, avail))
                bw, best = cw, cb
            if bw > avail:
                fails.append("%s：「%s」%dpx > 可用 %dpx（%s）" % (where, best, bw, avail, why))
            elif avail - bw < 8:
                tight.append("%s：「%s」%dpx / 可用 %dpx" % (where, best, bw, avail))
            if verbose:
                print("  %5d/%-5d %-4s %s 「%s」" % (bw, avail, chain, where, best[:30]))
    if fails:
        print("[text_budget] FAIL（%d 处）" % len(fails))
        for f in fails:
            print("  " + f)
        return 1
    print("[text_budget] PASS（查了 %d 项、调用点 %d 处、预算行 %d；字库 24px 链 %d 字 / 32px 链 %d 字；余量不足 8px 的 %d 项；屏上兜底的 %d 项）" % (
        checked, len(sites), len(rows), len(ADV["24"]), len(ADV["32"]), len(tight), len(clipped)))
    for t in tight:
        print("  tight " + t)
    for c in clipped:
        print("  clip " + c)
    return 0


def self_test():
    """门禁自己的判别性：宽度算法对已知数；放不下 / 表过期 / 没登记，三种情况一定被抓到。"""
    load_fonts()
    mc = load_macros()
    bad = 0
    for chain, s, want in (("24", "36.5", 55), ("24", "冷水箱", 72), ("24", "99.99 V · 9.99 A", 202),
                           ("24", "999.9 W", 106), ("24", "TEC1", 61), ("24", "切换到自动模式", 168),
                           ("24", "强制运行", 96), ("32", "手动模式", 128)):
        got = tw(chain, s)
        if got != want:
            print("[text_budget] SELFTEST FAIL 宽度 %spx「%s」= %d，应为 %d" % (chain, s, got, want))
            bad += 1
    if widest("24", ["开", "强制运行", "停止"]) != ("强制运行", 96):
        print("[text_budget] SELFTEST FAIL widest")
        bad += 1
    try:
        tw("32", "腋")                              # 32px 链里没有这个字
        print("[text_budget] SELFTEST FAIL 缺字没报")
        bad += 1
    except KeyError:
        pass
    if ev("H.manual ? SWITCH_W : SWITCH_W_AUTO", mc) != 464 or ev("VKEY_X(3)", mc) != 656 + 3 * 88:
        print("[text_budget] SELFTEST FAIL 版面表达式")
        bad += 1
    real = build_rows(mc)
    orig = globals()["build_rows"]

    def quiet(rows):
        globals()["build_rows"] = lambda m: rows
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = run()
        globals()["build_rows"] = orig
        return rc, buf.getvalue()

    rc, _ = quiet(real)
    if rc:                                         # 现状必须先过，后面的"改坏必红"才有意义
        return 1
    # ① 把手动页泵状态那一行的可用宽度改到 80px（「强关告警」96px 放不下）→ 必须红，且红在那一处
    pump_row = [r for r in real if r.prim == "ui_lab_set" and r.target == ("r->state",)]
    if len(pump_row) != 1:
        print("[text_budget] SELFTEST FAIL 预算表里泵状态那一行应恰好 1 行，实际 %d" % len(pump_row))
        return 1
    pump_row[0].avail = 80
    rc, out = quiet(real)
    if rc == 0 or "r->state" not in out:
        print("[text_budget] SELFTEST FAIL 把泵状态那一行改到 80px 没红（或没红在那一处）")
        bad += 1
    # ② 表里多一行对不上任何调用的 → 必须红
    stale = [r for r in real if r is not pump_row[0]] + [
        Row("tui_p4_mode.c", "ui_lab_set", None, "r->state", LITS, 96, note="按字面量重写（「未知」不在这一行里）"),
        Row("tui.c", "ui_text24", '"这一处调用不存在"', None, LITS, 400)]
    rc, out = quiet(stale)
    if rc == 0 or "预算表过期" not in out:
        print("[text_budget] SELFTEST FAIL 表过期没红")
        bad += 1
    # ③ 一处调用没登记 → 必须红：把调参页参数名那一行拿掉
    minus = [r for r in real if not (r.page == "tui_p1.c" and r.prim == "ui_text24" and r.arg == "p->name")]
    rc, out = quiet(minus)
    if rc == 0 or "p->name" not in out:
        print("[text_budget] SELFTEST FAIL 没登记的文字没红")
        bad += 1
    # ④ 字面量不在清单里 → 必须红：自动页泵状态那一行的清单去掉「未知」（调用点里有一处写的就是它）
    pump_auto = [r for r in real if r.prim == "ui_lab_set" and r.target == ("t->pump",)]
    if len(pump_auto) != 1:
        print("[text_budget] SELFTEST FAIL 预算表里自动页泵状态那一行应恰好 1 行，实际 %d" % len(pump_auto))
        return 1
    replaced = [r for r in real if r is not pump_auto[0]] + [
        Row("tui_p4_mode.c", "ui_lab_set", None, "t->pump", ["强关告警"], 100, note="清单少了")]
    rc, out = quiet(replaced)
    if rc == 0 or "这句字面量不在任何一行预算的清单里" not in out:
        print("[text_budget] SELFTEST FAIL 清单里少了一句字面量没红")
        bad += 1
    print("[text_budget] SELFTEST %s" % ("PASS" if not bad else "FAIL"))
    return 1 if bad else 0


if __name__ == "__main__":
    if "--self-test" in sys.argv:
        sys.exit(self_test())
    sys.exit(run("--verbose" in sys.argv))
