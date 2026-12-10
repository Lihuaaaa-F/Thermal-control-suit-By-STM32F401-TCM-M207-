/* test_control_manual.c — m1"模式"页的控制内核主机用例（2026-11-26 用户定的新功能）
 *
 * 覆盖：两路手动输出映射 / 只在变化时下发 / 非手动·安全态·越界拒绝 / 上电默认暂停 /
 *       进安全态与切自动时清零 / 风扇联动与恢复 / 模块回读关断后不自动重开 /
 *       屏链路断开 3 秒 = 急停（纯判定 + 急停路径 + 恢复后保持安全态直到确认 + 确认后仍是暂停）。
 * 源 = esp32/components/tcs_core：control.c + control_manual.c + link_loss_guard.c +
 *      param_registry.c + post_pure.c + tcs_link/proto.c。
 * control_service.c 里"判定 → 急停"那 10 行接线的逐字核对在 tests/test_m1_gates.py。
 * WP-ZONE（2026-12-10，老师新要求）：自动模式的判据换成"分区模拟体温 → 冷热阀 → 冷源 / 热源两路"
 * （zone_sim.h），见 test_control_esp32.c 文件头。本文件里靠"体温 36.0 / 38.0 / 40.0"摆出 HEAT / COOL 的用例
 * 改用 zone_demand()；HEAT 的载体是热源那一路 TEC2；自动模式下切风扇一律被拒（风扇全自动）。
 */
#include <stdio.h>
#include <string.h>
#include "control.h"
#include "control_manual.h"
#include "link_loss_guard.h"
#include "param_registry.h"
#include "post.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); fflush(stdout); } \
} while (0)

/* param_load_eeprom 引用的 eeprom 桩（本测试不调用，仅满足链接）*/
int eeprom_ready(void) { return 0; }
int eeprom_read_image(uint8_t img[EE_IMG_SIZE]) { (void)img; return -1; }

static void set_armed(uint8_t a) { post_arm_commit(a ? POST_ARM_ARMED_ONLINE : POST_ARM_UNARMED_ABSENT); }

/* ====== 输出记录桩：按顺序记下每一次输出 ====== */
typedef struct { char kind; uint8_t ch; uint8_t on; float v; } rec_t;
static rec_t  g_log[256];
static int    g_n;
static int    temp_fail;              /* 2026-11-28：模拟"目标写没被模块受理" */
static uint16_t g_bc_ids[64]; static int g_bc_n;

static void stub_fan(uint8_t on)        { if (g_n < 256) { g_log[g_n].kind = 'F'; g_log[g_n].on = on; g_n++; } }
static void stub_tec(uint8_t ch, uint8_t on) { if (g_n < 256) { g_log[g_n].kind = 'S'; g_log[g_n].ch = ch; g_log[g_n].on = on; g_n++; } }
static int stub_temp(uint8_t ch, float v)     { if (g_n < 256) { g_log[g_n].kind = 'T'; g_log[g_n].ch = ch; g_log[g_n].v = v; g_n++; } return temp_fail; }
static void bcast_rec(param_desc_t *p, uint8_t src)
        { (void)src; if (g_bc_n < 64) g_bc_ids[g_bc_n] = p->id; g_bc_n++; }
static int bc_has(uint16_t id)
{
    for (int i = 0; i < g_bc_n && i < 64; i++) if (g_bc_ids[i] == id) return 1;
    return 0;
}

static void log_reset(void) { g_n = 0; g_bc_n = 0; }
/* 最近的第 k 次（从 0 数）记录是不是"通道 ch 的开关 = on" */
static int has_sw(uint8_t ch, uint8_t on)
{
    for (int i = 0; i < g_n; i++)
        if (g_log[i].kind == 'S' && g_log[i].ch == ch && g_log[i].on == on) return 1;
    return 0;
}
static int has_temp(uint8_t ch, float v)
{
    for (int i = 0; i < g_n; i++)
        if (g_log[i].kind == 'T' && g_log[i].ch == ch && g_log[i].v == v) return 1;
    return 0;
}
static int count_kind(char k) { int c = 0; for (int i = 0; i < g_n; i++) if (g_log[i].kind == k) c++; return c; }
static int count_sw_on(void) { int c = 0; for (int i = 0; i < g_n; i++) if (g_log[i].kind == 'S' && g_log[i].on) c++; return c; }

static uint32_t s_now;
static void tick(void) { s_now += 500u; control_poll(s_now); }
static void tick100(void) { s_now += 100u; control_poll(s_now); }

/* 手动模式、未布防（没有体温探头的台架语义）、模块在线、水温正常 */
static void enter_manual(void)
{
    control_init(&(control_ops_t){
        .fan_set = stub_fan, .tec_sw = stub_tec, .tec_temp = stub_temp, .on_state = 0,
    });
    /* 与固件 main.c 同一处装配（除 M207 / 网页钩子）：广播、模式变更通知、写前校验 */
    param_registry_init(&(param_hooks_t){ .on_broadcast = bcast_rec,
                                          .on_mode_change = control_on_mode_change,
                                          .on_check = control_param_check });
    set_armed(0);
    g_tcs.body_sensor_ok = 0;
    g_tcs.m207_online = 1;
    g_tcs.m207_sensor_open = 0;
    g_tcs.tc1_act = 25.0f;
    g_tcs.tec1_on = 0; g_tcs.tec2_on = 0; g_tcs.fan_on = 0;
    s_now = 10000u;
    tick();                                   /* 时间基准 + 手动节拍跑起来 */
    log_reset();
}

static void release_estop_unarmed(void)
{
    tcs_alarm_ack();
    tick();
}

/* WP-ZONE：摆出"有区要冷 / 有区要热"（与 test_control_esp32.c 的同名助手同一口径）。
 * 要冷 = 分区 0 实际 38.1 → 冷阀开 → TEC1 制冷；要热 = 分区 1 实际 35.4 → 热阀开 → TEC2 制热。
 * 都不要 = 四区回 36.5 且阀清零。调完要再跑一拍规则才生效。*/
static void zone_demand(uint8_t cool, uint8_t heat)
{
    control_test_valve_set(0);
    control_test_zone_set(0, cool ? 381u : 365u);
    control_test_zone_set(1, heat ? 354u : 365u);
    control_test_zone_set(2, 365u);
    control_test_zone_set(3, 365u);
}

/* ====== r7f（独立复核 R7-01，2026-11-26）：断链 × 安全态原因 矩阵（L04）======
 * control_service.c 的 link_loss_check（控制节拍：先 control_poll，再问一次判定；要触发就走急停路径）
 * 在主机上的同构物。already_safe 一行与固件同一写法——逐字核对在 tests/test_m1_gates.py 第 1 项。*/
static int g_ll_estops;                /* 判定为"触发急停"的次数 */
static void link_check(link_loss_guard_t *g, int seen, uint32_t age)
{
    if (link_loss_guard_step(g, seen, age, link_loss_already_safe(control_safety_latched()))
        != TCS_LINK_LOSS_ESTOP) return;
    g_ll_estops++;
    tcs_emergency_stop_src(PARAM_SRC_KERNEL);   /* control_service.c 在这一拍做的事 */
}
/* 屏链路断开 lost_ms：每 100ms 一拍（对端帧龄每拍 +100ms）；从 heal_at 起每拍调一次 heal（故障源恢复）*/
static void link_lost_run(link_loss_guard_t *g, uint32_t lost_ms, uint32_t heal_at, void (*heal)(void))
{
    uint32_t age = 0u;
    for (uint32_t t = 0u; t < lost_ms; t += 100u) {
        if (heal && t >= heal_at) heal();
        tick100();
        age += 100u;
        link_check(g, 1, age);
    }
}
/* 屏链路恢复（对端帧龄 200ms）之后跑 ms 毫秒 */
static void link_alive_run(link_loss_guard_t *g, uint32_t ms, void (*heal)(void))
{
    for (uint32_t t = 0u; t < ms; t += 100u) {
        if (heal) heal();
        tick100();
        link_check(g, 1, 200u);
    }
}
static void heal_m207(void)  { g_tcs.m207_online = 1; }
static void heal_water(void) { g_tcs.tc1_act = 25.0f; }
static uint8_t s_ll_flick;
static void heal_body(void)  { s_ll_flick = (uint8_t)!s_ll_flick; g_tcs.body_sensor_ok = 1; g_tcs.body_temp = s_ll_flick ? 35.99f : 36.01f; }
static void heal_water2(void) { s_ll_flick = (uint8_t)!s_ll_flick; g_tcs.tc2_act = s_ll_flick ? 24.99f : 25.01f; }   /* 热源那一路的水温重新动起来 */
static void ll_begin(link_loss_guard_t *g) { memset(g, 0, sizeof *g); g_ll_estops = 0; log_reset(); }
static void ll_print(const char *row, const link_loss_guard_t *g)
{
    printf("   L04 %-8s：屏断链 5s 末 estop 判定 %d 次，tripped=%u，锁存=0x%02X，状态=%d，TEC1/TEC2 命令=%u/%u，模式=%u\n",
           row, g_ll_estops, (unsigned)g->tripped, (unsigned)control_safety_latched(), (int)control_state(),
           (unsigned)control_tec_cmd(1), (unsigned)control_tec_cmd(2), (unsigned)g_tcs.mode);
}
/* 自动模式制热中（已布防、体温探头在、模块在线、水温 25°C 不动）*/
static void enter_auto_heat(void)
{
    enter_manual();
    g_tcs.body_sensor_ok = 1;
    set_armed(1);
    (void)param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB);
    zone_demand(0, 1);                         /* 分区 2 要热 → 热源那一路 TEC2 制热（旧用例是体温 36.0）*/
    tick(); tick();
}

int main(void)
{
    /* ====== M01 上电默认暂停；两个参数的标志 ====== */
    enter_manual();
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M01 boot: both manual params default to pause");
    {
        const param_desc_t *a = param_find(PARAM_ID_TEC1_MANUAL);
        const param_desc_t *b = param_find(PARAM_ID_TEC2_MANUAL);
        CHECK(a && b && a->type == PARAM_TYPE_U8 && b->type == PARAM_TYPE_U8, "M01 both registered as U8");
        CHECK(a && (a->flags & PF_RW) && (a->flags & PF_SCREEN) && (a->flags & PF_WEB),
              "M01 TEC1: RW + SCREEN + WEB (web direction control, F3)");
        CHECK(a && !(a->flags & PF_PERSIST), "M01 TEC1: not persisted");
        CHECK(b && (b->flags & PF_RW) && (b->flags & PF_SCREEN) && (b->flags & PF_WEB),
              "M01 TEC2: RW + SCREEN + WEB (web direction control, F3)");
        CHECK(b && !(b->flags & PF_PERSIST), "M01 TEC2: not persisted");
        CHECK(a && a->min == 0.0f && a->max == 2.0f, "M01 range 0..2");
    }
    CHECK(control_manual_dir(1) == TEC_DIR_PAUSE && control_manual_dir(2) == TEC_DIR_PAUSE,
          "M01 boot: nothing applied");
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE && control_tec_dir(2) == TEC_DIR_PAUSE,
          "M01 boot: snapshot direction = pause");

    /* ====== M02 两路映射 ====== */
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK) == 0, "M02 write TEC1=cool accepted");
    CHECK(g_tcs.tec1_on == 0, "M02 not applied until the control tick (no I/O from the caller's task)");
    tick();
    /* 2026-12-10（用户要求）：手动制冷 / 制热的目标温度 = 参数 0x0F / 0x10（默认 1.0 / 45.0），
     * 不再是安全常量 15 / 45（那两个只留给自动模式）。用例 M17。*/
    CHECK(has_temp(1, 1.0f) && has_sw(1, 1), "M02 TEC1 cool: target = cool_tgt (1.0) + TCSW=1");
    CHECK(g_tcs.tec1_on == 1 && control_manual_dir(1) == TEC_DIR_COOL, "M02 TEC1 applied = cool");
    CHECK(control_tec_dir(1) == TEC_DIR_COOL, "M02 snapshot dir TEC1 = cool");
    log_reset();
    CHECK(param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK) == 0, "M02 write TEC2=heat accepted");
    tick();
    CHECK(has_temp(2, TEC_HEAT_TARGET_C) && has_sw(2, 1), "M02 TEC2 heat: target = heat_tgt (45.0) + TCSW=1");
    CHECK(control_tec_dir(2) == TEC_DIR_HEAT, "M02 snapshot dir TEC2 = heat");
    CHECK(control_tec_dir(1) == TEC_DIR_COOL, "M02 TEC1 unaffected by TEC2 write");
    log_reset();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    CHECK(has_temp(1, TEC_HEAT_TARGET_C) && has_sw(1, 1), "M02 TEC1 cool->heat re-sends target + on (heat_tgt 45.0)");
    CHECK(control_tec_dir(1) == TEC_DIR_HEAT, "M02 snapshot dir TEC1 = heat");
    log_reset();
    (void)param_set(PARAM_ID_TEC2_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(count_kind('S') == 1 && has_sw(2, 0) && count_kind('T') == 0, "M02 pause: only TCSW=0, no target");
    CHECK(control_tec_dir(2) == TEC_DIR_PAUSE, "M02 snapshot dir TEC2 = pause");

    /* ====== M03 只在变化时下发 ======
     * 水温读数要"活着"（每拍都在变）：合并进 e3a 的卡死判据之后，手动制热 + 水温读数 30 秒不变会进安全态
     * （那正是 M13 要验证的行为）；读数不抖的话这里量到的是安全态的输出，不是"没有重发"。*/
    log_reset();
    for (int i = 0; i < 100; i++) { g_tcs.tc1_act = (i & 1) ? 24.99f : 25.01f; tick(); }   /* 50 秒，参数不变 */
    CHECK(control_state() == CTRL_IDLE, "M03 live water: no SAFE");
    CHECK(g_n == 0, "M03 no re-send while params unchanged (100 ticks, 0 outputs)");

    /* ====== M04 越界拒绝（不钳制）===== */
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 3.0f, PARAM_SRC_LINK) == PARAM_REJECT_RANGE, "M04 3 rejected");
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 1.5f, PARAM_SRC_LINK) == PARAM_REJECT_RANGE, "M04 1.5 rejected");
    CHECK(param_set(PARAM_ID_TEC2_MANUAL, -1.0f, PARAM_SRC_LINK) == PARAM_REJECT_RANGE, "M04 -1 rejected");
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 2.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M04 rejected writes leave values untouched (old code clamped 3 -> 2)");
    log_reset();
    g_tcs.tc1_act = 24.99f; tick();
    CHECK(g_n == 0, "M04 rejected writes produce no output");

    /* ====== M05 非手动模式拒绝 ====== */
    enter_manual();
    g_tcs.body_sensor_ok = 1;                        /* 自动模式要有体温样本 */
    CHECK(param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB) == 0, "M05 switch to auto");
    tick();
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK) == PARAM_REJECT_NOT_MANUAL,
          "M05 manual param rejected in auto mode");
    CHECK(param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK) == PARAM_REJECT_NOT_MANUAL,
          "M05 manual param TEC2 rejected in auto mode");
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f, "M05 value unchanged");
    log_reset();
    tick();
    CHECK(g_n == 0, "M05 rejected write -> no output");

    /* ====== M06 切到自动：两路清零、第二路关、第一路交给状态机 ====== */
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    (void)param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.tec1_on == 1 && g_tcs.tec2_on == 1, "M06 precondition: both on in manual");
    log_reset();
    CHECK(param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB) == 0, "M06 switch to auto");
    tick();
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M06 switching to auto clears both manual params");
    CHECK(has_sw(1, 0) && has_sw(2, 0) && count_sw_on() == 0, "M06 both TEC switched off at the switch");
    CHECK(g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0, "M06 no output left running unmanaged");
    CHECK(control_manual_dir(1) == TEC_DIR_PAUSE && control_manual_dir(2) == TEC_DIR_PAUSE,
          "M06 manual applied state cleared");
    CHECK(bc_has(PARAM_ID_TEC1_MANUAL) && bc_has(PARAM_ID_TEC2_MANUAL),
          "M06 clearing is broadcast to the screen (0x11 mirror follows)");
    /* 自动规则接管：分区 1 要冷 → 制冷相位，两路 TEC 一起制冷（2026-12-10 晚：两路同向） */
    g_tcs.body_sensor_ok = 1;
    control_test_zone_set(0, 381u);           /* 分区 1 实际 38.1 > 目标 36.5 + 1.5 → 冷阀开（旧用例是体温 38.0）*/
    tick(); tick();
    CHECK(control_state() == CTRL_COOL, "M06 auto rule takes over (zone 1 too hot -> COOL)");
    CHECK(has_temp(1, TEC_COOL_TARGET_C) && has_sw(1, 1), "M06 the rule drives TEC1 cool");
    CHECK(control_tec_dir(1) == TEC_DIR_COOL && control_tec_dir(2) == TEC_DIR_COOL,
          "M06 snapshot: both TECs report cool by the rule (same direction)");

    /* ====== M07 风扇联动与恢复 ====== */
    enter_manual();
    CHECK(g_tcs.fan_on == 0, "M07 precondition: fan off");
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 TEC running -> fan on");
    CHECK(control_manual_fan_pref() == 0, "M07 user's fan choice remembered (off)");
    /* 用户在联动期间把风扇关了（2026-12-10 用户要求：手动模式下所有情况都能手动控制）：以用户为准，
     * 下一拍不再拉回（原先断言的是"forced back on"，翻转）。他动过之后，停止沿也不替他复原。*/
    log_reset();
    control_manual_fan(0);
    CHECK(g_tcs.fan_on == 0, "M07 the user turned the fan off while the TEC runs");
    tick100(); tick100();
    CHECK(g_tcs.fan_on == 0, "M07 the user's fan-off stands while the TEC runs (not forced back on)");
    CHECK(control_manual_fan_pref() == 0, "M07 the user's choice is off now");
    log_reset();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 0, "M07 both paused -> fan stays off (the user turned it off)");
    CHECK(control_manual_fan_pref() == 0, "M07 pref off");
    /* 用户原本开着风扇：联动结束后仍然开着 */
    enter_manual();
    control_manual_fan(1);
    CHECK(g_tcs.fan_on == 1, "M07 (setup) user turned fan on");
    (void)param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 fan stays on with TEC2 heat");
    CHECK(control_manual_fan_pref() == 1, "M07 user's fan choice remembered (on)");
    (void)param_set(PARAM_ID_TEC2_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 fan still on after both paused (user's choice was on)");
    /* 两路都在跑：只关一路，风扇仍开 */
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    (void)param_set(PARAM_ID_TEC2_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 one channel still running -> fan stays on");

    /* 联动开着、用户没动过：两路都停 → 风扇复原成联动之前用户的选择（关）*/
    (void)param_set(PARAM_ID_TEC2_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();                                         /* 上一段留下的 TEC2 也停：两路都停 */
    control_manual_fan(0);
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1 && control_manual_fan_pref() == 0, "M07 (setup) linkage on, untouched");
    (void)param_set(PARAM_ID_TEC1_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 0 && control_manual_fan_pref() == 0,
          "M07 untouched linkage: both paused -> fan back to the user's choice (off)");
    /* 联动开着、用户动过（关了又开）：停止沿以用户最后的为准——联动记号已被 control_manual_fan_touched 撤掉 */
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 (setup) linkage turned the fan on again");
    control_manual_fan(0);
    control_manual_fan(1);
    tick100();
    CHECK(g_tcs.fan_on == 1, "M07 (setup) the user toggled off and on during the linkage");
    (void)param_set(PARAM_ID_TEC1_MANUAL, 0.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.fan_on == 1, "M07 the user toggled during the linkage -> the fan stays on after both paused");

/* ====== M07b（r7f，独立复核 R7-03，2026-11-26）：自动模式 TEC 运行中风扇不许被关 ======
     * 修前：TCS_CMD_FAN_TOGGLE 只在安全态拒绝，自动状态机只在进 COOL / HEAT 那一拍开一次风扇——
     * 网页 / 屏上点一下风扇就把风扇关了，TEC 继续按状态机运行，直到下一次状态迁移（只剩 48°C 硬切断）。
     * 修后：自动模式 COOL / HEAT 下每拍重申风扇开（与手动的 fan_link 同做法），
     * 并在该状态下拒绝"关风扇"（回 -2，与安全态同一拒绝码）。
     * WP-ZONE（2026-12-10）：自动模式的风扇是"自动输出的一部分"——有自动输出就开、没有就关，切风扇的命令
     * 在整个自动模式里一律拒绝（连自动 IDLE 也是）；载体从体温换成 zone_demand()。
     * 用例 = 执行器不变量扫描：自动模式每个状态 × 每条命令。判别性见 mutation_control_manual.py 的 E01 / E02。
     * 不变量只管规则自己的 COOL / HEAT：自动 IDLE 下网页旧命令开的 TEC 不在此列（已知的旧口径，W2-20 同）。*/
    {
        static const uint8_t CMDS[] = { TCS_CMD_TEC1_ON, TCS_CMD_TEC1_OFF, TCS_CMD_TEC2_ON,
                                        TCS_CMD_TEC2_OFF, TCS_CMD_FAN_TOGGLE };
        static const uint8_t ZONE_OF_STATE[3][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 } };   /* IDLE / COOL / HEAT：要冷、要热 */
        int bad = 0, n = 0;
        for (int st = 0; st < 3; st++) {
            for (size_t c = 0; c < sizeof CMDS / sizeof CMDS[0]; c++) {
                enter_manual();
                g_tcs.body_sensor_ok = 1;
                set_armed(1);
                (void)param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB);
                zone_demand(ZONE_OF_STATE[st][0], ZONE_OF_STATE[st][1]);
                tick(); tick();
                (void)control_apply_cmd_src(CMDS[c], PARAM_SRC_WEB);
                for (int i = 0; i < 6; i++) tick100();
                n++;
                if ((control_state() == CTRL_COOL || control_state() == CTRL_HEAT)
                    && (control_tec_cmd(1) || control_tec_cmd(2)) && !g_tcs.fan_on) bad++;
            }
        }
        CHECK(n == 15, "M07b (sanity) 3 states x 5 commands scanned");
        CHECK(bad == 0, "M07b auto mode: the rule's output never runs with the fan off (all states x all commands)");

        /* 自动制热中"关风扇"被拒；有别处把风扇关了，下一拍重申开回来 */
        enter_manual();
        g_tcs.body_sensor_ok = 1;
        set_armed(1);
        (void)param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB);
        zone_demand(0, 1);
        tick(); tick();
        CHECK(control_state() == CTRL_HEAT && control_tec_cmd(2) == 1 && g_tcs.fan_on == 1,
              "M07b precondition: auto HEAT, TEC2 on, fan on");
        CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_WEB) == -2,
              "M07b fan off is refused while the auto output drives TEC2");
        CHECK(g_tcs.fan_on == 1, "M07b fan stays on after the refused command");
        control_manual_fan(0);                      /* 别的入口把风扇关了（网页旧命令 / 台架）*/
        CHECK(g_tcs.fan_on == 0, "M07b (setup) fan forced off behind the rule's back");
        tick100();
        CHECK(g_tcs.fan_on == 1, "M07b the next tick re-asserts the fan (auto HEAT)");
        /* 自动制冷同理 */
        zone_demand(1, 0); tick(); tick();
        CHECK(control_state() == CTRL_COOL && g_tcs.fan_on == 1, "M07b auto COOL, fan on");
        CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_WEB) == -2,
              "M07b fan off is refused while the auto output drives TEC1 (cool)");
        control_manual_fan(0);
        tick100();
        CHECK(g_tcs.fan_on == 1, "M07b the next tick re-asserts the fan (auto COOL)");
        /* 自动 IDLE（没有自动输出）：风扇关，切风扇同样被拒——自动模式里风扇不留给"网页点一下"的口子 */
        zone_demand(0, 0); tick();
        CHECK(control_state() == CTRL_IDLE && g_tcs.fan_on == 0, "M07b auto IDLE: nothing on, fan off");
        CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_WEB) == -2 && g_tcs.fan_on == 0,
              "M07b auto IDLE: the fan toggle is refused too (the fan is an automatic output)");
        /* 退回手动：风扇切换恢复可用 */
        (void)param_set(PARAM_ID_MODE, 0.0f, PARAM_SRC_WEB);
        tick100();
        CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_WEB) == 0 && g_tcs.fan_on == 1,
              "M07b manual mode: the fan toggle works again");
    }

    /* ====== M08 进安全态：两路清零；自愈解除后不自己恢复输出；风扇回到用户选择 ====== */
    enter_manual();
    control_manual_fan(0);
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    (void)param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.tec1_on == 1 && g_tcs.tec2_on == 1 && g_tcs.fan_on == 1, "M08 precondition: both on, fan linked");
    log_reset();
    set_armed(1);                                    /* 布防后拔体温探头 → 完整 FMEA → SAFE */
    g_tcs.body_sensor_ok = 1; tick();                /* 已布防且探头在：不进 SAFE */
    CHECK(control_state() == CTRL_IDLE, "M08 (sanity) armed + probe present: no SAFE");
    g_tcs.body_sensor_ok = 0;
    tick();
    CHECK(control_state() == CTRL_SAFE, "M08 probe lost (armed) -> SAFE");
    CHECK(g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0, "M08 SAFE: both TEC off");
    /* 2026-12-10：用户急停 / 故障前把风扇关着，进安全态的进入沿照样先把风扇打开（之后他可以再关）*/
    CHECK(g_tcs.fan_on == 1, "M08 SAFE: the entry edge opens the fan although the user had it off");
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M08 entering SAFE clears both manual params");
    CHECK(control_manual_dir(1) == TEC_DIR_PAUSE && control_manual_dir(2) == TEC_DIR_PAUSE,
          "M08 entering SAFE clears applied state");
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE && control_tec_dir(2) == TEC_DIR_PAUSE,
          "M08 snapshot shows pause");
    log_reset();
    g_tcs.body_sensor_ok = 1;                        /* 探头接回：2 秒自愈（通信类）*/
    for (int i = 0; i < 8; i++) tick();
    CHECK(control_state() == CTRL_IDLE, "M08 comm fault self-recovered -> IDLE");
    CHECK(count_sw_on() == 0 && g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0,
          "M08 outputs NOT restored after self-recovery");
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M08 params stay paused after self-recovery");
    CHECK(g_tcs.fan_on == 0, "M08 fan back to user's choice (off) after leaving SAFE");

    /* ====== M09 急停：清零；确认解除后回到手动、两路仍是暂停；安全态下拒绝 ====== */
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    (void)param_set(PARAM_ID_TEC2_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    log_reset();
    tcs_emergency_stop_src(PARAM_SRC_TOUCH);
    CHECK(g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0 && g_tcs.fan_on == 1, "M09 estop: TEC off, fan on");
    CHECK(control_state() == CTRL_SAFE && tcs_alarm_active(ALM_ESTOP) == 1, "M09 estop: SAFE + ALM_ESTOP");
    tick();
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
          "M09 estop clears both manual params");
    CHECK(control_manual_dir(1) == TEC_DIR_PAUSE && control_manual_dir(2) == TEC_DIR_PAUSE,
          "M09 estop clears applied state");
    CHECK(bc_has(PARAM_ID_TEC1_MANUAL) && bc_has(PARAM_ID_TEC2_MANUAL),
          "M09 clearing is broadcast to the screen");
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK) == PARAM_REJECT_SAFE,
          "M09 manual param rejected while estop latched");
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f, "M09 rejected write leaves pause");
    release_estop_unarmed();
    CHECK(control_state() == CTRL_IDLE, "M09 ack -> leaves SAFE");
    CHECK(g_tcs.mode == 0, "M09 back in manual mode");
    CHECK(count_sw_on() == 0 && g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0, "M09 outputs still paused after ack");
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE && control_tec_dir(2) == TEC_DIR_PAUSE,
          "M09 snapshot still pause after ack");
    /* 解除之后重新点"制冷"才会输出 */
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK) == 0, "M09 write accepted after ack");
    tick();
    CHECK(g_tcs.tec1_on == 1 && control_tec_dir(1) == TEC_DIR_COOL, "M09 user re-tap restarts output");

    /* ====== M10 超温锁存期间同样拒绝 ====== */
    enter_manual();
    g_tcs.tc1_act = 49.0f;
    tick();
    CHECK(control_state() == CTRL_SAFE, "M10 overtemp -> SAFE");
    CHECK(param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK) == PARAM_REJECT_SAFE,
          "M10 manual param rejected while overtemp latched");

    /* ====== M11 模块回读关断：不自动重开，参数置回暂停 ====== */
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    CHECK(g_tcs.tec1_on == 1, "M11 precondition: TEC1 cooling");
    log_reset();
    g_tcs.tec1_on = 0;                               /* 复联重同步读到模块实际是关的（TCSW?=0）*/
    tick();
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f, "M11 module reports off -> param back to pause");
    CHECK(count_sw_on() == 0, "M11 no automatic restart");
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE, "M11 snapshot shows pause");
    CHECK(bc_has(PARAM_ID_TEC1_MANUAL), "M11 pause broadcast to the screen (0x11)");

    /* ====== M12 网页 / 台架直控（旧命令）开着：如实报"开，但方向不是模式页设的" ====== */
    enter_manual();
    control_manual_tec(2, 1);
    tick();
    CHECK(g_tcs.tec2_on == 1, "M12 (setup) legacy TEC2 on");
    CHECK(control_tec_dir(2) == TEC_DIR_EXT, "M12 legacy on reported as EXT");
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE, "M12 TEC1 untouched");
    /* 模式页设的方向 + 旧命令把它关了：参数回暂停 */
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    log_reset();
    control_manual_tec(1, 0);
    tick();
    CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && g_tcs.tec1_on == 0, "M12 legacy off -> param pause, stays off");

    /* ====== L01 纯判定：屏链路断开 3 秒 = 急停 ====== */
    {
        link_loss_guard_t g = { 0 };
        CHECK(link_loss_guard_step(NULL, 1, 100000u, 0) == TCS_LINK_LOSS_NONE, "L01 NULL guard -> none");
        CHECK(link_loss_guard_step(&g, 0, 100000u, 0) == TCS_LINK_LOSS_NONE, "L01 never connected -> no estop");
        CHECK(link_loss_guard_step(&g, 1, 0u, 0) == TCS_LINK_LOSS_NONE, "L01 link alive -> none");
        CHECK(link_loss_guard_step(&g, 1, 2900u, 0) == TCS_LINK_LOSS_NONE, "L01 2.9 s -> no estop");
        CHECK(link_loss_guard_step(&g, 1, 2999u, 0) == TCS_LINK_LOSS_NONE, "L01 2.999 s -> no estop");
        CHECK(link_loss_guard_step(&g, 1, 3000u, 0) == TCS_LINK_LOSS_ESTOP, "L01 3.0 s -> estop");
        CHECK(link_loss_guard_step(&g, 1, 3100u, 1) == TCS_LINK_LOSS_NONE, "L01 estop already latched -> no repeat");
        CHECK(link_loss_guard_step(&g, 1, 60000u, 1) == TCS_LINK_LOSS_NONE, "L01 estop still latched after a minute -> quiet");
        CHECK(link_loss_guard_step(&g, 1, 100u, 0) == TCS_LINK_LOSS_NONE, "L01 link back -> none, re-armed");
        CHECK(link_loss_guard_step(&g, 1, 3000u, 0) == TCS_LINK_LOSS_ESTOP, "L01 next loss triggers again");
        CHECK(link_loss_guard_step(&g, 1, 100u, 1) == TCS_LINK_LOSS_NONE, "L01 recovered (safe) -> none");
        CHECK(link_loss_guard_step(&g, 1, 3000u, 1) == TCS_LINK_LOSS_NONE, "L01 already safe -> no repeat trigger");
        CHECK(link_loss_guard_step(&g, 1, 4000u, 0) == TCS_LINK_LOSS_ESTOP,
              "L01 [R8-04] the latch was cleared while the link is still lost -> trigger again");
        CHECK(link_loss_guard_step(&g, 1, 100u, 0) == TCS_LINK_LOSS_NONE, "L01 link back again");
        CHECK(link_loss_guard_step(&g, 1, 3000u, 0) == TCS_LINK_LOSS_ESTOP, "L01 re-armed after recovery");
        CHECK(link_loss_guard_step(&g, 0, 100000u, 0) == TCS_LINK_LOSS_NONE, "L01 never-connected wins over a long age");
    }

    /* ====== L01b（R8-04，独立复核 r8f）：already_safe 只认锁存里的**急停**位 ======
     * 超温 / 模块失联 / 体温失联 / 读数卡死这几种安全态都可能被人在网页上解除（或自己自愈）。
     * 把它们算成“这次断开已经处理过”，解除之后屏仍断着、设备就再也不会判急停（R8 实测 D）。*/
    {
        CHECK(link_loss_already_safe(0) == 0, "L01b nothing latched -> not already safe");
        CHECK(link_loss_already_safe(SAFETY_BIT_OVERTEMP) == 0,
              "L01b [R8-04] overtemp alone is not already safe (it can be acknowledged)");
        CHECK(link_loss_already_safe(SAFETY_BIT_M207_LOST) == 0, "L01b m207 lost alone -> not already safe");
        CHECK(link_loss_already_safe(SAFETY_BIT_BODY_LOST) == 0, "L01b body lost alone -> not already safe");
        CHECK(link_loss_already_safe(SAFETY_BIT_STUCK) == 0, "L01b stuck alone -> not already safe");
        CHECK(link_loss_already_safe(SAFETY_BIT_ESTOP) == 1, "L01b estop latched -> already safe (no repeat)");
        CHECK(link_loss_already_safe((uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) == 1,
              "L01b estop + overtemp -> already safe");
    }

    /* ====== L02 2.9 秒不触发：输出原样 ====== */
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    (void)param_set(PARAM_ID_TEC2_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    log_reset();
    {
        link_loss_guard_t g = { 0 };
        for (uint32_t a = 500u; a <= 2900u; a += 500u)
            CHECK(link_loss_guard_step(&g, 1, a, control_state() == CTRL_SAFE) == TCS_LINK_LOSS_NONE,
                  "L02 2.9 s lost -> no estop");
        CHECK(control_state() == CTRL_IDLE && g_tcs.tec1_on == 1 && g_tcs.tec2_on == 1,
              "L02 outputs untouched at 2.9 s");
        /* 3.0 秒：触发 → 走急停同一条路径 */
        CHECK(link_loss_guard_step(&g, 1, 3000u, control_state() == CTRL_SAFE) == TCS_LINK_LOSS_ESTOP,
              "L02 3.0 s lost -> estop");
        tcs_emergency_stop_src(PARAM_SRC_KERNEL);   /* control_service.c 在这一拍做的事 */
        CHECK(g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0, "L02 estop: both TEC off");
        CHECK(g_tcs.fan_on == 1, "L02 estop: fan on");
        CHECK(control_state() == CTRL_SAFE && tcs_alarm_active(ALM_ESTOP) == 1, "L02 estop latched");
        CHECK(g_tcs.mode == 0, "L02 estop forces manual");
        tick();
        CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
              "L02 link-loss estop clears both manual params");
        /* 链路恢复：保持安全态，直到确认 */
        log_reset();
        for (int i = 0; i < 12; i++) {              /* 6 秒，链路一直在 */
            CHECK(link_loss_guard_step(&g, 1, 200u, control_state() == CTRL_SAFE) == TCS_LINK_LOSS_NONE,
                  "L02 recovered -> guard quiet");
            tick();
        }
        CHECK(control_state() == CTRL_SAFE && tcs_alarm_active(ALM_ESTOP) == 1,
              "L02 stays in SAFE after the link is back (until acknowledged)");
        CHECK(count_sw_on() == 0, "L02 nothing restarted while waiting");
        release_estop_unarmed();
        CHECK(control_state() == CTRL_IDLE, "L02 ack after recovery -> leaves SAFE");
        CHECK(count_sw_on() == 0 && g_tcs.tec1_on == 0 && g_tcs.tec2_on == 0, "L02 outputs still paused after ack");
        CHECK(param_get(PARAM_ID_TEC1_MANUAL) == 0.0f && param_get(PARAM_ID_TEC2_MANUAL) == 0.0f,
              "L02 params still paused after ack");
        CHECK(control_tec_dir(1) == TEC_DIR_PAUSE && control_tec_dir(2) == TEC_DIR_PAUSE,
              "L02 snapshot still pause after ack");
    }

    /* ====== L03 从未连上：一直不触发 ====== */
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
    tick();
    {
        link_loss_guard_t g = { 0 };
        for (uint32_t a = 3000u; a <= 60000u; a += 3000u)
            CHECK(link_loss_guard_step(&g, 0, a, control_state() == CTRL_SAFE) == TCS_LINK_LOSS_NONE,
                  "L03 never connected -> never estop");
        CHECK(control_state() == CTRL_IDLE && g_tcs.tec1_on == 1, "L03 manual output keeps running (web-only bench)");
    }

    /* ====== L04 断链 × 安全态原因 矩阵（r7f，独立复核 R7-01；由 R7 的复现用例 t1 改写）======
     * 不变量 I2：屏链路断开 3 秒 = 急停；链路恢复后保持安全态，直到屏上确认。
     * 修前：control_service.c 把"状态机在安全态"一律当成"这次断开处理过了"。模块失联 / 体温失联 / 读数卡死的
     * 安全态会在源恢复 2 秒后自愈——屏断着链，故障一自愈设备就自己把 TEC 开了回来，没有人确认过。
     * 修后：already_safe 只认急停 / 超温锁存着的安全态（link_loss_already_safe）。
     * 每一行：先进入对应原因的安全态，再让屏断链 5 秒（第 1.5 秒起故障源恢复），然后链路恢复再跑 10 秒。
     *   急停 / 超温（只有确认能解除）：不重复触发、不叠加急停位，留在安全态；
     *   模块失联 / 体温失联 / 读数卡死（会自愈）：断链满 3 秒判一次急停，锁存里出现急停位，故障好了也不出去。*/
    {
        link_loss_guard_t g;
        uint8_t lat;

        /* ① 急停：屏先按了急停、然后线才断 */
        enter_auto_heat();
        CHECK(control_state() == CTRL_HEAT && g_tcs.tec2_on == 1, "L04 estop row: precondition HEAT");
        tcs_emergency_stop_src(PARAM_SRC_TOUCH);
        ll_begin(&g);
        link_lost_run(&g, 5000u, 0u, 0);
        ll_print("急停", &g);
        lat = control_safety_latched();
        CHECK(g_ll_estops == 0 && g.tripped == 1, "L04 estop row: link loss in an estop SAFE does not trigger again");
        CHECK(lat == SAFETY_BIT_ESTOP, "L04 estop row: latch unchanged (estop only)");
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L04 estop row: still SAFE, both TEC off");
        log_reset();
        link_alive_run(&g, 10000u, 0);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L04 estop row: link back -> stays SAFE until acknowledged");
        CHECK(count_sw_on() == 0, "L04 estop row: no TEC on while waiting");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && count_sw_on() == 0 && g_tcs.mode == 0,
              "L04 estop row: acknowledged -> IDLE in manual mode, nothing restarted");

        /* ② 超温（r7f 的“不叠加急停位”口径已按 R8-04 改）：超温**可以被人在网页上解除**，所以断链时
         *     不能把它当成“这次断开处理过了”——要把急停位补上。降温后网页 ack 只清得掉超温；屏仍
         *     断着 → 锁存空的那一拍下一拍立刻重新锁急停，TEC 不得开。屏回来 + ack 才恢复。*/
        enter_manual();
        g_tcs.tc1_act = 49.0f; tick();
        CHECK(control_state() == CTRL_SAFE && control_safety_latched() == SAFETY_BIT_OVERTEMP,
              "L04 overtemp row: precondition SAFE (OVERTEMP)");
        ll_begin(&g);
        link_lost_run(&g, 5000u, 1500u, heal_water);
        ll_print("超温", &g);
        CHECK(g_ll_estops == 1, "L04 overtemp row: link lost 3 s -> the estop bit is added (R8-04)");
        CHECK((control_safety_latched() & (SAFETY_BIT_OVERTEMP | SAFETY_BIT_ESTOP))
              == (SAFETY_BIT_OVERTEMP | SAFETY_BIT_ESTOP),
              "L04 overtemp row: both bits latched (overtemp + estop)");
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L04 overtemp row: still SAFE, both TEC off");
        /* 屏仍断着、水温已降、操作员在网页上按“解除” */
        tcs_alarm_ack();
        tick100(); link_check(&g, 1, 5100u);
        CHECK((control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L04 overtemp row: [R8-04] the estop is re-latched on the tick after the ack");
        tick100(); link_check(&g, 1, 5200u);
        CHECK(control_state() == CTRL_SAFE && count_sw_on() == 0,
              "L04 overtemp row: [R8-04] ack while the screen is still lost never brings the TEC back");
        log_reset();
        link_alive_run(&g, 10000u, heal_water);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L04 overtemp row: cooled down + link back -> still SAFE until acknowledged");
        CHECK(count_sw_on() == 0, "L04 overtemp row: no TEC on while waiting");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && count_sw_on() == 0,
              "L04 overtemp row: acknowledged (link back) -> IDLE, nothing restarted");

        /* ③ 模块失联（会自愈的安全态）：屏断链 3 秒 → 急停；模块回来也不自己恢复输出 */
        enter_auto_heat();
        s_now += 5000u;                            /* 越过 5 s 上电宽限 */
        g_tcs.m207_online = 0; tick100();
        CHECK(control_state() == CTRL_SAFE && control_safety_latched() == SAFETY_BIT_M207_LOST,
              "L04 m207 row: precondition SAFE (M207_LOST, no estop)");
        ll_begin(&g);
        link_lost_run(&g, 5000u, 1500u, heal_m207);
        ll_print("模块失联", &g);
        lat = control_safety_latched();
        CHECK(g_ll_estops == 1 && g.tripped == 1, "L04 m207 row: link lost 3 s -> estop tripped exactly once");
        CHECK((lat & SAFETY_BIT_ESTOP) != 0, "L04 m207 row: estop bit in the latch");
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L04 m207 row: still SAFE, both TEC off (module back at 1.5 s, no self-restart)");
        CHECK(g_tcs.mode == 0, "L04 m207 row: estop forces manual");
        log_reset();
        link_alive_run(&g, 10000u, heal_m207);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0 && count_sw_on() == 0,
              "L04 m207 row: link back + fault gone -> stays SAFE until acknowledged, no TEC on");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && count_sw_on() == 0 && g_tcs.mode == 0,
              "L04 m207 row: acknowledged -> IDLE in manual mode, nothing restarted");

        /* ④ 体温失联（会自愈）：同上 */
        enter_auto_heat();
        g_tcs.body_sensor_ok = 0; tick100();
        CHECK(control_state() == CTRL_SAFE && control_safety_latched() == SAFETY_BIT_BODY_LOST,
              "L04 body row: precondition SAFE (BODY_LOST, no estop)");
        ll_begin(&g);
        link_lost_run(&g, 5000u, 1500u, heal_body);
        ll_print("体温失联", &g);
        lat = control_safety_latched();
        CHECK(g_ll_estops == 1 && g.tripped == 1, "L04 body row: link lost 3 s -> estop tripped exactly once");
        CHECK((lat & SAFETY_BIT_ESTOP) != 0, "L04 body row: estop bit in the latch");
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L04 body row: still SAFE, both TEC off (probe back at 1.5 s, no self-restart)");
        log_reset();
        link_alive_run(&g, 10000u, heal_body);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0 && count_sw_on() == 0,
              "L04 body row: link back + fault gone -> stays SAFE until acknowledged, no TEC on");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && count_sw_on() == 0 && g_tcs.mode == 0,
              "L04 body row: acknowledged -> IDLE in manual mode, nothing restarted");

/* ⑤ 读数卡死（会自愈）：水温读数冻住、TEC 开满 10 分钟进的安全态；同上
         *     （WP-ZONE：体温那一路的卡死判据停用，这一行换成水温自己判出来——自动 HEAT 的 TEC2 开着，
         *     热源那一路的水温读数 tc2_act 一直是 0.0 不动，冻满 10 分钟 → STUCK，锁存里只有这一位）*/
        enter_auto_heat();
        for (int i = 0; i < 6100; i++) { g_tcs.tc1_act = (i & 1) ? 24.99f : 25.01f; tick100(); }
        CHECK(control_state() == CTRL_SAFE && control_safety_latched() == SAFETY_BIT_STUCK,
              "L04 stuck row: precondition SAFE (STUCK, no estop)");
        ll_begin(&g);
        link_lost_run(&g, 5000u, 1500u, heal_water2);
        ll_print("读数卡死", &g);
        lat = control_safety_latched();
        CHECK(g_ll_estops == 1 && g.tripped == 1, "L04 stuck row: link lost 3 s -> estop tripped exactly once");
        CHECK((lat & SAFETY_BIT_ESTOP) != 0, "L04 stuck row: estop bit in the latch");
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L04 stuck row: still SAFE, both TEC off (reading live again at 1.5 s, no self-restart)");
        log_reset();
        link_alive_run(&g, 10000u, heal_water2);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0 && count_sw_on() == 0,
              "L04 stuck row: link back + reading live -> stays SAFE until acknowledged, no TEC on");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && count_sw_on() == 0 && g_tcs.mode == 0,
              "L04 stuck row: acknowledged -> IDLE in manual mode, nothing restarted");
    }

    /* ====== L05（R8-04，独立复核 r8f）：超温 SAFE 里断链只记“已处理” → 网页 ack 后就没人看屏了 ======
     * 复现 R8 的 D：自动制热中超温 → SAFE；屏断链 5 秒；水温降下来后操作员在**网页**上按解除。
     * 修前：断链被记成“已处理”（tripped=1），ack 清掉超温后状态机按体温重新开 TEC，而屏一直断着，
     *       再也不会判急停（R8 主机实测 peer_age=8.2 s、tec1_cmd=1、estops=0）。
     * 修后：断链时把急停位补上；ack 之后锁存一空，下一拍链路仍断 → 立刻重新锁急停。
     * 判别性：mutation_control_manual.py 的 B11（把“这次断开已处理”的提前返回加回去）。*/
    {
        link_loss_guard_t g;
        enter_auto_heat();
        CHECK(control_state() == CTRL_HEAT && g_tcs.tec2_on == 1, "L05 precondition: auto HEAT");
        g_tcs.tc1_act = 60.0f; tick();                    /* 超温 → SAFE（只锁 OVERTEMP）*/
        CHECK(control_safety_latched() == SAFETY_BIT_OVERTEMP && control_state() == CTRL_SAFE,
              "L05 precondition: SAFE with OVERTEMP only (no estop yet)");
        ll_begin(&g);
        link_lost_run(&g, 5000u, 1500u, heal_water);      /* 屏断链 5 秒；水温 1.5 秒起恢复 */
        CHECK(g_ll_estops == 1 && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L05 [R8-04] link loss in an overtemp SAFE adds the estop bit");
        CHECK(control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0, "L05 outputs are off");
        /* 操作员在网页上按“解除”（屏仍然断着） */
        tcs_alarm_ack();
        tick100(); link_check(&g, 1, 5100u);
        CHECK((control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L05 [R8-04] the estop is re-latched on the tick after the ack");
        CHECK(control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L05 [R8-04] the web ack does not restart the TEC while the screen is still lost");
        tick100(); link_check(&g, 1, 5200u);
        CHECK(control_state() == CTRL_SAFE && control_tec_cmd(1) == 0 && control_tec_cmd(2) == 0,
              "L05 [R8-04] still SAFE with both TEC off while the screen is lost");
        /* 屏回来 + ack → 恢复（手动模式，不自动重启）*/
        link_alive_run(&g, 10000u, heal_water);
        CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_ESTOP) != 0,
              "L05 link back -> still SAFE until acknowledged");
        tcs_alarm_ack(); tick100();
        CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && g_tcs.mode == 0,
              "L05 acknowledged after the link is back -> IDLE in manual mode, nothing restarted");
    }

    /* ====== M13–M15 水温卡死在手动模式下的口径（2026-11-26，合并 e3a 之后加的）======
     * 合并之后这里当场变红：e3a 的水温卡死按 30 秒判，而手动模式是把水稳在一个固定目标上的，
     * 读数 30 秒不变是常态（真机实测 F2：健康读数逐位不变 30–53 秒是常事）。现在水温窗口是 10 分钟。*/
    /* M13 手动制热、水温冻在 25°C：10 分钟内不判（制热照常），满 10 分钟进安全态。*/
    enter_manual();
    g_tcs.tc1_act = 25.0f; tick();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK);   /* 制热 */
    tick();
    CHECK(control_tec_dir(1) == TEC_DIR_HEAT && g_tcs.tec1_on == 1, "M13 precondition: manual heat on");
    for (int i = 0; i < 1160; i++) tick();                           /* 累计 580 秒 */
    CHECK(control_state() == CTRL_IDLE && (control_safety_latched() & SAFETY_BIT_STUCK) == 0 && g_tcs.tec1_on == 1,
          "M13 frozen water: no trip before 10 min (manual heat keeps running)");
    for (int i = 0; i < 60; i++) tick();                              /* 累计 610 秒 */
    CHECK(control_state() == CTRL_SAFE && (control_safety_latched() & SAFETY_BIT_STUCK) != 0,
          "M13 frozen water for 10 min + heat -> SAFE");
    CHECK(g_tcs.tec1_on == 0, "M13 TEC1 off");
    /* M14 手动制冷、水温冻住：30 秒不判（制冷能力不足时水会停在稳态上）。*/
    enter_manual();
    g_tcs.tc1_act = 25.0f; tick();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);   /* 制冷 */
    tick();
    CHECK(control_tec_dir(1) == TEC_DIR_COOL && g_tcs.tec1_on == 1, "M14 precondition: manual cool on");
    for (int i = 0; i < 400; i++) tick();                             /* 200 秒 */
    CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && g_tcs.tec1_on == 1,
          "M14 frozen water while cooling: no trip at 30 s (nor at 200 s)");
    /* M15 手动制热、水温冻在 42°C（已到目标附近）：30 秒不判。*/
    enter_manual();
    g_tcs.tc1_act = 42.0f; tick();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK);
    tick();
    CHECK(control_tec_dir(1) == TEC_DIR_HEAT && g_tcs.tec1_on == 1, "M15 precondition: manual heat on at 42.0");
    for (int i = 0; i < 400; i++) tick();
    CHECK(control_state() == CTRL_IDLE && control_safety_latched() == 0 && g_tcs.tec1_on == 1,
          "M15 frozen water near the heat target: no trip at 30 s (nor at 200 s)");

    /* ====== M16 快照的输出方向跟着"开关状态是否可信"走（S 线 i3，2026-11-26：P1-09 / X03-F-08 收口）======
     * 模块离线时 g_tcs.tecN_on 只是本端的命令意图：上一次的方向还在里面，但执行器实际在做什么
     * 无从得知。control_tec_dir() 这时必须回暂停（屏另据快照的 tec_known 位把这一路画成"未知"），
     * 不能回上一次的方向。*/
    enter_manual();
    (void)param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK);   /* 制热 */
    tick();
    CHECK(control_tec_dir(1) == TEC_DIR_HEAT && control_tec_known() == 3,
          "M16 precondition: manual heat, TEC state known");
    g_tcs.m207_online = 0;                                          /* 拔掉 M207（未布防，不进安全态）*/
    CHECK(control_tec_dir(1) == TEC_DIR_PAUSE,
          "M16 module offline: snapshot direction is PAUSE, not the last direction");
    CHECK(control_manual_dir(1) == TEC_DIR_HEAT,
          "M16 the applied direction itself is still remembered (only the snapshot answers pause)");
    g_tcs.m207_online = 1;
    CHECK(control_tec_dir(1) == TEC_DIR_HEAT, "M16 back online: the direction reads again");

    /* ====== M17（2026-12-10，用户要求）：手动制冷 / 制热的目标温度就是参数 0x0F / 0x10 ======
     * "调参数应该是要直接改变 M207 对应的参数""手动制冷 / 制热的目标分别为 1 度和 45 度"。
     * 两个参数写进 M207 的设定温度（TCADJTEMP）：TEC 启动时下发一次；TEC 运行中改了参数 → 当拍改写模块设定
     * （没受理就下一拍重试）。调参页第 2 页就是这两个；自动模式不用它们（冷源 / 热源仍是安全常量 15 / 45）。====== */
    enter_manual();
    {
        const param_desc_t *c = param_find(PARAM_ID_COOL_TGT), *h = param_find(PARAM_ID_HEAT_TGT);
        CHECK(c && h, "M17 cool_tgt / heat_tgt registered (0x0F / 0x10)");
        CHECK(c && c->min == 1.0f && c->max == 20.0f && param_get(PARAM_ID_COOL_TGT) == 1.0f,
              "M17 cool_tgt 1.0..20.0, default 1.0");
        CHECK(h && h->min == 30.0f && h->max == 45.0f && param_get(PARAM_ID_HEAT_TGT) == 45.0f,
              "M17 heat_tgt 30.0..45.0, default 45.0");
        CHECK(c && (c->flags & PF_RW) && (c->flags & PF_SCREEN) && (c->flags & PF_WEB) && (c->flags & PF_PERSIST)
              && h && (h->flags & PF_RW) && (h->flags & PF_SCREEN) && (h->flags & PF_WEB) && (h->flags & PF_PERSIST),
              "M17 both RW + SCREEN + WEB + PERSIST (tune page, web, survive power cycle)");
        /* 不带 PF_M207：模块侧效应的唯一入口是控制内核（每拍比对、会重申），不是 param_set 的一次性下发——
         * 带上就成了 2026-11-28 那个漏洞（写一次改了模块目标，控制侧不知道）*/
        CHECK(c && !(c->flags & PF_M207) && h && !(h->flags & PF_M207), "M17 neither carries PF_M207");
        /* 默认值表没有错位：加这两行时漏了 s_defaults 的两项，后面所有参数的默认值整体错了一位（本次抓到）*/
        CHECK(param_get(0x100) == 0.4f && param_get(0x10D) == 8.0f,
              "M17 defaults after the new rows are still aligned (0x100 = 0.4, 0x10D = 8.0)");
        CHECK(param_get(PARAM_ID_BODY_HOT) == 37.5f && param_get(PARAM_ID_ZONE1_TGT) == 36.5f,
              "M17 defaults before the new rows are still aligned");

        /* 暂停中改目标：不动模块（没有方向可写）*/
        CHECK(param_set(PARAM_ID_COOL_TGT, 8.0f, PARAM_SRC_LINK) == 0, "M17 cool_tgt set to 8.0");
        CHECK(param_set(PARAM_ID_HEAT_TGT, 40.0f, PARAM_SRC_LINK) == 0, "M17 heat_tgt set to 40.0");
        log_reset();
        (void)param_set(PARAM_ID_COOL_TGT, 8.0f, PARAM_SRC_LINK);
        tick();
        CHECK(g_n == 0, "M17 changing the targets while paused does not touch the module");
        /* 启动制冷：模块设定 = cool_tgt */
        log_reset();
        (void)param_set(PARAM_ID_TEC1_MANUAL, 1.0f, PARAM_SRC_LINK);
        tick();
        CHECK(has_temp(1, 8.0f) && has_sw(1, 1) && count_kind('T') == 1, "M17 start cool: module target = cool_tgt");
        CHECK(control_manual_target(1) == 8.0f, "M17 applied target = 8.0");
        /* 运行中调参：当拍改写模块设定，只写设定、不碰开关 */
        log_reset();
        (void)param_set(PARAM_ID_COOL_TGT, 6.0f, PARAM_SRC_LINK);
        tick100();
        CHECK(has_temp(1, 6.0f) && count_kind('T') == 1 && count_kind('S') == 0,
              "M17 retarget while cooling: one TCADJTEMP write, no TCSW");
        CHECK(control_manual_target(1) == 6.0f && g_tcs.tec1_on == 1, "M17 applied target follows, channel keeps running");
        log_reset();
        tick(); tick();
        CHECK(g_n == 0, "M17 no re-send while the target is unchanged");
        /* 没受理（离线 / 忙）：下一拍重试，期间"已下发"的值不变 */
        log_reset();
        (void)param_set(PARAM_ID_COOL_TGT, 5.0f, PARAM_SRC_LINK);
        temp_fail = -2;
        tick100();
        CHECK(has_temp(1, 5.0f) && control_manual_target(1) == 6.0f, "M17 a rejected retarget keeps the old applied target");
        tick100();
        CHECK(count_kind('T') == 2, "M17 a rejected retarget is retried on the next tick");
        temp_fail = 0;
        tick100();
        CHECK(control_manual_target(1) == 5.0f && count_kind('T') == 3, "M17 accepted once the module takes it");
        /* 改的是另一个方向的参数：不碰正在制冷的这一路 */
        log_reset();
        (void)param_set(PARAM_ID_HEAT_TGT, 38.0f, PARAM_SRC_LINK);
        tick100(); tick100();
        CHECK(count_kind('T') == 0 && control_manual_target(1) == 5.0f, "M17 heat_tgt does not touch a cooling channel");
        /* 这一路改成制热：用 heat_tgt */
        log_reset();
        (void)param_set(PARAM_ID_TEC1_MANUAL, 2.0f, PARAM_SRC_LINK);
        tick();
        CHECK(has_temp(1, 38.0f) && has_sw(1, 1) && count_kind('T') == 1, "M17 direction change: module target = heat_tgt");
        CHECK(control_manual_target(1) == 38.0f, "M17 applied target = heat_tgt");
        (void)param_set(PARAM_ID_TEC1_MANUAL, 0.0f, PARAM_SRC_LINK);
        tick();
        /* 越界钳制：制冷目标最高 20、制热目标最低 30——"制冷目标低于水温、制热目标高于水温"不会被调反 */
        CHECK(param_set(PARAM_ID_COOL_TGT, 25.0f, PARAM_SRC_LINK) == 1 && param_get(PARAM_ID_COOL_TGT) == 20.0f,
              "M17 cool_tgt clamps to 20.0");
        CHECK(param_set(PARAM_ID_HEAT_TGT, 20.0f, PARAM_SRC_LINK) == 1 && param_get(PARAM_ID_HEAT_TGT) == 30.0f,
              "M17 heat_tgt clamps to 30.0");
        /* 自动模式不受这两个参数影响（冷源 / 热源仍是安全常量）*/
        (void)param_set(PARAM_ID_COOL_TGT, 8.0f, PARAM_SRC_LINK);
        (void)param_set(PARAM_ID_HEAT_TGT, 40.0f, PARAM_SRC_LINK);
        g_tcs.body_sensor_ok = 1;
        set_armed(1);
        (void)param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB);
        zone_demand(1, 0);
        log_reset();
        tick(); tick();
        CHECK(control_state() == CTRL_COOL && has_temp(1, TEC_COOL_TARGET_C),
              "M17 auto mode still uses the safety constant 15.0, not cool_tgt");
        zone_demand(0, 1);
        log_reset();
        tick(); tick();
        CHECK(control_state() == CTRL_HEAT && has_temp(2, TEC_HEAT_TARGET_C),
              "M17 auto mode heat still uses 45.0");
    }

    /* ====== M18（2026-12-10，用户要求）：急停后风扇先按安全侧开，用户可以手动关；泵同理 ======
     * "进入急停后风扇自动开启，但是我可以通过开关主页的按钮来关掉风扇，泵也要能够在手动页面中手动开关"。
     * 进入沿按安全侧（风扇开、两泵开）；之后用户的设定在锁存期间的重申下留得住，解除后带出去；
     * 再来一次急停，新的进入沿重新按安全侧开（上一次的手动设定不带过来）。TEC 的四条命令在安全态仍然被拒。====== */
    enter_manual();
    tcs_emergency_stop_src(PARAM_SRC_TOUCH);
    CHECK(g_tcs.fan_on == 1 && g_tcs.pump1_on == 1 && g_tcs.pump2_on == 1, "M18 estop: fan on, both pumps on");
    CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_TOUCH) == 0 && g_tcs.fan_on == 0,
          "M18 the user turns the fan off in SAFE");
    CHECK(control_apply_cmd_src(TCS_CMD_P1_OFF, PARAM_SRC_TOUCH) == 0
          && control_apply_cmd_src(TCS_CMD_P2_OFF, PARAM_SRC_TOUCH) == 0, "M18 the user turns both pumps off in SAFE");
    for (int i = 0; i < 8; i++) tick100();            /* 800ms：越过一次 500ms 重申 */
    CHECK(g_tcs.fan_on == 0 && g_tcs.pump1_on == 0 && g_tcs.pump2_on == 0,
          "M18 the SAFE re-assert keeps the user's choices");
    /* "回自动"= 交还给规则：安全态的规则就是强制运行——用户关掉的泵一回自动就重新被强制开 */
    CHECK(control_apply_cmd_src(TCS_CMD_P1_AUTO, PARAM_SRC_TOUCH) == 0, "M18 (setup) pump1 back to AUTO in SAFE");
    tick100();
    CHECK(g_tcs.pump1_on == 1 && g_tcs.pump2_on == 0,
          "M18 AUTO in SAFE hands pump1 back to the rule (forced on); pump2, still set to off, stays off");
    CHECK(control_apply_cmd_src(TCS_CMD_P1_OFF, PARAM_SRC_TOUCH) == 0, "M18 (setup) pump1 off again");
    tick100();
    CHECK(g_tcs.pump1_on == 0 && g_tcs.pump2_on == 0, "M18 (setup) both pumps off again");
    CHECK(control_apply_cmd_src(TCS_CMD_TEC1_ON, PARAM_SRC_TOUCH) == -2
          && control_apply_cmd_src(TCS_CMD_TEC2_ON, PARAM_SRC_TOUCH) == -2,
          "M18 TEC commands are still refused in SAFE (safety red line)");
    release_estop_unarmed();
    CHECK(control_state() == CTRL_IDLE && g_tcs.fan_on == 0, "M18 after ack: fan stays off (the user's choice)");
    CHECK(g_tcs.pump1_on == 0 && g_tcs.pump2_on == 0, "M18 after ack: pumps stay off (the user's setting)");
    /* 新的一次急停：进入沿重新按安全侧开 */
    tcs_emergency_stop_src(PARAM_SRC_TOUCH);
    CHECK(g_tcs.fan_on == 1 && g_tcs.pump1_on == 1 && g_tcs.pump2_on == 1,
          "M18 a fresh estop turns the fan and pumps on again");
    /* 用户只关风扇、泵没动：重申只保留风扇的选择，泵照旧强制运行 */
    CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_TOUCH) == 0 && g_tcs.fan_on == 0,
          "M18 (setup) fan off, pumps untouched");
    for (int i = 0; i < 8; i++) tick100();
    CHECK(g_tcs.fan_on == 0 && g_tcs.pump1_on == 1 && g_tcs.pump2_on == 1,
          "M18 pumps the user did not touch stay forced on");
    /* 用户在安全态里把风扇打开（急停前它是关的）：解除后以用户最后的为准——开着 */
    CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_TOUCH) == 0 && g_tcs.fan_on == 1,
          "M18 (setup) the user turned the fan back on in SAFE");
    release_estop_unarmed();
    CHECK(control_state() == CTRL_IDLE && g_tcs.fan_on == 1,
          "M18 after ack: the fan stays on (the user turned it on in SAFE; before the estop it was off)");
    /* 急停前用户已经把风扇手动关了：进入沿照样先把风扇打开（"进入急停后风扇自动开启"）*/
    release_estop_unarmed();
    control_manual_fan(0);
    CHECK(g_tcs.fan_on == 0, "M18 (setup) fan off before the estop");
    tcs_emergency_stop_src(PARAM_SRC_TOUCH);
    CHECK(g_tcs.fan_on == 1, "M18 the estop opens the fan even if the user had it off before");
    release_estop_unarmed();
    CHECK(g_tcs.fan_on == 0, "M18 ...and after the ack it is back to the pre-estop state (off)");
    /* 自动模式下风扇切换仍被拒（风扇是自动输出的一部分），M07b 已覆盖；这里只确认放行没有扩到自动模式 */
    g_tcs.body_sensor_ok = 1;
    set_armed(1);
    (void)param_set(PARAM_ID_MODE, 1.0f, PARAM_SRC_WEB);
    tick(); tick();
    CHECK(control_apply_cmd_src(TCS_CMD_FAN_TOGGLE, PARAM_SRC_TOUCH) == -2, "M18 auto mode: fan toggle still refused");

    printf("test_control_manual: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
