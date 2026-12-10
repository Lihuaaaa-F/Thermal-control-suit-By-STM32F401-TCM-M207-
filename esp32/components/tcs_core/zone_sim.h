/**
 * zone_sim.h — 分区体温（模拟值）与分区阀（模拟的开关）的纯逻辑（WP-ZONE，2026-12-10，老师新要求）
 *
 * 四个分区：腋下 / 前胸 / 后背 / 手臂。每区一个模拟体温、一个目标温度（参数 0x0B..0x0E）、
 * 两个阀：冷阀（接冷源那一路的泵 = 泵1 / TEC1）与热阀（接热源那一路的泵 = 泵2 / TEC2）。
 * 自动模式每 CTRL_EVAL_MS（500ms）判一次：
 *   某区 实际 > 目标 + 1.5°C → 该区冷阀开、热阀关；
 *   某区 实际 < 目标 − 1.0°C → 该区热阀开、冷阀关；
 *   中间保持（两个阀都不动）。
 * 规则摆完阀后再过一道"两路同向"（zone_sim_phase，用户 2026-12-10："自动模式两个 TEC 只能一起加热或制冷，
 * 不能一正一反"）：冷阀有开着的 → 制冷相位（热阀全关），否则热阀有开着的 → 制热相位，都没有 → 待机。
 * 制冷相位两路 TEC 都制冷 15.0、制热相位两路都制热 45.0；两路永不一冷一热（接线在 control.c）。
 *
 * 模拟体温只放内存：上电一律 36.5°C，范围 30.0..42.0，步长 0.1°C。阀也只放内存：上电全关。
 * 阀是模拟的开关，没有实物；它只会经"泵自动 = TEC 在转 或 该路有阀开"让泵真的转。
 * 手动模式下阀只由手动页点（0x15 的 28..35）；切到自动后由上面的规则接管。
 * 急停 / 超温的安全态阀全关（control.c 的 safe_outputs 调 zone_sim_valves_close）。
 *
 * 全是 static inline 的纯逻辑（与 protocol/tcs_proto.h 同一种做法）：只碰调用者给的结构体，零 HAL、
 * 零 FreeRTOS——凡是编了 control.c 的构建都自动带上这一份，主机单测 / 变异脚本不用改源文件清单
 * （esp32/tests/test_zone_sim.c 直接只编它）。跨任务的加锁与"谁在什么时候调"都在 control.c。
 * 体温用整数十分之一度：判定是精确比较，不依赖浮点相等；对外（快照 / 网页）再换算成 float。
 */
#ifndef TCS_ZONE_SIM_H
#define TCS_ZONE_SIM_H

#include <math.h>          /* lroundf：参数值 → 十分之一度 */
#include <stdint.h>
#include "tcs_proto.h"     /* tcs_valve_get / tcs_valve_set / tcs_valve_any：阀字节的位定义（协议唯一源）*/

#ifdef __cplusplus
extern "C" {
#endif

#define ZONE_N            4
#define ZONE_T_DEFAULT    365     /* 上电值 36.5°C（十分之一度）*/
#define ZONE_T_MIN        300     /* 30.0°C */
#define ZONE_T_MAX        420     /* 42.0°C */
#define ZONE_TENTHS       10      /* 1°C = 10 个单位 */
#define ZONE_T_STEP       1       /* 加减键一步 = 0.1°C = 1 个单位 */
#define ZONE_HOT_DT       15      /* 实际 > 目标 + 1.5°C → 冷阀开、热阀关 */
#define ZONE_COLD_DT      10      /* 实际 < 目标 − 1.0°C → 热阀开、冷阀关 */
#define ZONE_PUMP_COLD    1       /* 冷源那一路：泵1 / TEC1（阀字节 bit0-3）*/
#define ZONE_PUMP_HOT     2       /* 热源那一路：泵2 / TEC2（阀字节 bit4-7）*/
/* 自动模式的相位（两路 TEC 同向）：与 zone_sim_auto 返回值的位同值，便于对照 */
#define ZONE_PHASE_IDLE   0u      /* 没有阀开着：两路 TEC 都关 */
#define ZONE_PHASE_COOL   1u      /* 制冷相位：只有冷阀可能开着，两路 TEC 都制冷 */
#define ZONE_PHASE_HEAT   2u      /* 制热相位：只有热阀可能开着，两路 TEC 都制热 */

typedef struct {
    uint16_t t[ZONE_N];        /* 分区 0..3 的模拟体温，十分之一度，恒在 ZONE_T_MIN..ZONE_T_MAX */
    uint8_t  valve;            /* bit0-3 = 泵1 的分区 0..3 阀；bit4-7 = 泵2；1 = 开（同 0x20.valve）*/
} zone_sim_t;

/* 一致的读出副本：快照 / 网页 / 控制台经 control_zone_view() 一次取走，不逐个字段裸读 */
typedef struct {
    float    temp_c[ZONE_N];   /* 分区 0..3 的体温，°C */
    uint8_t  valve;            /* 同 zone_sim_t.valve */
    uint8_t  zflags;           /* 同 0x20.zflags（现在恒 TCS_ZFLAG_SIM）*/
} zone_view_t;

static inline int zone_pump_ok(int pump)
{
    return pump == ZONE_PUMP_COLD || pump == ZONE_PUMP_HOT;
}

static inline int zone_idx_ok(int zone)
{
    return zone >= 0 && zone < ZONE_N;
}

/* 四区 36.5°C，阀全关 */
static inline void zone_sim_init(zone_sim_t *z)
{
    int i;
    if (!z) return;
    for (i = 0; i < ZONE_N; i++) z->t[i] = ZONE_T_DEFAULT;
    z->valve = 0;
}

/* 四区回默认 36.5°C（阀不动）*/
static inline void zone_sim_reset(zone_sim_t *z)
{
    int i;
    if (!z) return;
    for (i = 0; i < ZONE_N; i++) z->t[i] = ZONE_T_DEFAULT;
}

/* 分区 zone（0..3）的模拟体温加 / 减 0.1°C（up = 0 减、1 加）。
 * 返回 0 = 改了；1 = 已经在范围端点，值没再变（屏端 / 网页按 CLAMP 回）；-1 = 分区或方向非法。*/
static inline int zone_sim_step(zone_sim_t *z, int zone, int up)
{
    int t;
    if (!z || !zone_idx_ok(zone) || (up != 0 && up != 1)) return -1;
    t = (int)z->t[zone] + (up ? ZONE_T_STEP : -ZONE_T_STEP);
    if (t < ZONE_T_MIN) t = ZONE_T_MIN;
    if (t > ZONE_T_MAX) t = ZONE_T_MAX;
    if ((uint16_t)t == z->t[zone]) return 1;            /* 已在端点：值没再变 */
    z->t[zone] = (uint16_t)t;
    return 0;
}

static inline uint8_t zone_sim_valve_get(const zone_sim_t *z, int pump, int zone)
{
    if (!z || !zone_pump_ok(pump) || !zone_idx_ok(zone)) return 0;
    return tcs_valve_get(z->valve, pump, zone);
}

/* 把某一路泵某个分区的阀切换（开 ↔ 关）。返回 0 = 切了；-1 = 参数非法（结构体不动）。*/
static inline int zone_sim_valve_toggle(zone_sim_t *z, int pump, int zone)
{
    if (!z || !zone_pump_ok(pump) || !zone_idx_ok(zone)) return -1;
    z->valve = tcs_valve_set(z->valve, pump, zone,
                             (uint8_t)(tcs_valve_get(z->valve, pump, zone) ? 0u : 1u));
    return 0;
}

/* 全关（安全态）*/
static inline void zone_sim_valves_close(zone_sim_t *z)
{
    if (z) z->valve = 0;
}

/* 该路泵（1 / 2）至少有一个阀开着：0 / 1。泵非法回 0。*/
static inline uint8_t zone_sim_any(const zone_sim_t *z, int pump)
{
    if (!z || !zone_pump_ok(pump)) return 0;
    return (uint8_t)(tcs_valve_any(z->valve, pump) ? 1u : 0u);
}

/* 自动规则：按 target（分区 0..3 的目标，十分之一度）把阀摆成规则要的样子。
 * 目标先夹到 ZONE_T_MIN..ZONE_T_MAX（参数表的范围本来就是 31.0..40.0，这里只是防御）。
 * 返回值：bit0 = 有区要冷，bit1 = 有区要热（= 规则摆完后两路各自的"有阀开"）；
 * z 或 target 为空时什么都不做、回 0。*/
static inline uint8_t zone_sim_auto(zone_sim_t *z, const int16_t target[ZONE_N])
{
    int i;
    int16_t tgt;
    uint8_t v;
    uint8_t want = 0;
    if (!z || !target) return 0;
    v = z->valve;
    for (i = 0; i < ZONE_N; i++) {
        tgt = target[i];
        if (tgt < ZONE_T_MIN) tgt = ZONE_T_MIN;
        if (tgt > ZONE_T_MAX) tgt = ZONE_T_MAX;
        if ((int)z->t[i] > (int)tgt + ZONE_HOT_DT) {
            /* 太热：该区冷阀开、热阀关 */
            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 1);
            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 0);
        } else if ((int)z->t[i] < (int)tgt - ZONE_COLD_DT) {
            /* 太冷：该区热阀开、冷阀关 */
            v = tcs_valve_set(v, ZONE_PUMP_HOT, i, 1);
            v = tcs_valve_set(v, ZONE_PUMP_COLD, i, 0);
        }
        /* 中间：保持——两个阀都不动 */
    }
    z->valve = v;
    if (tcs_valve_any(v, ZONE_PUMP_COLD)) want |= 1u;
    if (tcs_valve_any(v, ZONE_PUMP_HOT))  want |= 2u;
    return want;
}

/* 两路 TEC 同向（用户 2026-12-10："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）。
 * 在 zone_sim_auto 之后调，按摆完的阀定这一拍的相位，并把阀收成同一个方向：
 *   冷阀有开着的 → 热阀全关，回 ZONE_PHASE_COOL；
 *   否则热阀有开着的 → 回 ZONE_PHASE_HEAT（这时冷阀一定都关着）；
 *   都没有 → ZONE_PHASE_IDLE（阀不动）。
 * 冷热都要时制冷优先：过热比过冷危险，要热的区等冷阀都关了再轮到。只碰 z->valve。z 为空回待机。*/
static inline uint8_t zone_sim_phase(zone_sim_t *z)
{
    if (!z) return ZONE_PHASE_IDLE;
    if (tcs_valve_any(z->valve, ZONE_PUMP_COLD)) {
        z->valve = (uint8_t)(z->valve & 0x0Fu);   /* 制冷相位：热阀（bit4-7）全关 */
        return ZONE_PHASE_COOL;
    }
    if (tcs_valve_any(z->valve, ZONE_PUMP_HOT)) return ZONE_PHASE_HEAT;
    return ZONE_PHASE_IDLE;
}

/* 参数表里的目标温度（°C）→ 十分之一度并夹到范围内（四舍五入；NaN 当 0，夹成下限）*/
static inline int16_t zone_target_tenths(float target_c)
{
    long t;
    if (!(target_c == target_c)) target_c = 0.0f;
    t = lroundf(target_c * (float)ZONE_TENTHS);
    if (t < ZONE_T_MIN) t = ZONE_T_MIN;
    if (t > ZONE_T_MAX) t = ZONE_T_MAX;
    return (int16_t)t;
}

/* 分区体温 → °C（给快照 / 网页；恰好一位小数）*/
static inline float zone_temp_c(uint16_t t_tenths)
{
    return (float)t_tenths / (float)ZONE_TENTHS;
}

/* 快照末尾的分区标志字节：现在恒为"体温是模拟值"（TCS_ZFLAG_SIM）*/
static inline uint8_t zone_sim_flags(void)
{
    return (uint8_t)TCS_ZFLAG_SIM;
}

#ifdef __cplusplus
}
#endif
#endif /* TCS_ZONE_SIM_H */
