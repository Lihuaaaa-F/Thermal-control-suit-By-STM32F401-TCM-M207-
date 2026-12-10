/* test_ui_pump.c — 双水泵在屏上的纯逻辑（WP-PUMP，2026-12-07 用户裁决）
 *
 * 用户三条要求里的后两条：手动 / 自动页（模式页）要能操作泵；主页要显示泵当前的开 / 关。
 * 这里验 ui_model.c 里为它们新加的判定（不依赖 LVGL），画在 tui_p0.c / tui_p4_mode.c：
 *   - 主页：ui_home_state 带出两路泵的实际输出与强关告警；主控不在时归零（页面画"泵？"）；差分位 UI_H_PUMP；
 *   - 模式页"水泵"标签页：ui_pump_state（输出 / 设置 / 告警 / 安全态）、三个键的高亮跟主控回读的设置、
 *     状态文字、点了能不能发（链路；急停 / 超温一定拦，模块 / 探头 / 体温报警交给主控裁决；不看温控是手动
 *     还是自动）、点了之后等主控回读的确认；
 *   - 横幅：TEC 在转而泵被强制关 = 红底、只提示不确认、排在急停 / 超温之后、压过会自己好的通信类。
 *
 * 用法：由 tests/run_all.sh 末尾的 ui_pump 一行编译运行。
 * 判别性：tests/mutation_ui_model.py 的 P01–P25 逐个把这些判定改坏，本文件必须变红。
 */
#include <stdio.h>
#include <string.h>
#include "ui_model.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); fflush(stdout); } \
} while (0)
#define STREQ(a, b, name) do { \
    if (strcmp((a), (b)) == 0) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d): 得到 \"%s\" 期望 \"%s\"\n", name, __LINE__, (a), (b)); fflush(stdout); } \
} while (0)

/* 主控在线、模块在、体温探头在；now / seq 给确认反馈用 */
static ui_in_t in_up(uint32_t now, uint32_t seq)
{
    ui_in_t in;
    memset(&in, 0, sizeof in);
    in.now_ms = now;
    in.snap_age_ms = 100u;
    in.snap_seq = seq;
    in.m207_online = 1;
    in.body_ok = 1;
    in.tec_known = 0x03u;
    return in;
}

static void pump_fill(ui_in_t *in, uint8_t p1_on, uint8_t p2_on,
                     uint8_t m1, uint8_t m2, uint8_t warn)
{
    in->pump_on   = (uint8_t)((p1_on ? 1u : 0u) | (p2_on ? 2u : 0u));
    in->pump_mode = (uint8_t)((m1 & 0x03u) | (uint8_t)((m2 & 0x03u) << 2));
    in->pump_warn = (uint8_t)(warn & 0x03u);
}

int main(void)
{
    ui_in_t in = in_up(1000u, 10u);
    ui_link_view_t lv = ui_link_view(&in);
    ui_home_t h;
    ui_pump_state_t ps;
    ui_banner_t b;
    const char *hint;

    /* ====== 主页：泵开 / 泵关 ====== */
    pump_fill(&in, 1, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
    ui_home_state(&in, &lv, &h);
    CHECK(h.pump1 == 1 && h.pump2 == 0, "home: pump1 on / pump2 off follow the master readback");
    CHECK(h.pump_warn == 0, "home: no force-off warning");
    {
        ui_home_t was = h, now;
        uint32_t m;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
        ui_home_state(&in, &lv, &now);
        m = ui_home_diff(&was, &now);
        CHECK(m == UI_H_PUMP, "home: pump2 switching on raises exactly UI_H_PUMP (nothing else is repainted)");
        was = now;
        pump_fill(&in, 0, 1, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
        ui_home_state(&in, &lv, &now);
        CHECK(ui_home_diff(&was, &now) == UI_H_PUMP, "home: pump1 switching off raises UI_H_PUMP");
        was = now;
        pump_fill(&in, 0, 1, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0x02u);   /* 泵2 强关告警 */
        ui_home_state(&in, &lv, &now);
        CHECK(ui_home_diff(&was, &now) == UI_H_PUMP && now.pump_warn == 0x02u,
              "home: a force-off warning changes the pill colour -> UI_H_PUMP");
        was = now;
        ui_home_state(&in, &lv, &now);
        CHECK(ui_home_diff(&was, &now) == 0, "home: nothing changed -> no repaint");
        /* 设置变了、输出没变：主页只显示开 / 关，不重画 */
        was = now;
        pump_fill(&in, 0, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_OFF, 0x02u);
        ui_home_state(&in, &lv, &now);
        CHECK(ui_home_diff(&was, &now) == 0, "home: a mode change with the same output does not repaint the pill");
    }
    /* 主控断了：实际输出是陈旧值，归零（页面据此画"泵？"），告警也不拿旧的画红 */
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    pump_fill(&in, 1, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_ON, 0x03u);
    ui_home_state(&in, &lv, &h);
    CHECK(lv.link == UI_LINK_DOWN && h.pump1 == 0 && h.pump2 == 0 && h.pump_warn == 0,
          "home: controller away -> pump state is zero (the page paints 'pump?'), stale warning dropped");

    /* ====== 模式页"水泵"标签页：状态 ====== */
    in = in_up(1000u, 10u);
    lv = ui_link_view(&in);
    pump_fill(&in, 1, 0, TCS_PUMP_MODE_OFF, TCS_PUMP_MODE_ON, 0x01u);
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.link == UI_LINK_UP && ps.safe == 0, "pump page: link up, not in SAFE");
    CHECK(ps.on[0] == 1 && ps.on[1] == 0, "pump page: actual output per channel");
    CHECK(ps.mode[0] == UI_PUMP_OFF && ps.mode[1] == UI_PUMP_ON, "pump page: setting per channel (nibble order)");
    CHECK(ps.warn[0] == 1 && ps.warn[1] == 0, "pump page: force-off warning per channel");

    /* 安全态的口径与 TEC 方向键一致（急停 / 超温 / 模块 / 探头 / 体温）。
     * 其中"主控一定在安全态、一定拒绝泵设置"的只有急停 / 超温（trip：不受布防影响）；
     * 模块 / 探头 / 体温三位未布防时只置位、主控并不在安全态——台架上不接 M207 就是这样，泵照样可以操作。
     * 2026-12-08 真机帧发现并改正：原先五位一起当成一定在安全态，不接模块的台架上泵键点不动 */
    {
        const uint16_t safe_bits[] = { ALM_ESTOP, ALM_OVERTEMP, ALM_M207, ALM_SENSOR_OPEN, ALM_BODY_SENSOR };
        uint8_t all = 1, trip_first_two = 1, trip_others = 0;
        for (int i = 0; i < 5; i++) {
            in.alarm = safe_bits[i];
            ui_pump_state(&in, &lv, &ps);
            if (!ps.safe) all = 0;
            if (i < 2) { if (!ps.trip) trip_first_two = 0; }
            else       { if ( ps.trip) trip_others = 1; }
        }
        CHECK(all, "pump page: every safety alarm puts the page in SAFE (master forces both pumps on)");
        CHECK(trip_first_two, "pump page: estop / overtemp are a certain SAFE (trip) whatever the arming");
        CHECK(!trip_others, "pump page: module / probe / body alarms alone are not a certain SAFE (unarmed bench)");
        in.alarm = ALM_EEPROM;
        ui_pump_state(&in, &lv, &ps);
        CHECK(ps.safe == 0 && ps.trip == 0, "pump page: the EEPROM hint bit is not a SAFE state");
        in.alarm = ALM_SERVICE;
        ui_pump_state(&in, &lv, &ps);
        CHECK(ps.safe == 0 && ps.trip == 0, "pump page: ALM_SERVICE alone is not a SAFE state");
        in.alarm = (uint16_t)(ALM_M207 | ALM_OVERTEMP);
        ui_pump_state(&in, &lv, &ps);
        CHECK(ps.safe == 1 && ps.trip == 1, "pump page: overtemp latched on top of a module alarm -> still a certain SAFE");
        in.alarm = 0;
    }
    /* 温控是手动还是自动，都不影响水泵页（泵的自动只跟 TEC 开没开走）*/
    in.mode = 1;
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.safe == 0 && ui_pump_tap_block(&ps) == NULL && ps.mode[0] == UI_PUMP_OFF,
          "pump page: automatic temperature mode neither blocks the keys nor hides the setting");
    in.mode = 0;

    /* 主控断了：设置 / 输出 / 告警一律清零，三个键都置灰（断开前残留的报警位也不拿来判安全态）*/
    in.alarm = ALM_ESTOP;
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.link == UI_LINK_DOWN && ps.on[0] == 0 && ps.on[1] == 0 && ps.mode[0] == 0 && ps.mode[1] == 0
          && ps.warn[0] == 0 && ps.warn[1] == 0 && ps.safe == 0 && ps.trip == 0,
          "pump page: controller away -> everything unknown");
    in.alarm = 0;
    CHECK(ui_pump_btn_style(&ps, 0, UI_PUMP_AUTO) == UI_MD_BTN_OFF
          && ui_pump_btn_style(&ps, 1, UI_PUMP_OFF) == UI_MD_BTN_OFF,
          "pump page: controller away -> all keys greyed out");
    STREQ(ui_pump_state_text(&ps, 0), "未知", "pump page: controller away -> 'unknown'");

    /* 差分位 */
    in = in_up(1000u, 10u);
    lv = ui_link_view(&in);
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
    ui_pump_state(&in, &lv, &ps);
    {
        ui_pump_state_t was = ps, now;
        pump_fill(&in, 1, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_ON >> 0), "pump diff: pump1 output -> UI_P_ON << 0");
        was = now;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_ON << 1), "pump diff: pump2 output -> UI_P_ON << 1");
        was = now;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_AUTO, 0);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_MODE >> 0), "pump diff: pump1 setting -> UI_P_MODE << 0");
        was = now;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_OFF, 0);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_MODE << 1), "pump diff: pump2 setting -> UI_P_MODE << 1");
        was = now;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_OFF, 0x02u);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_WARN << 1), "pump diff: pump2 warning -> UI_P_WARN << 1");
        was = now;
        pump_fill(&in, 1, 1, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_OFF, 0x03u);
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == (UI_P_WARN >> 0), "pump diff: pump1 warning -> UI_P_WARN << 0");
        was = now;
        in.alarm = ALM_ESTOP;
        ui_pump_state(&in, &lv, &now);
        CHECK(ui_pump_diff(&was, &now) == UI_P_SAFE, "pump diff: SAFE entered -> UI_P_SAFE");
        was = now;
        in.alarm = 0;
        in.snap_age_ms = 9000u;
        lv = ui_link_view(&in);
        ui_pump_state(&in, &lv, &now);
        CHECK((ui_pump_diff(&was, &now) & UI_P_LINK) != 0 && now.on[0] == 0 && now.mode[1] == 0,
              "pump diff: link change raises UI_P_LINK (the page repaints both cards; fields read zero)");
    }

    /* 三个键的高亮：只跟主控回读的设置，一路只看自己 */
    in = in_up(1000u, 10u);
    lv = ui_link_view(&in);
    pump_fill(&in, 1, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
    ui_pump_state(&in, &lv, &ps);
    CHECK(ui_pump_btn_style(&ps, 0, UI_PUMP_AUTO) == UI_MD_BTN_ON
          && ui_pump_btn_style(&ps, 0, UI_PUMP_ON) == UI_MD_BTN_NORMAL
          && ui_pump_btn_style(&ps, 0, UI_PUMP_OFF) == UI_MD_BTN_NORMAL, "keys: pump1 highlights only 'auto'");
    CHECK(ui_pump_btn_style(&ps, 1, UI_PUMP_OFF) == UI_MD_BTN_ON
          && ui_pump_btn_style(&ps, 1, UI_PUMP_AUTO) == UI_MD_BTN_NORMAL
          && ui_pump_btn_style(&ps, 1, UI_PUMP_ON) == UI_MD_BTN_NORMAL, "keys: pump2 highlights only 'off' (not pump1's)");
    CHECK(ui_pump_btn_style(&ps, 0, UI_PUMP_ON) == UI_MD_BTN_NORMAL, "keys: 'on' is not highlighted while pump1 runs in auto");
    CHECK(ui_pump_btn_style(&ps, 5, UI_PUMP_AUTO) == UI_MD_BTN_NORMAL, "keys: bad channel -> normal style");
    pump_fill(&in, 0, 0, 3, TCS_PUMP_MODE_ON, 0);          /* 没见过的设置码：三个都不高亮 */
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.mode[0] == 3 && ui_pump_btn_style(&ps, 0, UI_PUMP_AUTO) == UI_MD_BTN_NORMAL
          && ui_pump_btn_style(&ps, 0, UI_PUMP_ON) == UI_MD_BTN_NORMAL
          && ui_pump_btn_style(&ps, 0, UI_PUMP_OFF) == UI_MD_BTN_NORMAL, "keys: an unknown setting code highlights nothing");

    /* 状态文字 */
    pump_fill(&in, 1, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
    ui_pump_state(&in, &lv, &ps);
    STREQ(ui_pump_state_text(&ps, 0), "运行", "text: pump running");
    STREQ(ui_pump_state_text(&ps, 1), "停止", "text: pump stopped");
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_OFF, TCS_PUMP_MODE_AUTO, 0x01u);
    ui_pump_state(&in, &lv, &ps);
    STREQ(ui_pump_state_text(&ps, 0), "强关告警", "text: forced off while its TEC runs -> warning text");
    STREQ(ui_pump_state_text(&ps, 1), "停止", "text: the other pump is unaffected");
    in.alarm = ALM_ESTOP;                                    /* 安全态：主控强制开，设置停在"关" */
    ui_pump_state(&in, &lv, &ps);
    {
        ui_pump_state_t s2 = ps;
        s2.on[0] = 1; s2.warn[0] = 0;
        STREQ(ui_pump_state_text(&s2, 0), "强制运行", "text: SAFE forces the pump on although its setting is 'off'");
        s2.on[0] = 0;
        STREQ(ui_pump_state_text(&s2, 0), "停止", "text: SAFE but the pump is not running -> plain 'stopped'");
        s2.on[0] = 1; s2.mode[0] = UI_PUMP_AUTO;
        STREQ(ui_pump_state_text(&s2, 0), "强制运行", "text: SAFE forces the pump on although its setting is 'auto'");
        s2.mode[0] = UI_PUMP_ON;
        STREQ(ui_pump_state_text(&s2, 0), "运行", "text: SAFE but the setting is 'on' -> plain 'running' (the setting explains it)");
    }
    in.alarm = 0;
    /* 未布防、模块不在的台架：模块报警位置着，主控并不在安全态（state=0，照常接受泵设置）。
     * 2026-12-08 真机帧：这种台架上把泵设成"开"，状态文字写成了"强制运行" */
    in.alarm = ALM_M207;
    pump_fill(&in, 1, 0, TCS_PUMP_MODE_ON, TCS_PUMP_MODE_AUTO, 0);
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.safe == 1 && ps.trip == 0, "bench without the module: 'safe' by the alarm bit, but not a certain trip");
    STREQ(ui_pump_state_text(&ps, 0), "运行", "text: module alarm but the setting is 'on' -> 'running', never 'forced'");
    STREQ(ui_pump_state_text(&ps, 1), "停止", "text: module alarm, the other pump is off -> 'stopped'");
    in.alarm = 0;

    /* 点键之前先问 */
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
    ui_pump_state(&in, &lv, &ps);
    CHECK(ui_pump_tap_block(&ps) == NULL, "tap: nothing blocks when the controller is up and healthy");
    /* 2026-12-10（用户："泵也要能够在手动页面中手动开关"，急停后的安全态里也算）：超温 / 急停锁存下不再拦——
     * 主控在安全态里放行泵的手动设置（进安全态那一拍两泵先强制运行，用户点过哪一路就以用户为准）。
     * 原先这两条断言的是「安全态下不可操作」，翻转。阀键仍然拦（ui_valve_tap_block，见 test_ui_zone.c）。*/
    in.alarm = ALM_OVERTEMP;
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.trip == 1 && ps.safe == 1, "tap: overtemp is still a certain SAFE (the state text keeps saying 'forced')");
    CHECK(ui_pump_tap_block(&ps) == NULL, "tap: overtemp SAFE -> the pump keys still work (the user may switch them)");
    in.alarm = ALM_ESTOP;
    ui_pump_state(&in, &lv, &ps);
    CHECK(ps.trip == 1 && ui_pump_tap_block(&ps) == NULL, "tap: estop SAFE -> the pump keys still work (the user may switch them)");
    /* 模块 / 探头 / 体温报警：不提前拦——主控收不收由主控定（未布防的台架上收；2026-12-08 真机帧发现
     * 原先在这里拦了，不接模块的台架上泵键点不动）。被拒时由 ui_pump_cmd_poll 说同一句话（见下）*/
    {
        const uint16_t not_trip[] = { ALM_M207, ALM_SENSOR_OPEN, ALM_BODY_SENSOR };
        uint8_t none_blocked = 1;
        for (int i = 0; i < 3; i++) {
            in.alarm = not_trip[i];
            ui_pump_state(&in, &lv, &ps);
            if (ui_pump_tap_block(&ps) != NULL) none_blocked = 0;
        }
        CHECK(none_blocked, "tap: module / probe / body alarms alone do not block the pump keys (the master decides)");
    }
    /* 报警位置着、点击之后设置没变（布防后模块失联 = 主控真在安全态，会拒）：说的是安全态，不是"没接受" */
    {
        ui_pump_cmd_t c;
        ui_mode_cmd_result_t r;
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.snap_seq = 11u; in.now_ms = 1600u;                 /* 新快照、过了静置 450ms */
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_SAFE && c.waiting == 0, "cmd: not accepted under a module alarm -> says SAFE, not 'rejected'");
        STREQ(ui_mode_cmd_hint(r), "安全态下不可操作，请先解除报警", "cmd: SAFE wording under a module alarm");
        /* 报警位置着、主控收了（未布防的台架）：新快照带来设置 = 成了，不出提示 */
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.snap_seq = 12u;
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_ON);
        CHECK(r == UI_MC_DONE && ui_mode_cmd_hint(r) == NULL, "cmd: module alarm but the master accepted -> done, no toast");
    }
    in.snap_seq = 10u; in.now_ms = 1000u;
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    ui_pump_state(&in, &lv, &ps);
    hint = ui_pump_tap_block(&ps);
    CHECK(hint && strcmp(hint, "主控连接中断，现在不能操作") == 0,
          "tap: controller away -> the link wording wins over SAFE (same order as the TEC keys)");

    /* ====== 点了之后：以主控回读的设置为准 ====== */
    {
        ui_pump_cmd_t c;
        ui_mode_cmd_result_t r;
        in = in_up(2000u, 10u);
        lv = ui_link_view(&in);
        pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
        ui_pump_state(&in, &lv, &ps);
        memset(&c, 0xAA, sizeof c);
        ui_pump_cmd_start(&c, &in, 1, UI_PUMP_OFF);
        CHECK(c.waiting == 1 && c.ch == 1 && c.mode == UI_PUMP_OFF && c.sent_ms == 2000u && c.seq_at_send == 10u,
              "cmd: start records channel / setting / time / snapshot seq");
        /* 还没到静置时间：不下结论 */
        in.now_ms = 2100u;
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_WAIT && c.waiting == 1, "cmd: before the settle time -> keep waiting");
        /* 点击之前到的那一帧不算回话：序号没变、设置却"已是"要的 -> 不算成 */
        pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0);
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_OFF);
        CHECK(r == UI_MC_WAIT && c.waiting == 1, "cmd: the same snapshot seq is not a reply even if the setting matches");
        /* 新快照 + 设置已是它：成了（不用等满静置时间），之后不再出提示 */
        in.snap_seq = 11u;
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_OFF);
        CHECK(r == UI_MC_DONE && c.waiting == 0, "cmd: a new snapshot carrying the setting -> done");
        CHECK(ui_mode_cmd_hint(r) == NULL, "cmd: done -> no toast");
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_DONE && ui_mode_cmd_hint(r) == NULL, "cmd: nothing is pending -> nothing is ever reported");
        /* 来了新快照、设置没变，但静置时间还没过：不下结论（在途的旧帧可能还没排完）*/
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.snap_seq = 13u;
        in.now_ms = 2300u;                                     /* 300ms < 静置 450ms */
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_WAIT && c.waiting == 1, "cmd: new snapshot but the settle time is not over -> keep waiting");
        /* 来了新快照、设置没变：过完静置时间后说"没接受" */
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.snap_seq = 14u;                                     /* 点击之后来的新快照 */
        in.now_ms = 2800u;                                     /* 500ms > 静置 450ms */
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_REJECTED && c.waiting == 0, "cmd: new snapshots but the setting did not change -> rejected");
        STREQ(ui_mode_cmd_hint(r), "主控没有接受这次操作，请重试", "cmd: rejected wording");
        /* 是安全态（点击之后才进的）：说安全态，不说"没接受" */
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.snap_seq = 15u;
        in.now_ms = 3300u;                                     /* 500ms：过了静置时间 */
        in.alarm = ALM_ESTOP;
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_SAFE && c.waiting == 0, "cmd: rejected in SAFE -> says so");
        STREQ(ui_mode_cmd_hint(r), "安全态下不可操作，请先解除报警", "cmd: SAFE wording");
        CHECK(r != UI_MC_NOT_MANUAL, "cmd: the pump never reports 'not in manual mode'");
        in.alarm = 0;
        /* 点击之后链路断了：屏上的设置是旧值，说明不了"没改成" */
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_OFF);
        in.now_ms = 3800u;                                     /* 500ms：过了静置时间 */
        in.snap_age_ms = 9000u;
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_NO_REPLY && c.waiting == 0, "cmd: link lost after the tap -> no reply");
        STREQ(ui_mode_cmd_hint(r), "主控没有响应，请检查连接", "cmd: no-reply wording");
        /* 一帧新快照都没来：等到超时才说没回话 */
        in = in_up(5000u, 20u);
        ui_pump_cmd_start(&c, &in, 0, UI_PUMP_ON);
        in.now_ms = 5500u;                                     /* 500ms：过了静置、没到超时 */
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_WAIT && c.waiting == 1, "cmd: no new snapshot yet, before the timeout -> keep waiting");
        in.now_ms = 5801u;                                     /* 801ms > 超时 800ms */
        r = ui_pump_cmd_poll(&c, &in, UI_PUMP_AUTO);
        CHECK(r == UI_MC_NO_REPLY && c.waiting == 0, "cmd: no new snapshot by the timeout -> no reply");
    }

    /* ====== 横幅：TEC 在转、泵被强制关 ====== */
    in = in_up(1000u, 10u);
    in.tank_hot = UI_TANK_BOOT_HOT;                       /* WP-ZONE：开机左冷右热——泵1 冷水泵、泵2 热水泵 */
    lv = ui_link_view(&in);
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_OFF, TCS_PUMP_MODE_AUTO, 0);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_NONE, "banner: no warning, no alarm -> nothing");
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_OFF, TCS_PUMP_MODE_AUTO, 0x01u);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN && b.red == 1, "banner: pump1 warning -> red pump banner");
    STREQ(b.title, "冷水泵被强制关闭", "banner: pump1 title names the pump (WP-ZONE: after its cold tank)");
    STREQ(b.detail, "TEC 运行或有阀开 · 请打开水泵", "banner: detail says what to do (WP-ZONE: a valve left open counts too)");
    CHECK(b.extra == 0, "banner: no other alarms -> extra 0");
    CHECK(b.tap == UI_BN_TAP_HINT, "banner: tapping gives a hint, never an ack (ack cannot clear it)");
    hint = ui_banner_tap_hint(&b);
    CHECK(hint && strstr(hint, "手动页") && strstr(hint, "自动") && !strstr(hint, "标签"),
          "banner: the hint points at the manual page (WP-ZONE: the pump tab now lives there)");
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_OFF, 0x02u);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN, "banner: pump2 warning alone also raises it");
    STREQ(b.title, "热水泵被强制关闭", "banner: pump2 title names the other pump (WP-ZONE: after its hot tank)");
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_OFF, TCS_PUMP_MODE_OFF, 0x03u);
    ui_banner_select(&in, &lv, &b);
    STREQ(b.title, "两路水泵被强制关闭", "banner: both pumps -> one banner for both");
    in.alarm = (uint16_t)(ALM_EEPROM | ALM_SERVICE);         /* 与既有口径一致：ALM_PROTO 这类提示位不计数 */
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN && b.extra == 2, "banner: other alarms are counted in '还有 N 条'");
    in.alarm = 0;
    /* 第一行 / 第二行都放得进横幅结构（一个汉字 3 字节）*/
    CHECK(strlen(b.title) < sizeof b.title && strlen(b.detail) < sizeof b.detail,
          "banner: longest pump wording fits the banner buffers");
    /* 急停 / 超温压过它（那两位在的时候主控本来就强制开泵，现实里不会同时出现）*/
    in.tec1 = 0; in.tec2 = 0; in.fan = 1; in.estop_peer = 1;
    in.alarm = ALM_ESTOP;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_ESTOP, "banner: estop outranks the pump banner");
    in.estop_peer = 0;
    in.alarm = ALM_OVERTEMP;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_OVERTEMP, "banner: overtemp outranks the pump banner");
    /* 它压过会自己好的通信类与提示类：泵停着而 TEC 在转是眼下就要处理的事 */
    in.alarm = ALM_SERVICE;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN && b.extra == 1, "banner: the pump banner outranks the service banner");
    in.alarm = ALM_M207;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN && b.extra == 1, "banner: the pump banner outranks self-recovering comm alarms");
    in.alarm = ALM_BODY_SENSOR;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN, "banner: the pump banner outranks the body-sensor banner");
    in.alarm = ALM_EEPROM;
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN, "banner: the pump banner outranks the informational banner");
    in.alarm = 0;
    /* 主控不在：链路中断照旧压过一切（屏上的告警位是陈旧的，不能拿它画红横幅）*/
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_LINK_LOST, "banner: controller away -> link-lost banner still wins");
    /* 告警消失（切回自动 / 打开 / TEC 停下）：横幅自己没了，不需要确认 */
    in = in_up(1000u, 10u);
    lv = ui_link_view(&in);
    pump_fill(&in, 0, 0, TCS_PUMP_MODE_AUTO, TCS_PUMP_MODE_AUTO, 0);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_NONE, "banner: warning gone -> banner gone by itself");

    printf("test_ui_pump: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
