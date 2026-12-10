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
    p->tec_prev = 0;
}

void pump_ch_set_mode(pump_ch_t *p, uint8_t mode)
{
    if (!p) return;
    if (mode > PUMP_MODE_OFF) mode = PUMP_MODE_AUTO;
    if (p->mode == mode) return;
    p->mode = mode;
    /* 进入 AUTO 时不改 out：下一步按规则重新定（TEC 没在转、也不在延停窗内 → 停）。*/
    p->warn = 0;
}

uint8_t pump_ch_step(pump_ch_t *p, uint32_t now_ms,
                     uint8_t tec_on, uint8_t safety_on)
{
    uint8_t out;

    if (!p) return 0;
    p->warn = 0;
    tec_on = tec_on ? 1u : 0u;

    /* 延停窗 = TEC 由开变关的那一步起 PUMP_RUNON_MS，计真实时间，与当前模式 / 安全态无关：
     * 安全态强制开、手动强开、强关的这段时间都算在窗内。TEC 再开 → 窗作废。
     * 2026-12-10（用户：急停恢复后泵不该自己开着——没有 TEC 在工作泵就不该开）：原来只看"上一拍泵在转
     * 而这一拍 TEC 没开"就起算，安全态强制开之后、手动"开"切回"自动"都会被当成"TEC 刚关"，再转 30s。*/
    if (tec_on) {
        p->lag_active = 0;
        p->lag_since_ms = 0;
    } else if (p->tec_prev) {
        p->lag_active = 1;
        p->lag_since_ms = now_ms;
    } else if (p->lag_active && (uint32_t)(now_ms - p->lag_since_ms) >= PUMP_RUNON_MS) {
        p->lag_active = 0;
        p->lag_since_ms = 0;
    }
    p->tec_prev = tec_on;

    if (safety_on) {
        /* 安全态优先级最高：两泵强制运行，手动模式不生效。*/
        out = 1;
    } else if (p->mode == PUMP_MODE_ON) {
        out = 1;
    } else if (p->mode == PUMP_MODE_OFF) {
        out = 0;
        p->warn = tec_on ? 1u : 0u;     /* 强关但 TEC 还在跑：只告警 */
    } else {                             /* AUTO */
        out = (uint8_t)(tec_on || p->lag_active);
    }

    p->out = out;
    return out;
}
