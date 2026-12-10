/**
 * test_pump_pure.c — 水泵三态策略纯逻辑单测（L1，主机 MSVC 编译）
 *
 * 覆盖：AUTO 联动、30s 延停、FORCE_ON/OFF、TEC 冲突告警、SAFE 覆盖、
 * 模式切换与延时起点。构建注册见 tests/run_m207_tests.sh。
 * 2026-12-10（用户：急停恢复后泵不该自己开着——没有 TEC 在工作泵就不该开）：延停只从 TEC 由开变关的
 * 那一步起算、计真实时间。安全态强制开之后 / 手动"开"切回"自动"而 TEC 没在转 → 立即停。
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

    /* 先让 TEC 停下来、延停走完（泵已停）*/
    CHECK(pump_ch_step(&p, 93000, 0, 0) == 0 && p.warn == 0, "force off, TEC off");
    pump_ch_set_mode(&p, PUMP_MODE_AUTO);
    CHECK(pump_ch_step(&p, 93000 + PUMP_RUNON_MS, 0, 0) == 0 && p.lag_active == 0,
          "(setup) run-on over, pump off");

    /* TEC 本来就没在转时进安全态：解除后立即停，不再转 30s。
     * 原来只看"上一拍泵在转而这一拍 TEC 没开"，把安全态的强制开当成了"TEC 刚关"。*/
    CHECK(pump_ch_step(&p, 200000, 0, 1) == 1, "safety forces the pump on although the TEC is off");
    CHECK(pump_ch_step(&p, 260000, 0, 0) == 0 && p.lag_active == 0,
          "safety released, TEC was never on -> pump stops at once");
    CHECK(pump_ch_step(&p, 270000, 0, 0) == 0, "and it stays off");

    /* 急停打断正在跑的 TEC：延停从 TEC 被切断的那一步起算，安全态里照走。
     * 安全态 10s 就解除 → 解除后只补完剩余；到切断后满 30s 停（不是解除后再转 30s）。*/
    CHECK(pump_ch_step(&p, 300000, 1, 0) == 1, "(setup) TEC on -> pump on");
    CHECK(pump_ch_step(&p, 310000, 0, 1) == 1 && p.lag_active == 1,
          "estop cuts the TEC: pump forced on, run-on counted from this step");
    CHECK(pump_ch_step(&p, 320000, 0, 1) == 1, "still in SAFE 10 s later");
    CHECK(pump_ch_step(&p, 320000, 0, 0) == 1, "SAFE released 10 s after the cut: pump keeps running (run-on left)");
    CHECK(pump_ch_step(&p, 310000 + PUMP_RUNON_MS - 1, 0, 0) == 1, "run-on still on 29.999 s after the cut");
    CHECK(pump_ch_step(&p, 310000 + PUMP_RUNON_MS, 0, 0) == 0, "run-on ends 30 s after the cut");

    /* 安全态超过 30s 才解除：延停早走完了，解除即停 */
    CHECK(pump_ch_step(&p, 400000, 1, 0) == 1, "(setup) TEC on again");
    CHECK(pump_ch_step(&p, 410000, 0, 1) == 1, "estop again");
    CHECK(pump_ch_step(&p, 410000 + PUMP_RUNON_MS + 5000, 0, 1) == 1, "SAFE outlasts the run-on: pump still forced on");
    CHECK(pump_ch_step(&p, 410000 + PUMP_RUNON_MS + 6000, 0, 0) == 0,
          "SAFE released after the run-on window: pump stops at once");

    /* 手动"开"而 TEC 没在转，切回"自动"：没有 TEC 工作过，不延停，立即停（同一条原则）*/
    pump_ch_set_mode(&p, PUMP_MODE_ON);
    CHECK(pump_ch_step(&p, 500000, 0, 0) == 1, "force on");
    pump_ch_set_mode(&p, PUMP_MODE_AUTO);
    CHECK(pump_ch_step(&p, 510000, 0, 0) == 0 && p.lag_active == 0,
          "force->auto with the TEC off: pump stops at once (no run-on)");

    /* TEC 刚关、延停窗没走完时强开再回自动：只走完剩余（窗的起点仍是 TEC 关的那一步）*/
    CHECK(pump_ch_step(&p, 600000, 1, 0) == 1, "(setup) TEC on");
    CHECK(pump_ch_step(&p, 610000, 0, 0) == 1 && p.lag_active == 1, "(setup) TEC off -> run-on from here");
    pump_ch_set_mode(&p, PUMP_MODE_ON);
    CHECK(pump_ch_step(&p, 620000, 0, 0) == 1, "force on during the run-on window");
    pump_ch_set_mode(&p, PUMP_MODE_AUTO);
    CHECK(pump_ch_step(&p, 630000, 0, 0) == 1, "back to auto: still inside the window -> pump on");
    CHECK(pump_ch_step(&p, 610000 + PUMP_RUNON_MS, 0, 0) == 0, "and it ends with the window (20 s later, not 30)");

    /* 非法模式回 AUTO */
    pump_ch_set_mode(&p, 9);
    CHECK(p.mode == PUMP_MODE_AUTO, "bad mode clamps to AUTO");

    printf("test_pump: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
