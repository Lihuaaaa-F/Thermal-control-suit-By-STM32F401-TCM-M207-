/* test_control.c — 联动控制状态机 PC 单测（任务书 §5.1 向量）
 * 滞回边界 ±0.001：(37.7,COOL)(37.3,退出)(36.3,HEAT)(36.7,退出)
 * 传感器丢失任意态→SAFE；SAFE 人工确认才回 IDLE；手动模式不联动但安全态仍生效。
 */
#include <stdio.h>
#include <string.h>
#include "control.h"
#include "param_registry.h"
#include "post.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); } \
} while (0)

/* H6：布防判据已迁移到 post 三态机（control 经 post_armed() 读取），测试直写状态 */
static void set_armed(uint8_t a)
{
    post_arm_commit(a ? POST_ARM_ARMED_ONLINE : POST_ARM_UNARMED_ABSENT);
}

/* ====== 输出记录桩 ====== */
static int fan_calls, tec_calls, temp_calls;
static uint8_t last_fan; static uint8_t last_tec_on, last_tec_ch;
static float last_temp_v; static uint8_t last_temp_ch;

static void stub_fan(uint8_t on)        { fan_calls++; last_fan = on; }
static void stub_tec(uint8_t ch, uint8_t on)  { tec_calls++; last_tec_ch = ch; last_tec_on = on; }
static void stub_temp(uint8_t ch, float v)    { temp_calls++; last_temp_ch = ch; last_temp_v = v; }

/* P0-02：链路 CMD 钩子桩（文件作用域：MSVC 不支持嵌套函数定义）*/
static int hook_calls;
static uint8_t hook_last;
static void hook_cb(uint8_t cmd) { hook_calls++; hook_last = cmd; }

static void reset_stubs(void)
{
    fan_calls = tec_calls = temp_calls = 0;
}

/* 推进 500ms 评估节拍 */
static uint32_t s_now;
static void tick(void) { s_now += 500u; control_poll(s_now); }

static void enter_auto_healthy(void)
{
    control_init(&(control_ops_t){
        .fan_set = stub_fan, .tec_sw = stub_tec, .tec_temp = stub_temp, .on_state = 0,
    });
    param_registry_init(&(param_hooks_t){0});
    set_armed(1);                                      /* H6：布防=完整 FMEA */
    g_tcs.body_sensor_ok = 1;
    g_tcs.m207_online = 1;
    g_tcs.tc1_act = 25.0f;
    s_now = 10000u;   /* 越过 5s 上电宽限 */
    (void)param_set(PARAM_ID_MODE, 1.0f, 4);
    reset_stubs();
}

int main(void)
{
    /* ====== 滞回边界（默认 37.5/36.5/0.2）====== */
    enter_auto_healthy();
    g_tcs.body_temp = 37.7f + 0.001f;   /* >37.7 进制冷 */
    tick();
    CHECK(control_state() == CTRL_COOL, "37.7+eps -> COOL");
    CHECK(last_temp_ch == 1 && last_temp_v == 15.0f, "cool target 15.0 (常量)");
    CHECK(last_tec_ch == 1 && last_tec_on == 1, "tec1 on");
    CHECK(last_fan == 1, "fan on");

    /* <37.3 退制冷 */
    g_tcs.body_temp = 37.3f - 0.001f;
    tick();
    CHECK(control_state() == CTRL_IDLE, "37.3-eps -> exit COOL");
    CHECK(last_tec_on == 0, "tec off on exit");
    CHECK(last_fan == 0, "fan off on exit");
    /* 滞回带内不抖动：37.5（带内）保持 */
    g_tcs.body_temp = 37.5f;
    tick();
    CHECK(control_state() == CTRL_IDLE, "in-band no action");

    /* <36.3 进制热 */
    g_tcs.body_temp = 36.3f - 0.001f;
    tick();
    CHECK(control_state() == CTRL_HEAT, "36.3-eps -> HEAT");
    CHECK(last_temp_v == 45.0f, "heat target 45.0 (常量)");
    CHECK(last_fan == 1, "fan on heat");
    /* >36.7 退制热 */
    g_tcs.body_temp = 36.7f + 0.001f;
    tick();
    CHECK(control_state() == CTRL_IDLE, "36.7+eps -> exit HEAT");

    /* ====== 传感器丢失任意态 → SAFE（手动模式也生效）====== */
    enter_auto_healthy();
    (void)param_set(PARAM_ID_MODE, 0.0f, 4);    /* 手动 */
    control_manual_tec(1, 1);                   /* 手动开 TEC */
    CHECK(last_tec_on == 1, "manual tec on");
    reset_stubs();
    g_tcs.body_sensor_ok = 0;                   /* 拔传感器 */
    tick();
    CHECK(control_state() == CTRL_SAFE, "sensor loss -> SAFE (manual too)");
    CHECK(last_tec_on == 0, "SAFE tec off");
    CHECK(last_fan == 1, "SAFE fan on");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 1, "ALM_BODY_SENSOR set");

    /* 手动 TEC 在 SAFE 被拒 */
    reset_stubs();
    control_manual_tec(1, 1);
    CHECK(tec_calls == 0, "manual tec blocked in SAFE");
    control_manual_fan(0);
    CHECK(fan_calls == 0, "manual fan-off blocked in SAFE");

    /* 传感器恢复但报警位保持 → 人工确认才回 IDLE（F3）*/
    g_tcs.body_sensor_ok = 1;
    tick();
    CHECK(control_state() == CTRL_SAFE, "alarm latched until ack");
    tcs_alarm_ack();
    tick();
    CHECK(control_state() == CTRL_IDLE, "ack -> IDLE");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 0, "alarm cleared");

    /* ====== M207 失联 → SAFE（宽限期后）====== */
    enter_auto_healthy();
    tick();              /* 先在健康态跑一拍：boot_ms 基准在此捕获 */
    s_now += 5000u;      /* 越过宽限 */
    g_tcs.m207_online = 0;
    tick();
    CHECK(control_state() == CTRL_SAFE, "m207 loss -> SAFE");
    CHECK(tcs_alarm_active(ALM_M207) == 1, "ALM_M207 set");
    tcs_alarm_ack();     /* m207 仍 offline → 报警位不清 */
    CHECK(tcs_alarm_active(ALM_M207) == 1, "m207 alarm latched while offline");
    g_tcs.m207_online = 1;
    tcs_alarm_ack();
    tick();
    CHECK(control_state() == CTRL_IDLE, "recovered+ack -> IDLE");

    /* ====== M207 上电宽限：前 5s 不因 online=0 进 SAFE ====== */
    control_init(&(control_ops_t){
        .fan_set = stub_fan, .tec_sw = stub_tec, .tec_temp = stub_temp, .on_state = 0,
    });
    param_registry_init(&(param_hooks_t){0});
    set_armed(1);
    g_tcs.body_sensor_ok = 1;
    g_tcs.m207_online = 0;
    s_now = 1000u;
    tick();
    CHECK(control_state() == CTRL_IDLE, "boot grace no SAFE");
    s_now = 10000u;
    tick();
    CHECK(control_state() == CTRL_SAFE, "after grace SAFE");

    /* ====== 急停 ====== */
    enter_auto_healthy();
    (void)param_set(PARAM_ID_MODE, 1.0f, 4);
    g_tcs.body_temp = 40.0f;
    tick();   /* COOL */
    reset_stubs();
    tcs_emergency_stop();
    CHECK(control_state() == CTRL_SAFE, "estop -> SAFE");
    CHECK(last_tec_on == 0 && last_fan == 1, "estop tec off fan on");
    CHECK(tcs_alarm_active(ALM_ESTOP) == 1, "ALM_ESTOP set");
    CHECK(param_get(PARAM_ID_MODE) == 0.0f, "estop -> manual mode");
    /* 自持：ack 后仍需 estop 清 latch */
    g_tcs.m207_online = 1;
    tcs_alarm_ack();
    CHECK(tcs_alarm_active(ALM_ESTOP) == 0, "estop latch cleared by ack");
    tick();
    CHECK(control_state() == CTRL_IDLE, "estop cleared -> IDLE");

    /* 过热硬阈值（R1 修复 P0-01：必须切断，不是只报警）
     * R-14：断言前清零桩计数，避免"上一段残留值"造成假阳性。*/
    enter_auto_healthy();
    reset_stubs();
    g_tcs.tc1_act = 48.5f;
    tick();
    CHECK(tcs_alarm_active(ALM_OVERTEMP) == 1, "overtemp alarm at >48");
    CHECK(control_state() == CTRL_SAFE, "P0-01 overtemp -> SAFE");
    CHECK(tec_calls >= 2 && last_tec_on == 0, "P0-01 overtemp both tec off");
    CHECK(fan_calls >= 1 && last_fan == 1, "P0-01 overtemp fan on");
    /* 温度回落但未 ack：仍停在 SAFE（本地超温自持，R-03）*/
    g_tcs.tc1_act = 40.0f;
    tick();
    CHECK(control_state() == CTRL_SAFE, "P0-01 overtemp holds without ack");
    CHECK(control_overtemp_latched() == 1, "P0-01 overtemp local latch set");
    tcs_alarm_ack();
    CHECK(tcs_alarm_active(ALM_OVERTEMP) == 0, "overtemp cleared under 48");
    CHECK(control_overtemp_latched() == 0, "P0-01 overtemp latch cleared by ack");
    tick();
    CHECK(control_state() == CTRL_IDLE, "P0-01 overtemp ack -> IDLE");

    /* R1 修复 P0-02：急停意图幂等（自持后不重复广播；由主循环按 200ms 重发负责）
     * R-15：第二次按键仍要执行本地安全动作，只是不再发第二帧 cmd 8。*/
    {
        control_set_cmd_hook(hook_cb);
        enter_auto_healthy();
        hook_calls = 0;
        tcs_emergency_stop();
        CHECK(hook_calls == 1, "P0-02 estop sends first intent frame (smoke)");
        CHECK(control_estop_tx_pending() == 1, "P0-02 estop intent pending");
        reset_stubs();
        tcs_emergency_stop();
        CHECK(hook_calls == 1, "P0-02 second estop is idempotent");
        CHECK(tec_calls >= 2 && last_tec_on == 0 && last_fan == 1,
              "P0-02 second estop still forces safe outputs");
        CHECK(control_estop_latched() == 1, "P0-02 estop latch set");
        hook_calls = 0;
        g_tcs.tc1_act = 30.0f;
        g_tcs.body_sensor_ok = 1;
        g_tcs.m207_online = 1;
        tcs_alarm_ack();
        CHECK(control_estop_latched() == 0, "P0-02 ack clears latch");
        /* R-04 判别性：ack 只清"自持"，不清"投递"——断链期间确认后仍要补发 */
        CHECK(control_estop_tx_pending() == 1, "R-04 ack does not cancel pending delivery");
        control_estop_tx_confirm();               /* 模拟快照出现 ALM_ESTOP */
        CHECK(control_estop_tx_pending() == 0, "R-04 peer confirm clears pending");
        CHECK(hook_calls == 1, "P0-02 ack notifies peer (smoke)");

        /* N-01 判别性：超温走独立停机请求（cmd 11），不借用急停语义 */
        enter_auto_healthy();
        hook_calls = 0; hook_last = 0;
        g_tcs.tc1_act = 49.0f;
        tick();
        CHECK(hook_calls == 1 && hook_last == TCS_CMD_OVERTEMP_STOP,
              "N-01 overtemp sends OVERTEMP_STOP (not ESTOP)");
        CHECK(control_estop_latched() == 0, "N-01 overtemp does not latch estop");
        CHECK(control_overtemp_tx_pending() == 1, "N-01 overtemp pending set");
        g_tcs.tc1_act = 40.0f;
        tcs_alarm_ack();
        CHECK(control_overtemp_tx_pending() == 0, "N-01 ack clears overtemp pending");
        control_set_cmd_hook(0);
    }

    /* 复核 A1（2026-11-23）：PROD 不跑 control_poll 时，主循环用快照温度调用
     * control_observe_temp() 仍要完成"切断 + 置报警 + 发 cmd 11"。*/
    {
        control_set_cmd_hook(hook_cb);
        enter_auto_healthy();
        hook_calls = 0; hook_last = 0;
        reset_stubs();
        g_tcs.tc1_act = 48.5f;
        control_observe_temp(g_tcs.tc1_act);
        CHECK(control_state() == CTRL_SAFE, "A1 observe_temp -> SAFE");
        CHECK(tec_calls >= 2 && last_tec_on == 0, "A1 observe_temp stops TEC");
        CHECK(tcs_alarm_active(ALM_OVERTEMP) == 1, "A1 observe_temp raises alarm");
        CHECK(hook_calls == 1 && hook_last == TCS_CMD_OVERTEMP_STOP,
              "A1 observe_temp sends cmd 11");
        CHECK(control_overtemp_latched() == 1, "A1 observe_temp latches");
        /* 幂等：再调一次不再发第二帧（重发交给 pending 块）*/
        hook_calls = 0;
        control_observe_temp(48.5f);
        CHECK(hook_calls == 0, "A1 observe_temp idempotent");
        /* 不超温不动 */
        enter_auto_healthy();
        reset_stubs(); hook_calls = 0;
        control_observe_temp(40.0f);
        CHECK(control_state() == CTRL_IDLE && tec_calls == 0, "A1 normal temp no action");
        g_tcs.tc1_act = 40.0f;
        tcs_alarm_ack();
        control_set_cmd_hook(0);
    }

    /* ====== WP-A.5 未布防（默认 0）：传感器类异常只记状态沿，不上横幅不进 SAFE ====== */
    enter_auto_healthy();
    set_armed(0);
    reset_stubs();
    g_tcs.body_temp = 37.0f;                           /* 带内温度：FSM 无动作可断言 */
    g_tcs.body_sensor_ok = 0;                          /* 拔体温传感器 */
    tick();
    CHECK(control_state() != CTRL_SAFE, "unarmed: sensor loss no SAFE");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 0, "unarmed: no ALM_BODY_SENSOR");
    CHECK(fan_calls == 0 && tec_calls == 0, "unarmed: outputs untouched (in-band body)");
    s_now += 5000u;                                    /* 越过 M207 上电宽限 */
    g_tcs.m207_online = 0;                             /* 再拔 M207 */
    tick();
    CHECK(tcs_alarm_active(ALM_M207) == 0, "unarmed: no ALM_M207");
    CHECK(control_state() != CTRL_SAFE, "unarmed: m207 loss no SAFE");

    /* 重新布防 → 同一异常立即进完整 FMEA */
    set_armed(1);
    tick();
    CHECK(control_state() == CTRL_SAFE, "re-arm -> full FMEA SAFE");
    CHECK(tcs_alarm_active(ALM_M207) == 1, "re-arm: ALM_M207 set");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 1, "re-arm: ALM_BODY_SENSOR set");

    /* 急停不受布防影响（安全边界）*/
    enter_auto_healthy();
    set_armed(0);
    tcs_emergency_stop();
    CHECK(control_state() == CTRL_SAFE && tcs_alarm_active(ALM_ESTOP) == 1,
          "unarmed: estop still SAFE+alarm");

    /* 过热硬阈值不受布防影响（安全边界）*/
    enter_auto_healthy();
    set_armed(0);
    g_tcs.tc1_act = 48.5f;
    tick();
    CHECK(tcs_alarm_active(ALM_OVERTEMP) == 1, "unarmed: overtemp still raises");

    /* ====== S 线 i3（条目 9）：状态迁移环（最近 8 条，.noinit，纯逻辑 + CRC 判有效）====== */
    {
        extern tcs_trace_t g_trace_ring;
        tcs_trace_t t;
        tcs_trace_ent_t e;
        tcs_trace_reset(&t);
        CHECK(tcs_trace_valid(&t) && tcs_trace_count(&t) == 0, "T1 a fresh ring is valid and empty");
        for (int i = 0; i < 5; i++) {
            memset(&e, 0, sizeof e);
            e.ms = (uint32_t)(100u * (uint32_t)i);
            e.from = (uint8_t)(i & 3); e.to = (uint8_t)((i + 1) & 3);
            tcs_trace_push(&t, &e);
        }
        CHECK(tcs_trace_valid(&t) && tcs_trace_count(&t) == 5 && t.seq == 5, "T2 five entries, seq counted");
        CHECK(tcs_trace_at(&t, 0) && tcs_trace_at(&t, 0)->ms == 0 &&
              tcs_trace_at(&t, 4) && tcs_trace_at(&t, 4)->ms == 400, "T3 oldest first, newest last");
        CHECK(tcs_trace_at(&t, 5) == NULL, "T4 past the end -> NULL");
        for (int i = 5; i < 11; i++) {
            memset(&e, 0, sizeof e); e.ms = (uint32_t)(100u * (uint32_t)i);
            tcs_trace_push(&t, &e);
        }
        CHECK(tcs_trace_count(&t) == TCS_TRACE_N && t.seq == 11 &&
              tcs_trace_at(&t, TCS_TRACE_N - 1) && tcs_trace_at(&t, TCS_TRACE_N - 1)->ms == 1000,
              "T5 wrap-around: only the last 8 survive");
        {
            tcs_trace_t c = t;
            ((uint8_t *)&c)[3] ^= 0x01u;      /* 一位翻转 */
            CHECK(!tcs_trace_valid(&c) && tcs_trace_count(&c) == 0 && tcs_trace_at(&c, 0) == NULL,
                  "T6 one flipped byte -> the whole ring is invalid");
            c = t; c.magic = 0;
            CHECK(!tcs_trace_valid(&c), "T7 bad magic -> invalid");
            memset(&c, 0xFF, sizeof c);       /* 掉电后的随机内容 */
            CHECK(!tcs_trace_valid(&c), "T8 0xFF garbage -> invalid");
            tcs_trace_push(&c, &e);
            CHECK(tcs_trace_valid(&c) && tcs_trace_count(&c) == 1, "T9 pushing into garbage starts a fresh ring");
        }
        /* 真状态机：一次急停 → 一笔 ev=1（急停登记）+ 一笔迁移 */
        control_init(&(control_ops_t){0});
        param_registry_init(&(param_hooks_t){0});
        set_armed(0);
        g_tcs.body_sensor_ok = 1; g_tcs.m207_online = 1; g_tcs.tc1_act = 25.0f;
        control_poll(1000u);
        tcs_trace_reset(&g_trace_ring);        /* 用例里清一次；目标机不清——正是要看复位前的 */
        tcs_emergency_stop();
        CHECK(tcs_trace_count(control_trace()) >= 2, "T10 an emergency stop writes entries");
        {
            const tcs_trace_ent_t *a = tcs_trace_at(control_trace(), 0);
            const tcs_trace_ent_t *b = tcs_trace_at(control_trace(), 1);
            CHECK(a && a->ev == 1 && a->to == CTRL_SAFE, "T11 the first entry is the estop registration (to SAFE)");
            CHECK(b && b->ev == 0 && b->to == CTRL_SAFE && b->from == CTRL_IDLE,
                  "T12 then the state machine transition IDLE -> SAFE");
            CHECK(a && a->ms == 1000u, "T13 entries carry the last poll timestamp");
        }
    }

    /* ====== WP-PUMP（2026-12-07）：模式页"水泵"标签页的发送入口 ======
     * 屏侧没有泵，三个设置一律经 0x15（cmd 12..17）交主控执行；台架 / 仿真档也一样（没有本地泵可直控，
     * 这一点与风扇不同）。命令码 = 该泵的首码 + 设置：泵1 自动 / 开 / 关 = 12 / 13 / 14，泵2 = 15 / 16 / 17。*/
    {
        control_set_cmd_hook(hook_cb);
        enter_auto_healthy();
        hook_calls = 0; hook_last = 0;
        CHECK(control_pump_set(1, TCS_PUMP_MODE_AUTO) == 0 && hook_calls == 1 && hook_last == TCS_CMD_P1_AUTO,
              "WP-PUMP pump1 auto -> cmd 12");
        CHECK(control_pump_set(1, TCS_PUMP_MODE_ON) == 0 && hook_last == TCS_CMD_P1_ON, "WP-PUMP pump1 on -> cmd 13");
        CHECK(control_pump_set(1, TCS_PUMP_MODE_OFF) == 0 && hook_last == TCS_CMD_P1_OFF, "WP-PUMP pump1 off -> cmd 14");
        CHECK(control_pump_set(2, TCS_PUMP_MODE_AUTO) == 0 && hook_last == TCS_CMD_P2_AUTO, "WP-PUMP pump2 auto -> cmd 15");
        CHECK(control_pump_set(2, TCS_PUMP_MODE_ON) == 0 && hook_last == TCS_CMD_P2_ON, "WP-PUMP pump2 on -> cmd 16");
        CHECK(control_pump_set(2, TCS_PUMP_MODE_OFF) == 0 && hook_last == TCS_CMD_P2_OFF, "WP-PUMP pump2 off -> cmd 17");
        CHECK(hook_calls == 6, "WP-PUMP each call sends exactly one frame");
        CHECK(TCS_CMD_P1_AUTO == 12 && TCS_CMD_P2_OFF == 17, "WP-PUMP pump command codes are 12..17");
        hook_calls = 0;
        CHECK(control_pump_set(0, TCS_PUMP_MODE_ON) == -1 && control_pump_set(3, TCS_PUMP_MODE_ON) == -1,
              "WP-PUMP bad channel rejected");
        CHECK(control_pump_set(1, 3) == -1 && control_pump_set(2, 255) == -1, "WP-PUMP bad setting rejected");
        CHECK(hook_calls == 0, "WP-PUMP rejected calls send nothing");
        CHECK(tec_calls == 0 && fan_calls == 0, "WP-PUMP never drives a local actuator");
        control_set_cmd_hook(0);
        CHECK(control_pump_set(1, TCS_PUMP_MODE_ON) == -1, "WP-PUMP without the link hook: -1 (nothing is sent)");
    }

    /* ====== WP-UCON（2026-12-10）：台架 / 仿真档里风扇切换是本地的，不发帧 ======
     * 交付档走链路（cmd 5，tests/test_prod_link_only.c 盯着）。写在这里是为了把两档的差别钉住：
     * 台架档上用注入点击点风扇键，验不到"屏 → 主控"这一段（首轮上机时在这里误判过）。*/
    {
        control_set_cmd_hook(hook_cb);
        enter_auto_healthy();                 /* 只要它的 control_init（装本地钩子）和一个非 SAFE 的本地状态 */
        g_tcs.fan_on = 0;
        reset_stubs(); hook_calls = 0;
        control_fan_toggle();
        CHECK(fan_calls == 1 && last_fan == 1 && g_tcs.fan_on == 1 && hook_calls == 0,
              "UCON bench: the fan toggle drives the local fan and sends nothing to the master");
        control_fan_toggle();
        CHECK(fan_calls == 2 && last_fan == 0 && g_tcs.fan_on == 0 && hook_calls == 0,
              "UCON bench: toggles back locally, still no link command");
    }

    printf("test_control: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
