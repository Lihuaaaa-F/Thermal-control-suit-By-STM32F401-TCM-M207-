/* tui_p1.c — 调参页：两页各 4 个参数，每行 = 名称 / 范围提示 / 当前值 / 本行的 − ＋ 键（WP-ZONE，2026-12-09）
 *
 * 老师 2026-12-09 的要求：参数变多了，不再用横条（滑条），只保留加减，步长固定 0.1，不要步进调节。
 * 第 1 页：四个分区体温的目标温度（腋下 / 前胸 / 后背 / 手臂，0x0B..0x0E）；
 * 第 2 页（2026-12-10 用户要求）：手动模式两路 TEC 的目标温度——制冷目标（0x0F，默认 1.0）、
 * 制热目标（0x10，默认 45.0）——加体温过热 / 过冷阈值。改动立即生效并同步到主控：
 * 手动 TEC 正在运行时改目标，主控当拍改写 M207 模块的设定温度（模块自己的 PID 按它控温）。
 * 原来的 TEC1 / TEC2 水箱设定温度（0x01 / 0x02）还在注册表里（网页可写），但不再是控制目标，所以从这页撤下。
 * 长按连调：按住 0.4 秒走第一步，之后每 0.15 秒一步（否则从 25.0 调到 15.0 要点 100 下）。
 *
 * 全部就地更新（U 线 S3/S5）：改值、别处（网页 / 镜像）改参都只动对应的文字，不整页重建。
 * − ＋ 键永远作用于**自己所在的那一行**；底栏的大 − ＋ 作用于选中行。翻页 = 整页重建（不常发生）。 */
#include "tui.h"
#include "ui_common.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- 版面（px）---- */
#define ROW_X       32
#define ROW_W       960
#define ROW_H       88
#define ROW_Y0      56
#define ROW_GAP     16
#define NAME_X      (ROW_X + 24)          /* 56 */
#define NAME_Y      30                    /* 相对行顶（88 高的行里 24px 字垂直居中）*/
#define RANGE_X     352                   /* 范围提示的起点（原滑条轨道的起点）*/
#define VAL_RIGHT   720                   /* 数值右缘；单位跟在它后面到 745 为止，离本行的 − 键（760）还有 15
                                           * （WP-ZONE 复查：原 728 时 20px 的 "°C" 离键只剩 7px，见 tools/text_budget.py）*/
#define UNIT_GAP    4
#define UNIT_Y      33                    /* 相对行顶（与 32px 数值的基线对齐）*/
#define VAL_Y       25                    /* 相对行顶（32px，行高 38）*/
#define KEY_XM      (ROW_X + 728)         /* 760 */
#define KEY_XP      (ROW_X + 840)         /* 872 */
#define KEY_Y       12
#define KEY_W       96
#define KEY_H       64
#define PAGE_N      2
#define STEP        0.1f                  /* 步长固定 0.1（不要步进调节）*/

/* 两页的参数 id。第 1 页四个分区目标温度（WP-ZONE），第 2 页制冷 / 制热目标 + 体温过热 / 过冷阈值。 */
static const uint16_t s_ids[PAGE_N][4] = {
    { PARAM_ID_ZONE1_TGT, PARAM_ID_ZONE_TGT(1), PARAM_ID_ZONE_TGT(2), PARAM_ID_ZONE_TGT(3) },
    { PARAM_ID_COOL_TGT, PARAM_ID_HEAT_TGT, PARAM_ID_BODY_HOT, PARAM_ID_BODY_COLD }
};

typedef struct {
    ui_button_t zone;          /* 整行可点：选中 */
    lv_obj_t   *bar;           /* 选中指示条 */
    lv_obj_t   *val, *unit;
    lv_obj_t   *range;         /* "范围 31.0-40.0°C"（灰色提示，取代原滑条）*/
    ui_button_t minus, plus;
    ui_sym_t    sym_m, sym_p;  /* − ＋ 的矢量笔画（选中时换色）*/
    int         y;
} row_t;

static row_t     s_row[4];
static float     s_shown[4];         /* 每行上次画上去的值（与注册表比对，变了才重画）*/
static lv_obj_t *s_scr;              /* 四行的父对象（= s_rows）*/
static lv_obj_t *s_rows;             /* 四行容器：有横幅时整体下移（tui_p1_set_banner_room）*/
static lv_obj_t *s_hint;             /* 顶栏那句用法/禁用提示 */
static lv_obj_t *s_pageno;           /* 底栏页码 "1/2" */
static uint8_t   s_hint_off;         /* s_hint 当前写的是"主控断了不能调参" */
static uint8_t   s_room;             /* 当前是否给横幅让了位 */
static int       s_sel;
static int       s_page;
static uint8_t   s_built;
static ui_button_t s_big_minus, s_big_plus, s_next;
static ui_sym_t    s_bsym_m, s_bsym_p;

static int row_y(int i) { return ROW_Y0 + i * (ROW_H + ROW_GAP); }
static const param_desc_t *pd(int i) { return param_find(s_ids[s_page][i]); }

/* ============ 换算 ============ */

/* 落到 0.1 的格子上并夹进 [min,max]（浮点的 0.1 不能直接连加：36.5 + 0.1 × 10 会漂到 37.49999）*/
static float quantize(const param_desc_t *p, float v)
{
    v = p->min + roundf((v - p->min) / STEP) * STEP;
    if (v < p->min) v = p->min;
    if (v > p->max) v = p->max;
    return v;
}

/* ============ 画一行 ============ */

static void row_show(int i, float v)
{
    row_t *r = &s_row[i];
    char b[24];
    snprintf(b, sizeof b, "%.1f", (double)v);
    ui_lab_set(r->val, b);
    /* 数值右对齐到 VAL_RIGHT：变宽变窄都只往左长，单位不跳 */
    lv_obj_set_x(r->val, VAL_RIGHT - ui_text32_w(b));
    lv_obj_set_x(r->unit, VAL_RIGHT + UNIT_GAP);
    s_shown[i] = v;
}

static void row_refresh(int i)
{
    const param_desc_t *p = pd(i);
    if (p) row_show(i, p->value);
}

static void select_paint(void)
{
    for (int i = 0; i < 4; i++) {
        row_t *r = &s_row[i];
        int sel = (i == s_sel);
        lv_color_t c = sel ? TKS_BLUE : TKS_TX2;
        ui_button_set_style(&r->zone, sel ? UI_BTN_CARD_SEL : UI_BTN_CARD);
        if (sel) lv_obj_set_hidden(r->bar, false);
        else     lv_obj_set_hidden(r->bar, true);
        ui_symbol_color(&r->sym_m, c);
        ui_symbol_color(&r->sym_p, c);
        /* 数值的不透明底色（build_row：就地刷新时连底一起重画）要跟着这一行选没选中走。v1.4 起整行可选中，
         * 底色没跟着改——选中行的数字底下留一块卡片色（2026-12-10 WP-UCON 真机帧查出来）。选中的底色与
         * UI_BTN_CARD_SEL 同一个 token。*/
        if (r->val) lv_obj_set_style_bg_color(r->val, sel ? TKS_PRESS : TKS_CARD, 0);
    }
}

/* ============ 落值 ============ */

#define HINT_ON  "加减键立即生效，长按连调"
#define HINT_OFF "主控连接中断，现在不能调参"

/* 主控在线才能改参：屏端注册表只是镜像，帧发不出去时 param_set 照样返回 0，本地值
 * 会在下一次镜像泵时被主控打回去——使用者看到的是"改了又自己变回去"。
 * 所以主控断了就明说现在不能改，而不是让他白点。（独立复核 P2-4）*/
static int link_up(void)
{
    const ui_in_t *in;
    const ui_link_view_t *lv;
    tui_input(&in, &lv);
    return lv->link == UI_LINK_UP;
}

static void apply_value(int i, float v)
{
    const param_desc_t *p = pd(i);
    if (!p) return;
    if (!link_up()) { ui_toast(HINT_OFF); return; }
    int rv = param_set(s_ids[s_page][i], quantize(p, v), PARAM_SRC_TOUCH);
    if (rv == -2) ui_toast("没有改成：过冷阈值必须低于过热阈值");
    else if (rv < 0) ui_toast("这个参数现在不能修改");
    row_refresh(i);
}

/* ============ 点击 ============ */

/* 长按连调的键：轻点 = CLICKED 一步；长按 = LONG_PRESSED 起每拍一步，松手时那一下 CLICKED 不走 */
static int repeat_step(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) return 0;
    if (code == LV_EVENT_CLICKED && ui_press_was_long((lv_obj_t *)lv_event_get_target(e))) return 0;
    return 1;
}

static void clk_back(lv_event_t *e) { LV_UNUSED(e); tui_request(TUI_HOME); }

static void select_row(int i)
{
    if (s_sel == i) return;
    s_sel = i;
    select_paint();
}

static void clk_row(lv_event_t *e) { select_row((int)(intptr_t)lv_event_get_user_data(e)); }

static void step_row(int i, int dir)
{
    const param_desc_t *p = (i >= 0 && i < 4) ? pd(i) : NULL;
    if (p) apply_value(i, p->value + (float)dir * STEP);
}

static void clk_key(lv_event_t *e)
{
    intptr_t ud = (intptr_t)lv_event_get_user_data(e);
    int i = (int)(ud >> 4);
    int dir = (int)(ud & 0xF) ? 1 : -1;
    if (!repeat_step(e)) return;
    select_row(i);
    step_row(i, dir);
}

static void clk_big(lv_event_t *e)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(e);
    if (!repeat_step(e)) return;
    step_row(s_sel, dir);
}

static void clk_next(lv_event_t *e)
{
    LV_UNUSED(e);
    tui_tune_next_page();
}

/* ============ 构建 ============ */

static void build_row(int i)
{
    row_t *r = &s_row[i];
    const param_desc_t *p = pd(i);
    int y = row_y(i);
    char lo[16], hi[16];
    r->y = y;
    if (!p) return;

    r->zone = ui_button(s_scr, ROW_X, y, ROW_W, ROW_H, "", UI_BTN_CARD, &tcs_font_lv24,
                        clk_row, (void *)(intptr_t)i);
    ui_box(s_scr, ROW_X + 1, y + ROW_H - 3, ROW_W - 2, 2, TKS_CLINE, 0);   /* 卡片底饰线 */
    r->bar = ui_box(s_scr, ROW_X + 1, y + 1, 4, ROW_H - 5, TKS_BLUE, 0);

    ui_text24(s_scr, NAME_X, y + NAME_Y, p->name, TKS_TX);
    /* 范围提示取代原滑条：一眼看得出这一项能调到哪 */
    snprintf(lo, sizeof lo, "%.1f", (double)p->min);
    snprintf(hi, sizeof hi, "%.1f", (double)p->max);
    {
        char range[48];
        snprintf(range, sizeof range, "范围 %s-%s%s", lo, hi, p->unit);
        r->range = ui_text24(s_scr, RANGE_X, y + NAME_Y, range, TKS_TX2);
    }
    r->val = ui_lab(s_scr, 0, y + VAL_Y, &tcs_font_lv32, TKS_HERO, "");
    lv_obj_set_style_bg_color(r->val, TKS_CARD, 0);
    lv_obj_set_style_bg_opa(r->val, LV_OPA_COVER, 0);
    r->unit = ui_aux20(s_scr, VAL_RIGHT + UNIT_GAP, y + UNIT_Y, p->unit, TKS_TX2);

    r->minus = ui_button_repeat(s_scr, KEY_XM, y + KEY_Y, KEY_W, KEY_H, "", UI_BTN_GHOST,
                                &tcs_font_lv24, clk_key, (void *)(intptr_t)(i << 4));
    r->sym_m = ui_symbol(r->minus.obj, 0, 28, 4, TKS_TX2);
    r->plus = ui_button_repeat(s_scr, KEY_XP, y + KEY_Y, KEY_W, KEY_H, "", UI_BTN_GHOST,
                               &tcs_font_lv24, clk_key, (void *)(intptr_t)((i << 4) | 1));
    r->sym_p = ui_symbol(r->plus.obj, 1, 28, 4, TKS_TX2);
    s_shown[i] = NAN;
    row_refresh(i);
}

/* 顶栏（返回 + 标题 + 提示）直接画在屏幕上不动；四行画在容器 s_rows 里，底栏画在 s_body 上。
 * 坐标一律按屏幕绝对位置写（容器都在 (0,0)）。*/
void tui_p1_build(lv_obj_t *scr)
{
    char pn[16];
    memset(s_row, 0, sizeof s_row);
    for (int i = 0; i < 4; i++) s_shown[i] = NAN;
    if (s_sel < 0 || s_sel > 3) s_sel = 0;
    if (s_page < 0 || s_page >= PAGE_N) s_page = 0;
    s_built = 0;
    s_room = 0;

    /* 顶栏：返回 + 标题 + 一句用法（右边是常驻状态条）*/
    ui_button(scr, 24, 8, 120, 40, "‹ 返回", UI_BTN_GHOST, &tcs_font_lv24, clk_back, NULL);
    ui_text32(scr, 176, 16, "调参", TKS_TX);
    s_hint_off = 0xFF;
    s_hint = ui_text24(scr, 280, 22, HINT_ON, TKS_TX2);

    lv_obj_t *body = ui_box(scr, 0, 0, 1024, 600, TKS_BG, 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    s_rows = ui_box(body, 0, 0, 1024, 600, TKS_BG, 0);
    lv_obj_set_style_bg_opa(s_rows, LV_OPA_TRANSP, 0);
    s_scr = s_rows;

    for (int i = 0; i < 4; i++) build_row(i);
    select_paint();

    /* 底栏：对"选中行"生效的大 − ＋（长按连调）、翻页键、页码 */
    s_big_minus = ui_button_repeat(body, 32, 472, 96, 96, "", UI_BTN_PRIMARY, &tcs_font_lv32,
                                   clk_big, (void *)(intptr_t)-1);
    s_bsym_m = ui_symbol(s_big_minus.obj, 0, 36, 5, TKS_BLUE);
    s_big_plus = ui_button_repeat(body, 896, 472, 96, 96, "", UI_BTN_PRIMARY, &tcs_font_lv32,
                                  clk_big, (void *)(intptr_t)1);
    s_bsym_p = ui_symbol(s_big_plus.obj, 1, 36, 5, TKS_BLUE);
    /* 翻页键占原步进键的位置（160,488,176,64），落 8px 网格 */
    s_next = ui_button(body, 160, 488, 176, 64, "下一页", UI_BTN_PRIMARY, &tcs_font_lv24, clk_next, NULL);
    snprintf(pn, sizeof pn, "%d/%d", s_page + 1, PAGE_N);
    s_pageno = ui_text24(body, 360, 504, pn, TKS_TX2);
    s_built = 1;
    (void)tui_p1_update();
}

/* 二级页的横幅占 y 64..120（会盖住第一行）。有横幅时：四行整体下移 72px（从 128 起，
 * 末行到 528），底栏压扁挪到最底下（532..588）；没有横幅时回到原位。
 * 只改位置和尺寸，不重建任何对象——就地更新手里的句柄全部照旧有效。*/
void tui_p1_set_banner_room(int room)
{
    if (!s_built || (uint8_t)(room ? 1 : 0) == s_room) return;
    s_room = (uint8_t)(room ? 1 : 0);
    lv_obj_set_y(s_rows, room ? 72 : 0);
    lv_obj_set_pos(s_big_minus.obj, 32, room ? 532 : 472);
    lv_obj_set_height(s_big_minus.obj, room ? 56 : 96);
    lv_obj_set_pos(s_big_plus.obj, 896, room ? 532 : 472);
    lv_obj_set_height(s_big_plus.obj, room ? 56 : 96);
    lv_obj_set_pos(s_next.obj, 160, room ? 536 : 488);
    lv_obj_set_size(s_next.obj, 176, room ? 48 : 64);
    lv_obj_set_y(s_pageno, room ? 546 : 504);
}

/* 别处（网页 / 控制台 / 镜像）改了参数：只重画值变了的行；顶栏提示跟着链路状态走 */
int tui_p1_update(void)
{
    if (!s_built) return 1;
    for (int i = 0; i < 4; i++) {
        const param_desc_t *p = pd(i);
        if (p && p->value != s_shown[i]) row_refresh(i);
    }
    uint8_t off = link_up() ? 0u : 1u;
    if (off != s_hint_off) {
        s_hint_off = off;
        ui_lab_set(s_hint, off ? HINT_OFF : HINT_ON);
        lv_obj_set_style_text_color(s_hint, off ? TKS_RED : TKS_TX2, 0);
    }
    return 0;
}

/* ---- 翻页（底栏"下一页"键；三档都有）---- */
void tui_tune_next_page(void)
{
    if (!s_built || tui_current() != TUI_TUNE) return;
    s_page = (s_page + 1) % PAGE_N;
    tui_request_rebuild();
}

/* ---- 走查钩子（g_ui_cmd 9..12、200+i / 210+i；与真实触摸走同一套 apply_value）----
 * 2026-11-24（S 线 C01）：只有台架 / 仿真档编译。
 * U 线 S7：只在本页时有效：别的页上 s_row 里的对象早已被删，不能碰。*/
#if TCS_PROFILE >= 1
void tui_step_param(int dir)
{
    if (!s_built || tui_current() != TUI_TUNE) return;
    step_row(s_sel, dir);
}

void tui_sel_next(void)
{
    if (!s_built || tui_current() != TUI_TUNE) return;
    s_sel = (s_sel + 1) % 4;
    select_paint();
}

/* 第 row 行（0..7：0..3 第 1 页，4..7 第 2 页）设到范围端点。帧矩阵取证用：经 param_link_sync 直接写屏端
 * 注册表镜像（与主控参数镜像同一条静默路径），不经 param_set、不发帧——只为把"最短数值"摆上屏。
 * 主控在线时下一帧参数镜像会把它打回去，所以用的时候要配合冻结输入或断开的主控。*/
void tui_tune_set_extreme(int row, int to_max)
{
    int page, i;
    const param_desc_t *p;
    if (row < 0 || row >= PAGE_N * 4) return;
    page = row / 4;
    i = row % 4;
    p = param_find(s_ids[page][i]);
    if (!p) return;
    param_link_sync(s_ids[page][i], to_max ? p->max : p->min);
    if (!s_built || tui_current() != TUI_TUNE) return;
    if (page != s_page) { s_page = page; tui_request_rebuild(); return; }
    s_shown[i] = NAN;
    row_refresh(i);
}
#endif /* TCS_PROFILE >= 1：走查钩子 */
