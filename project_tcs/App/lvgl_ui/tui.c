/* tui.c — 实时 UI 层：页管理 / 顶栏状态条 / 报警横幅 / 弹窗 / 提示条 / 刷新节拍
 * 页面与横幅的"显示什么"全部由 ui_model 决定（纯逻辑、可单测）；这里只负责画。 */
#include "tui.h"
#include "ui_common.h"
#include "link_snap.h"
#include "control.h"
#include <stdio.h>
#include <string.h>

/* 主循环在"快照带来状态变化"时写（ms）：用来量"状态变化 → 上屏"的真实延迟 */
volatile uint32_t g_ui_state_change_ms;
volatile uint32_t g_ui_state_change_seq;
volatile uint32_t g_ui_bn_built_ms;    /* 取证：横幅最近一次整条构建的时刻 */
volatile uint32_t g_ui_ack_sent_ms;    /* 取证：点横幅发确认的时刻 */
volatile uint32_t g_ui_stat[8];
volatile uint32_t g_ui_probe[80];

static tui_page_t s_page = TUI_HOME;
#if TCS_PROFILE >= 1
static int        s_diag_mode;
#endif
static lv_obj_t * s_scr;
static lv_obj_t * s_mask;               /* 模态遮罩（弹窗在场时暂停刷新）*/
static tui_dlg_kind_t s_dlg;            /* 当前开着的弹窗是哪一个 */
static int        s_pending = -2;       /* -2 无 / -1 重建当前 / >=0 切页 */
static int        s_rebuilt;
static uint32_t   s_last_tick;
static ui_in_t    s_in;
static ui_link_view_t s_lv;
/* WP-ZONE（2026-12-09）：水箱名字的记忆（bit0 = TEC1 叫热水箱，bit1 = TEC2）。
 * 上电还没出现过方向：左卡冷水箱、右卡热水箱；之后由 ui_tank_remember 按两路的冷 / 热方向改写。 */
static uint8_t s_tank_hot = UI_TANK_BOOT_HOT;
/* 自动模式的相位记忆（两路 TEC 同向）：哪一路在制冷两块都叫冷水箱、哪一路在制热都叫热水箱；见 ui_model.h */
static uint8_t s_tank_auto_hot = UI_TANK_AUTO_HOT;
#if TCS_PROFILE >= 1
volatile uint32_t g_ui_inj_on;              /* 台架 / 仿真档：冻结输入（说明见 tui.h）*/
/* 主机按字段偏移写这一份。故意不用 const：冻结分支真的读它，链接器才不会把它当无引用数据回收掉
 * （2026-12-09 第一次构建：const 指针被 --gc-sections 回收，verify_prod_clean --expect-hooks 报缺符号）。*/
ui_in_t *g_ui_inj_ptr = &s_in;
#endif

static void input_refresh(void);

/* m1（模式页）：点击回调里要"此刻"的输入（同上，给页面文件用）*/
void tui_input_refresh(void) { input_refresh(); }

/* ---- 横幅 ---- */
#define BN_X      208
#define BN_W      440      /* 右边给顶栏状态条留出 660..1000 */
#define BN_H      60      /* U4：24px 字库行高 28 → 两行 56 + 上下 4 */
/* 顶栏状态条：两枚胶囊右对齐到 x=1000，总宽（胶囊 + 间距）不得超过下面这个数——槽位是 660..1000
 * （WP-ZONE，2026-12-09：与 tools/text_budget.py 的 STRIP_SLOT / STRIP_GAP 是同一组数，门禁会核对）*/
#define UI_STRIP_SLOT_W   340
#define UI_STRIP_GAP_PX   12
static ui_banner_t s_bn;
static uint8_t     s_bn_have;
static lv_obj_t *  s_bn_layer;
static lv_obj_t *  s_bn_detail;   /* 横幅第二行：主控断开时每秒只改它的文字，不重建横幅 */
static ui_ack_t    s_ack;
static ui_bn_kind_t s_ack_kind;

/* ---- 顶栏状态条（每一页都在；诊断页除外——它整屏自绘）---- */
static ui_pill_t s_pctrl, s_pmod;
static char      s_pctrl_text[24], s_pmod_text[24];
static uint8_t   s_strip_valid;

/* ---- 提示条 ---- */
#define UI_TOAST_MS  3500u     /* 一句 20 字左右的提示，3.5s 够读一遍 */
static lv_obj_t *s_toast_box, *s_toast_label;
static uint32_t  s_toast_until;

#if TCS_PROFILE >= 1
void tui_diag_set_mode(int mode) { s_diag_mode = mode; }
#endif
tui_page_t tui_current(void) { return s_page; }
int tui_last_was_rebuild(void) { int v = s_rebuilt; s_rebuilt = 0; return v; }

void tui_input(const ui_in_t **in, const ui_link_view_t **lv)
{
    *in = &s_in;
    *lv = &s_lv;
}

/* ================= 提示条 ================= */

/* 提示条（高 56）的竖向中心：落在横幅槽位的正下方——首页横幅在 8..64，二级页在 64..120。
 * 两个位置都够不着底栏急停键。*/
static int toast_center_y(void) { return (s_page == TUI_HOME) ? 100 : 164; }

static void toast_hide(void)
{
    if (s_toast_box) lv_obj_set_hidden(s_toast_box, true);
}

void ui_toast(const char *text)
{
    if (!text || !*text) return;
    if (!s_toast_box) {
        s_toast_box = ui_box(lv_layer_top(), 0, 0, 10, 56, TKS_HERO, 12);
        s_toast_label = ui_text_center(s_toast_box, &tcs_font_lv24, TKS_WHITE, "");
    }
    lv_obj_set_width(s_toast_box, ui_text_w(&tcs_font_lv24, text) + 48);
    lv_obj_align(s_toast_box, LV_ALIGN_CENTER, 0, toast_center_y() - 300);
    ui_lab_set(s_toast_label, text);
    lv_obj_set_hidden(s_toast_box, false);
    s_toast_until = lv_tick_get() + UI_TOAST_MS;
    g_ui_stat[4]++;
    g_ui_stat[7] = lv_tick_get();      /* 出现时刻：减去发确认的时刻 = 确认→出提示的延迟 */
}

static void toast_tick(uint32_t now)
{
    if (s_toast_box && !lv_obj_is_hidden(s_toast_box) &&
        (int32_t)(now - s_toast_until) >= 0)
        lv_obj_set_hidden(s_toast_box, true);
}

/* ================= 顶栏状态条 ================= */

static void led_colors(ui_led_t led, lv_color_t *bg, lv_color_t *fg, lv_color_t *dot)
{
    *dot = TKS_GREEN;
    switch (led) {
        case UI_LED_GREEN:  *bg = TKS_CARD;   *fg = TKS_TX;    *dot = TKS_GREEN;  break;
        case UI_LED_GRAY:   *bg = TKS_CARD;   *fg = TKS_TX2;   *dot = TKS_GRAY;   break;
        case UI_LED_YELLOW: *bg = TKS_WARNBG; *fg = TKS_WARNTX; *dot = TKS_YELLOW; break;
        default:            *bg = TKS_ALMBG;  *fg = TKS_ALMTX;  *dot = TKS_RED;    break;
    }
}

static void strip_update(int force)
{
    if (!s_pctrl.obj || !s_pmod.obj) return;   /* 诊断页没有状态条 */
    char a[24], b[24];
    ui_led_t la, lb;
    ui_status_ctrl(&s_lv, a, sizeof a, &la);
    ui_status_module(&s_lv, b, sizeof b, &lb);
    /* WP-ZONE（2026-12-09，文字宽度预算门禁 tools/text_budget.py 量出来的）：「主控断开 N 分」断了
     * 10 分钟以上两枚胶囊就宽过状态条的槽位（660..1000），左端顶到横幅框上。放不下时主控这一枚只留
     * 「主控断开」——断了多久横幅第二行写着（"数据停在 N 分钟前"）。宽度用实测文字宽算，与下面
     * 摆位置用的是同一个函数。*/
    if (ui_pill_width(&tcs_font_lv24, a, UI_PILL_DOT_R) + UI_STRIP_GAP_PX
        + ui_pill_width(&tcs_font_lv24, b, UI_PILL_DOT_R) > UI_STRIP_SLOT_W)
        snprintf(a, sizeof a, "主控断开");
    if (!force && s_strip_valid && strcmp(a, s_pctrl_text) == 0 && strcmp(b, s_pmod_text) == 0)
        return;
    lv_color_t bg, fg, dot;
    /* 两枚都右对齐到 x=1000：先放"模块"，再按它的宽度放"主控"。
     * 宽度用实测文字宽算，不读 lv_obj_get_width：刚改完尺寸时布局还没刷新，读到的是旧值
     * （2026-11-24 真机：二级页上两枚胶囊就是这样被放到了屏幕外）。*/
    led_colors(lb, &bg, &fg, &dot);
    ui_pill_set(&s_pmod, b, bg, fg, UI_PILL_DOT_R, dot);
    int wb = ui_pill_width(&tcs_font_lv24, b, UI_PILL_DOT_R);
    ui_pill_move(&s_pmod, 1000 - wb, 16);
    led_colors(la, &bg, &fg, &dot);
    ui_pill_set(&s_pctrl, a, bg, fg, UI_PILL_DOT_R, dot);
    int wa = ui_pill_width(&tcs_font_lv24, a, UI_PILL_DOT_R);
    ui_pill_move(&s_pctrl, 1000 - wb - UI_STRIP_GAP_PX - wa, 16);
    snprintf(s_pctrl_text, sizeof s_pctrl_text, "%s", a);
    snprintf(s_pmod_text, sizeof s_pmod_text, "%s", b);
    s_strip_valid = 1;
}

static void strip_build(void)
{
    s_pctrl = ui_pill(s_scr, 700, 16, 40, &tcs_font_lv24);
    s_pmod  = ui_pill(s_scr, 836, 16, 40, &tcs_font_lv24);
    s_strip_valid = 0;
    strip_update(1);
}

static void strip_drop(void)
{
    /* 诊断页不建状态条，但旧句柄已随整屏清掉：不置空的话下一拍 strip_update 会往已释放的
     * 内存里写样式（独立复核 P2-2）。*/
    s_pctrl.obj = s_pctrl.dot = s_pctrl.label = NULL;
    s_pmod.obj = s_pmod.dot = s_pmod.label = NULL;
    s_strip_valid = 0;
}

/* ================= 报警横幅 ================= */

/* 横幅出现/消失时让二级页把内容挪开/挪回（横幅占 y 64..120，会压住第一行）*/
static void page_banner_room(int room)
{
    switch (s_page) {
        case TUI_TUNE:  tui_p1_set_banner_room(room); break;
        case TUI_CHART: tui_p2_set_banner_room(room); break;
        case TUI_CONN:  tui_p3_set_banner_room(room); break;
        case TUI_MODE:  tui_p4_set_banner_room(room); break;   /* m1（模式页）*/
        default: break;
    }
}

static void banner_tap(lv_event_t *e)
{
    LV_UNUSED(e);
    if (!s_bn_have) return;
    g_ui_stat[3]++;
    if (s_bn.tap == UI_BN_TAP_ACK) {
        /* 发确认；结果由之后的主控快照给出（ui_ack_poll），这里不抢先清屏上的报警。
         * 先现读一次链路状态：s_in 是上一拍刷新的，拿它的快照序号当"点击时的"，
         * 会把点击前刚到的那一帧当成"主控已经回话"（独立复核 P2-3）。*/
        input_refresh();
        s_ack_kind = s_bn.kind;
        g_ui_ack_sent_ms = lv_tick_get();
        tcs_alarm_ack();
        ui_ack_start(&s_ack, &s_in);
    } else {
        const char *h = ui_banner_tap_hint(&s_bn);
        if (h) ui_toast(h);
    }
}

static void banner_build(const ui_banner_t *b)
{
    /* 首页占顶栏槽位（y=6，高 60）；二级页顶栏被"返回/标题/状态条"占着，横幅落在其下方（y=64）。
     * U4（2026-11-27）：24px 字库行高 24→28 后两行正好 56，上下各留 2px。*/
    int y0 = (s_page == TUI_HOME) ? 6 : 64;
    lv_color_t bg = b->red ? TKS_ALMBG : TKS_WARNBG;
    lv_color_t tx = b->red ? TKS_ALMTX : TKS_WARNTX;
    s_bn_layer = ui_box(s_scr, 0, 0, 1024, 600, TKS_BG, 0);
    lv_obj_set_style_bg_opa(s_bn_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(s_bn_layer, false);
    lv_obj_t *box = ui_box(s_bn_layer, BN_X, y0, BN_W, BN_H, bg, 12);
    lv_obj_set_clickable(box, true);
    lv_obj_add_event_cb(box, banner_tap, LV_EVENT_CLICKED, NULL);
    if (b->red) ui_icon_sq20(s_bn_layer, BN_X + 18, y0 + 20, tx);
    else        ui_icon_tri20(s_bn_layer, BN_X + 18, y0 + 20, tx, bg);
    ui_text24(s_bn_layer, BN_X + 50, y0 + 4, b->title, tx);
    s_bn_detail = ui_text24(s_bn_layer, BN_X + 50, y0 + 32, b->detail, tx);
    if (b->extra) {
        /* "还有 N 条"：放第一行右端（标题都短，第二行留给说明）*/
        char cnt[24];
        snprintf(cnt, sizeof(cnt), "还有%d条", b->extra);
        int cw = ui_text24_w(cnt) + 16;
        int cx0 = BN_X + BN_W - cw - 12;
        ui_outline(s_bn_layer, cx0, y0 + 4, cx0 + cw - 1, y0 + 36, tx);
        ui_text24(s_bn_layer, cx0 + 8, y0 + 4, cnt, tx);
    }
}

static void banner_sync(void)
{
    ui_banner_t want;
    ui_banner_select(&s_in, &s_lv, &want);
    /* 确认在途：横幅保持不动。点击瞬间本地先清报警位、随后快照又把旧位回灌，再过一两拍
     * 主控处理完才真正消失——不冻结的话横幅会"消失→回来→消失"闪一下（2026-11-24 真机）。*/
    if (s_ack.waiting && s_bn_have) return;
    if (want.kind == UI_BN_NONE) {
        if (s_bn_layer) lv_obj_delete(s_bn_layer);
        s_bn_layer = NULL;
        s_bn_detail = NULL;
        if (s_bn_have) {
            s_bn_have = 0;
            page_banner_room(0);
        }
        return;
    }
    if (s_bn_have && want.kind == s_bn.kind && want.red == s_bn.red &&
        want.extra == s_bn.extra && strcmp(want.title, s_bn.title) == 0) {
        /* 只有第二行变了（主控断开时的"数据停在 N 秒前"每秒变一次）：只改这一行文字。
         * 整条横幅删了重建会让那块区域每秒重画一次，看着一闪一闪。*/
        if (strcmp(want.detail, s_bn.detail) != 0) {
            snprintf(s_bn.detail, sizeof s_bn.detail, "%s", want.detail);
            if (s_bn_detail) ui_lab_set(s_bn_detail, s_bn.detail);
        }
        return;
    }
    if (s_bn_layer) lv_obj_delete(s_bn_layer);
    s_bn_detail = NULL;
    s_bn = want;
    uint8_t was_there = s_bn_have;
    s_bn_have = 1;
    banner_build(&s_bn);
    g_ui_stat[2]++;
    g_ui_bn_built_ms = lv_tick_get();
    if (!was_there) page_banner_room(1);
}

static void ack_poll(void)
{
    uint16_t still = 0;
    ui_ack_result_t r = ui_ack_poll(&s_ack, &s_in, &still);
    if (r == UI_ACK_WAIT) return;
    switch (r) {
        case UI_ACK_ALL_CLEAR:
            /* 急停会把设备切到手动：如实告诉使用者下一步（急停复位后不自动重启）。
             * 文案跟着主控快照里的模式走，不写死"手动"。*/
            if (s_ack_kind == UI_BN_ESTOP) {
                if (s_lv.link == UI_LINK_UP && s_in.mode)
                    ui_toast("急停已解除 · 已恢复自动温控");
                else
                    /* m1（模式页）：首页的模式键不再切换，提示改指模式页 */
                    ui_toast("急停已解除 · 现在是手动模式，到模式页可切回自动温控");
            }
            else if (s_ack_kind == UI_BN_OVERTEMP)
                ui_toast("超温已解除，可以继续使用");
            else
                ui_toast("已恢复");
            break;
        case UI_ACK_PARTIAL: {
            const char *why = ui_ack_reason(still, &s_lv);
            ui_toast(why ? why : "还有报警没解除");
            break;
        }
        case UI_ACK_NO_REPLY:
            ui_toast("主控没有响应，请检查连接");
            break;
        default:
            break;
    }
}

/* ================= 弹窗 ================= */

void tui_dlg_close(void)
{
    if (s_mask) { lv_obj_delete(s_mask); s_mask = NULL; }
    s_dlg = TUI_DLG_NONE;
}

tui_dlg_kind_t tui_dlg_kind(void) { return s_mask ? s_dlg : TUI_DLG_NONE; }

static void dlg_estop_ok(lv_event_t *e)
{
    LV_UNUSED(e);
    input_refresh();                   /* 链路状态要此刻的，不用上一拍留下的 */
    uint8_t up = (uint8_t)(s_lv.link == UI_LINK_UP);
    tcs_emergency_stop();
    tui_dlg_close();
    /* 此刻只是"指令已发出"：执行器有没有停，要等主控的快照来说（横幅随后会写明）。
     * 主控断着：屏端已记下急停意图，链路恢复后由 main.c 自动重发。*/
    if (up) ui_toast("急停指令已发出 · 等待主控确认");
    else    ui_toast("主控连接中断 · 急停指令已记下，连上后立即送达");
}

static void dlg_cancel(lv_event_t *e)
{
    LV_UNUSED(e);
    tui_dlg_close();
}

/* 标题 + 正文 + 两个键（确认键随 danger 取红/蓝，取消键统一幽灵样式）。
 * 遮罩是一个可点击的整屏对象：它把点击吃掉，后面的页面收不到（不需要回调）。*/
static void build_dialog(tui_dlg_kind_t kind, const char *title, const char *body,
                         const char *ok, int danger, lv_event_cb_t ok_cb)
{
    if (s_mask) return;
    s_dlg = kind;
    /* 确认反馈等到一半时开了弹窗：弹窗期间不跑 ack_poll，关窗后才会冒出一条过时的提示。
     * 开窗就放弃这次等待（独立复核 P3-5）。*/
    ui_ack_cancel(&s_ack);
    s_mask = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_mask);
    lv_obj_set_size(s_mask, 1024, 600);
    lv_obj_set_pos(s_mask, 0, 0);
    lv_obj_set_style_bg_opa(s_mask, LV_OPA_TRANSP, 0);
    ui_mask_dots(s_mask);

    ui_card(s_mask, 256, 136, 512, 320, TKS_WHITE, TKS_BORDER);
    ui_text32(s_mask, 296, 168, title, danger ? TKS_RED : TKS_TX);
    ui_text24(s_mask, 296, 232, body, TKS_TX);
    ui_button(s_mask, 296, 344, 192, 88, ok, danger ? UI_BTN_DANGER : UI_BTN_PRIMARY,
              &tcs_font_lv24, ok_cb, NULL);
    ui_button(s_mask, 536, 344, 192, 88, "取消", UI_BTN_GHOST, &tcs_font_lv24, dlg_cancel, NULL);
}

void tui_dlg_estop(void)
{
    build_dialog(TUI_DLG_ESTOP, "确认急停？", "TEC 将全部停止，风扇全开。", "确认急停", 1, dlg_estop_ok);
}

static void dlg_mode_ok(lv_event_t *e)
{
    LV_UNUSED(e);
    input_refresh();
    uint8_t up = (uint8_t)(s_lv.link == UI_LINK_UP);
    tui_dlg_close();
    /* 主控断了就别改：屏端注册表只是镜像，帧发不出去时本地模式会被下一次镜像泵打回去 */
    if (!up) { ui_toast("主控连接中断，现在不能切换模式"); return; }
    if (param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_TOUCH) < 0)
        ui_toast("没有改成：这个参数现在不能修改");
}

void tui_dlg_mode(void)
{
    build_dialog(TUI_DLG_MODE, "切换到自动模式？", "按各分区体温自动开关冷热阀。", "切换", 0, dlg_mode_ok);
}

/* ================= 页管理 ================= */

void tui_goto(tui_page_t p)
{
    s_page = p;
    tui_dlg_close();
    toast_hide();                      /* 提示是说刚才能那一页的事，换了页就不再挂着 */
    ui_ack_cancel(&s_ack);
#if TCS_PROFILE >= 1
    ui_rect_reset();                   /* 台架 / 仿真档：控件坐标登记随页清零 */
#endif
    lv_obj_clean(s_scr);
    /* 旧横幅随整屏清掉；状态条与页面内容由下面的构建重建 */
    s_bn_layer = NULL;
    s_bn_detail = NULL;
    s_bn_have = 0;
    switch (p) {
        case TUI_HOME:  tui_p0_build(s_scr); break;
        case TUI_TUNE:  tui_p1_build(s_scr); break;
        case TUI_CHART: tui_p2_build(s_scr); break;
        case TUI_CONN:  tui_p3_build(s_scr); break;
        case TUI_MODE:  tui_p4_build(s_scr); break;   /* m1（模式页）*/
#if TCS_PROFILE >= 1
        case TUI_DIAG:  tui_diag_build(s_scr, s_diag_mode); break;   /* 诊断页：只走查用，交付档到不了这一页 */
#endif
        default: break;
    }
    if (p != TUI_DIAG) strip_build();
    else               strip_drop();
    s_rebuilt = 1;
    g_ui_stat[0]++;
}

void tui_request(tui_page_t p) { s_pending = (int)p; }
void tui_request_rebuild(void) { s_pending = -1; }

/* ================= 走查命令（probe 写 g_ui_cmd）=================
 * 2026-11-24（S 线 C01，审查条目 M03-F-12）：整段只在台架/仿真档编译。
 * 这些命令能开弹窗、切页、切风扇、切模式、改参数——交付固件里不该有一条
 * "往 RAM 写个数就能做到这些"的路。 */
#if TCS_PROFILE >= 1
volatile uint32_t g_ui_cmd;

static void ui_cmd_dispatch(uint32_t cmd)
{
    switch (cmd) {
        case 1:  tui_dlg_estop(); break;
        case 2:  tui_dlg_mode(); break;
        case 3:  tui_request(TUI_TUNE); break;
        case 4:  tui_request(TUI_CHART); break;
        case 5:  tui_request(TUI_CONN); break;
        case 6:  control_fan_toggle(); break;          /* 风扇状态由就地更新跟上，不重建 */
        case 7:  (void)param_set(PARAM_ID_MODE, 0.0f, PARAM_SRC_TOUCH); break;
        case 8:  banner_tap(NULL); break;              /* 与点击横幅同一条路径 */
        case 9:  tui_step_param(+1); break;
        case 10: tui_step_param(-1); break;
        case 11: tui_tune_next_page(); break;          /* WP-ZONE：原"步进切换"，步进键已去掉 */
        case 12: tui_sel_next(); break;
        case 13: tui_request(TUI_HOME); break;
        /* 14（原"滑条中点"）、18 / 19（原模式页两个标签页）：WP-ZONE 去掉了滑条与标签页，命令号留空不复用 */
        case 15: tui_dlg_close(); break;
        case 16: tui_dlg_close(); tui_dlg_estop(); break;
        case 17: tui_request(TUI_MODE); break;      /* m1（模式页）：走查 / estop_matrix 用 */
        /* —— 诊断页（只走查用）—— */
        case 100: tui_diag_set_mode(0); tui_request(TUI_DIAG); break;
        case 101: tui_diag_set_mode(1); tui_request(TUI_DIAG); break;
        case 102: tui_diag_set_mode(2); tui_request(TUI_DIAG); break;
        case 103: tui_diag_set_mode(3); tui_request(TUI_DIAG); break;
        /* —— 调参页第 i 行设到范围端点（WP-ZONE，帧矩阵取证；i = 0..7：0..3 第 1 页，4..7 第 2 页）—— */
        default:
            if (cmd >= 200 && cmd < 208)      tui_tune_set_extreme((int)(cmd - 200), 1);
            else if (cmd >= 210 && cmd < 218) tui_tune_set_extreme((int)(cmd - 210), 0);
            break;
    }
}
#endif /* TCS_PROFILE >= 1：走查命令 */

/* ================= 节拍 ================= */

static ui_vr_t s_vr;                     /* S 线 i3（条目 11）：版本拒收计数的变化跟踪 */

static void input_refresh(void)
{
    uint32_t age, seq;
    uint8_t have;
#if TCS_PROFILE >= 1
    if (g_ui_inj_on) {
        /* 台架 / 仿真档冻结输入：不重读链路与快照，画面完全由主机写进来的那份 ui_in_t 决定。
         * 只走时间（提示条时长、等回读的超时都要它）。*/
        ui_in_t *inj = g_ui_inj_ptr;
        inj->now_ms = lv_tick_get();
        s_lv = ui_link_view(inj);
        return;
    }
#endif
    tcs_link_snap_info(&age, &seq, &have);
    memset(&s_in, 0, sizeof s_in);
    s_in.now_ms = lv_tick_get();
    s_in.snap_age_ms = have ? age : UI_LINK_NEVER;
    s_in.snap_seq = have ? seq : 0;
    /* 屏端 g_tcs 就是最近一帧快照的镜像（snap_apply / snap_reassert 维护）*/
    s_in.m207_online = g_tcs.m207_online;
    s_in.body_ok = g_tcs.body_sensor_ok;
    s_in.sensor_open = (g_tcs.alarm_bits & ALM_SENSOR_OPEN) ? 1u : 0;
    s_in.alarm = g_tcs.alarm_bits;
    s_in.mode = g_tcs.mode;
    s_in.fan = g_tcs.fan_on;
    s_in.tec1 = g_tcs.tec1_on;
    s_in.tec2 = g_tcs.tec2_on;
    s_in.tc1_act = g_tcs.tc1_act;
    s_in.tc2_act = g_tcs.tc2_act;
    s_in.body = g_tcs.body_temp;
    /* 急停：屏端记下的（本地自持，或报警位里有）与"主控已执行"（最近一帧快照里才有）
     * 是两件事，横幅文案据此区分"已发出/已执行/没送到"。*/
    s_in.estop_local = (control_estop_latched() || (g_tcs.alarm_bits & ALM_ESTOP)) ? 1u : 0u;
    s_in.estop_peer = tcs_link_snap_peer_estop();
    /* m1（模式页）：两路 TEC 的输出方向与电学量（main.c 从 0x20 / 0x21 落下来的镜像）*/
    {
        tcs_link_tec_t t;
        tcs_link_tec_copy(&t);
        s_in.dir1 = t.dir1; s_in.dir2 = t.dir2;
        s_in.tec_valid = t.valid;
        s_in.tec_v1 = t.v1; s_in.tec_i1 = t.i1;
        s_in.tec_v2 = t.v2; s_in.tec_i2 = t.i2;
        s_in.tec_known = t.known;                   /* S 线 i3：哪一路的开关状态可信 */
        /* S 线 i3（条目 11）：链路不新鲜 + 版本拒收计数还在涨 -> 横幅换「主控固件与屏不匹配」*/
        s_in.ver_mismatch = ui_vr_mismatch(&s_vr, tcs_link_snap_ver_rejects(), s_in.now_ms);
    }
    /* WP-PUMP：两路水泵的开关 / 设置 / 强关告警（main.c 从 0x20 / 0x21 落下来的镜像）*/
    {
        tcs_link_pump_t p;
        tcs_link_pump_copy(&p);
        s_in.pump_on   = (uint8_t)((p.on1 ? 1u : 0u) | (p.on2 ? 2u : 0u));
        s_in.pump_mode = (uint8_t)((p.mode1 & 0x03u) | (uint8_t)((p.mode2 & 0x03u) << 2));
        s_in.pump_warn = (uint8_t)(p.warn & 0x03u);
    }
    /* WP-ZONE（2026-12-09）：分区体温（模拟值）与阀（0x20 末尾 / 0x21），目标温度取屏端注册表镜像 */
    {
        tcs_link_zone_t z;
        int i;
        tcs_link_zone_copy(&z);
        for (i = 0; i < 4; i++) {
            s_in.zone[i] = z.t[i];
            s_in.zone_tgt[i] = param_get(PARAM_ID_ZONE_TGT(i));
        }
        s_in.valve = z.valve;
        /* 2026-12-10：手动模式两路 TEC 的目标温度（参数 0x0F / 0x10 的镜像），主页"设定"用 */
        s_in.cool_tgt = param_get(PARAM_ID_COOL_TGT);
        s_in.heat_tgt = param_get(PARAM_ID_HEAT_TGT);
    }
    s_lv = ui_link_view(&s_in);
    /* 水箱名字：两份记忆各记各的——手动用的那份每拍更新，跟着各自的真实方向走（ui_tank_remember）；自动模式
     * 用的那份只在自动模式里记相位（ui_tank_auto_remember：两路 TEC 同向），手动时怎么用都不带偏它。
     * 显示用 ui_tank_hot_show：自动模式 = 相位，手动 = 记忆 */
    {
        ui_mode_state_t ms;
        ui_mode_state(&s_in, &s_lv, &ms);
        s_tank_hot = ui_tank_remember(s_tank_hot, ms.dir[0], ms.dir[1]);
        s_tank_auto_hot = ui_tank_auto_tick(s_tank_auto_hot, s_in.mode != 0u, ms.dir[0], ms.dir[1]);
        s_in.tank_hot = ui_tank_hot_show(s_tank_hot, s_in.mode != 0u, s_tank_auto_hot);
    }
}

static int page_update(void)
{
    switch (s_page) {
        case TUI_HOME:  return tui_p0_update();
        case TUI_TUNE:  return tui_p1_update();
        case TUI_CHART: return tui_p2_update();
        case TUI_CONN:  return tui_p3_update();
        case TUI_MODE:  return tui_p4_update();     /* m1（模式页）*/
        default:        return 0;
    }
}

void tui_tick(void)
{
    /* ⓪ 走查命令消费（probe 写入；只在台架/仿真档）*/
#if TCS_PROFILE >= 1
    if (g_ui_cmd) {
        uint32_t c = g_ui_cmd;
        g_ui_cmd = 0;
        ui_cmd_dispatch(c);
    }
#endif
    /* ① 延后导航/重建：在 lv_timer_handler 之外的上下文执行（LVGL 回调里不能删/建屏）*/
    if (s_pending != -2 && !s_mask) {
        int p = s_pending;
        s_pending = -2;
        if (p < 0) tui_goto(s_page);
        else       tui_goto((tui_page_t)p);
    }
    /* ①b 确认在途：每圈都看一眼（主循环约 10ms 一圈），结果一出就提示，不等下一个 200ms 节拍。
     * 只读链路状态和报警位，不画东西；真正出结果的那一下才弹提示条。*/
    if (s_ack.waiting && !s_mask) {
        input_refresh();
        ack_poll();
    }
    /* ② 周期刷新 */
    uint32_t now = lv_tick_get();
    if (now - s_last_tick < UI_TICK_MS) return;
    s_last_tick = now;
    input_refresh();
    strip_update(0);
    if (!s_mask) {
        /* 确认在途时页面状态冻结不到半秒：本地确认会先清报警位、约 10ms 后又被快照回灌，
         * 赶上这个空档的一拍会让急停键灰、红、灰、红闪一下（独立复核 P3-5）。*/
        if (!s_ack.waiting && page_update()) tui_goto(s_page);
        banner_sync();
    }
    toast_tick(now);
}

void tui_init(void)
{
    lv_obj_t *act = lv_screen_active();
    ui_screen_init(act);
    s_scr = lv_obj_create(NULL);
    ui_screen_init(s_scr);
    lv_screen_load(s_scr);
    memset(&s_in, 0, sizeof s_in);
    s_in.snap_age_ms = UI_LINK_NEVER;
    s_lv = ui_link_view(&s_in);
    tui_goto(TUI_HOME);
    s_last_tick = lv_tick_get();
}
