/**
 * pump_policy.c — 水泵控制策略实现（纯 C；见头文件优先级表）
 */
#include "pump_policy.h"

void pump_ch_init(pump_ch_t *p)
{
    if (!p) return;
    p->mode = PUMP_MODE_AUTO;
    p->out = 0;
    p->warn = 0;
    p->lag_active = 0;
    p->lag_since_ms = 0;
}

void pump_ch_set_mode(pump_ch_t *p, uint8_t mode)
{
    if (!p) return;
    if (mode > PUMP_MODE_OFF) mode = PUMP_MODE_AUTO;
    if (p->mode == mode) return;
    p->mode = mode;
    /* 进入 AUTO 时不改 out：若上一拍泵在转且 TEC 已关，step 会自动起算延停。*/
    p->warn = 0;
}

uint8_t pump_ch_step(pump_ch_t *p, uint32_t now_ms,
                     uint8_t tec_on, uint8_t safety_on)
{
    uint8_t out;

    if (!p) return 0;
    p->warn = 0;

    if (safety_on) {
        /* 安全态优先级最高：两泵强制运行，手动模式不生效。*/
        p->lag_active = 0;
        p->lag_since_ms = 0;
        out = 1;
    } else if (p->mode == PUMP_MODE_ON) {
        p->lag_active = 0;
        p->lag_since_ms = 0;
        out = 1;
    } else if (p->mode == PUMP_MODE_OFF) {
        p->lag_active = 0;
        p->lag_since_ms = 0;
        out = 0;
        p->warn = tec_on ? 1u : 0u;     /* 强关但 TEC 还在跑：只告警 */
    } else {                             /* AUTO */
        if (tec_on) {
            p->lag_active = 0;
            p->lag_since_ms = 0;
            out = 1;
        } else if (p->out) {
            /* TEC 刚关（或手动从 ON 切回 AUTO）：起算 30s 延停。*/
            if (!p->lag_active) {
                p->lag_active = 1;
                p->lag_since_ms = now_ms;
            }
            if ((uint32_t)(now_ms - p->lag_since_ms) < PUMP_RUNON_MS) {
                out = 1;
            } else {
                p->lag_active = 0;
                p->lag_since_ms = 0;
                out = 0;
            }
        } else {
            p->lag_active = 0;
            p->lag_since_ms = 0;
            out = 0;
        }
    }

    p->out = out;
    return out;
}
