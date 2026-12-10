/**
 * control_manual.c — 手动模式两路 TEC 输出映射（m1"模式"页）。设计见 control_manual.h。
 */
#include "control_manual.h"
#include "param_registry.h"
#include "control.h"          /* TEC_COOL_TARGET_C / TEC_HEAT_TARGET_C：参数取不到时的兜底 */

static control_manual_ops_t s_ops;
static uint8_t s_applied[2];       /* 已下发的方向；下标 0 = TEC1，1 = TEC2 */
static float   s_applied_tgt[2];   /* 已下发的目标温度：模块设定温度（TCADJTEMP）里现在是这个值 */
static uint8_t s_fan_active_prev;  /* 上一拍有没有 TEC 在运行：用来认出启动沿 / 停止沿 */
static uint8_t s_fan_link_on;      /* 1 = 联动在启动沿把风扇打开了，且用户此后没动过 */
static uint8_t s_fan_user;         /* 联动打开之前用户的风扇选择（停止沿复原用）*/

static uint16_t pid_of(uint8_t idx)
{
    return idx ? PARAM_ID_TEC2_MANUAL : PARAM_ID_TEC1_MANUAL;
}

static uint8_t tec_on(uint8_t idx)
{
    return idx ? (uint8_t)(g_tcs.tec2_on ? 1u : 0u) : (uint8_t)(g_tcs.tec1_on ? 1u : 0u);
}

/* 2026-12-10（用户要求）：手动制冷 / 制热的目标温度就是参数表里的两个参数（0x0F / 0x10）——它们写进
 * M207 的设定温度（TCADJTEMP），模块自己的 PID 按它控温。调参页改这两个参数：
 *   TEC 正在朝这个方向运行 → 下一拍把新值直接写进模块（control_manual_poll 里的"运行中调参"）；
 *   暂停中 → 下次启动时写入。
 * 自动模式不用这两个：冷源 / 热源仍是 control.h 的安全常量。
 * 参数取不到（表里没有这一行时 param_get 回 0；两个范围都不含 0）→ 退回安全常量。*/
static float target_of(uint8_t dir)
{
    float v;
    if (dir == TEC_DIR_COOL) {
        v = param_get(PARAM_ID_COOL_TGT);
        return (v > 0.0f) ? v : TEC_COOL_TARGET_C;
    }
    if (dir == TEC_DIR_HEAT) {
        v = param_get(PARAM_ID_HEAT_TGT);
        return (v > 0.0f) ? v : TEC_HEAT_TARGET_C;
    }
    return 0.0f;
}

void control_manual_init(const control_manual_ops_t *ops)
{
    if (ops) s_ops = *ops;
    s_applied[0] = TEC_DIR_PAUSE;
    s_applied[1] = TEC_DIR_PAUSE;
    s_applied_tgt[0] = s_applied_tgt[1] = 0.0f;
    s_fan_active_prev = 0;
    s_fan_link_on = 0;
    s_fan_user = 0;
}

/* 风扇联动（2026-12-10 改，用户要求：手动模式下所有情况都能手动控制）：
 *   启动沿（从没有 TEC 运行到有）→ 风扇要是关着的就打开，这是散热侧的安全动作；记下用户原来是关的。
 *   之后不再每拍重申——用户在 TEC 运行中把风扇关了就以用户为准（原先每拍拉回，屏上表现为"点了没反应"）。
 *   停止沿（两路都停）→ 风扇是联动开的、且用户期间没动过，才复原成联动之前用户的选择；用户动过就保持。*/
static void fan_link(void)
{
    uint8_t active = (uint8_t)((s_applied[0] != TEC_DIR_PAUSE) || (s_applied[1] != TEC_DIR_PAUSE));
    if (active && !s_fan_active_prev) {
        if (!g_tcs.fan_on) {
            s_fan_user = 0;                 /* 联动之前风扇是关的（否则走不到这里）*/
            if (s_ops.fan_set) s_ops.fan_set(1);
            s_fan_link_on = 1;
        } else {
            s_fan_link_on = 0;              /* 风扇本来就是开的：是用户的，停止时不替他关 */
        }
    } else if (!active && s_fan_active_prev) {
        if (s_fan_link_on && s_ops.fan_set) s_ops.fan_set(s_fan_user);
        s_fan_link_on = 0;
    }
    s_fan_active_prev = active;
}

void control_manual_poll(void)
{
    for (uint8_t i = 0; i < 2u; i++) {
        uint8_t req = (uint8_t)param_get(pid_of(i));
        if (req > TEC_DIR_HEAT) req = TEC_DIR_PAUSE;      /* 防御：表里只会有 0..2 */
        if (req != s_applied[i]) {
            /* 只在参数变化时下发：先设目标再开（与自动状态机同一顺序）；暂停只发关。
             * 2026-11-28：目标没被模块受理就不开（离线 / 排队满 / 被拒）。原先 (void) 丢掉返回值，
             * 目标没写进去也照样 TCSW=1；方向切换时模块还带着旧目标通电。
             * 失败时先把本通道关掉（fail-safe），s_applied 保持暂停 → 下一拍重试。*/
            if (req != TEC_DIR_PAUSE) {
                float tgt = target_of(req);
                int tr = -1;
                if (s_ops.tec_temp) tr = s_ops.tec_temp((uint8_t)(i + 1u), tgt);
                if (tr != 0) {
                    /* 目标没受理：本通道发关（不能只看 s_applied——通道可能是自动模式/外部命令
                     * 开着的，此刻正带着旧目标运行）。只在"命令意图还是开"时发一次，避免每拍
                     * 灌一条 TCSW=0。s_applied 置回暂停 → 下一拍重试目标。*/
                    if (tec_on(i) && s_ops.tec_sw) s_ops.tec_sw((uint8_t)(i + 1u), 0);
                    s_applied[i] = TEC_DIR_PAUSE;
                    continue;
                }
                s_applied_tgt[i] = tgt;
                if (s_ops.tec_sw) s_ops.tec_sw((uint8_t)(i + 1u), 1);
            } else {
                if (s_ops.tec_sw) s_ops.tec_sw((uint8_t)(i + 1u), 0);
            }
            s_applied[i] = req;
            continue;
        }
        /* 运行中调参（2026-12-10，用户要求"调参数应该直接改变 M207 对应的参数"）：这一路正按某个方向
         * 运行，目标温度参数变了 → 当拍把新值写进模块的设定温度。没受理（离线 / 忙）就下一拍再试，
         * 期间模块仍按旧目标控温——方向没变，不算"带着错的目标通电"。*/
        if (s_applied[i] != TEC_DIR_PAUSE) {
            float want = target_of(s_applied[i]);
            if (want != s_applied_tgt[i]) {
                if (!s_ops.tec_temp || s_ops.tec_temp((uint8_t)(i + 1u), want) == 0)
                    s_applied_tgt[i] = want;
            }
        }
        /* 已下发"开"，模块回读却是关（模块被断电重启后复联重同步、网页 / 台架把它关了）：
         * 不自动重开——把参数也置回暂停，屏上如实显示暂停；用户重新点才会再输出。*/
        if (s_applied[i] != TEC_DIR_PAUSE && !tec_on(i)) {
            if (param_get(pid_of(i)) != 0.0f)
                (void)param_set(pid_of(i), 0.0f, PARAM_SRC_KERNEL);
            s_applied[i] = TEC_DIR_PAUSE;
        }
    }
    fan_link();
}

void control_manual_reset(int restore_fan)
{
    for (uint8_t i = 0; i < 2u; i++) {
        if (s_applied[i] != TEC_DIR_PAUSE && s_ops.tec_sw) s_ops.tec_sw((uint8_t)(i + 1u), 0);
        s_applied[i] = TEC_DIR_PAUSE;
        s_applied_tgt[i] = 0.0f;
        if (param_get(pid_of(i)) != 0.0f)
            (void)param_set(pid_of(i), 0.0f, PARAM_SRC_KERNEL);
    }
    /* 联动记号清掉。只有"切到自动"（restore_fan = 1）且风扇是联动开的，才复原成用户原来的选择——
     * 自动状态机会从下一拍起自己定风扇。安全态（restore_fan = 0）不碰风扇。*/
    if (s_fan_link_on && restore_fan && s_ops.fan_set) s_ops.fan_set(s_fan_user);
    s_fan_link_on = 0;
    s_fan_active_prev = 0;
}

int control_manual_check(int manual_mode, int in_safe, int latched)
{
    if (!manual_mode) return PARAM_REJECT_NOT_MANUAL;
    if (in_safe || latched) return PARAM_REJECT_SAFE;
    return 0;
}

uint8_t control_manual_dir(uint8_t ch)
{
    return (ch == 1u || ch == 2u) ? s_applied[ch - 1u] : TEC_DIR_PAUSE;
}

uint8_t control_manual_fan_pref(void)
{
    /* 风扇是联动开的、用户没动过 → 用户的选择是联动之前那个；否则当前状态就是用户的选择 */
    if (s_fan_link_on) return s_fan_user;
    return (uint8_t)(g_tcs.fan_on ? 1u : 0u);
}

void control_manual_fan_touched(void)
{
    s_fan_link_on = 0;              /* 用户动过：停止沿不再替他复原 */
}

float control_manual_target(uint8_t ch)
{
    return (ch == 1u || ch == 2u) ? s_applied_tgt[ch - 1] : 0.0f;
}
