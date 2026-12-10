/**
 * pump_policy.h — 水泵控制策略（纯 C，零 IDF 依赖；PC 单测直接编译）
 *
 * 每通道独立三态：AUTO(0) / FORCE_ON(1) / FORCE_OFF(2)。
 * 优先级：SAFE/急停 > FORCE_ON > FORCE_OFF > AUTO。
 * AUTO：TEC 开 → 泵开；TEC 关 → 继续 30s（延停）后关。
 * 延停只从"TEC 由开变关"的那一步起算，计真实时间（强开 / 强关 / 安全态期间照走）——没有 TEC 工作过
 * 就不延停：安全态强制开之后、或手动"开"切回"自动"，TEC 没在转、也不在延停窗内 → 立即停
 * （用户 2026-12-10：急停恢复后泵不该自己开着，没有 TEC 在工作泵就不该开）。
 * FORCE_OFF 且对应 TEC 在运行 → warn=1（只告警，不拦 TEC——用户 2026-12-07 裁决）。
 */
#ifndef TCS_PUMP_POLICY_H
#define TCS_PUMP_POLICY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUMP_MODE_AUTO  0u
#define PUMP_MODE_ON    1u
#define PUMP_MODE_OFF   2u

#define PUMP_RUNON_MS   30000u   /* TEC 关后水泵延停（余热/余冷循环）*/

typedef struct {
    uint8_t  mode;           /* PUMP_MODE_* */
    uint8_t  out;            /* 上一次策略输出 0/1 */
    uint8_t  warn;           /* FORCE_OFF 且 TEC 运行 */
    uint8_t  lag_active;     /* 延停计时中（TEC 由开变关起 30s；与模式无关，照走）*/
    uint32_t lag_since_ms;   /* 延停起点（lag_active=1 有效）*/
    uint8_t  tec_prev;       /* 上一步收到的 tec_on：只在它 1→0 的那一步起算延停 */
} pump_ch_t;

void    pump_ch_init(pump_ch_t *p);
void    pump_ch_set_mode(pump_ch_t *p, uint8_t mode);
/* 每拍调用；返回本拍应输出的 0/1，并更新 p->warn / 延停计时。 */
uint8_t pump_ch_step(pump_ch_t *p, uint32_t now_ms,
                     uint8_t tec_on, uint8_t safety_on);

#ifdef __cplusplus
}
#endif
#endif /* TCS_PUMP_POLICY_H */
