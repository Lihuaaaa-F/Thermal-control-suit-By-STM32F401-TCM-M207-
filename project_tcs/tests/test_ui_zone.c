/* test_ui_zone.c — 水箱 / 水泵改名与分区体温 / 分区阀的纯逻辑（WP-ZONE，2026-12-09 老师新要求）
 *
 * 老师六条要求里，屏端新增的判定都在 ui_model.c（不依赖 LVGL），画在 tui_p0 / tui_p2 / tui_p4_mode：
 *   - 水箱跟各自 TEC 的方向叫冷水箱 / 热水箱：只有"确实是冷 / 确实是热"才改名字，暂停 / 未知 /
 *     不是模式页设的方向都沿用上一次；开机左卡冷水箱、右卡热水箱；泵随水箱叫冷水泵 / 热水泵；
 *   - 主页差分位 UI_H_NAME：名字翻转时只重画卡标题；主控不在时名字沿用上一次的；
 *   - 强关告警横幅按水箱名字叫泵，点击提示指向手动页（水泵标签页已并进去）；
 *   - 分区状态：主控不在时阀 / 目标一律归零；阀字节的位序（泵1 低 4 位 = 分区 0..3，泵2 高 4 位）；
 *   - 阀键拦"主控不在" / "主控一定在安全态"的急停 / 超温 / 自动温控模式（阀归主控的分区规则管，主控拒绝手动切阀）；
 *     分区体温加减键只拦"主控不在"（改的是主控内存里的模拟值）；
 *     等回读时主控已切到自动 → UI_MC_NOT_MANUAL（与"只能在手动模式下调节"同一句话）；
 *   - 阀状态块："冷阀开 / 冷阀关 / 热阀开 / 热阀关"，断链"冷阀? / 热阀?"，不把"不知道"画成"已关"；
 *   - 点阀键后等主控回读（命令是"切换"，以回读为准，不抢先高亮）。
 *
 * 用法：由 tests/run_all.sh 末尾的 ui_zone 一行编译运行。
 * 判别性：tests/mutation_ui_model.py 的 Z 系列逐个把这些判定改坏，本文件必须变红。
 */
#include <stddef.h>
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

/* 主控在线、模块在、体温探头在；now / seq 给等回读用 */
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
    in.tank_hot = UI_TANK_BOOT_HOT;
    return in;
}

int main(void)
{
    ui_in_t in = in_up(1000u, 10u);
    ui_link_view_t lv = ui_link_view(&in);
    ui_zone_state_t zs, zw;
    ui_valve_chip_t chip;
    ui_valve_cmd_t c;
    ui_home_t h1, h2;
    ui_banner_t b;
    ui_mode_cmd_result_t r;
    const char *blk;
    int z;

    /* ====== 水箱 / 水泵的名字 ====== */
    STREQ(ui_tank_name(0x00u, 0), "冷水箱", "tank: bit0 clear -> TEC1 side is the cold tank");
    STREQ(ui_tank_name(0x00u, 1), "冷水箱", "tank: bit1 clear -> TEC2 side is the cold tank");
    STREQ(ui_tank_name(0x03u, 0), "热水箱", "tank: bit0 set -> TEC1 side is the hot tank");
    STREQ(ui_tank_name(0x03u, 1), "热水箱", "tank: bit1 set -> TEC2 side is the hot tank");
    STREQ(ui_tank_name(0x01u, 0), "热水箱", "tank: the two sides are named independently (TEC1 hot)");
    STREQ(ui_tank_name(0x01u, 1), "冷水箱", "tank: the two sides are named independently (TEC2 cold)");
    STREQ(ui_tank_name(0x02u, 0), "冷水箱", "tank: the two sides are named independently (TEC1 cold)");
    STREQ(ui_tank_name(0x02u, 1), "热水箱", "tank: the two sides are named independently (TEC2 hot)");
    STREQ(ui_pump_name(0x00u, 0), "冷水泵", "pump: follows its tank (cold)");
    STREQ(ui_pump_name(0x00u, 1), "冷水泵", "pump: pump2 follows tank2 (cold)");
    STREQ(ui_pump_name(0x03u, 0), "热水泵", "pump: pump1 follows tank1 (hot)");
    STREQ(ui_pump_name(0x03u, 1), "热水泵", "pump: pump2 follows tank2 (hot)");
    STREQ(ui_pump_name(0x01u, 1), "冷水泵", "pump: pump2 keeps its own tank's name (TEC1 hot only)");
    STREQ(ui_pump_name(0x02u, 0), "冷水泵", "pump: pump1 keeps its own tank's name (TEC2 hot only)");

    /* 记忆：开机左冷右热；只有确实是冷 / 热才改 */
    CHECK(UI_TANK_BOOT_HOT == 0x02u, "boot: left card cold, right card hot");
    CHECK(ui_tank_remember(UI_TANK_BOOT_HOT, UI_TD_UNKNOWN, UI_TD_UNKNOWN) == 0x02u,
          "remember: unknown keeps the last names");
    CHECK(ui_tank_remember(0x03u, UI_TD_COOL, UI_TD_COOL) == 0x00u, "remember: cooling -> cold");
    CHECK(ui_tank_remember(0x03u, UI_TD_COOL, UI_TD_PAUSE) == 0x02u, "remember: one side cools, the other pauses");
    CHECK(ui_tank_remember(0x00u, UI_TD_HEAT, UI_TD_HEAT) == 0x03u, "remember: heating -> hot");
    CHECK(ui_tank_remember(0x00u, UI_TD_HEAT, UI_TD_COOL) == 0x01u, "remember: TEC1 heats, TEC2 cools");
    CHECK(ui_tank_remember(0x01u, UI_TD_COOL, UI_TD_HEAT) == 0x02u, "remember: both sides swap at once");
    /* 暂停 / 不是模式页设的方向：沿用上一次 */
    CHECK(ui_tank_remember(0x01u, UI_TD_PAUSE, UI_TD_EXT) == 0x01u, "remember: pause / ext keep the last names");
    CHECK(ui_tank_remember(0x02u, UI_TD_EXT, UI_TD_PAUSE) == 0x02u, "remember: ext / pause keep the last names");
    CHECK(ui_tank_remember(0x00u, UI_TD_PAUSE, UI_TD_UNKNOWN) == 0x00u, "remember: cold stays cold while paused");
    CHECK(ui_tank_remember(0x03u, UI_TD_UNKNOWN, UI_TD_UNKNOWN) == 0x03u, "remember: hot stays hot while unknown");
    /* 各管各的位；hot 的高位不带出来 */
    CHECK(ui_tank_remember(0x02u, UI_TD_HEAT, UI_TD_UNKNOWN) == 0x03u, "remember: TEC1 only touches bit0");
    CHECK(ui_tank_remember(0x01u, UI_TD_UNKNOWN, UI_TD_COOL) == 0x01u, "remember: TEC2 only touches bit1");
    CHECK(ui_tank_remember(0x07u, UI_TD_UNKNOWN, UI_TD_UNKNOWN) == 0x03u, "remember: bits above bit1 are dropped");

    /* ====== 主页：名字记忆原样带过去；翻转只置 UI_H_NAME ====== */
    in.tank_hot = 0x01u;
    lv = ui_link_view(&in);
    ui_home_state(&in, &lv, &h1);
    CHECK(h1.link == UI_LINK_UP && h1.tank_hot == 0x01u, "home: tank memory is carried into the home state");
    in.tank_hot = 0x02u;
    ui_home_state(&in, &lv, &h2);
    CHECK(ui_home_diff(&h1, &h2) == UI_H_NAME, "home: a name flip raises exactly UI_H_NAME");
    CHECK(ui_home_diff(&h2, &h2) == 0, "home: nothing changed -> no repaint");
    in.snap_age_ms = 9000u;                                   /* 主控断了 */
    lv = ui_link_view(&in);
    ui_home_state(&in, &lv, &h1);
    CHECK(h1.link == UI_LINK_DOWN && h1.tank_hot == 0x02u && h1.tec1 == 0 && h1.pump1 == 0,
          "home: link down keeps the last names, zeroes the live values");
    in.snap_age_ms = 100u;
    lv = ui_link_view(&in);
    ui_home_state(&in, &lv, &h2);
    {
        uint32_t d = ui_home_diff(&h1, &h2);      /* LINK | TECK：断链时开关状态归"未知"，恢复后可信 */
        CHECK((d & UI_H_NAME) == 0 && (d & UI_H_LINK) != 0, "home: link back does not look like a name flip");
    }
    in = in_up(1000u, 10u);

    /* ====== 横幅：强关告警按水箱名字叫泵 ====== */
    in.pump_on = 0; in.pump_mode = 0;
    in.pump_warn = 0x01u; in.tank_hot = 0x00u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    CHECK(b.kind == UI_BN_PUMP_WARN && b.red == 1 && b.tap == UI_BN_TAP_HINT, "banner: pump warning stays a red hint banner");
    STREQ(b.title, "冷水泵被强制关闭", "banner: pump1 named after a cold tank");
    in.tank_hot = 0x01u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    STREQ(b.title, "热水泵被强制关闭", "banner: pump1 named after a hot tank");
    in.pump_warn = 0x02u; in.tank_hot = 0x00u;                    /* bit1 没置：TEC2 一侧是冷水箱 */
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    STREQ(b.title, "冷水泵被强制关闭", "banner: pump2 follows tank2 (cold here)");
    in.tank_hot = 0x02u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    STREQ(b.title, "热水泵被强制关闭", "banner: pump2 follows tank2 (hot here)");
    in.pump_warn = 0x03u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    STREQ(b.title, "两路水泵被强制关闭", "banner: both pumps -> one banner for both");
    CHECK(strlen(b.title) < sizeof b.title, "banner: longest pump wording fits the banner buffer");
    in.pump_warn = 0x01u;
    lv = ui_link_view(&in);
    ui_banner_select(&in, &lv, &b);
    blk = ui_banner_tap_hint(&b);
    CHECK(blk && strstr(blk, "手动页") && strstr(blk, "自动"), "banner: the hint points at the manual page");
    CHECK(!blk || !strstr(blk, "标签"), "banner: the hint no longer points at the removed pump tab");
    in.pump_warn = 0;

    /* ====== 分区状态 ====== */
    in.valve = 0x81u;
    in.zone[0] = 36.5f; in.zone[3] = 37.1f;
    for (z = 0; z < 4; z++) in.zone_tgt[z] = 36.5f + 0.5f * (float)z;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zs);
    CHECK(zs.link == UI_LINK_UP && zs.trip == 0, "zone: link up, no trip");
    CHECK(zs.valve[0][0] == 1 && zs.valve[1][0] == 0 && zs.valve[1][3] == 1 && zs.valve[0][3] == 0,
          "zone: valve bits - pump1 low nibble, pump2 high nibble");
    CHECK(!zs.valve[0][1] && !zs.valve[0][2] && !zs.valve[1][1] && !zs.valve[1][2], "zone: closed valves read 0");
    CHECK(zs.target[0] > 36.49f && zs.target[0] < 36.51f && zs.target[3] > 37.99f && zs.target[3] < 38.01f,
          "zone: targets are the registry mirror values");
    in.valve = 0x5Au;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.valve[0][1] == 1 && zw.valve[0][3] == 1 && zw.valve[1][0] == 1 && zw.valve[1][2] == 1,
          "zone: every bit lands in its own zone (0x5A)");
    in.valve = 0x81u;
    /* 主控不在：阀 / 目标归零，不看陈旧值 */
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.link == UI_LINK_DOWN && zw.trip == 0, "zone: link down -> link DOWN, trip 0");
    {
        int any = 0;
        for (int p = 0; p < 2; p++)
            for (z = 0; z < 4; z++) any += zw.valve[p][z];
        for (z = 0; z < 4; z++) any += (zw.target[z] != 0.0f);
        CHECK(any == 0, "zone: link down -> valves and targets are zeroed");
    }
    in.snap_age_ms = 100u;
    lv = ui_link_view(&in);
    /* 急停 / 超温 = 一定在安全态；模块 / 探头 / 体温报警不算 */
    in.alarm = (uint16_t)ALM_ESTOP;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.trip == 1, "zone: estop latched -> trip");
    in.alarm = (uint16_t)ALM_OVERTEMP;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.trip == 1, "zone: overtemp -> trip");
    in.alarm = (uint16_t)(ALM_M207 | ALM_BODY_SENSOR);
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.trip == 0, "zone: module / probe alarms are left to the controller");
    in.alarm = 0;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zs);
    /* 自动温控模式：阀归主控的分区规则管——记下这一拍主控在不在自动 */
    in.mode = 1;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.auto_mode == 1, "zone: controller in auto mode -> auto_mode 1");
    CHECK(zs.auto_mode == 0, "zone: manual (the state taken above) -> auto_mode 0");
    /* 主控不在：模式是断开那一刻的旧值，auto_mode 与阀 / 目标一起归零 */
    in.snap_age_ms = 9000u;
    lv = ui_link_view(&in);
    ui_zone_state(&in, &lv, &zw);
    CHECK(zw.link == UI_LINK_DOWN && zw.auto_mode == 0, "zone: link down -> auto_mode zeroed with the valves");
    in.snap_age_ms = 100u; in.mode = 0;
    lv = ui_link_view(&in);
    /* 差分位 */
    zw = zs; zw.valve[1][2] = 1;
    CHECK(ui_zone_diff(&zs, &zw) == UI_Z_VALVE, "zone diff: one valve -> UI_Z_VALVE only");
    zw = zs; zw.target[2] += 0.1f;
    CHECK(ui_zone_diff(&zs, &zw) == UI_Z_TGT, "zone diff: a target -> UI_Z_TGT only");
    zw = zs; zw.trip = 1;
    CHECK(ui_zone_diff(&zs, &zw) == UI_Z_TRIP, "zone diff: trip -> UI_Z_TRIP only");
    zw = zs; zw.link = UI_LINK_DOWN;
    CHECK(ui_zone_diff(&zs, &zw) == UI_Z_LINK, "zone diff: link -> UI_Z_LINK only");
    CHECK(ui_zone_diff(&zs, &zs) == 0, "zone diff: nothing changed -> 0");
    zw = zs; zw.auto_mode = 1;
    CHECK(ui_zone_diff(&zs, &zw) == UI_Z_AUTO, "zone diff: auto mode -> UI_Z_AUTO only");
    {
        /* 字段全同、只有填充字节不同：不能比出差异 */
        ui_zone_state_t pad;
        memcpy(&pad, &zs, sizeof pad);
        size_t pad_n = offsetof(ui_zone_state_t, target) - offsetof(ui_zone_state_t, auto_mode) - sizeof pad.auto_mode;
        CHECK(pad_n >= 1 && pad_n <= 3, "zone diff precondition: 1..3 padding bytes sit before target[]");
        memset((uint8_t *)&pad + offsetof(ui_zone_state_t, target) - pad_n, 0xFF, pad_n);
        CHECK(ui_zone_diff(&zs, &pad) == 0, "zone diff: padding bytes are never compared");
    }

    /* ====== 分区名 ====== */
    STREQ(ui_zone_name(0), "腋下", "zone name 0");
    STREQ(ui_zone_name(1), "前胸", "zone name 1");
    STREQ(ui_zone_name(2), "后背", "zone name 2");
    STREQ(ui_zone_name(3), "手臂", "zone name 3");
    STREQ(ui_zone_name(4), "", "zone name out of range -> empty");
    STREQ(ui_zone_name(-1), "", "zone name negative -> empty");

    /* ====== 点击前先问 ====== */
    CHECK(ui_zone_tap_block(&zs) == NULL, "zone step: link up -> may send, even in a trip");
    zw = zs; zw.trip = 1;
    CHECK(ui_zone_tap_block(&zw) == NULL, "zone step: the simulated temperature may be changed in the safe state");
    zw = zs; zw.link = UI_LINK_DOWN;
    blk = ui_zone_tap_block(&zw);
    CHECK(blk && strcmp(blk, "主控连接中断，现在不能调整") == 0, "zone step: link down -> blocked with the link wording");
    CHECK(ui_valve_tap_block(&zs) == NULL, "valve: link up, no trip -> may send");
    zw = zs; zw.trip = 1;
    blk = ui_valve_tap_block(&zw);
    CHECK(blk && strcmp(blk, "安全态下不可操作，请先解除报警") == 0, "valve: trip -> blocked with the safe-state wording");
    CHECK(!blk || strcmp(blk, "主控连接中断，现在不能操作") != 0, "valve: the trip wording is not the link wording");
    zw = zs; zw.link = UI_LINK_DOWN;
    blk = ui_valve_tap_block(&zw);
    CHECK(blk && strcmp(blk, "主控连接中断，现在不能操作") == 0, "valve: link down -> blocked");
    /* 自动温控模式：阀归主控的分区规则管，手动切不了 → 阀键点了不发帧；分区体温加减不受影响 */
    zw = zs; zw.auto_mode = 1;
    blk = ui_valve_tap_block(&zw);
    CHECK(blk && strcmp(blk, "只能在手动模式下调节") == 0, "valve: auto mode -> blocked with the not-manual wording");
    CHECK(ui_zone_tap_block(&zw) == NULL, "zone step: auto mode still allows the simulated temperature to be changed");
    zw.trip = 1;
    blk = ui_valve_tap_block(&zw);
    CHECK(blk && strcmp(blk, "安全态下不可操作，请先解除报警") == 0, "valve: a trip outranks auto mode in the wording");
    zw.link = UI_LINK_DOWN;
    blk = ui_valve_tap_block(&zw);
    CHECK(blk && strcmp(blk, "主控连接中断，现在不能操作") == 0, "valve: link down outranks auto mode in the wording");
    /* 阀键样式：断链全灰；开 = 高亮；关 = 普通；下标越界 = 普通 */
    CHECK(ui_valve_btn_style(&zs, 0, 0) == UI_VB_ON && ui_valve_btn_style(&zs, 1, 3) == UI_VB_ON, "valve style: an open valve is highlighted");
    CHECK(ui_valve_btn_style(&zs, 0, 1) == UI_VB_OFF && ui_valve_btn_style(&zs, 1, 0) == UI_VB_OFF, "valve style: a closed valve is plain");
    CHECK(ui_valve_btn_style(&zw, 0, 0) == UI_VB_GRAY && ui_valve_btn_style(&zw, 1, 3) == UI_VB_GRAY
          && ui_valve_btn_style(&zw, 0, 1) == UI_VB_GRAY, "valve style: link down -> every key grey");
    CHECK(ui_valve_btn_style(&zs, 2, 0) == UI_VB_OFF && ui_valve_btn_style(&zs, 0, 4) == UI_VB_OFF
          && ui_valve_btn_style(&zs, -1, 0) == UI_VB_OFF, "valve style: out-of-range index -> plain, never highlighted");
    {
        ui_zone_state_t edge = zs;
        edge.valve[1][0] = 1;                                 /* 内存里紧挨着 valve[0][3] 之后的那一位 */
        CHECK(ui_valve_btn_style(&edge, 0, 4) == UI_VB_OFF,
              "valve style: zone 4 of pump1 never reads pump2's zone 0");
    }

    /* ====== 阀状态块 ====== */
    ui_valve_chip(&zs, 0, 0, &chip);
    CHECK(strcmp(chip.text, "冷阀开") == 0 && chip.lit == 1, "chip: cold valve open -> blue");
    ui_valve_chip(&zs, 0, 1, &chip);
    CHECK(strcmp(chip.text, "冷阀关") == 0 && chip.lit == 0, "chip: cold valve closed -> grey");
    ui_valve_chip(&zs, 1, 3, &chip);
    CHECK(strcmp(chip.text, "热阀开") == 0 && chip.lit == 2, "chip: hot valve open -> red");
    ui_valve_chip(&zs, 1, 0, &chip);
    CHECK(strcmp(chip.text, "热阀关") == 0 && chip.lit == 0, "chip: hot valve closed -> grey");
    ui_valve_chip(&zs, 0, 4, &chip);                         /* 下标越界按分区 0 */
    CHECK(strcmp(chip.text, "冷阀开") == 0 && chip.lit == 1, "chip: zone index is masked to 0..3");
    ui_valve_chip(&zw, 0, 0, &chip);
    CHECK(strcmp(chip.text, "冷阀?") == 0 && chip.lit == 0, "chip: link down -> unknown, never drawn as closed");
    ui_valve_chip(&zw, 1, 2, &chip);
    CHECK(strcmp(chip.text, "热阀?") == 0 && chip.lit == 0, "chip: link down (hot side) -> unknown");

    /* ====== 点阀键之后等回读 ====== */
    ui_valve_cmd_start(&c, &in, 0, 2, 1);
    CHECK(c.waiting == 1 && c.pump == 0 && c.zone == 2 && c.want == 1 && c.sent_ms == 1000u && c.seq_at_send == 10u,
          "valve cmd: start records pump / zone / want / time / seq");
    ui_valve_cmd_start(&c, &in, 3, 7, 9);
    CHECK(c.pump == 1 && c.zone == 3 && c.want == 1, "valve cmd: arguments are masked");
    ui_valve_cmd_start(&c, &in, 1, 1, 2);
    CHECK(c.want == 1, "valve cmd: want is normalised to 0 / 1");
    c.waiting = 0;
    CHECK(ui_valve_cmd_poll(&c, &in, 1) == UI_MC_DONE, "valve cmd: nothing pending -> DONE");
    ui_valve_cmd_start(&c, &in, 0, 0, 1);
    in.snap_seq = 11u;                                        /* 点击之后来的新快照：阀已经是想要的 */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_DONE && c.waiting == 0, "valve cmd: new snapshot shows the wanted state -> DONE");
    ui_valve_cmd_start(&c, &in, 0, 0, 1);
    r = ui_valve_cmd_poll(&c, &in, 1);                        /* 还是点击那一刻的那一帧：不算 */
    CHECK(r == UI_MC_WAIT && c.waiting == 1, "valve cmd: the old snapshot showing 'open' proves nothing");
    ui_valve_cmd_start(&c, &in, 0, 1, 0);                     /* 想关 */
    in.now_ms = 1100u; in.snap_seq = 12u;                     /* 新帧来了，阀还开着：静置期内不下结论 */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_WAIT && c.waiting == 1, "valve cmd: new frame, unchanged -> wait through the settle time");
    in.now_ms = 1451u;                                        /* 451ms > 静置 450ms */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_REJECTED && c.waiting == 0, "valve cmd: unchanged after the settle time -> REJECTED");
    ui_valve_cmd_start(&c, &in, 0, 1, 0);
    in.alarm = (uint16_t)ALM_ESTOP;
    in.now_ms = 2500u; in.snap_seq = 13u;
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_SAFE && c.waiting == 0, "valve cmd: rejected while estop is latched -> SAFE");
    in.alarm = 0;
    /* 点击之后链路断了：陈旧值说明不了"没切成" */
    ui_valve_cmd_start(&c, &in, 0, 1, 1);
    in.now_ms = 2951u; in.snap_age_ms = 9000u;                     /* 过了静置期（450ms）才下结论 */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_NO_REPLY && c.waiting == 0, "valve cmd: link dropped after the tap -> NO_REPLY");
    in.snap_age_ms = 100u;
    /* 一帧新快照都没来：等到超时才说没回话 */
    in = in_up(5000u, 20u);
    ui_valve_cmd_start(&c, &in, 0, 1, 0);
    in.now_ms = 5500u;
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_WAIT && c.waiting == 1, "valve cmd: no new snapshot before the timeout -> keep waiting");
    in.now_ms = 5801u;                                        /* 801ms > 超时 800ms */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_NO_REPLY && c.waiting == 0, "valve cmd: no new snapshot by the timeout -> NO_REPLY");
    /* 点击之后主控被切到了自动（网页 / 另一端切的）：新帧来了、阀没变——不是"没回话"，是"只能在手动模式下调节"。
     * 另起一段时间基准（上面那几条的时间戳是彼此接着写的，别插在它们中间）*/
    in = in_up(9000u, 30u);
    ui_valve_cmd_start(&c, &in, 0, 1, 0);
    in.mode = 1;
    in.now_ms = 9500u; in.snap_seq = 31u;                        /* 过了静置期、来了新帧，阀还开着 */
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_NOT_MANUAL && c.waiting == 0, "valve cmd: the controller went auto after the tap -> NOT_MANUAL");
    STREQ(ui_mode_cmd_hint(r), "只能在手动模式下调节", "valve cmd: NOT_MANUAL carries the not-manual wording");
    /* 急停 / 超温还在的时候先说安全态 */
    ui_valve_cmd_start(&c, &in, 0, 1, 0);
    in.alarm = (uint16_t)ALM_ESTOP;
    in.now_ms = 10500u; in.snap_seq = 32u;
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_SAFE, "valve cmd: a latched estop outranks auto mode in the reason");
    /* 同样一帧、主控还在手动：普通拒绝（上面两条的对照——它们不是因为走了别的分支才得到那个结果）*/
    ui_valve_cmd_start(&c, &in, 0, 1, 0);
    in.alarm = 0; in.mode = 0;
    in.now_ms = 11500u; in.snap_seq = 33u;
    r = ui_valve_cmd_poll(&c, &in, 1);
    CHECK(r == UI_MC_REJECTED, "valve cmd: manual mode, unchanged valve -> plain REJECTED (control for the two above)");

    printf("test_ui_zone: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
