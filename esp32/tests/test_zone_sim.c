/**
 * test_zone_sim.c — 分区体温（模拟值）与分区阀的纯逻辑单测（WP-ZONE，2026-12-10；主机 MSVC 编译）
 *
 * 覆盖：上电值与范围、加减 0.1 与端点夹住、回默认、阀切换与非法参数、全关、"该路有阀开"、
 * 自动规则（> 目标 + 1.5 开冷阀关热阀；< 目标 − 1.0 开热阀关冷阀；中间保持；四个分区各管各的；
 * 目标夹范围）、目标换算成十分之一度、标志字节；
 * 两路 TEC 同向（2026-12-10 晚，用户："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：zone_sim_phase。
 * 构建注册见 tests/run_m207_tests.sh（zonepure）。判别性：tests/mutation_zone_sim.py 把每条规则
 * 逐个改坏，本文件必须变红。
 */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "zone_sim.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { printf("FAIL: %s (line %d)\n", name, __LINE__); g_fail++; } \
} while (0)

static int near(float a, float b) { return fabsf(a - b) < 0.001f; }

static void set_all(zone_sim_t *z, int t)
{
    int i;
    for (i = 0; i < ZONE_N; i++) z->t[i] = (uint16_t)t;
}

/* 主控每拍的顺序：先按规则摆阀，再收成同一个相位 */
static uint8_t auto_ph(zone_sim_t *z, const int16_t *tgt)
{
    (void)zone_sim_auto(z, tgt);
    return zone_sim_phase(z);
}

int main(void)
{
    zone_sim_t z, keep;
    int16_t tgt[ZONE_N];
    int i, rv, n;

    /* ====== 上电值 ====== */
    memset(&z, 0xA5, sizeof z);
    zone_sim_init(&z);
    for (i = 0; i < ZONE_N; i++) CHECK(z.t[i] == 365, "init: every zone starts at 36.5");
    CHECK(z.valve == 0, "init: every valve closed");

    /* ====== 加减 0.1 ====== */
    CHECK(zone_sim_step(&z, 0, 1) == 0 && z.t[0] == 366, "step: +0.1 on zone 0 only");
    CHECK(z.t[1] == 365 && z.t[2] == 365 && z.t[3] == 365, "step: the other zones are not touched");
    CHECK(zone_sim_step(&z, 0, 0) == 0 && z.t[0] == 365, "step: -0.1 on zone 0");
    CHECK(zone_sim_step(&z, 3, 1) == 0 && z.t[3] == 366 && z.t[0] == 365, "step: +0.1 on zone 3 only");
    z.t[3] = 365;

    /* 上端点：41.9 还能加到 42.0；42.0 再加回 1、值不变 */
    z.t[1] = 419;
    CHECK(zone_sim_step(&z, 1, 1) == 0 && z.t[1] == 420, "step: 41.9 -> 42.0 still changes");
    CHECK(zone_sim_step(&z, 1, 1) == 1 && z.t[1] == 420, "step: 42.0 + 0.1 stays 42.0, reports the endpoint");
    CHECK(zone_sim_step(&z, 1, 1) == 1 && z.t[1] == 420, "step: the endpoint is stable");
    /* 下端点：30.1 还能减到 30.0；30.0 再减回 1、值不变 */
    z.t[1] = 301;
    CHECK(zone_sim_step(&z, 1, 0) == 0 && z.t[1] == 300, "step: 30.1 -> 30.0 still changes");
    CHECK(zone_sim_step(&z, 1, 0) == 1 && z.t[1] == 300, "step: 30.0 - 0.1 stays 30.0, reports the endpoint");

    /* 非法参数：回 -1，结构体不动 */
    keep = z;
    CHECK(zone_sim_step(&z, -1, 1) == -1, "step: zone -1 rejected");
    CHECK(zone_sim_step(&z, 4, 1) == -1, "step: zone 4 rejected");
    CHECK(zone_sim_step(&z, 0, 2) == -1, "step: direction 2 rejected");
    CHECK(zone_sim_step(&z, 0, -1) == -1, "step: direction -1 rejected");
    CHECK(zone_sim_step(NULL, 0, 1) == -1, "step: NULL rejected");
    CHECK(memcmp(&keep, &z, sizeof z) == 0, "step: a rejected call leaves the state alone");

    /* 从上电值一直加 / 一直减：永远不出范围，到端点的步数是对的 */
    zone_sim_init(&z);
    for (n = 0; n < 200 && zone_sim_step(&z, 2, 1) == 0; n++) { }
    CHECK(n == 55 && z.t[2] == 420, "step: 36.5 -> 42.0 takes exactly 55 steps and never leaves the range");
    for (n = 0; n < 300 && zone_sim_step(&z, 2, 0) == 0; n++) { }
    CHECK(n == 120 && z.t[2] == 300, "step: 42.0 -> 30.0 takes exactly 120 steps and never leaves the range");

    /* ====== 回默认：四个分区都回 36.5，阀不动 ====== */
    zone_sim_init(&z);
    z.t[0] = 300; z.t[1] = 420; z.t[2] = 410; z.t[3] = 310;
    (void)zone_sim_valve_toggle(&z, 1, 1);
    zone_sim_reset(&z);
    for (i = 0; i < ZONE_N; i++) CHECK(z.t[i] == 365, "reset: zone back to 36.5");
    CHECK(z.valve == 0x02, "reset: valves are left alone");

    /* ====== 阀：切换 / 读取 / 非法参数 ====== */
    zone_sim_init(&z);
    CHECK(zone_sim_valve_toggle(&z, 1, 2) == 0 && z.valve == 0x04, "valve: pump1 zone2 opens (bit2)");
    CHECK(zone_sim_valve_get(&z, 1, 2) == 1, "valve: pump1 zone2 reads open");
    CHECK(zone_sim_valve_get(&z, 2, 2) == 0, "valve: pump2 zone2 is still closed");
    CHECK(zone_sim_valve_toggle(&z, 1, 2) == 0 && z.valve == 0x00, "valve: toggling again closes it");
    CHECK(zone_sim_valve_toggle(&z, 2, 0) == 0 && z.valve == 0x10, "valve: pump2 zone0 opens (bit4)");
    CHECK(zone_sim_valve_toggle(&z, 2, 3) == 0 && z.valve == 0x90, "valve: pump2 zone3 opens (bit7)");
    CHECK(zone_sim_valve_toggle(&z, 1, 0) == 0 && z.valve == 0x91, "valve: pump1 zone0 opens (bit0)");
    CHECK(zone_sim_valve_get(&z, 1, 0) == 1 && zone_sim_valve_get(&z, 2, 0) == 1
          && zone_sim_valve_get(&z, 2, 3) == 1 && zone_sim_valve_get(&z, 1, 3) == 0
          && zone_sim_valve_get(&z, 1, 1) == 0 && zone_sim_valve_get(&z, 2, 1) == 0,
          "valve: each bit lands in its own pump and zone");
    keep = z;
    CHECK(zone_sim_valve_toggle(&z, 0, 0) == -1, "valve: pump 0 rejected");
    CHECK(zone_sim_valve_toggle(&z, 3, 0) == -1, "valve: pump 3 rejected");
    CHECK(zone_sim_valve_toggle(&z, 1, 4) == -1, "valve: zone 4 rejected");
    CHECK(zone_sim_valve_toggle(&z, 1, -1) == -1, "valve: zone -1 rejected");
    CHECK(zone_sim_valve_toggle(NULL, 1, 0) == -1, "valve: NULL rejected");
    CHECK(memcmp(&keep, &z, sizeof z) == 0, "valve: a rejected toggle leaves the state alone");
    CHECK(zone_sim_valve_get(&z, 0, 0) == 0 && zone_sim_valve_get(&z, 1, 4) == 0
          && zone_sim_valve_get(NULL, 1, 0) == 0, "valve: a bad index never reads as open");
    zone_sim_valves_close(&z);
    CHECK(z.valve == 0, "valve: close-all");
    zone_sim_valves_close(NULL);                       /* 必须能吞下空指针 */

    /* ====== 某一路有阀开 ====== */
    z.valve = 0x08;
    CHECK(zone_sim_any(&z, 1) == 1 && zone_sim_any(&z, 2) == 0, "any: only pump1 has an open valve");
    z.valve = 0x80;
    CHECK(zone_sim_any(&z, 1) == 0 && zone_sim_any(&z, 2) == 1, "any: only pump2 has an open valve");
    z.valve = 0x88;
    CHECK(zone_sim_any(&z, 1) == 1 && zone_sim_any(&z, 2) == 1, "any: both pumps have an open valve");
    z.valve = 0;
    CHECK(zone_sim_any(&z, 1) == 0 && zone_sim_any(&z, 2) == 0, "any: nothing open");
    z.valve = 0x55;
    CHECK(zone_sim_any(&z, 1) == 1 && zone_sim_any(&z, 2) == 1, "any: 0x55 has both nibbles open");
    CHECK(zone_sim_any(&z, 0) == 0 && zone_sim_any(&z, 3) == 0 && zone_sim_any(NULL, 1) == 0,
          "any: a bad pump never reads as open");

    /* ====== 自动规则（目标 36.5）====== */
    for (i = 0; i < ZONE_N; i++) tgt[i] = 365;
    zone_sim_init(&z);
    CHECK(zone_sim_auto(&z, tgt) == 0 && z.valve == 0, "auto: 36.5 against 36.5 changes nothing");
    z.t[0] = 380;                                      /* 38.0 = 目标 + 1.5：不是"大于"，不动 */
    CHECK(zone_sim_auto(&z, tgt) == 0 && z.valve == 0, "auto: actual == target + 1.5 does not open the cold valve");
    z.t[0] = 381;                                      /* 38.1 > 38.0：冷阀开 */
    CHECK(zone_sim_auto(&z, tgt) == 1 && z.valve == 0x01, "auto: actual > target + 1.5 opens the cold valve");
    z.t[1] = 355;                                      /* 35.5 = 目标 − 1.0：不是"小于"，不动 */
    CHECK(zone_sim_auto(&z, tgt) == 1 && z.valve == 0x01, "auto: actual == target - 1.0 does not open the hot valve");
    z.t[1] = 354;                                      /* 35.4 < 35.5：热阀开 */
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x21, "auto: actual < target - 1.0 opens the hot valve");
    /* 回到中间：保持 */
    z.t[0] = 370; z.t[1] = 360;
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x21, "auto: inside the band the valves hold");
    /* 翻过去：原来的阀关、另一个开 */
    z.t[0] = 354;                                      /* 分区 0 现在太冷 */
    CHECK(zone_sim_auto(&z, tgt) == 2 && z.valve == 0x30, "auto: a zone that turns cold closes its cold valve and opens the hot one");
    z.t[1] = 381;                                      /* 分区 1 现在太热 */
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x12, "auto: a zone that turns hot closes its hot valve and opens the cold one");
    z.t[0] = 380; z.t[1] = 355;                        /* 刚好回到边界外侧：保持 */
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x12, "auto: just inside the band still holds");
    /* 手动点开的"两个阀都开"在中间带里原样保留 */
    zone_sim_init(&z);
    z.valve = 0x11;                                    /* 分区 0 冷热阀都开着 */
    set_all(&z, 365);
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x11, "auto: both valves of a zone stay as they were inside the band");
    z.t[0] = 381;
    CHECK(zone_sim_auto(&z, tgt) == 1 && z.valve == 0x01, "auto: too hot closes the hot valve even if it was opened by hand");

    /* 四个分区各管各的（位号：泵1 分区 0..3 = 0x01 0x02 0x04 0x08；泵2 = 0x10 0x20 0x40 0x80）*/
    zone_sim_init(&z);
    set_all(&z, 365);
    z.t[0] = 354; z.t[1] = 365; z.t[2] = 365; z.t[3] = 381;
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x18, "auto: zone 0 hot-side, zone 3 cold-side, the other two untouched");
    z.t[1] = 300; z.t[2] = 420;
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x3C, "auto: every zone lands on its own two bits");
    z.t[0] = 420; z.t[3] = 300;
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0xA5, "auto: zones swap sides on their own bits only");

    /* 目标是每个分区自己的 */
    zone_sim_init(&z);
    set_all(&z, 365);
    tgt[0] = 400; tgt[1] = 350; tgt[2] = 365; tgt[3] = 365;
    CHECK(zone_sim_auto(&z, tgt) == 2 && z.valve == 0x10, "auto: each zone is judged against its own target");
    tgt[0] = 350; tgt[1] = 400;
    CHECK(zone_sim_auto(&z, tgt) == 2 && z.valve == 0x30, "auto: moving a target moves only that zone");

    /* 目标夹到范围：太小按 30.0、太大按 42.0 */
    zone_sim_init(&z);
    set_all(&z, 365);
    tgt[0] = 100; tgt[1] = 500; tgt[2] = 365; tgt[3] = 365;
    CHECK(zone_sim_auto(&z, tgt) == 3 && z.valve == 0x21, "auto: an out-of-range target is clamped before it is used");
    CHECK(tgt[0] == 100 && tgt[1] == 500, "auto: clamping does not write back into the caller's targets");
    /* 夹范围真的在起作用：这两个读数只有在"目标先夹到 30.0 / 42.0"时才是"保持" */
    zone_sim_init(&z);
    set_all(&z, 300);
    for (i = 0; i < ZONE_N; i++) tgt[i] = 280;
    CHECK(zone_sim_auto(&z, tgt) == 0 && z.valve == 0, "auto: a target below 30.0 is judged as 30.0");
    set_all(&z, 420);
    tgt[0] = 500; tgt[1] = 440; tgt[2] = 500; tgt[3] = 500;
    CHECK(zone_sim_auto(&z, tgt) == 0 && z.valve == 0, "auto: a target above 42.0 is judged as 42.0");
    keep = z;
    CHECK(zone_sim_auto(&z, NULL) == 0 && memcmp(&keep, &z, sizeof z) == 0, "auto: no targets -> nothing happens");
    CHECK(zone_sim_auto(NULL, tgt) == 0, "auto: NULL state -> nothing happens");

    /* ====== 两路 TEC 同向（用户 2026-12-10）：zone_sim_phase 把摆完的阀收成同一个方向 ====== */
    CHECK(ZONE_PHASE_IDLE == 0u && ZONE_PHASE_COOL == 1u && ZONE_PHASE_HEAT == 2u,
          "phase: codes match the want bits of zone_sim_auto");
    zone_sim_init(&z);
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_IDLE && z.valve == 0, "phase: nothing open -> idle");
    z.valve = 0x10;                                     /* 只有热阀开着 */
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_HEAT && z.valve == 0x10, "phase: only a hot valve open -> heating, valves untouched");
    z.valve = 0x21;                                     /* 冷热阀都开着（规则摆完、还没收）*/
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_COOL && z.valve == 0x01, "phase: cold and hot open -> cooling, hot valves closed");
    z.valve = 0x02;
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_COOL && z.valve == 0x02, "phase: a cold valve open -> cooling");
    z.valve = 0x80;
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_HEAT && z.valve == 0x80, "phase: a hot valve open -> heating");
    z.valve = 0;
    CHECK(zone_sim_phase(&z) == ZONE_PHASE_IDLE && z.valve == 0, "phase: back to idle");
    CHECK(zone_sim_phase(NULL) == ZONE_PHASE_IDLE, "phase: NULL state -> idle");

    /* 规则 + 相位连起来跑（目标 36.5；上面夹范围的用例改过 tgt，这里重摆）*/
    for (i = 0; i < ZONE_N; i++) tgt[i] = 365;
    zone_sim_init(&z);
    set_all(&z, 365);
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_IDLE && z.valve == 0, "phase: all zones at target -> idle");
    z.t[0] = 381;                                       /* 分区 0 太热 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_COOL && z.valve == 0x01, "phase: a zone too hot -> cooling, its cold valve open");
    z.t[1] = 354;                                       /* 分区 1 太冷：与分区 0 的冷需求同时存在 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_COOL && z.valve == 0x01,
          "phase: cold and heat wanted together -> cooling wins, the hot valve is NOT opened");
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_COOL && z.valve == 0x01,
          "phase: the cold zone keeps asking every cycle and is still held off");
    z.t[0] = 354;                                       /* 分区 0 也掉到太冷：它的冷阀关、热阀开 → 没有冷阀了 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_HEAT && z.valve == 0x30, "phase: no cold valve left -> heating, both hot valves open");
    z.t[0] = 365; z.t[1] = 365;                         /* 都回中间带：热阀保持 → 仍是制热相位 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_HEAT && z.valve == 0x30, "phase: valves held inside the band keep the phase");
    z.t[0] = 381;                                       /* 分区 0 又太热：冷阀开 → 切回制冷，热阀全关 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_COOL && z.valve == 0x01,
          "phase: a zone turning hot switches back to cooling and closes every hot valve");
    z.t[0] = 300;                                       /* 分区 0 掉到太冷：冷阀全关 → 轮到制热 */
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_HEAT && z.valve == 0x10, "phase: once no cold valve is left the cold zones get their heat");
    /* 手动点开的热阀在中间带被规则保持 → 没有冷阀时就是制热相位；一有冷阀就被收掉 */
    zone_sim_init(&z);
    set_all(&z, 365);
    z.valve = 0x10;
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_HEAT && z.valve == 0x10, "phase: a hot valve held open by hand means heating");
    z.t[3] = 381;
    CHECK(auto_ph(&z, tgt) == ZONE_PHASE_COOL && z.valve == 0x08, "phase: one zone turning hot closes the hand-opened hot valve");

    /* ====== 目标 °C → 十分之一度 ====== */
    CHECK(zone_target_tenths(36.5f) == 365, "tenths: 36.5 -> 365");
    CHECK(zone_target_tenths(36.46f) == 365, "tenths: 36.46 rounds to 365");
    CHECK(zone_target_tenths(36.44f) == 364, "tenths: 36.44 rounds to 364");
    CHECK(zone_target_tenths(31.0f) == 310 && zone_target_tenths(40.0f) == 400, "tenths: the registry range ends");
    CHECK(zone_target_tenths(25.0f) == 300, "tenths: below the range clamps to 30.0");
    CHECK(zone_target_tenths(45.0f) == 420, "tenths: above the range clamps to 42.0");
    CHECK(zone_target_tenths(-5.0f) == 300, "tenths: negative clamps to 30.0");
    {
        volatile float zero = 0.0f;
        CHECK(zone_target_tenths(zero / zero) == 300, "tenths: NaN does not poison the comparison");
    }

    /* ====== 对外交换 ====== */
    CHECK(near(zone_temp_c(365), 36.5f) && near(zone_temp_c(421), 42.1f) && near(zone_temp_c(0), 0.0f),
          "temp: tenths -> °C");
    CHECK(zone_sim_flags() == TCS_ZFLAG_SIM, "flags: the snapshot flag says the values are simulated");
    CHECK(ZONE_N == 4 && ZONE_T_DEFAULT == 365 && ZONE_T_MIN == 300 && ZONE_T_MAX == 420
          && ZONE_HOT_DT == 15 && ZONE_COLD_DT == 10, "constants: the teacher's numbers");

    printf("test_zone_sim: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
