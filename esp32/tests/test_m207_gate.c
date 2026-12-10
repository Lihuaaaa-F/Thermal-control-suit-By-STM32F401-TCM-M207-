/* test_m207_gate.c — TEC 禁开闸（WP-ZONE 验收，2026-12-10；m207_core.c 的 M207_TEC_GATE 段）
 *
 * 用户不在现场、全程不许 TEC 出力的测试靠这道闸：诊断档上电默认落下，m207_tec(ch, 1) 与 raw 帧里的
 * TCSW=<非 0> 一律丢弃（回 -3）并计数，不建在途事务、不上线路；"关"与其它参数写照常。
 * tecgate 0 放开后与没有闸时相同；上电初始化重新落下、计数清零。
 *
 * 这份用例用 -DM207_TEC_GATE_TEST 编译（只有它拨得动闸）；其余 m207 用例不带这个宏 = 交付档口径。
 * 测试台见 m207_tb.h。判别性：把 m207_tec() 里那一行闸删掉，"TEC ON dropped" 与 "no TCSW=1 frame
 * ever left" 两组断言必红。
 */
#include "m207_tb.h"

/* 1. 上电默认落下：两路的"开"都被丢弃；"关"与设定温度照常；不计成队列丢弃 */
static void test_gate_default_drops_on(void)
{
    m207_qstats_t st0, st1;
    tb_init();
    TB_CHECK(m207_tec_gate_get() == 1, "boots with the gate closed");
    TB_CHECK(m207_tec_gate_blocked() == 0, "blocked counter starts at 0");
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(30);
    int n0 = TB.ntx;
    m207_stats_queue(&st0);

    TB_CHECK(m207_tec(1, 1) == -3, "TEC1 ON dropped (-3)");
    TB_CHECK(m207_tec(2, 1) == -3, "TEC2 ON dropped (-3)");
    TB_CHECK(m207_tec_gate_blocked() == 2, "both drops counted");
    m207_stats_queue(&st1);
    TB_CHECK(st1.qdrop == st0.qdrop, "a gated ON is not a queue drop");
    tb_run(20);
    TB_CHECK(tb_tx_since(n0, "TC1:TCSW=1") == -1, "no TEC1 ON frame ever left");
    TB_CHECK(tb_tx_since(n0, "TC2:TCSW=1") == -1, "no TEC2 ON frame ever left");
    TB_CHECK(TB.m.sw[1] == 0 && TB.m.sw[2] == 0, "module TCSW still 0 on both channels");

    int n1 = TB.ntx;
    TB_CHECK(m207_tec(1, 0) == 0, "OFF still accepted");
    tb_tick();
    TB_CHECK(tb_tx_at(n1, "TC1:TCSW=0"), "OFF is the very next frame on the wire");
    TB_CHECK(m207_set_temp(1, 1.0f) == 0, "setpoint write unaffected by the gate");
    TB_CHECK(m207_map_set(0x100, 0.5f) == 0, "mapped parameter write unaffected by the gate");
    TB_CHECK(m207_tec(3, 1) == -1, "bad channel still -1 (channel check comes first)");
    TB_CHECK(m207_tec_gate_blocked() == 2, "OFF / setpoint / bad channel are not counted");
}

/* 2. raw 帧（台架直查 / 注入）：只要是把 TEC 打开的写就拦；关、设定、查询照常 */
static void test_gate_raw(void)
{
    tb_init();
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(30);
    int n0 = TB.ntx;
    TB_CHECK(m207_send_raw("TC1:TCSW=1") == -3, "raw TCSW=1 dropped");
    TB_CHECK(m207_send_raw("TC2:TCSW=1\r") == -3, "raw TCSW=1 with CR dropped");
    TB_CHECK(m207_send_raw("TC1:TCSW=01") == -3, "raw TCSW=01 (leading zero) dropped");
    TB_CHECK(m207_send_raw("tc1:tcsw=1") == -3, "lower-case raw TCSW=1 dropped too");
    TB_CHECK(m207_send_raw("TC1:TCSW= 1") == -3, "raw TCSW=<space>1 dropped too");
    TB_CHECK(m207_send_raw("TC1:TCSW=00") == 0, "raw TCSW=00 is an OFF: allowed");
    TB_CHECK(m207_send_raw("TC1:TCSW?") == 0, "raw TCSW query allowed");
    TB_CHECK(m207_tec_gate_blocked() == 5, "raw drops counted, allowed ones not");
    tb_run(20);
    TB_CHECK(tb_tx_since(n0, "TC1:TCSW=1") == -1, "no raw TCSW=1 frame ever left");
    TB_CHECK(tb_tx_since(n0, "TC2:TCSW=1") == -1, "no raw TCSW=1 frame ever left (TC2)");
    TB_CHECK(tb_tx_since(n0, "tc1:tcsw=1") == -1, "no lower-case raw ON frame ever left");
    TB_CHECK(tb_tx_since(n0, "TC1:TCSW= 1") == -1, "no raw ON frame with a space ever left");
    TB_CHECK(TB.m.sw[1] == 0 && TB.m.sw[2] == 0, "module TCSW still 0 after raw attempts");

    int n1 = TB.ntx;
    TB_CHECK(m207_send_raw("TC1:TCSW=0") == 0, "raw TCSW=0 allowed");
    TB_CHECK(m207_send_raw("TC1:TCADJTEMP=5.0") == 0, "raw setpoint allowed");
    TB_CHECK(m207_send_raw("TC1:TCACTTEMP?") == 0, "raw query allowed");
    tb_run(8);
    TB_CHECK(tb_tx_since(n1, "TC1:TCSW=0") != -1, "raw OFF on the wire");
    TB_CHECK(tb_tx_since(n1, "TC1:TCADJTEMP=5.0") != -1, "raw setpoint on the wire");
}

/* 3. 放开与重新落下：tecgate 0 之后与没有闸时相同；上电初始化把闸重新放下、计数清零 */
static void test_gate_release_and_rearm(void)
{
    tb_init();
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(30);
    int n0 = TB.ntx;
    TB_CHECK(m207_tec(1, 1) == -3, "gated before release");
    TB_CHECK(m207_tec_gate_set(5) == 0 && m207_tec_gate_get() == 1, "any non-zero argument keeps it closed");
    TB_CHECK(m207_tec_gate_set(0) == 0, "release accepted");
    TB_CHECK(m207_tec_gate_get() == 0, "gate open");
    TB_CHECK(m207_tec(1, 1) == 0, "ON queued once released");
    tb_run(40);
    TB_CHECK(tb_tx_since(n0, "TC1:TCSW=1") != -1, "ON on the wire once released");
    TB_CHECK(TB.m.sw[1] == 1, "module switched on once released");
    TB_CHECK(m207_tec_gate_blocked() == 1, "released ON is not counted");

    tb_init();                       /* = 上电初始化 */
    TB_CHECK(m207_tec_gate_get() == 1, "init re-arms the gate");
    TB_CHECK(m207_tec_gate_blocked() == 0, "init clears the counter");
    TB_CHECK(m207_tec(1, 1) == -3, "gated again after re-init (even while offline)");
}

int main(void)
{
    test_gate_default_drops_on();
    test_gate_raw();
    test_gate_release_and_rearm();
    return tb_done("m207gate");
}
