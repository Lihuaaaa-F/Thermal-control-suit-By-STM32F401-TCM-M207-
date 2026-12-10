/**
 * ui_model.c — 见 ui_model.h。纯逻辑：不 include 任何 LVGL / HAL 头文件。
 */
#include "ui_model.h"
#include <stdio.h>
#include <string.h>

/* ====== 连接视图 ====== */

ui_link_view_t ui_link_view(const ui_in_t *in)
{
    ui_link_view_t v;
    memset(&v, 0, sizeof v);
    uint8_t ever = (in->snap_age_ms != UI_LINK_NEVER);
    uint8_t fresh = (uint8_t)(ever && in->snap_age_ms <= UI_LINK_STALE_MS);
    v.link = fresh ? UI_LINK_UP : (ever ? UI_LINK_DOWN : UI_LINK_NEVER_SEEN);
    v.stale = (uint8_t)(v.link != UI_LINK_UP);
    /* 主控不在时三个源一律"未知"：最近一帧快照里的值是陈旧数据，不能拿来冒充"在线" */
    if (!fresh) {
        v.module = UI_SRC_UNKNOWN;
        v.body = UI_SRC_UNKNOWN;
        v.down_ms = ever ? in->snap_age_ms : in->now_ms;
        return v;
    }
    v.module = (in->m207_online && !in->sensor_open) ? UI_SRC_OK : UI_SRC_LOST;
    v.body = in->body_ok ? UI_SRC_OK : UI_SRC_LOST;
    v.down_ms = 0;
    return v;
}

/* ====== 状态胶囊 ====== */

/* 主控断开这么久之后，"秒"改说"分钟"（状态胶囊与横幅共用）*/
#define UI_DOWN_MIN_S  100u

void ui_status_ctrl(const ui_link_view_t *lv, char *text, size_t cap, ui_led_t *led)
{
    switch (lv->link) {
        case UI_LINK_UP:
            snprintf(text, cap, "主控已连接");
            *led = UI_LED_GREEN;
            break;
        case UI_LINK_NEVER_SEEN:
            snprintf(text, cap, "主控未连接");
            *led = UI_LED_RED;
            break;
        default: {
            uint32_t s = lv->down_ms / 1000u;
            if (s < UI_DOWN_MIN_S) snprintf(text, cap, "主控断开 %us", (unsigned)s);
            else          snprintf(text, cap, "主控断开 %u分", (unsigned)(s / 60u));
            *led = UI_LED_RED;
            break;
        }
    }
}

void ui_status_module(const ui_link_view_t *lv, char *text, size_t cap, ui_led_t *led)
{
    switch (lv->module) {
        case UI_SRC_OK:
            snprintf(text, cap, "模块在线");
            *led = UI_LED_GREEN;
            break;
        case UI_SRC_UNKNOWN:
            snprintf(text, cap, "模块未知");
            *led = UI_LED_GRAY;
            break;
        default:
            snprintf(text, cap, "模块失联");
            *led = UI_LED_YELLOW;
            break;
    }
}

/* ====== 横幅 ====== */

/* R9-08（独立复核 R9，2026-11-26）：ALM_PROTO（对端协议版本不一致）是**提示位**，不参与任何
 * 安全判定，也没有可点开的详情。它原先被算进"还有 N 条"：版本不配对时，急停 / 超温 / 功能启动
 * 失败横幅会写"还有 1 条"，但没有任何一条横幅能指出是协议版本——用户找不到那"一条"。
 * 计数时把它排除；它自己另有一条横幅文案（见 ui_banner_select）与确认原因（ui_ack_reason）。*/
#define UI_ALARM_TIPS_MASK   ((uint16_t)ALM_PROTO)

static uint8_t alarm_count(uint16_t alarm)
{
    uint8_t n = 0;
    alarm = (uint16_t)(alarm & (uint16_t)~UI_ALARM_TIPS_MASK);
    for (uint16_t b = alarm; b; b &= (uint16_t)(b - 1u)) n++;
    return n;
}

static void set_banner(ui_banner_t *b, ui_bn_kind_t kind, uint8_t red, ui_bn_tap_t tap,
                       const char *title, const char *detail, uint8_t extra)
{
    memset(b, 0, sizeof *b);
    b->kind = kind;
    b->red = red;
    b->tap = tap;
    snprintf(b->title, sizeof b->title, "%s", title);
    snprintf(b->detail, sizeof b->detail, "%s", detail);
    b->extra = extra;
}

/* S 线 i3（条目 11）：版本拒收计数的变化跟踪。首拍只建基准；计数变了就记时刻；
 * 返回 1 = 最新一次计数变化就在 UI_VR_WINDOW_MS 之内（链路不新鲜期间还在涨）。
 * 窗口取 2 s：快照 200ms 一帧被全拒时，计数每 200ms 就涨一次；链路真断了两边都不涨。*/
#define UI_VR_WINDOW_MS 2000u
uint8_t ui_vr_mismatch(ui_vr_t *v, uint32_t cnt, uint32_t now_ms)
{
    if (!v) return 0;
    if (!v->have) { v->have = 1; v->last_cnt = cnt; v->last_change_ms = 0; return 0; }  /* 首拍只建基准 */
    if (cnt != v->last_cnt) { v->last_cnt = cnt; v->last_change_ms = now_ms ? now_ms : 1u; }
    if (!cnt || !v->last_change_ms) return 0;      /* 计数为 0、或建基准后还没涨过 */
    return (uint8_t)((uint32_t)(now_ms - v->last_change_ms) <= UI_VR_WINDOW_MS);
}

void ui_banner_select(const ui_in_t *in, const ui_link_view_t *lv, ui_banner_t *out)
{
    memset(out, 0, sizeof *out);
    if (lv->link != UI_LINK_UP) {
        char detail[80];
        /* 屏端已经记下急停、却还没送到主控：这是此刻最要紧的一件事，压过"连接中断"本身。
         * 屏端会在链路恢复后自动重发急停意图（main.c），所以文案说"连上后立即送达"。
         * 第二行要放进 390px 宽的横幅里：比这更长会顶到右边的状态胶囊。*/
        if (in->estop_local) {
            if (lv->link == UI_LINK_NEVER_SEEN)
                snprintf(detail, sizeof detail, "连上后立即送达 · 正在等待主控");
            else
                snprintf(detail, sizeof detail, "连上后立即送达 · 数据停在 %us 前",
                         (unsigned)(lv->down_ms / 1000u));
            set_banner(out, UI_BN_ESTOP_UNSENT, 1, UI_BN_TAP_HINT, "急停尚未送达主控", detail, 0);
            return;
        }
        if (lv->link == UI_LINK_NEVER_SEEN) {
            snprintf(detail, sizeof detail, "正在等待主控 · 连上后自动刷新");
        } else {
            /* 满 UI_DOWN_MIN_S 秒改说"分钟"，与状态胶囊（ui_status_ctrl）同一口径 */
            uint32_t s = lv->down_ms / 1000u;
            if (s < UI_DOWN_MIN_S)
                snprintf(detail, sizeof detail, "数据停在 %us 前 · 自动重连中", (unsigned)s);
            else
                snprintf(detail, sizeof detail, "数据停在 %u 分钟前 · 自动重连中", (unsigned)(s / 60u));
        }
        /* S 线 i3（条目 11）：链路不新鲜、但版本拒收计数还在涨 = 主控在发帧、屏不收（版本不配对）。
         * 行为与"连接中断"完全一样（只换文案）：链路照旧不新鲜，执行器/模式显示未知、按钮不可点。*/
        if (in->ver_mismatch) {
            set_banner(out, UI_BN_VER_MISMATCH, 1, UI_BN_TAP_HINT,
                       "主控固件与屏不匹配", "请同步升级后再用", 0);
            return;
        }
        /* 此时屏上的报警位也是陈旧的：不拿它画横幅，等链路回来再按真值显示 */
        set_banner(out, UI_BN_LINK_LOST, 1, UI_BN_TAP_HINT, "主控连接中断", detail, 0);
        return;
    }

    uint16_t a = in->alarm;
    if (a & ALM_ESTOP) {
        /* "TEC 已停 · 风扇全速"是主控快照里的事实，不是屏端按了键就能替它说的话：
         * 只有主控快照带了急停位、且执行器状态确实如此，才这么写。
         * 否则只说"指令已发出，等待确认"（独立复核 P1-1，2026-11-24）。*/
        uint8_t extra = (uint8_t)(alarm_count(a) - 1u);
        if (in->estop_peer && !in->tec1 && !in->tec2 && in->fan)
            set_banner(out, UI_BN_ESTOP, 1, UI_BN_TAP_ACK, "急停已触发",
                       "TEC 已停 · 风扇全速 · 点击解除", extra);
        else if (in->estop_peer)
            set_banner(out, UI_BN_ESTOP, 1, UI_BN_TAP_ACK, "急停已触发",
                       "主控已执行急停 · 点击解除", extra);
        else
            set_banner(out, UI_BN_ESTOP_PENDING, 1, UI_BN_TAP_HINT, "急停指令已发出",
                       "等待主控确认 · 确认后可点此解除", extra);
        return;
    }
    if (a & ALM_OVERTEMP) {
        set_banner(out, UI_BN_OVERTEMP, 1, UI_BN_TAP_ACK, "水温过高",
                   "已停止加热 · 降下来后点击解除", (uint8_t)(alarm_count(a) - 1u));
        return;
    }
    /* WP-PUMP（2026-12-07）：TEC 在转、水泵却被强制关（主控 pump_policy 判定，经快照的 pump 字节带来）；
     * WP-ZONE 起这一路有阀开着也算。
     * 它不是报警位——"确认"清不掉它，把水泵切回自动 / 打开（或 TEC 停下）才消失：所以只给提示、不发确认。
     * 排在急停 / 超温之后：那两位在的时候两泵本来就是强制开的，不会与它同时出现；
     * 排在会自己好的通信类之前：水泵停着而 TEC 在转是眼下就要处理的事。*/
    if (in->pump_warn & 0x03u) {
        uint8_t w = (uint8_t)(in->pump_warn & 0x03u);
        char who[40];
        /* WP-ZONE：泵随水箱叫冷水泵 / 热水箱（ui_pump_name），不再写"贴身 / 环境" */
        if (w == 0x03u)
            snprintf(who, sizeof who, "两路水泵被强制关闭");
        else
            snprintf(who, sizeof who, "%s被强制关闭", ui_pump_name(in->tank_hot, (w & 0x02u) ? 1 : 0));
        set_banner(out, UI_BN_PUMP_WARN, 1, UI_BN_TAP_HINT, who,
                   "TEC 运行或有阀开 · 请打开水泵", alarm_count(a));
        return;
    }
    /* S 线 i3（P1-12 的另一半）：主控有后台服务没能启动（ALM_SERVICE）。这一位确认不掉——要断电重启，
     * 所以不给"点击解除"，只给提示；排在急停 / 超温之后（安全第一），压过会自己好的通信类（根因在这儿）。*/
    if (a & ALM_SERVICE) {
        set_banner(out, UI_BN_SERVICE, 1, UI_BN_TAP_HINT, "功能启动失败",
                   "部分功能不可用 · 请断电重启", (uint8_t)(alarm_count(a) - 1u));
        return;
    }
    /* 自动恢复类：源没好之前点确认没有意义（主控会拒绝），所以文案只说"接好后自动恢复" */
    const char *auto_title = NULL;
    if (a & ALM_BODY_SENSOR)      auto_title = "体温传感器失联";
    else if (a & ALM_SENSOR_OPEN) auto_title = "水温探头断线";
    else if (a & ALM_M207)        auto_title = "温控模块通信中断";
    if (auto_title) {
        set_banner(out, UI_BN_AUTO, 0, UI_BN_TAP_HINT, auto_title,
                   "温控已暂停 · 接好后自动恢复", (uint8_t)(alarm_count(a) - 1u));
        return;
    }
    if (a & ALM_EEPROM) {
        set_banner(out, UI_BN_INFO, 0, UI_BN_TAP_ACK, "参数校验失败",
                   "已恢复默认参数 · 重新设定后恢复保护", 0);   /* S 线 i3 条目 5：写清后果（对照规格 §6 布防语义）*/
        return;
    }
    /* R9-08：对端协议版本不一致（ALM_PROTO）。排在安全类和通信类之后——它是提示，不改变
     * 设备当前的安全态；但主控收不下屏发的帧（版本不符被丢弃）时，屏上的按钮点了没反应，
     * 必须给一句人话。文案复用现有"主控固件与屏不匹配"（字库覆盖率门禁限定了用字）。*/
    if (a & ALM_PROTO) {
        set_banner(out, UI_BN_VER_MISMATCH, 1, UI_BN_TAP_HINT,
                   "主控固件与屏不匹配", "请同步升级后再用", 0);
        return;
    }
    /* 没有报警位、但源确实不在（未布防时不上报警）：只提示，不说"已停止"——未布防时并不停机 */
    if (lv->body == UI_SRC_LOST) {
        set_banner(out, UI_BN_INFO, 0, UI_BN_TAP_HINT, "体温传感器未连接",
                   in->mode ? "接好后自动开始自动温控" : "体温不显示 · 接好后自动恢复", 0);
    } else if (lv->module == UI_SRC_LOST) {
        set_banner(out, UI_BN_INFO, 0, UI_BN_TAP_HINT,
                   in->sensor_open ? "水温探头未连接" : "温控模块未连接",
                   "水温不显示 · 接好后自动恢复", 0);
    }
}

const char *ui_banner_tap_hint(const ui_banner_t *b)
{
    switch (b->tap) {
        case UI_BN_TAP_ACK:   return NULL;             /* 由确认反馈（ui_ack_*）出提示 */
        case UI_BN_TAP_HINT:
            if (b->kind == UI_BN_LINK_LOST)    return "正在重新连接主控，连上后会自动刷新";
            if (b->kind == UI_BN_ESTOP_UNSENT) return "急停指令已记下，主控连上后立即送达";
            if (b->kind == UI_BN_ESTOP_PENDING) return "主控确认执行后才能解除";
            if (b->kind == UI_BN_SERVICE)       return "功能没能恢复，请断电重启";
            if (b->kind == UI_BN_VER_MISMATCH)  return "屏只能经探针烧录，请先烧屏";   /* S 线 i3，条目 11 */   /* S 线 i3；字库覆盖率门禁限定了用字 */
            if (b->kind == UI_BN_PUMP_WARN)     return "到手动页把水泵切回自动或打开";   /* WP-PUMP：确认清不掉它；WP-ZONE：水泵标签页已并进手动页 */
            return "接好后会自动恢复，不需要点确认";
        default:              return NULL;
    }
}

/* ====== 点击"解除 / 恢复"后的反馈 ====== */

void ui_ack_start(ui_ack_t *a, const ui_in_t *in)
{
    a->waiting = 1;
    a->sent_ms = in->now_ms;
    a->seq_at_send = in->snap_seq;
}

void ui_ack_cancel(ui_ack_t *a)
{
    a->waiting = 0;
}

ui_ack_result_t ui_ack_poll(ui_ack_t *a, const ui_in_t *in, uint16_t *still)
{
    if (!a->waiting) return UI_ACK_WAIT;
    if (still) *still = 0;
    /* 先静置一段时间再下结论。点击那一刻已经现读了快照序号（tui.c 在 ui_ack_start 前调
     * input_refresh），所以"点击前到的那一帧"不会被当成回话；静置是为了跳过**点击之后**
     * 才发出、但主控还没处理完确认的那一两帧旧快照（快照 200ms 一帧）。
     * 真机（2026-11-24）：静置 450ms 时，点确认到出提示 530ms。*/
    if ((uint32_t)(in->now_ms - a->sent_ms) < UI_ACK_SETTLE_MS) return UI_ACK_WAIT;
    /* 点击之后链路断了：屏上残留的报警位是断开那一刻的旧值，说明不了"没解除"，
     * 结论只能是"主控没回话"（独立复核 P2-3）。*/
    if (in->snap_age_ms > UI_LINK_STALE_MS) {
        a->waiting = 0;
        return UI_ACK_NO_REPLY;
    }
    uint8_t new_snap = (uint8_t)(in->snap_seq != a->seq_at_send);
    if (!new_snap) {
        if ((uint32_t)(in->now_ms - a->sent_ms) < UI_ACK_TIMEOUT_MS) return UI_ACK_WAIT;
        a->waiting = 0;
        return UI_ACK_NO_REPLY;
    }
    /* 静置之后，按主控当前的报警位说话 */
    a->waiting = 0;
    if (in->alarm == 0) return UI_ACK_ALL_CLEAR;
    if (still) *still = in->alarm;
    return UI_ACK_PARTIAL;
}

const char *ui_ack_reason(uint16_t still, const ui_link_view_t *lv)
{
    if (still & ALM_BODY_SENSOR) return "体温传感器仍失联";
    if (still & ALM_SENSOR_OPEN) return "水温探头仍断线";
    if (still & ALM_M207)        return "温控模块仍失联";
    if (still & ALM_OVERTEMP)    return "水温仍高于 48°C";
    if (still & ALM_ESTOP) {
        /* 急停只在其余源都健康时才解除：残留原因就是同帧里的别的东西 */
        if (lv->body == UI_SRC_LOST)   return "急停未解除：体温传感器仍失联";
        if (lv->module == UI_SRC_LOST) return "急停未解除：温控模块仍失联";
        return "急停仍未解除，请再点一次";
    }
    if (still & ALM_EEPROM)       return "参数校验仍失败，请重新设定";
    if (still & ALM_SERVICE)      return "有功能没能启动，请重新启动";   /* S 线 i3 */
    if (still & ALM_PROTO)        return "主控固件与屏不匹配";           /* R9-08：不再"没原因" */
    return NULL;
}

/* ====== 主页差分 ====== */

void ui_home_state(const ui_in_t *in, const ui_link_view_t *lv, ui_home_t *out)
{
    memset(out, 0, sizeof *out);
    out->link = lv->link;
    out->module = lv->module;
    out->body = lv->body;
    /* 急停键：只要屏端记下了急停（哪怕主控断了、还没送到）就是灰的——再点也不会有别的
     * 动作（意图已在，链路恢复后自动重发），红键反而像"还没急停"。*/
    out->estop = in->estop_local ? 1u : 0u;
    /* WP-ZONE：水箱名字的记忆原样带过来——主控不在时沿用上一次的名字（下面直接 return 之前先记）*/
    out->tank_hot = in->tank_hot;
    /* 主控不在时，执行器/模式都是陈旧值：保持 0，屏幕按"未知"画，不做乐观显示 */
    if (lv->link != UI_LINK_UP) return;
    out->mode = in->mode ? 1u : 0u;
    out->fan = in->fan ? 1u : 0u;
    out->tec1 = in->tec1 ? 1u : 0u;
    out->tec2 = in->tec2 ? 1u : 0u;
    /* S 线 i3（P1-09 收口）：主控说这一路的开关状态不可信（M207 离线）时，胶囊画"未知"，
     * 不拿命令意图冒充"已关"（tui_p0.c 的 paint_tec 同时看这两个量）*/
    out->tec_known = (uint8_t)(in->tec_known & 0x03u);
    /* WP-PUMP：两路水泵的实际输出（主页"泵开 / 泵关"）与强关告警（胶囊画红）。主控不在时保持 0 */
    out->pump1 = (uint8_t)(in->pump_on & 1u);
    out->pump2 = (uint8_t)((in->pump_on >> 1) & 1u);
    out->pump_warn = (uint8_t)(in->pump_warn & 0x03u);
}

uint32_t ui_home_diff(const ui_home_t *was, const ui_home_t *now)
{
    uint32_t m = 0;
    if (was->link != now->link)   m |= UI_H_LINK;
    if (was->module != now->module) m |= UI_H_MODULE | UI_H_LINK;
    if (was->body != now->body)   m |= UI_H_BODY;
    if (was->mode != now->mode)   m |= UI_H_MODE;
    if (was->fan != now->fan)     m |= UI_H_FAN;
    if (was->tec1 != now->tec1)   m |= UI_H_TEC1;
    if (was->tec2 != now->tec2)   m |= UI_H_TEC2;
    if (was->estop != now->estop) m |= UI_H_ESTOP;
    if (was->tec_known != now->tec_known) m |= UI_H_TECK;
    if (was->pump1 != now->pump1 || was->pump2 != now->pump2 ||
        was->pump_warn != now->pump_warn) m |= UI_H_PUMP;
    if (was->tank_hot != now->tank_hot) m |= UI_H_NAME;       /* WP-ZONE：冷 / 热名字翻转 */
    return m;
}

/* ====== m1"模式"页（用户 2026-11-26 定的新功能）====== */

void ui_mode_key(uint8_t online, uint8_t mode, char *text, size_t cap, uint8_t *enabled)
{
    snprintf(text, cap, "%s", mode ? "自动" : "手动");
    *enabled = online ? 1u : 0u;
}

ui_tec_dir_t ui_mode_dir_of(uint8_t d)
{
    switch (d) {
        case TCS_TEC_DIR_PAUSE: return UI_TD_PAUSE;
        case TCS_TEC_DIR_COOL:  return UI_TD_COOL;
        case TCS_TEC_DIR_HEAT:  return UI_TD_HEAT;
        default:                return UI_TD_EXT;   /* 3 以及任何没见过的码：开着，但不是模式页设的 */
    }
}

/* 主控在安全态（或急停 / 超温 / 模块、探头报警未解除）：主控会拒绝手动输出（control_param_check）*/
#define UI_SAFE_ALARMS  (ALM_ESTOP | ALM_OVERTEMP | ALM_M207 | ALM_SENSOR_OPEN | ALM_BODY_SENSOR)

/* 点击之后链路断了没有（与 ui_ack_poll 同一口径；写成函数是为了不重复 mutation_ui_model.py 的锚点原文）*/
static int link_is_stale(const ui_in_t *in) { return in->snap_age_ms > UI_LINK_STALE_MS; }

void ui_mode_state(const ui_in_t *in, const ui_link_view_t *lv, ui_mode_state_t *out)
{
    memset(out, 0, sizeof *out);
    out->link = lv->link;
    out->estop = (uint8_t)(in->estop_local != 0u);
    /* 主控不在：方向、电学量、模式都是断开那一刻的旧值——一律"未知 / 不可点"，不抢先也不假装实时 */
    if (out->link != UI_LINK_UP) return;
    out->manual = (uint8_t)(in->mode == 0);
    out->safe = (uint8_t)((in->alarm & UI_SAFE_ALARMS) != 0);
    /* S 线 i3（P1-09 收口）：主控说这一路的开关状态不可信（M207 离线）→ "未知"、转灰，
     * 不拿上一次的方向冒充当前状态；版面不变 */
    out->dir[0] = (in->tec_known & 1u) ? ui_mode_dir_of(in->dir1) : UI_TD_UNKNOWN;
    out->dir[1] = ((in->tec_known >> 1) & 1u) ? ui_mode_dir_of(in->dir2) : UI_TD_UNKNOWN;
    out->elec_ok[0] = (uint8_t)(in->tec_valid & 1u);
    out->elec_ok[1] = (uint8_t)((in->tec_valid >> 1) & 1u);
    out->keys_on = (uint8_t)(out->manual && !out->safe);
    out->fan = in->fan ? 1u : 0u;
    /* 风扇：2026-12-10（用户要求）手动模式下任何状态都能切——原先这里的 fan_locked（有 TEC 在制冷 / 制热就
     * 不可关）取消；联动只在 TEC 启动的那一沿开一次，之后以用户为准（主控 control_manual.c）*/
}

uint32_t ui_mode_diff(const ui_mode_state_t *was, const ui_mode_state_t *now)
{
    uint32_t m = 0;
    if (was->link != now->link)     m |= UI_M_LINK;
    if (was->manual != now->manual) m |= UI_M_MODE;
    if (was->safe != now->safe)     m |= UI_M_SAFE;
    if (was->estop != now->estop)   m |= UI_M_ESTOP;
    if (was->dir[0] != now->dir[0]) m |= UI_M_DIR1;
    if (was->dir[1] != now->dir[1]) m |= UI_M_DIR2;
    if (was->elec_ok[0] != now->elec_ok[0]) m |= UI_M_ELEC1;
    if (was->elec_ok[1] != now->elec_ok[1]) m |= UI_M_ELEC2;
    if (was->fan != now->fan) m |= UI_M_FAN;
    return m;
}

int ui_mode_btn_style(const ui_mode_state_t *s, int ch, ui_tec_dir_t btn)
{
    if (s->link != UI_LINK_UP) return UI_MD_BTN_OFF;
    if (ch < 0 || ch > 1) return UI_MD_BTN_NORMAL;
    /* 高亮的是这一路主控回读里"当前生效"的方向；通道开着但不是模式页设的 → 三个都不高亮。
     * 2026-11-27 用户现场（U1）：原实现是两路共用循环，TEC1 暂停而 TEC2 制冷时
     * TEC1 的"制冷"键也被点亮——改为只看本路。*/
    return (s->dir[ch] == btn) ? UI_MD_BTN_ON : UI_MD_BTN_NORMAL;
}

const char *ui_mode_dir_text(ui_tec_dir_t d)
{
    switch (d) {
        case UI_TD_PAUSE:   return "暂停";
        case UI_TD_COOL:    return "制冷中";
        case UI_TD_HEAT:    return "制热中";
        case UI_TD_EXT:     return "输出中";
        default:            return "未知";
    }
}

/* 小字里的电压 / 电流：各两位；不出现 -0.00 */
static float tidy2(float v)
{
    return (v > -0.005f && v < 0.005f) ? 0.0f : v;
}

int ui_mode_power(const ui_in_t *in, const ui_mode_state_t *s, int ch,
                  char *power, size_t pcap, char *vi, size_t vcap)
{
    float v, i, p;
    if (!s->elec_ok[ch ? 1 : 0]) {
        snprintf(power, pcap, "未知");
        snprintf(vi, vcap, "未知");
        return 0;
    }
    v = ch ? in->tec_v2 : in->tec_v1;
    i = ch ? in->tec_i2 : in->tec_i1;
    if (!(v == v) || !(i == i) || i < 0.0f) {     /* NaN / 负电流：当没数 */
        snprintf(power, pcap, "未知");
        snprintf(vi, vcap, "未知");
        return 0;
    }
    p = (v < 0.0f ? -v : v) * i;
    if (p > 999.0f) p = 999.0f;                    /* 主数字最多四位：再大就不像读数了 */
    snprintf(power, pcap, "%.1f W", (double)p);
    snprintf(vi, vcap, "%.2f V · %.2f A", (double)tidy2(v), (double)i);
    return 1;
}

const char *ui_mode_tap_block(const ui_mode_state_t *s)
{
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";
    if (s->safe)               return "安全态下不可操作，请先解除报警";
    if (!s->manual)            return "只能在手动模式下调节";
    return NULL;
}

const char *ui_mode_fan_block(const ui_mode_state_t *s)
{
    /* r7f（独立复核 R7-06，2026-11-26）：链路不新鲜时与方向键同一条口径——所有能让风扇动作的入口
     * 都不可用（主控此刻的命令落不到执行器，屏上也不该报"已切换"）。
     * 2026-12-10（用户要求"手动模式下所有情况都可以手动控制"）：原先还拦"TEC 运行中想关"（联动期间风扇
     * 不可关），现在不拦——主控只在 TEC 启动的那一沿把风扇打开，之后以用户为准。*/
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";
    /* 模式页的风扇键只在手动页上有；主控刚被别处切成自动、页面还没重建的那一拍，仍然拦住（主控回 -2）*/
    if (!s->manual) return "自动模式下不能手动开关风扇";
    return NULL;
}

const char *ui_home_fan_block(const ui_home_t *s)
{
    /* r7f（独立复核 R7-06，2026-11-26）：首页风扇卡片与模式页风扇键同一个口径——链路不新鲜时不发 0x15。
     * 原先 clk_fan 无条件 control_fan_toggle()，快照停更时点它照样发帧（手动模式暂停期就是真把风扇切了）。
     * 2026-12-10（用户："主页的风扇开关点击没反应"）：自动模式下主控拒绝切换（风扇是自动输出的一部分，回 -2），
     * 屏端原先照发帧、不等应答、不提示——现在直接说清楚。手动模式下所有状态都放行，安全态也是
     * （急停后风扇先开着，用户可以从这里关掉；主控那边不再拒绝）。*/
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";
    if (s->mode)               return "自动模式下不能手动开关风扇";
    return NULL;
}

void ui_mode_cmd_start(ui_mode_cmd_t *c, const ui_in_t *in, uint8_t dir)
{
    c->waiting = 1;
    c->sent_ms = in->now_ms;
    c->seq_at_send = in->snap_seq;
    c->dir = dir;
}

ui_mode_cmd_result_t ui_mode_cmd_poll(ui_mode_cmd_t *c, const ui_in_t *in, ui_tec_dir_t now)
{
    uint32_t dt;
    if (!c->waiting) return UI_MC_DONE;
    dt = in->now_ms - c->sent_ms;
    /* 主控回读已经是这个方向（而且是点击之后来的新快照）：成了。不用等满静置时间——
     * 快照 200ms 一帧，高亮越早跟上手指越好。*/
    if (now == ui_mode_dir_of(c->dir) && in->snap_seq != c->seq_at_send) {
        c->waiting = 0;
        return UI_MC_DONE;
    }
    if (dt < UI_ACK_SETTLE_MS) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */
    /* 点击之后链路断了：屏上残留的方向是断开那一刻的旧值，说明不了"没改成" */
    if (link_is_stale(in)) {
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    if (in->snap_seq == c->seq_at_send) {              /* 一帧新快照都没来 */
        if (dt < UI_ACK_TIMEOUT_MS) return UI_MC_WAIT;
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    /* 来了新快照、方向还是没变：按主控当前状态说原因（主控的拒绝码不透传到屏端，
     * 报警位与模式是同一帧里的事实）*/
    c->waiting = 0;
    if (in->alarm & UI_SAFE_ALARMS) return UI_MC_SAFE;
    if (in->mode != 0)               return UI_MC_NOT_MANUAL;
    return UI_MC_REJECTED;
}

const char *ui_mode_cmd_hint(ui_mode_cmd_result_t r)
{
    switch (r) {
        case UI_MC_NO_REPLY:   return "主控没有响应，请检查连接";
        case UI_MC_SAFE:       return "安全态下不可操作，请先解除报警";
        case UI_MC_NOT_MANUAL: return "只能在手动模式下调节";
        case UI_MC_REJECTED:   return "主控没有接受这次操作，请重试";
        default:               return NULL;           /* 成了 / 还在等：不出提示 */
    }
}

/* ====== WP-PUMP（2026-12-07）：模式页"水泵"标签页 ====== */

/* 急停 / 超温不受布防影响：位置即锁存，主控一定在安全态（control.c：锁存位 → alarm_bits）。
 * 模块 / 探头 / 体温三位不同——未布防时传感器故障只置报警位、不进安全态（台架上不接 M207 就是这样），
 * 主控此时照常接受泵设置。屏端分不出这两种。
 * 2026-12-08 真机帧发现并改正：原先五位一起拦，不接模块的台架上泵键点不动、"开"着也写"强制运行"。
 * 2026-12-10（用户要求）：泵键连前两位也不拦了——主控在安全态里放行泵的手动设置（以用户为准）。
 * trip 现在只给阀键用（ui_valve_tap_block：急停 / 超温下阀被规则强制全关，主控仍拒绝手动切阀）。*/
#define UI_PUMP_TRIP_ALARMS  (ALM_ESTOP | ALM_OVERTEMP)

void ui_pump_state(const ui_in_t *in, const ui_link_view_t *lv, ui_pump_state_t *out)
{
    memset(out, 0, sizeof *out);
    out->link = lv->link;
    /* 主控不在：设置与输出都是断开那一刻的旧值——一律"未知 / 不可点"，不抢先也不假装实时 */
    if (out->link != UI_LINK_UP) return;
    out->safe    = (uint8_t)((in->alarm & UI_SAFE_ALARMS) != 0);
    out->trip    = (uint8_t)((in->alarm & UI_PUMP_TRIP_ALARMS) != 0);
    out->on[0]   = (uint8_t)(in->pump_on & 1u);
    out->on[1]   = (uint8_t)((in->pump_on >> 1) & 1u);
    out->mode[0] = (uint8_t)(in->pump_mode & 0x03u);
    out->mode[1] = (uint8_t)((in->pump_mode >> 2) & 0x03u);
    out->warn[0] = (uint8_t)(in->pump_warn & 0x01u);
    out->warn[1] = (uint8_t)((in->pump_warn >> 1) & 0x01u);
}

uint32_t ui_pump_diff(const ui_pump_state_t *was, const ui_pump_state_t *now)
{
    uint32_t m = 0;
    if (was->link != now->link) m |= UI_P_LINK;
    if (was->safe != now->safe) m |= UI_P_SAFE;
    for (int ch = 0; ch < 2; ch++) {
        if (was->on[ch]   != now->on[ch])   m |= (uint32_t)UI_P_ON   << ch;
        if (was->mode[ch] != now->mode[ch]) m |= (uint32_t)UI_P_MODE << ch;
        if (was->warn[ch] != now->warn[ch]) m |= (uint32_t)UI_P_WARN << ch;
    }
    return m;
}

int ui_pump_btn_style(const ui_pump_state_t *s, int ch, int mode)
{
    if (s->link != UI_LINK_UP) return UI_MD_BTN_OFF;
    if (ch < 0 || ch > 1) return UI_MD_BTN_NORMAL;
    /* 高亮的是主控回读里"当前设置"；设置是没见过的码（3）→ 三个都不高亮 */
    return (s->mode[ch] == (uint8_t)mode) ? UI_MD_BTN_ON : UI_MD_BTN_NORMAL;
}

const char *ui_pump_state_text(const ui_pump_state_t *s, int ch)
{
    uint8_t on = s->on[ch ? 1 : 0];
    if (s->link != UI_LINK_UP) return "未知";
    /* 安全态：两泵由主控强制开——设置可能停在"关"或"自动"，如实说"强制运行"，免得看着像设置没生效。
     * 设置就是"开"时写"运行"：泵转是设置的结果；未布防、模块报警的台架上主控并不强制，说"强制"是错的。
     * 2026-12-10 起用户可以在安全态里把泵关掉：关了就不转，走最后一句写"停止"（主控以用户为准）*/
    if (s->safe && on && s->mode[ch ? 1 : 0] != UI_PUMP_ON) return "强制运行";
    if (s->warn[ch])           return "强关告警";    /* TEC 在转、泵被强制关 */
    return on ? "运行" : "停止";
}

const char *ui_pump_tap_block(const ui_pump_state_t *s)
{
    /* 链路不新鲜时不发 0x15（与模式页方向键 / 风扇键同一条口径）*/
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";
    /* 2026-12-10（用户要求：泵要能在手动页面里手动开关，急停后的安全态里也算）：原先急停 / 超温锁存下也拦
     * （"安全态下不可操作"），因为那时主控回 -2。现在主控放行——进安全态那一拍两泵先强制运行，用户点过
     * 哪一路，哪一路就按用户的设置走——这里就不再拦。模块 / 探头 / 体温报警照旧不拦：发给主控裁决 */
    return NULL;
}

void ui_pump_cmd_start(ui_pump_cmd_t *c, const ui_in_t *in, uint8_t ch, uint8_t mode)
{
    c->waiting = 1;
    c->ch = (uint8_t)(ch & 1u);
    c->mode = mode;
    c->sent_ms = in->now_ms;
    c->seq_at_send = in->snap_seq;
}

ui_mode_cmd_result_t ui_pump_cmd_poll(ui_pump_cmd_t *c, const ui_in_t *in, uint8_t mode_now)
{
    uint32_t dt;
    if (!c->waiting) return UI_MC_DONE;
    dt = in->now_ms - c->sent_ms;
    /* 主控回读的设置已经是它（而且是点击之后来的新快照）：成了。不用等满静置时间 */
    if (mode_now == c->mode && in->snap_seq != c->seq_at_send) {
        c->waiting = 0;
        return UI_MC_DONE;
    }
    if (dt < UI_ACK_SETTLE_MS) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */
    /* 点击之后链路断了：屏上残留的设置是断开那一刻的旧值，说明不了"没改成" */
    if (link_is_stale(in)) {
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    if (in->snap_seq == c->seq_at_send) {              /* 一帧新快照都没来 */
        if (dt < UI_ACK_TIMEOUT_MS) return UI_MC_WAIT;
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    /* 来了新快照、设置还是没变：按主控当前状态说原因（主控的拒绝码不透传到屏端）*/
    c->waiting = 0;
    if (in->alarm & UI_SAFE_ALARMS) return UI_MC_SAFE;
    return UI_MC_REJECTED;
}

/* ====== WP-ZONE（2026-12-09，老师新要求）：水箱 / 水泵的名字，分区体温与分区阀 ====== */

uint8_t ui_tank_remember(uint8_t hot, ui_tec_dir_t dir1, ui_tec_dir_t dir2)
{
    uint8_t h = (uint8_t)(hot & 0x03u);
    /* 只有"确实是冷 / 确实是热"才改名字：暂停、未知、开着但不是模式页设的方向，都沿用上一次的 */
    if (dir1 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x01u);
    if (dir1 == UI_TD_HEAT) h = (uint8_t)(h | 0x01u);
    if (dir2 == UI_TD_COOL) h = (uint8_t)(h & (uint8_t)~0x02u);
    if (dir2 == UI_TD_HEAT) h = (uint8_t)(h | 0x02u);
    return h;
}

const char *ui_tank_name(uint8_t hot, int ch)
{
    uint8_t is_hot = (uint8_t)((ch ? (hot >> 1) : hot) & 0x01u);
    return is_hot ? "热水箱" : "冷水箱";
}

const char *ui_pump_name(uint8_t hot, int ch)
{
    uint8_t is_hot = (uint8_t)((ch ? (hot >> 1) : hot) & 0x01u);
    return is_hot ? "热水泵" : "冷水泵";
}

/* 曲线页的两条水温线按物理水箱分（2026-12-10 晚，用户："曲线中还是按照贴身水箱和环境水箱来分曲线就不会有命名问题"）：
 * 下标 0 = 贴身水箱（TC1 / TEC1 那一路），下标 1 = 环境水箱（TC2 / TEC2）。名字固定，不跟 TEC 方向改——
 * 自动模式两路同向时两张水箱卡都叫冷水箱，图例要是也跟着改名就有两条同名的线。只用于曲线的图例（tui_p2）。*/
const char *ui_curve_tank_name(int ch)
{
    return ch ? "环境水箱" : "贴身水箱";
}

/* 自动模式的相位记忆（两路 TEC 同向，见 ui_model.h 的 UI_TANK_AUTO_HOT）：哪一路在制冷，两块都记成冷水箱；
 * 哪一路在制热，都记成热水箱；都没开（暂停 / 未知 / 不是模式页设的）不动。
 * 只看"哪一路"而不要求两路都是：换向的那一拍模块先关后开，或者其中一路目标没被受理，相位仍然说得清。*/
uint8_t ui_tank_auto_remember(uint8_t auto_hot, ui_tec_dir_t dir1, ui_tec_dir_t dir2)
{
    uint8_t h = (uint8_t)(auto_hot & 0x03u);
    if (dir1 == UI_TD_COOL || dir2 == UI_TD_COOL) h = 0x00u;
    else if (dir1 == UI_TD_HEAT || dir2 == UI_TD_HEAT) h = 0x03u;
    return h;
}

/* 每拍的用法：只有自动模式才动相位记忆。手动模式里两路可以一冷一热，记进去的话再切自动，待机时的名字会被手动那次带偏。*/
uint8_t ui_tank_auto_tick(uint8_t auto_hot, uint8_t auto_mode, ui_tec_dir_t dir1, ui_tec_dir_t dir2)
{
    if (!auto_mode) return (uint8_t)(auto_hot & 0x03u);
    return ui_tank_auto_remember(auto_hot, dir1, dir2);
}

uint8_t ui_tank_hot_show(uint8_t hot, uint8_t auto_mode, uint8_t auto_hot)
{
    /* 自动模式 = 相位记忆，手动模式 = 各自方向的记忆；只管显示，不动记忆（记忆由 tui.c 每拍先更新）*/
    if (auto_mode) return (uint8_t)(auto_hot & 0x03u);
    return (uint8_t)(hot & 0x03u);
}

float ui_tank_target(const ui_in_t *in, int ch)
{
    uint8_t is_hot;
    if (ch < 0 || ch > 1) return 0.0f;
    /* 跟着这一块显示的名字走（冷水箱 / 热水箱 = in->tank_hot）——名字和设定永远对得上 */
    is_hot = (uint8_t)((ch ? (in->tank_hot >> 1) : in->tank_hot) & 0x01u);
    /* 自动模式 = 主控的安全常量（两路同向、同一个目标）；手动模式 = 参数，主控写进 M207 的就是它 */
    if (in->mode != 0u) return is_hot ? UI_TGT_AUTO_HEAT : UI_TGT_AUTO_COOL;
    return is_hot ? in->heat_tgt : in->cool_tgt;
}

void ui_zone_state(const ui_in_t *in, const ui_link_view_t *lv, ui_zone_state_t *out)
{
    int p, z;
    memset(out, 0, sizeof *out);
    out->link = lv->link;
    /* 主控不在：阀与目标都是断开那一刻的旧值——一律"未知 / 不可点"，不抢先也不假装实时 */
    if (out->link != UI_LINK_UP) return;
    out->trip = (uint8_t)((in->alarm & UI_PUMP_TRIP_ALARMS) != 0);
    for (p = 0; p < 2; p++)
        for (z = 0; z < 4; z++)
            out->valve[p][z] = (uint8_t)((in->valve >> (p * 4 + z)) & 1u);
    /* 自动温控模式：阀归主控的分区规则管（主控拒绝手动切阀）→ 阀键点了不发帧。手动页才画阀键，但这一拍主控
     * 可能刚被切到自动（网页 / 另一端切的、页面还没重建）——点击前那一问以点击时的快照为准 */
    out->auto_mode = (uint8_t)(in->mode != 0);
    for (z = 0; z < 4; z++) out->target[z] = in->zone_tgt[z];
}

uint32_t ui_zone_diff(const ui_zone_state_t *was, const ui_zone_state_t *now)
{
    uint32_t m = 0;
    if (was->link != now->link) m |= UI_Z_LINK;
    if (was->trip != now->trip) m |= UI_Z_TRIP;
    if (was->auto_mode != now->auto_mode) m |= UI_Z_AUTO;
    /* 逐位比（不用 memcmp：结构体里有填充字节，没被 memset 的时候会比出假差异）*/
    for (int p = 0; p < 2; p++)
        for (int z = 0; z < 4; z++)
            if (was->valve[p][z] != now->valve[p][z]) m |= UI_Z_VALVE;
    for (int z = 0; z < 4; z++)
        if (was->target[z] != now->target[z]) m |= UI_Z_TGT;
    return m;
}

const char *ui_zone_name(int z)
{
    static const char *const name[4] = { "腋下", "前胸", "后背", "手臂" };
    return (z >= 0 && z < 4) ? name[z] : "";
}

const char *ui_zone_tap_block(const ui_zone_state_t *s)
{
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能调整";
    return NULL;
}

int ui_valve_btn_style(const ui_zone_state_t *s, int pump, int z)
{
    if (s->link != UI_LINK_UP) return UI_VB_GRAY;
    if (pump < 0 || pump > 1 || z < 0 || z > 3) return UI_VB_OFF;
    return s->valve[pump][z] ? UI_VB_ON : UI_VB_OFF;
}

const char *ui_valve_tap_block(const ui_zone_state_t *s)
{
    /* 链路不新鲜时不发 0x15（与模式页方向键 / 风扇键同一条口径）*/
    if (s->link != UI_LINK_UP) return "主控连接中断，现在不能操作";
    /* 急停 / 超温：主控在安全态，阀被规则强制全关、手动切换会被拒 → 不发帧。
     * 模块 / 探头 / 体温报警不在这里拦（见 UI_PUMP_TRIP_ALARMS）：发给主控裁决，被拒时 ui_valve_cmd_poll 给同一句话 */
    if (s->trip)               return "安全态下不可操作，请先解除报警";
    /* 自动温控模式：阀由主控的分区规则接管（主控拒绝手动切阀，与网页同一口径）→ 不发帧。
     * 手动页才画阀键，但这一拍主控可能刚被切到自动（网页 / 另一端切的、页面还没重建）*/
    if (s->auto_mode)          return "只能在手动模式下调节";
    return NULL;
}

void ui_valve_chip(const ui_zone_state_t *s, int hot, int z, ui_valve_chip_t *out)
{
    uint8_t on;
    z &= 3;
    if (s->link != UI_LINK_UP) {            /* 主控不在：不知道阀开着没有——不把"不知道"画成"已关" */
        out->text = hot ? "热阀?" : "冷阀?";
        out->lit = 0;
        return;
    }
    on = s->valve[hot ? 1 : 0][z];
    out->text = hot ? (on ? "热阀开" : "热阀关") : (on ? "冷阀开" : "冷阀关");
    out->lit = (uint8_t)(on ? (hot ? 2u : 1u) : 0u);
}

void ui_valve_cmd_start(ui_valve_cmd_t *c, const ui_in_t *in, uint8_t pump, uint8_t zone, uint8_t want)
{
    c->waiting = 1;
    c->pump = (uint8_t)(pump & 1u);
    c->zone = (uint8_t)(zone & 3u);
    c->want = want ? 1u : 0u;
    c->sent_ms = in->now_ms;
    c->seq_at_send = in->snap_seq;
}

ui_mode_cmd_result_t ui_valve_cmd_poll(ui_valve_cmd_t *c, const ui_in_t *in, uint8_t valve_now)
{
    uint32_t dt;
    if (!c->waiting) return UI_MC_DONE;
    dt = in->now_ms - c->sent_ms;
    /* 主控回读的阀已经是点击之后应有的状态（而且是点击之后来的新快照）：成了 */
    if ((valve_now ? 1u : 0u) == c->want && in->snap_seq != c->seq_at_send) {
        c->waiting = 0;
        return UI_MC_DONE;
    }
    if (dt < UI_ACK_SETTLE_MS) return UI_MC_WAIT;      /* 与"点确认"同一个静置口径 */
    /* 点击之后链路断了：屏上残留的阀状态是断开那一刻的旧值，说明不了"没切成" */
    if (link_is_stale(in)) {
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    if (in->snap_seq == c->seq_at_send) {              /* 一帧新快照都没来 */
        if (dt < UI_ACK_TIMEOUT_MS) return UI_MC_WAIT;
        c->waiting = 0;
        return UI_MC_NO_REPLY;
    }
    /* 来了新快照、阀还是没变：按主控当前状态说原因 */
    c->waiting = 0;
    if (in->alarm & UI_PUMP_TRIP_ALARMS) return UI_MC_SAFE;
    /* 点击之后主控被切到了自动（网页 / 另一端切的）：阀归规则管，手动切换被拒 */
    if (in->mode != 0) return UI_MC_NOT_MANUAL;
    return UI_MC_REJECTED;
}
