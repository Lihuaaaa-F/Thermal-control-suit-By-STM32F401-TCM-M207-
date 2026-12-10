/* tui_p4_mode.c — 模式页：手动页 / 自动页（WP-ZONE，2026-12-09 老师新要求）
 *
 * 自动页 = 模拟页：只看、只调分区体温。顶部一行两个水箱信息块（名字 / 水温 / TEC 状态 / 功率 / 泵状态，
 * 整块可点 → 曲线页），下面四张分区卡（腋下 / 前胸 / 后背 / 手臂）：名字与目标温度、48px 的分区体温
 * （模拟值）、一对加减键（长按连调）、两个阀状态块"冷阀开 / 热阀关"。
 * 这一页**没有** TEC 键、泵键、阀键、风扇键：冷热阀由主控按"分区实际体温 对 目标温度"自动开关
 * （实际 > 目标 + 1.5 开冷阀关热阀；实际 < 目标 − 1.0 开热阀关冷阀；中间保持），风扇全自动。
 *
 * 手动页排成四行：水箱行（信息块 + 三个 TEC 键"制冷 / 暂停 / 制热"）、它的泵与四个分区阀、
 * 另一个水箱行、它的泵与阀。泵是真实控制（"自动 / 开 / 关"），阀是模拟的（主控内存里的开关，点亮 = 开，
 * 手动模式下只由这里的键改）。原来 3 张温度卡里的体温挪到标题行中间（点它也进曲线页）。
 * 原"温控 | 水泵"两个标签页取消——泵和阀并进了手动页。
 *
 * 水箱改叫冷水箱 / 热水箱：名字跟各自 TEC 的方向走（ui_tank_name），泵随水箱叫冷水泵 / 热水泵（ui_pump_name）。
 *
 * 显示什么、能不能点、点了之后提示什么，全部由 ui_model 决定（ui_mode_* / ui_pump_* / ui_zone_*，主机可单测）；
 * 这里只负责画。建页时建全部控件，之后只就地改文字和样式，不整页重建；唯一重建的时机是手动 / 自动互换（版面不同）。
 * 按钮高亮以主控回读的实际输出为准（快照里的 tec_dir / pump / valve），不抢先高亮。
 *
 * 版面（1024×600，8px 网格）：顶栏 0–64；横幅位 64–120（版面给它留着，内容从 128 起，不用挪）；
 * 水箱行 y 128–192 / 288–352（高 64）；泵与阀行 y 208–272 / 368–432（高 64；手动页）；
 * 分区卡 y 208–440（216×232，x 32 / 280 / 528 / 776；自动页）；
 * 底栏 y 472–568：手动页"风扇 32–264 + 切换模式 280–744"，自动页"切换模式 32–712"；急停与首页同位同尺寸
 * （TUI_ESTOP_*，顶 464）。末行底 440 / 432 与急停顶 464 之间留 24 / 32px。
 * 键：TEC 键 128×64（间距 24），泵键 88×64、阀键 72×64（间距 16），分区加减键 88×64——高度都不低于规范的 64。 */
#include "tui.h"
#include "ui_common.h"
#include "control.h"
#include "link_snap.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- 版面（px）---- */
#define TROW_Y(ch)     (128 + (ch) * 160)         /* 水箱行顶：128 / 288 */
#define ROW_H          64
#define AUTO_INFO_W    464                        /* 自动页：两块水箱信息并排 */
#define AUTO_INFO_X(ch) (32 + (ch) * 496)         /* 32 / 528 */
#define MAN_INFO_W     504                        /* 手动页：信息块 32..536 */
#define TKEY_X(k)      (560 + (k) * 152)          /* 手动页 TEC 键：560 / 712 / 864 */
#define TKEY_W         128
#define PROP_Y(ch)     (TROW_Y(ch) + 80)          /* 泵与阀行顶：208 / 368 */
#define PLABEL_X       48                         /* "冷水泵" */
#define PSTATE_X       128                        /* "运行 / 停止 / …" */
#define PKEY_X(k)      (240 + (k) * 104)          /* 240 / 344 / 448 */
#define PKEY_W         88
#define VLABEL_X       568                        /* "分区阀" */
#define VKEY_X(z)      (656 + (z) * 88)           /* 656 / 744 / 832 / 920 */
#define VKEY_W         72
#define ZCARD_Y        208
#define ZCARD_H        232
#define ZCARD_W        216
#define ZCARD_X(z)     (32 + (z) * 248)           /* 32 / 280 / 528 / 776 */
#define ZPAD           12
#define ZKEY_W         88
#define ZKEY_H         64
#define ZKEY_Y         100                        /* 相对卡顶 */
#define ZCHIP_Y        180
#define ZCHIP_H        40
#define ZTGT_LAB_X     88                         /* "目标" 相对卡左 */
#define ZTGT_X         144                        /* 目标数值（20px）相对卡左，右缘 = 204 = 卡宽 − 12 */
#define BAR_Y          472
#define BAR_H          96
#define FAN_X          32
#define FAN_W          232
#define SWITCH_X       280
#define SWITCH_W       464
#define SWITCH_W_AUTO  680
#define BODY_X         336                        /* 手动页标题行的体温读数（原标签键的位置）*/
#define BODY_Y         8
#define BODY_W         192
#define BODY_H         40
#define PAD            12                         /* 水箱信息块内边距（与分区卡的 ZPAD 一致）。
                                                    * 原为 16：自动页第二行「999.9 W 99.99 V · 99.99 A」+ 泵状态「强关告警」
                                                    * 在最宽数值下要 436px，16 时只剩 400px（tools/text_budget.py 量出来的）*/
#define NAME_W         80                         /* 水箱名占的宽（名字 72 + 间距 8）*/

static const char *const s_key_name[3] = { "制冷", "暂停", "制热" };
static const uint8_t s_key_dir[3] = { TCS_TEC_DIR_COOL, TCS_TEC_DIR_PAUSE, TCS_TEC_DIR_HEAT };   /* 键 → 参数值 */
static const char *const s_pump_name[3] = { "自动", "开", "关" };
static const uint8_t s_pump_mode[3] = { TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_OFF };  /* 键 → 设置 */

typedef struct {
    int x, y, w;                   /* 信息块左上角（文字的定位基准）与宽 */
    lv_obj_t *name, *val, *status, *power, *pump;
} tank_t;

typedef struct {
    lv_obj_t  *name, *state;       /* "冷水泵" / "运行 / 停止 / 强制运行 / 强关告警 / 未知" */
    ui_button_t key[3];            /* 自动 / 开 / 关 */
    ui_button_t valve[4];          /* 这一路的四个分区阀（模拟）*/
} pump_t;

typedef struct {
    lv_obj_t  *tgt, *val, *unit;
    ui_button_t minus, plus;
    ui_button_t cold, hot;         /* 阀状态块（不可点）*/
    ui_sym_t   sym_m, sym_p;
} zone_t;

static struct {
    ui_button_t fan, bottom_switch, estop, body;
    tank_t   tk[2];
    ui_button_t tkey[2][3];        /* 手动页的 TEC 键 */
    pump_t   pp[2];                /* 手动页的泵与阀行 */
    zone_t   zn[4];                /* 自动页的分区卡 */
    ui_mode_state_t st;            /* 上次画上去的状态（diff 的基准）*/
    ui_mode_cmd_t cmd;             /* 点了方向键之后等主控回读 */
    uint8_t  cmd_ch;
    ui_pump_state_t pst;
    ui_pump_cmd_t  pcmd;           /* 点了泵键之后等主控回读 */
    ui_zone_state_t zst;
    ui_valve_cmd_t  vcmd;          /* 点了阀键之后等主控回读 */
    uint8_t  built, manual, grayed;
    uint8_t  tank_hot;             /* 上次画上去的水箱名字 */
} H;
static lv_obj_t *s_scr;

/* ---- 带不透明底的文字：变值时连背景一起重画，PARTIAL 模式下双写帧缓冲不留残影（同首页）。
 * 卡片里的用卡底色，页面底上的用页面底色。 ---- */
static lv_obj_t *lab_bg(lv_obj_t *p, int x, int y, lv_color_t c, const lv_font_t *f, const char *txt,
                        lv_color_t bg)
{
    lv_obj_t *l = ui_lab(p, x, y, f, c, txt);
    if (l) {
        lv_obj_set_style_bg_color(l, bg, 0);
        lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    }
    return l;
}
#define CARD_LAB(p, x, y, c, f, t)   lab_bg(p, x, y, c, f, t, TKS_CARD)
#define PAGE_LAB(p, x, y, c, f, t)   lab_bg(p, x, y, c, f, t, TKS_BG)

static void set_color(lv_obj_t *o, lv_color_t c)
{
    if (o) lv_obj_set_style_text_color(o, c, 0);
}

/* ================= 点击 ================= */

static void clk_back(lv_event_t *e)  { LV_UNUSED(e); tui_request(TUI_HOME); }
static void clk_chart(lv_event_t *e) { LV_UNUSED(e); tui_request(TUI_CHART); }   /* 与首页水箱卡同一条路径 */

/* 长按连调的键：轻点 = CLICKED 一步；长按 = LONG_PRESSED 起每拍一步，松手时那一下 CLICKED 不走 */
static int repeat_step(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) return 0;
    if (code == LV_EVENT_CLICKED && ui_press_was_long((lv_obj_t *)lv_event_get_target(e))) return 0;
    return 1;
}

/* 自动页分区卡的加减键。user = 分区 * 2 + (0 减 / 1 加)。改的是主控里的模拟体温，高亮无关——数值跟快照走 */
static void clk_zone(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_zone_state_t now;
    const char *blk;
    if (!repeat_step(e)) return;
    tui_input_refresh();                   /* 要"此刻"的快照序号 */
    tui_input(&in, &lv);
    ui_zone_state(in, lv, &now);
    blk = ui_zone_tap_block(&now);
    if (blk) { ui_toast(blk); return; }    /* 主控会拒的：不发帧，直接说原因 */
    if (control_zone_step((uint8_t)(id >> 1), id & 1) != 0)
        ui_toast("主控没有响应，请检查连接");
}

/* WP-PUMP：泵键。user = 行 × 4 + 键。以主控回读的设置为准，不抢先高亮。*/
static void clk_pump(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    int row = id >> 2, k = id & 3;
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_pump_state_t now;
    const char *blk;
    tui_input_refresh();                   /* 要"此刻"的快照序号：点击前到的那一帧不算回话 */
    tui_input(&in, &lv);
    ui_pump_state(in, lv, &now);
    blk = ui_pump_tap_block(&now);
    if (blk) { ui_toast(blk); return; }    /* 主控会拒的：不发帧，直接说原因 */
    if (now.mode[row] == s_pump_mode[k]) return;   /* 已经是这个设置 */
    if (control_pump_set((uint8_t)(row + 1), s_pump_mode[k]) != 0) {
        ui_toast("主控没有响应，请检查连接");
        return;
    }
    ui_pump_cmd_start(&H.pcmd, in, (uint8_t)row, s_pump_mode[k]);
}

/* 手动页的阀键（模拟）。user = 泵 × 4 + 分区。命令是"切换"：点之前先记下应该变成什么，
 * 以主控回读为准（ui_valve_cmd_poll），不抢先高亮。同一个阀上一下还没回读就不再发。*/
static void clk_valve(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    int pump = id >> 2, z = id & 3;
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_zone_state_t now;
    const char *blk;
    tui_input_refresh();
    tui_input(&in, &lv);
    ui_zone_state(in, lv, &now);
    blk = ui_valve_tap_block(&now);
    if (blk) { ui_toast(blk); return; }    /* 主控会拒的：不发帧，直接说原因 */
    if (H.vcmd.waiting && H.vcmd.pump == (uint8_t)pump && H.vcmd.zone == (uint8_t)z) return;
    if (control_valve_toggle((uint8_t)(pump + 1), (uint8_t)z) != 0) {
        ui_toast("主控没有响应，请检查连接");
        return;
    }
    ui_valve_cmd_start(&H.vcmd, in, (uint8_t)pump, (uint8_t)z, (uint8_t)(now.valve[pump][z] ^ 1u));
}

static void clk_estop(lv_event_t *e)
{
    LV_UNUSED(e);
    /* 与首页的急停键同一规则：已急停（对端锁存，或长按兜底刚触发）→ 不再弹"确认急停？"
     * （弹窗会盖住红色横幅，而横幅正是解除入口）。*/
    if (control_estop_latched() || (g_tcs.alarm_bits & ALM_ESTOP)) return;
    tui_dlg_estop();
}

/* 屏端注册表只是镜像，可能陈旧（断链期间主控把手动参数清回了暂停，0x11 没送到）：
 * 镜像里已经是这个值时 param_set 会相等短路、一帧都不发——这一下直接补发（同一条等 ACK 的 0x12）。
 * 常规情形仍走 param_set（写参数唯一路径：侧效应 + 广播 + 等确认）。*/
static void mode_write(uint16_t id, float v)
{
    if (param_get(id) != v) {
        (void)param_set(id, v, PARAM_SRC_TOUCH);
        return;
    }
    (void)tcs_link_write_param(id, PARAM_TYPE_U8, v);
}

/* 三个方向键：user = 行 × 4 + 键 */
static void clk_key(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    int row = id >> 2, k = id & 3;
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_mode_state_t now;
    const char *blk;
    tui_input_refresh();                   /* 要"此刻"的快照序号：点击前到的那一帧不算回话 */
    tui_input(&in, &lv);
    ui_mode_state(in, lv, &now);
    blk = ui_mode_tap_block(&now);
    if (blk) { ui_toast(blk); return; }    /* 主控会拒的：不发帧，直接说原因 */
    if (now.dir[row] == ui_mode_dir_of(s_key_dir[k])) return;   /* 已经是这个方向 */
    mode_write(row ? PARAM_ID_TEC2_MANUAL : PARAM_ID_TEC1_MANUAL, (float)s_key_dir[k]);
    ui_mode_cmd_start(&H.cmd, in, s_key_dir[k]);
    H.cmd_ch = (uint8_t)row;
}

static void clk_fan(lv_event_t *e)
{
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_mode_state_t now;
    const char *blk;
    LV_UNUSED(e);
    tui_input_refresh();
    tui_input(&in, &lv);
    ui_mode_state(in, lv, &now);
    blk = ui_mode_fan_block(&now);
    if (blk) { ui_toast(blk); return; }    /* 主控不在 / 刚被切成自动：直接说原因（2026-12-10 起 TEC 运行中、安全态里都能切）*/
    control_fan_toggle();                  /* 与首页同一个入口（0x15，由主控执行）*/
}

/* 切换模式：切到自动要二次确认；切到手动立即生效（与切自动之前的老规则一致，不需要确认）*/
static void clk_switch(lv_event_t *e)
{
    const ui_in_t *in;
    const ui_link_view_t *lv;
    LV_UNUSED(e);
    tui_input_refresh();
    tui_input(&in, &lv);
    if (lv->link != UI_LINK_UP) { ui_toast("主控连接中断，现在不能切换模式"); return; }
    if (in->mode) {
        if (param_set(PARAM_ID_MODE, 0.0f, PARAM_SRC_TOUCH) < 0)
            ui_toast("没有改成：这个参数现在不能修改");
    } else {
        tui_dlg_mode();                     /* 确认框里再 param_set(PARAM_ID_MODE, 1) */
    }
}

/* ================= 就地绘制 ================= */

static int key_style(const ui_mode_state_t *s, int ch, int k)
{
    ui_tec_dir_t d = (k == 0) ? UI_TD_COOL : (k == 1) ? UI_TD_PAUSE : UI_TD_HEAT;
    switch (ui_mode_btn_style(s, ch, d)) {
        case UI_MD_BTN_ON:  return (k == 0) ? UI_BTN_ON_COOL : (k == 1) ? UI_BTN_ON_PAUSE : UI_BTN_ON_HEAT;
        case UI_MD_BTN_OFF: return UI_BTN_DISABLED;
        default:            return UI_BTN_PRIMARY;
    }
}

static lv_color_t dir_color(ui_tec_dir_t d)
{
    switch (d) {
        case UI_TD_COOL:  return TKS_BLUE;
        case UI_TD_HEAT:  return TKS_YELLOW;
        case UI_TD_PAUSE: return TKS_TX2;
        case UI_TD_EXT:   return TKS_TX;
        default:          return TKS_GRAY;
    }
}

/* 开着的阀：这一路叫冷水箱就是蓝（冷阀），叫热水箱就是红（热阀） */
static int valve_on_style(uint8_t tank_hot, int ch)
{
    return ((ch ? (tank_hot >> 1) : tank_hot) & 1u) ? UI_BTN_ON_HOT : UI_BTN_ON_COOL;
}

static int chip_style(uint8_t lit)
{
    return (lit == 1u) ? UI_BTN_ON_COOL : (lit == 2u) ? UI_BTN_ON_HOT : UI_BTN_GHOST;
}

static void paint_tec_keys(int ch, const ui_mode_state_t *s)
{
    for (int k = 0; k < 3; k++)
        ui_button_set_style(&H.tkey[ch][k], key_style(s, ch, k));
}

static void paint_fan(const ui_mode_state_t *s)
{
    uint8_t on = (uint8_t)(s->link == UI_LINK_UP);
    ui_button_set_style(&H.fan, on ? UI_BTN_PRIMARY : UI_BTN_DISABLED);
    if (on) ui_button_set_text(&H.fan, s->fan ? "风扇 开" : "风扇 关");
}

static void paint_switch(const ui_mode_state_t *s)
{
    uint8_t on = (uint8_t)(s->link == UI_LINK_UP);
    int style = on ? UI_BTN_PRIMARY : UI_BTN_DISABLED;
    /* U5（2026-11-27 用户现场）：顶栏那个重复的"切换到自动 ›"已删，只保留底栏大键 */
    ui_button_set_style(&H.bottom_switch, style);
    if (!on) return;                          /* 断链：文字保持上一次的 */
    ui_button_set_text(&H.bottom_switch, s->manual ? "切换到自动模式" : "切换到手动模式");
}

static void paint_estop(uint8_t estop)
{
    ui_button_set_style(&H.estop, estop ? UI_BTN_LATCHED : UI_BTN_DANGER);
}

/* 泵与阀行：泵名跟水箱走，"运行 / 停止"跟主控回读的实际输出，三个键的高亮跟回读的设置，
 * 四个阀键的高亮跟回读的阀位。强关告警画红；主控断开画灰。*/
static void pump_paint(int ch, const ui_pump_state_t *s, const ui_zone_state_t *zs, uint8_t tank_hot)
{
    pump_t *r = &H.pp[ch];
    lv_color_t c;
    if (s->warn[ch])                  c = TKS_RED;
    else if (s->link != UI_LINK_UP)   c = TKS_GRAY;
    else if (s->on[ch])               c = TKS_GREEN;
    else                              c = TKS_TX2;
    ui_lab_set(r->name, ui_pump_name(tank_hot, ch));
    ui_lab_set(r->state, ui_pump_state_text(s, ch));
    set_color(r->state, c);
    for (int k = 0; k < 3; k++) {
        int st = ui_pump_btn_style(s, ch, s_pump_mode[k]);
        ui_button_set_style(&r->key[k],
                            (st == UI_MD_BTN_ON) ? UI_BTN_ON_COOL :
                            (st == UI_MD_BTN_OFF) ? UI_BTN_DISABLED : UI_BTN_PRIMARY);
    }
    for (int z = 0; z < 4; z++) {
        int vs = ui_valve_btn_style(zs, ch, z);
        ui_button_set_style(&r->valve[z], (vs == UI_VB_GRAY) ? UI_BTN_DISABLED :
                                         (vs == UI_VB_ON)   ? valve_on_style(tank_hot, ch) : UI_BTN_GHOST);
    }
}

/* 分区卡的阀状态块 + 加减键可点性 */
static void zone_paint_state(int z, const ui_zone_state_t *s, uint8_t tank_hot)
{
    zone_t *q = &H.zn[z];
    ui_valve_chip_t c;
    int on = (uint8_t)(s->link == UI_LINK_UP);
    ui_valve_chip(s, 0, z, &c);
    ui_chip_set(&q->cold, c.text, chip_style(c.lit));
    ui_valve_chip(s, 1, z, &c);
    ui_chip_set(&q->hot, c.text, chip_style(c.lit));
    ui_button_set_style(&q->minus, on ? UI_BTN_PRIMARY : UI_BTN_DISABLED);
    ui_button_set_style(&q->plus, on ? UI_BTN_PRIMARY : UI_BTN_DISABLED);
    (void)tank_hot;
}

/* 两页共用的那几块：TEC 键、风扇、切换模式、急停 */
static void paint_controls(const ui_mode_state_t *s)
{
    if (H.manual) {
        paint_tec_keys(0, s);
        paint_tec_keys(1, s);
    }
    paint_fan(s);
    paint_switch(s);
    paint_estop(s->estop);
}

/* ================= 数值 ================= */

/* 水箱信息块的两行字。force = 断链状态下建页（没有可信的数可停，摆占位）*/
static void tank_paint(int ch, const ui_in_t *in, const ui_link_view_t *lv, const ui_mode_state_t *s, int force)
{
    tank_t *t = &H.tk[ch];
    char v[72], pw[24], vi[40];
    int vx = t->x + PAD + NAME_W;
    if (lv->stale) {
        if (force) {
            ui_lab_set(t->name, ui_tank_name(in->tank_hot, ch));
            snprintf(v, sizeof v, "TEC%d --.-°C", ch + 1);
            ui_lab_set(t->val, v);
            lv_obj_set_x(t->status, vx + ui_text24_w(v) + 8);
            ui_lab_set(t->status, "未知");
            ui_lab_set(t->power, "功率未知");
            if (t->pump) ui_lab_set(t->pump, "未知");
        }
        return;                             /* 主控断开：数值转灰并停在断开那一刻，不假装实时 */
    }
    /* 第一行：水箱名 | TECn + 水温 | TEC 状态 */
    ui_lab_set(t->name, ui_tank_name(in->tank_hot, ch));
    if (lv->module == UI_SRC_OK)
        snprintf(v, sizeof v, "TEC%d %.1f°C", ch + 1, (double)(ch ? in->tc2_act : in->tc1_act));
    else
        snprintf(v, sizeof v, "TEC%d --.-°C", ch + 1);
    ui_lab_set(t->val, v);
    lv_obj_set_x(t->status, vx + ui_text24_w(v) + 8);      /* 状态跟在实测宽度后面 */
    ui_lab_set(t->status, ui_mode_dir_text(s->dir[ch]));
    set_color(t->status, dir_color(s->dir[ch]));
    /* 第二行：功率 + 电压电流；自动页后面再跟泵状态 */
    if (ui_mode_power(in, s, ch, pw, sizeof pw, vi, sizeof vi))
        snprintf(v, sizeof v, "%s %s", pw, vi);
    else
        snprintf(v, sizeof v, "功率未知");
    ui_lab_set(t->power, v);
    if (t->pump) {
        ui_pump_state_t ps;
        ui_pump_state(in, lv, &ps);
        lv_obj_set_x(t->pump, t->x + PAD + ui_text24_w(v) + 8);
        ui_lab_set(t->pump, ui_pump_state_text(&ps, ch));
        if (ps.warn[ch])                  set_color(t->pump, TKS_RED);
        else if (ps.on[ch])               set_color(t->pump, TKS_GREEN);
        else                              set_color(t->pump, TKS_TX2);
    }
}

/* 分区卡：目标温度与分区体温（每拍就地刷新，同文不重设）*/
static void zone_paint_value(int z, const ui_in_t *in)
{
    zone_t *q = &H.zn[z];
    char b[24];
    snprintf(b, sizeof b, "%.1f", (double)in->zone_tgt[z]);
    ui_lab_set(q->tgt, b);
    snprintf(b, sizeof b, "%.1f", (double)in->zone[z]);
    ui_lab_set(q->val, b);
    lv_obj_set_x(q->unit, ZCARD_X(z) + ZPAD + ui_text_w(&tcs_font_lv48, b) + 8);
}

static void body_paint(const ui_in_t *in, const ui_link_view_t *lv, int force)
{
    char b[32];
    if (lv->stale) {
        if (force) ui_button_set_text(&H.body, "体温 --.-");
        return;
    }
    if (lv->body == UI_SRC_OK) snprintf(b, sizeof b, "体温 %.1f°C", (double)in->body);
    else                       snprintf(b, sizeof b, "体温 --.-");
    ui_button_set_text(&H.body, b);
}

/* 断链 ↔ 在线：数值文字整体转灰 / 回色（文字本身停在断开那一刻）*/
static void gray_paint(int gray)
{
    lv_color_t c_val = gray ? TKS_GRAY : TKS_TX;
    lv_color_t c_aux = gray ? TKS_GRAY : TKS_TX2;
    lv_color_t c_big = gray ? TKS_GRAY : TKS_HERO;
    for (int ch = 0; ch < 2; ch++) {
        set_color(H.tk[ch].val, c_val);
        set_color(H.tk[ch].status, gray ? TKS_GRAY : dir_color(H.st.dir[ch]));
        set_color(H.tk[ch].power, c_aux);
        set_color(H.tk[ch].pump, c_aux);
        if (H.pp[ch].state) set_color(H.pp[ch].state, c_aux);
    }
    for (int z = 0; z < 4 && !H.manual; z++) {
        set_color(H.zn[z].val, c_big);
        set_color(H.zn[z].unit, c_aux);
        set_color(H.zn[z].tgt, c_aux);
    }
}

static void paint_values(const ui_in_t *in, const ui_link_view_t *lv, const ui_mode_state_t *s, int force)
{
    int gray = lv->stale;
    if (gray != H.grayed) {
        H.grayed = (uint8_t)gray;
        gray_paint(gray);
    }
    if (!gray) {
        for (int ch = 0; ch < 2; ch++) tank_paint(ch, in, lv, s, force);
        for (int z = 0; z < 4 && !H.manual; z++) zone_paint_value(z, in);
    } else {
        for (int ch = 0; ch < 2; ch++) tank_paint(ch, in, lv, s, force);
    }
    if (H.manual) body_paint(in, lv, force);
}

/* ================= 构建 ================= */

static void tank_build(int ch)
{
    tank_t *t = &H.tk[ch];
    int x = H.manual ? 32 : AUTO_INFO_X(ch);
    int w = H.manual ? MAN_INFO_W : AUTO_INFO_W;
    /* 行顶：手动页两块上下排（128 / 288）；自动页两块并排在第一行（都是 128）——分区卡从 208 起。
     * 2026-12-10 WP-UCON 真机帧查出来：这里原来不分版面一律 TROW_Y(ch)，自动页的第二块被画到 288、
     * 压在后两张分区卡底下，只在卡缝里露出一条；它整块可点（进曲线页），点后两区的大号温度会误触到它。*/
    int y = H.manual ? TROW_Y(ch) : TROW_Y(0);
    /* 整块可点 → 曲线页（与首页水箱卡同一条路径）*/
    ui_button(s_scr, x, y, w, ROW_H, "", UI_BTN_CARD, &tcs_font_lv24, clk_chart, NULL);
    t->x = x; t->y = y; t->w = w;
    t->name   = ui_text24(s_scr, x + PAD, y + 4, "", TKS_TX);
    t->val    = CARD_LAB(s_scr, x + PAD + NAME_W, y + 4, TKS_TX, &tcs_font_lv24, "");
    t->status = CARD_LAB(s_scr, x + PAD + NAME_W, y + 4, TKS_TX, &tcs_font_lv24, "");
    t->power  = CARD_LAB(s_scr, x + PAD, y + 33, TKS_TX2, &tcs_font_lv24, "");
    if (!H.manual)
        t->pump = CARD_LAB(s_scr, x + PAD, y + 33, TKS_TX2, &tcs_font_lv24, "");
}

static void pump_build(int ch)
{
    pump_t *r = &H.pp[ch];
    int y = PROP_Y(ch);
    r->name  = PAGE_LAB(s_scr, PLABEL_X, y + 18, TKS_TX, &tcs_font_lv24, "");
    r->state = PAGE_LAB(s_scr, PSTATE_X, y + 18, TKS_TX2, &tcs_font_lv24, "");
    for (int k = 0; k < 3; k++)
        r->key[k] = ui_button(s_scr, PKEY_X(k), y, PKEY_W, ROW_H, s_pump_name[k],
                              UI_BTN_PRIMARY, &tcs_font_lv24, clk_pump, (void *)(intptr_t)(ch * 4 + k));
    ui_text24(s_scr, VLABEL_X, y + 18, "分区阀", TKS_TX);
    for (int z = 0; z < 4; z++)
        r->valve[z] = ui_button(s_scr, VKEY_X(z), y, VKEY_W, ROW_H, ui_zone_name(z),
                                UI_BTN_GHOST, &tcs_font_lv24, clk_valve, (void *)(intptr_t)(ch * 4 + z));
}

static void zone_build(int z)
{
    zone_t *q = &H.zn[z];
    int x = ZCARD_X(z), y = ZCARD_Y;
    ui_card(s_scr, x, y, ZCARD_W, ZCARD_H, TKS_CARD, TKS_BORDER);
    ui_text24(s_scr, x + ZPAD, y + 10, ui_zone_name(z), TKS_TX);
    ui_text24(s_scr, x + ZTGT_LAB_X, y + 10, "目标", TKS_TX2);
    q->tgt  = CARD_LAB(s_scr, x + ZTGT_X, y + 14, TKS_TX2, &tcs_font_lv20, "");
    q->val  = CARD_LAB(s_scr, x + ZPAD, y + 40, TKS_HERO, &tcs_font_lv48, "--.-");
    q->unit = ui_text24(s_scr, x + ZPAD, y + 60, "°C", TKS_TX2);
    /* 断链状态下建页时数值停在占位 "--.-"：单位先摆到它后面（与首页同一教训）*/
    lv_obj_set_x(q->unit, x + ZPAD + ui_text_w(&tcs_font_lv48, "--.-") + 8);
    q->minus = ui_button_repeat(s_scr, x + ZPAD, y + ZKEY_Y, ZKEY_W, ZKEY_H, "", UI_BTN_PRIMARY,
                                &tcs_font_lv24, clk_zone, (void *)(intptr_t)(z * 2));
    q->sym_m = ui_symbol(q->minus.obj, 0, 28, 4, TKS_BLUE);
    q->plus  = ui_button_repeat(s_scr, x + ZPAD + ZKEY_W + 16, y + ZKEY_Y, ZKEY_W, ZKEY_H, "", UI_BTN_PRIMARY,
                                &tcs_font_lv24, clk_zone, (void *)(intptr_t)(z * 2 + 1));
    q->sym_p = ui_symbol(q->plus.obj, 1, 28, 4, TKS_BLUE);
    q->cold  = ui_chip(s_scr, x + ZPAD, y + ZCHIP_Y, ZKEY_W, ZCHIP_H, "", &tcs_font_lv24);
    q->hot   = ui_chip(s_scr, x + ZPAD + ZKEY_W + 16, y + ZCHIP_Y, ZKEY_W, ZCHIP_H, "", &tcs_font_lv24);
}

void tui_p4_build(lv_obj_t *scr)
{
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_pump_state_t ps;
    ui_zone_state_t zs;

    s_scr = scr;
    memset(&H, 0, sizeof H);
    tui_input(&in, &lv);
    ui_mode_state(in, lv, &H.st);
    /* 主控断了进来时模式是旧值：按手动版面建（键都是灰的），链路回来再按真值重建 */
    H.manual = (uint8_t)(H.st.link == UI_LINK_UP && in->mode == 0);
    H.tank_hot = in->tank_hot;
    H.grayed = 0xFF;                        /* 强制 paint_values 先上一次颜色 */

    ui_button(scr, 24, 8, 120, 40, "‹ 返回", UI_BTN_GHOST, &tcs_font_lv24, clk_back, NULL);
    ui_text32(scr, 176, 16, H.manual ? "手动模式" : "自动模式", TKS_TX);
    if (H.manual)
        /* 原体温卡的读数：挪到标题行中间（原标签键的位置），点它进曲线页 */
        H.body = ui_button(scr, BODY_X, BODY_Y, BODY_W, BODY_H, "", UI_BTN_GHOST, &tcs_font_lv24, clk_chart, NULL);
    else
        ui_text24(scr, BODY_X, 22, "分区体温为模拟值", TKS_TX2);

    for (int ch = 0; ch < 2; ch++) {
        tank_build(ch);
        if (H.manual) {
            for (int k = 0; k < 3; k++)
                H.tkey[ch][k] = ui_button(scr, TKEY_X(k), TROW_Y(ch), TKEY_W, ROW_H, s_key_name[k],
                                          UI_BTN_PRIMARY, &tcs_font_lv24, clk_key,
                                          (void *)(intptr_t)(ch * 4 + k));
            pump_build(ch);
        }
    }
    if (!H.manual)
        for (int z = 0; z < 4; z++) zone_build(z);

    /* 底栏：风扇（只有手动页）/ 切换模式 / 急停（与首页同位同尺寸）*/
    if (H.manual)
        H.fan = ui_button(scr, FAN_X, BAR_Y, FAN_W, BAR_H, "", UI_BTN_PRIMARY, &tcs_font_lv24, clk_fan, NULL);
    H.bottom_switch = ui_button(scr, H.manual ? SWITCH_X : FAN_X, BAR_Y, H.manual ? SWITCH_W : SWITCH_W_AUTO,
                                BAR_H, "", UI_BTN_PRIMARY, &tcs_font_lv24, clk_switch, NULL);
    H.estop = ui_button(scr, TUI_ESTOP_X, TUI_ESTOP_Y, TUI_ESTOP_W, TUI_ESTOP_H, "急停", UI_BTN_DANGER,
                        &tcs_font_lv32, clk_estop, NULL);

    H.built = 1;
    paint_controls(&H.st);
    ui_pump_state(in, lv, &ps);
    ui_zone_state(in, lv, &zs);
    H.pst = ps;
    H.zst = zs;
    if (H.manual) {
        pump_paint(0, &ps, &zs, H.tank_hot);
        pump_paint(1, &ps, &zs, H.tank_hot);
    } else {
        for (int z = 0; z < 4; z++) zone_paint_state(z, &zs, H.tank_hot);
    }
    paint_values(in, lv, &H.st, 1);
}

/* ================= 每拍更新 ================= */

int tui_p4_update(void)
{
    const ui_in_t *in;
    const ui_link_view_t *lv;
    ui_mode_state_t now;
    ui_pump_state_t pnow;
    ui_zone_state_t znow;
    uint32_t m;

    if (!H.built) return 1;
    tui_input(&in, &lv);
    ui_mode_state(in, lv, &now);
    m = ui_mode_diff(&H.st, &now);
    if (m & UI_M_MODE) return 1;             /* 手动 / 自动版面不同：整页重建（tui.c 做）*/
    ui_pump_state(in, lv, &pnow);
    ui_zone_state(in, lv, &znow);
    if (m || ui_pump_diff(&H.pst, &pnow) || ui_zone_diff(&H.zst, &znow) || in->tank_hot != H.tank_hot) {
        if (m) paint_controls(&now);         /* 链路在 / 不在、方向、风扇、急停：键的可点性与高亮 */
        if (H.manual) {
            pump_paint(0, &pnow, &znow, in->tank_hot);
            pump_paint(1, &pnow, &znow, in->tank_hot);
        } else {
            for (int z = 0; z < 4; z++) zone_paint_state(z, &znow, in->tank_hot);
        }
        H.st = now;
        H.pst = pnow;
        H.zst = znow;
        H.tank_hot = in->tank_hot;
        g_ui_stat[1]++;
    }
    paint_values(in, lv, &now, 0);

    /* 点了方向键 / 泵键 / 阀键：以主控回读为准；成了不出声（高亮自己会动），没成说原因 */
    if (H.cmd.waiting) {
        ui_mode_cmd_result_t r = ui_mode_cmd_poll(&H.cmd, in, now.dir[H.cmd_ch]);
        const char *hint = ui_mode_cmd_hint(r);
        if (hint) ui_toast(hint);
    }
    if (H.pcmd.waiting) {
        ui_mode_cmd_result_t r = ui_pump_cmd_poll(&H.pcmd, in, pnow.mode[H.pcmd.ch]);
        const char *hint = ui_mode_cmd_hint(r);
        if (hint) ui_toast(hint);
    }
    if (H.vcmd.waiting) {
        ui_mode_cmd_result_t r = ui_valve_cmd_poll(&H.vcmd, in, znow.valve[H.vcmd.pump][H.vcmd.zone]);
        const char *hint = ui_mode_cmd_hint(r);
        if (hint) ui_toast(hint);
    }
    return 0;
}

/* 二级页的横幅占 y 64..120。本页内容从 128 起，版面已经给它留了位置，不需要挪——
 * 底栏急停键也因此在横幅出现时保持在原位。保留这个接口是为了和其它二级页一致。*/
void tui_p4_set_banner_room(int room)
{
    (void)room;
}
