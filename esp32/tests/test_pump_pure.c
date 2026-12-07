/**
 * test_pump_pure.c — 水泵三态策略纯逻辑单测（L1，主机 MSVC 编译）
 *
 * 覆盖：AUTO 联动、30s 延停、FORCE_ON/OFF、TEC 冲突告警、SAFE 覆盖、
 * 模式切换与延时起点。构建注册见 tests/run_m207_tests.sh。
 */
#include <stdio.h>
#include <stdint.h>
#include "pump_policy.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { printf("FAIL: %s\n", name); g_fail++; } \
} while (0)

int main(void)
{
    pump_ch_t p;
    pump_ch_init(&p);
    CHECK(p.mode == PUMP_MODE_AUTO && p.out == 0, "init AUTO/off");

    CHECK(pump_ch_step(&p, 0, 0, 0) == 0, "auto idle off");

    /* TEC 开 → 泵开 */
    CHECK(pump_ch_step(&p, 1000, 1, 0) == 1 && p.warn == 0, "auto tec on -> pump on");

    /* TEC 关 → 30s 延停（起点=第一次看到 tec=0 的拍）*/
    CHECK(pump_ch_step(&p, 2000, 0, 0) == 1, "auto tec off -> lag on");
    CHECK(pump_ch_step(&p, 2000 + PUMP_RUNON_MS - 1, 0, 0) == 1, "lag still on 29.999s");
    CHECK(pump_ch_step(&p, 2000 + PUMP_RUNON_MS, 0, 0) == 0, "lag expires at 30s");

    /* 延停期间 TEC 再开：计时清零，继续开 */
    CHECK(pump_ch_step(&p, 40000, 1, 0) == 1, "tec on during lag -> on");
    CHECK(pump_ch_step(&p, 41000, 0, 0) == 1, "tec off again -> lag");
    CHECK(pump_ch_step(&p, 41000 + 10000, 1, 0) == 1, "tec re-on resets lag");
    CHECK(pump_ch_step(&p, 51000, 0, 0) == 1, "new lag starts");
    CHECK(pump_ch_step(&p, 51000 + PUMP_RUNON_MS - 1, 0, 0) == 1, "new lag 29.999s");
    CHECK(pump_ch_step(&p, 51000 + PUMP_RUNON_MS, 0, 0) == 0, "new lag expires");

    /* FORCE_OFF：TEC 在跑 → 关 + 告警；TEC 停 → 告警清 */
    pump_ch_set_mode(&p, PUMP_MODE_OFF);
    CHECK(pump_ch_step(&p, 90000, 1, 0) == 0 && p.warn == 1,
          "force off + tec on -> off + warn");
    CHECK(pump_ch_step(&p, 91000, 0, 0) == 0 && p.warn == 0,
          "force off + tec off -> warn clears");

    /* SAFE 覆盖 FORCE_OFF */
    CHECK(pump_ch_step(&p, 92000, 1, 1) == 1 && p.warn == 0,
          "safety overrides force off -> on, no warn");

    /* 退出 SAFE、TEC 关：AUTO 从"泵在转"起算延停 */
    pump_ch_set_mode(&p, PUMP_MODE_AUTO);
    CHECK(pump_ch_step(&p, 100000, 0, 0) == 1, "auto after safety -> lag on");
    CHECK(pump_ch_step(&p, 100000 + PUMP_RUNON_MS - 1, 0, 0) == 1, "safety lag 29.999s");
    CHECK(pump_ch_step(&p, 100000 + PUMP_RUNON_MS, 0, 0) == 0, "safety lag expires");

    /* FORCE_ON → AUTO 时泵已停：不凭空延停 */
    pump_ch_set_mode(&p, PUMP_MODE_ON);
    CHECK(pump_ch_step(&p, 140000, 0, 0) == 1, "force on");
    pump_ch_set_mode(&p, PUMP_MODE_AUTO);
    CHECK(pump_ch_step(&p, 150000, 0, 0) == 1, "force->auto keeps running (lag)");
    CHECK(pump_ch_step(&p, 150000 + PUMP_RUNON_MS, 0, 0) == 0, "force->auto lag expires");

    /* 非法模式回 AUTO */
    pump_ch_set_mode(&p, 9);
    CHECK(p.mode == PUMP_MODE_AUTO, "bad mode clamps to AUTO");

    printf("test_pump: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
