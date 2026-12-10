/**
 * control.h — 联动控制状态机（任务书 §3.6）+ 安全态 + 报警位管理（§6.2）
 *
 * 每 500ms 评估一次。WP-ZONE（2026-12-10，老师新要求）起自动模式的输入换成四个分区的体温（模拟值，
 * zone_sim.h）：分区体温对分区目标 → 冷热阀 → 冷源那一路（TEC1 / 泵1）制冷、热源那一路（TEC2 / 泵2）
 * 制热。原来的单点体温阈值（body_hot / body_cold / hyst）不再驱动任何输出，参数原样留在表里。
 * 手动模式(0)：TEC/风扇由模式页 / 网页直控，阀由手动页点，状态机旁路——但安全态优先级高于手动。
 * 自动模式(1)：IDLE/COOL/HEAT/COOL_AND_HEAT/SAFE 迁移表见 .c 顶部注释。
 * 安全常量：制热目标 45.0°C / 制冷目标 15.0°C / 过热硬阈值 48°C（不进参数表）。
 *
 * 零 HAL 依赖（PC 单测直接编译）；输出经 control_ops_t 注入：
 * 目标板 main 装配到 fan_set/m207_tec/m207_set_temp，PC 测试桩记录调用。
 */
#ifndef TCS_CONTROL_H
#define TCS_CONTROL_H

#include <stdint.h>
#include "tcs_proto.h"   /* ALM_* 报警位定义（双端同一份，PC 可编译）*/
#include "pump_policy.h" /* WP-PUMP：水泵三态策略（PUMP_MODE_* / PUMP_RUNON_MS）*/
#include "zone_sim.h"    /* WP-ZONE：分区体温（模拟值）与分区阀的纯逻辑（static inline）*/

#ifdef __cplusplus
extern "C" {
#endif

/* ====== 安全常量（硬编码红线，§6.2/§3.6）======
 * 自动模式冷源 / 热源的水箱目标。手动模式的目标是参数 0x0F / 0x10（默认 1.0 / 45.0，调参页可改，
 * 见 control_manual.c）；参数取不到时那边才退回这两个值。*/
#define TEC_HEAT_TARGET_C   45.0f
#define TEC_COOL_TARGET_C   15.0f
#define ALM_OVERTEMP_HARD_C 48.0f
#define CTRL_EVAL_MS        500u
#define CTRL_BOOT_GRACE_MS  5000u   /* 上电 M207 首联宽限（期间不因 online=0 进 SAFE）*/

typedef enum {
    CTRL_IDLE = 0,
    CTRL_COOL,            /* 自动：只有冷源那一路（TEC1）在制冷 */
    CTRL_HEAT,            /* 自动：只有热源那一路（TEC2）在制热 */
    CTRL_SAFE,
    /* WP-ZONE：自动模式下两路各自独立——有区要冷、同时有区要热时两路都开。网页"状态"按这个值显示。
     * 协议里不带它（屏从 tec_dir / tec 开关画），所以加在枚举末尾、老值不动。*/
    CTRL_COOL_AND_HEAT = 4,
} ctrl_state_t;

/* ====== 安全锁存位（R1 修复 P0-01/P0-04/P0-08）======
 * 语义：危险源置位后，out_tec_sw 的"开"被无条件压成 0，直到人工 ack 且源已恢复。
 * 与 ALM_* 的区别：ALM 是显示位；latch 是执行器硬门控。同一事件同时置两者，
 * 但清位条件不同（ALM 可被显示层覆盖，latch 只有 ack 能清）。
 * 持久化：main 注入 safety_persist/safety_load；PC 单测传 NULL，退化为纯 RAM。 */
#define SAFETY_BIT_OVERTEMP   (1u << 0)
#define SAFETY_BIT_BODY_LOST  (1u << 1)
#define SAFETY_BIT_M207_LOST  (1u << 2)
#define SAFETY_BIT_ESTOP      (1u << 3)
/* 读数卡死（M09-F-09 / X04-F-06）：源自报健康，但读数逐位不变 ≥ 卡死窗口（体温 CTRL_STUCK_WINDOW_MS = 30s；
 * 水温 CTRL_STUCK_WATER_WINDOW_MS = 10min，2026-11-26 真机实测后改的，理由见 control.c）且 TEC 已开
 * 同样久。与上面四位的区别：只在运行时成立，**不落盘**——复位后"哪个通道、冻在哪个值"都无从得知，
 * 而运行时判据会在 TEC 重新开满一个窗口后再次触发，落盘不增加保护；反而会在上电恢复时因为
 * 通道归属丢失（见 s_stuck_chn）把没有体温探头的设备永久锁在 SAFE。按通信类自动恢复：读数重新
 * 开始变化后 2s 自清。不受布防门控。*/
#define SAFETY_BIT_STUCK      (1u << 4)
/* 卡死窗口两个常量都定义在 control.c（体温 30s = 300 拍，审查方案 M09-F-09 的 N=300；水温 10min）*/

typedef struct {
    void (*fan_set)(uint8_t on);
    void (*tec_sw)(uint8_t ch, uint8_t on);     /* TCx:TCSW */
    /* TCx:TCADJTEMP（自动模式切目标）。返回 0 = 模块服务已受理；非 0 = 没受理（离线 / 忙 / 被拒）。
     * 调用方必须先看到 0 才能跟着发 TCSW=1——"先设目标、后开"不能只保证入队顺序（见 control.c）。*/
    int  (*tec_temp)(uint8_t ch, float v);
    void (*on_state)(ctrl_state_t st);          /* 迁移日志钩子，可 NULL */
    void    (*safety_persist)(uint8_t latch);   /* latch 变化时落盘，可 NULL */
    uint8_t (*safety_load)(void);               /* 启动读回 latch，可 NULL */
    /* 安全关断通道（P1-09，AD-4）：SAFE 的 TCSW=0——进入沿 + 锁存期间每 500ms 的重申、以及
     * cmd 11 的停机——都走这里。可为 NULL：退化为 tec_sw（普通命令队列）。
     * 为什么要单独一条通道：普通队列在模块离线时拒收（m207_tec 回 -2），离线沿还会被清空，
     * "关"就送不到执行器。实现方（tcs_m207 的 m207_tec_force，i3 批次）的约定：
     *   不占普通队列；离线也记下意图，复联第一帧补发；读回到关之后服务侧自己解除保持。
     *   重试的节拍由这里的锁存重申给出（服务侧不自带定时器）。
     * 只有"关"走这条通道：状态机与手动的"开"永远走 tec_sw。*/
    void    (*tec_force)(uint8_t ch, uint8_t on);
    /* 安全关断旁路是否已排空（2026-11-28）：1 = 没有待发的关断帧。安全锁存落盘要等它。
     * NULL = 视为已排空（主机单测 / 没有 m207 服务的装配），落盘立即执行。*/
    uint8_t (*lanes_idle)(void);
    /* 注入源是否在生效（S 线 i3，M09-F-09 的注入档口径）：ch 1 = 体温、2 = 水温；非 0 = 这一路的读数
     * 是注入值（人给的常数）→ 卡死判据豁免这一路，生效 / 失效各打一次 W 级日志。
     * 交付档不接（NULL）= 行为不变：真实读数逐位不变满窗口仍然进安全态。*/
    uint8_t (*stuck_exempt)(uint8_t ch);
    /* WP-PUMP（2026-12-07 用户裁决）：泵输出。ch = 1 / 2；0 = 已写到硬件，-1 = 失败（控制侧如实记 OFF，
     * 下一拍重试）。可为 NULL：没有泵驱动的装配退化为只记状态。只有 control.c 的 out_pump_ch 调它。*/
    int  (*pump_set)(uint8_t ch, uint8_t on);
} control_ops_t;

void  control_init(const control_ops_t *ops);
/* 控制节拍（U 线 E1：服务任务每 100ms 调一次；自动模式的状态机评估仍每 CTRL_EVAL_MS 一次）。
 * 100ms 粒度决定：故障发现、通信类自愈计时、退出 SAFE；锁存期间给模块重申输出的
 * 频率由 control.c 限在 500ms。*/
void  control_poll(uint32_t now_ms);
ctrl_state_t control_state(void);
/* 微秒计时 → 毫秒时间戳（control_poll 的 now_ms 由它来）。必须走 64 位除：
 * 先截成 int32 再除，开机 35 分 47 秒后时间戳会倒跳 71 分钟。*/
uint32_t control_ms_from_us(int64_t us);

/* 手动直控（UI/网页/CLI 同一入口；SAFE/急停期 TEC 拒绝、风扇拒绝关）*/
void  control_manual_tec(uint8_t ch, uint8_t on);
void  control_manual_fan(uint8_t on);
/* ====== WP-PUMP：双水泵（2026-12-07 用户裁决）======
 * 每通道三态：PUMP_MODE_AUTO（跟随对应 TEC：TEC 开即开，TEC 关后延停 PUMP_RUNON_MS）/
 * FORCE_ON / FORCE_OFF。优先级：安全态（SAFE / 态锁存 / 急停）> 强开 > 强关 > 自动。
 * 安全态两泵强制运行；强制关而对应 TEC 在运行只告警（g_tcs.pump_warn），不停 TEC（用户裁决）。
 * 模式只在 RAM 里，上电一律自动。ttl_ms = 0 常驻；> 0 到期回自动（console 临时手动用）。*/
int     control_manual_pump(uint8_t ch, uint8_t mode, uint32_t ttl_ms);
   /* 返回 0 = 已设置；-1 = 坏通道 / 坏模式；-2 = 安全态拒绝（两泵强制运行，手动不生效）*/
uint8_t  control_pump_mode(uint8_t ch);    /* 当前模式 PUMP_MODE_*；坏通道返回 0xFF */
uint8_t  control_pump_warn(void);          /* = g_tcs.pump_warn：bit0 = 泵1 bit1 = 泵2 */
/* mode 切换通知（param on_mode_change 钩子转发）。
 * WP-ZONE 起的口径：切到自动 = 两路手动输出回暂停、阀交给分区规则；退出自动 = 自动开着的那两路 TEC 关、
 * 风扇关（风扇是自动输出的一部分），阀保持原状、由手动页点。只登记请求，由 control_poll 在控制任务里做。*/
void  control_on_mode_change(uint8_t m);

/* ====== WP-ZONE（2026-12-10，老师新要求）：分区体温（模拟值）与分区阀 =====
 * 纯逻辑在 zone_sim.h；这里是跨任务的入口（链路任务收屏的 0x15、httpd 收网页、控制台写，快照任务读），
 * 内部一把自旋锁。模拟体温与阀只放内存：上电四区 36.5°C、阀全关。 */
int     control_zone_step(int zone, int up);      /* 分区 0..3 加 / 减 0.1°C（up = 0 减 / 1 加）：
                                                   * 0 = 改了；1 = 已在范围端点 30.0 / 42.0（屏端 / 网页按 CLAMP 回）；
                                                   * -1 = 参数非法 */
int     control_zone_reset(void);                 /* 四个分区回默认 36.5°C（恒 0）*/
int     control_zone_valve_toggle(int pump, int zone);  /* 0 = 切了；-1 = 参数非法；
                                                   * -2 = 自动模式下拒绝（阀归分区规则）或急停 / 超温锁存下拒绝
                                                   *     （阀被规则强制全关）*/
uint8_t control_zone_any(int pump);               /* 该路泵（1 / 2）至少一个阀开着 */
void    control_zone_view(zone_view_t *out);      /* 一致的读出副本（快照 / 网页 / 控制台）*/

/* ====== 报警位（§6.2）====== */
void  tcs_alarm_raise(uint16_t bit);            /* 置位（幂等）；触发顶栏红横幅+网页横幅 */
uint8_t tcs_alarm_active(uint16_t bit);
/* 人工确认清除（屏按钮 / 0x15 cmd=9 alarm_ack）：
 * 仅当报警源已恢复（传感器 ok、M207 online、tc1_act≤硬阈值、非急停自持）才清位。 */
void  tcs_alarm_ack(void);

/* 急停（屏弹窗确认 / 网页 / 0x15 cmd=8 / console estop 同一入口；ESP32 侧没有物理急停键）：
 * 双通道 TCSW=0 + 风扇开 + mode=手动 + ALM_ESTOP + 广播。
 * _src 版本记下是谁按的（PARAM_SRC_*，进事件日志）；无参版本按"控制台"记。*/
void  tcs_emergency_stop_src(uint8_t src);
void  tcs_emergency_stop(void);

/* ====== 安全锁存读侧（R1 修复；console/网页/诊断用）====== */
uint8_t control_safety_latched(void);           /* 非 0 = 仍在安全锁存 */
/* TEC 开关状态是否"已知"（P1-09）：bit0=TC1 bit1=TC2。1 = 模块在线，开关状态可信；
 * 0 = 未知——离线期间 g_tcs.tec*_on 只是本端的命令意图，执行器实际状态无从得知，
 * 快照 / 界面不得把它显示成"已关"。g_tcs.tec_known 是它的缓存副本（每拍刷新，最多晚一拍）。*/
uint8_t control_tec_known(void);
/* 命令意图（只有控制写）与模块回显（M207 服务写）分开取（X03-F-08）：
 * control_tec_cmd() = 控制要 TEC 开关是什么；control_tec_act() = 模块上次回显的 TCSW。两者可以不一致
 * （回显晚到 / 模块离线期间的旧值），"复联判据""卡死判据"读 cmd，界面要显示"实际"读 act。*/
uint8_t control_tec_cmd(uint8_t ch);
uint8_t control_tec_act(uint8_t ch);
/* M207 服务在收到 TCSW? 应答时写模块回显（i3）：control_tec_act() 只跟它走，不跟控制自己下的命令走。
 * ch = 1 / 2；其它通道忽略。*/
void    control_tec_echo_set(uint8_t ch, uint8_t on);
/* N-01：设备服务层（M207 解析等）可直接置安全锁存——超温切断不得只依赖 control 任务存活。
 * trip 只置锁存并记"待落盘"，**不写 flash**：调用方必须在执行器关断命令发出之后调
 * control_safety_persist()（见 control.c 的 tcs_emergency_stop_src / 超温旁路 / 控制节拍末尾）。
 * 这样最坏关断延迟不再包含一次 SPI flash 写（页满 GC 可达数百毫秒）。*/
void    control_safety_trip(uint8_t bit);
/* 把"待落盘"的锁存写进 NVS。幂等；没有待写内容时立即返回。只能在关断命令发出之后调用。*/
void    control_safety_persist(void);

#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
/* 只读导出（S 线 i3，条目 8）：体温 / 水温读数"逐位不变"的最长连续时长（毫秒；含正在进行的这一段）。
 * which：1 = 体温、2 = TC1 水温、3 = TC2 水温（R8-06：两路水温各算各的，不再混成一路）。
 * 给 mstat 量 TEC 开着时的读数抖动（F2 第四节第 3 点）；不参与判据。
 * 交付档不编译（诊断功能的实现体也进 #if）。*/
uint32_t control_stuck_max_ms(uint8_t which, uint32_t now_ms);
#endif

/* 统一命令执行端（网页 WS 与屏幕 0x15 共用一份语义，避免两处 switch 漂移）。
 * 覆盖 cmd 1..9（TEC1/2 开/关、风扇切换、自动/手动、急停、确认）、cmd 12..17
 * （WP-PUMP：两路水泵各 自动 / 开 / 关）与 cmd 20..36（WP-ZONE：分区体温加减 20..27、阀切换 28..35、
 * 模拟体温回默认 36）；返回 0=执行成功，1=分区体温已在范围端点、值没再变（调用方按 CLAMP 回），
 * -1=未知命令 / 参数非法，-2=被拒绝（SAFE 下的手动执行器命令、急停/超温锁存期间切自动或切阀、
 * 自动模式下的风扇切换与阀切换——这两样在自动模式下都归规则 / 自动输出）。
 * 10（保存到模块）依赖 tcs_m207，由调用方处理；11（屏侧观测到超温的停机请求）只给屏链路用，
 * 网页不得下发（websocket.c 只放行 1..10 与 12..36）。
 * _src 版本由调用方说明命令来自哪里（PARAM_SRC_*），改模式与急停时原样带进参数表；
 * 无参版本按"控制台"（台架自测、单测）。*/
int control_apply_cmd_src(uint8_t cmd, uint8_t src);
int control_apply_cmd(uint8_t cmd);

/* 参数写入前的安全校验：接到 param_hooks_t.on_check。返回 0 放行，-2 拒绝。
 * 现有规则：急停/超温锁存期间不得切到自动模式（急停复位后不得自动重启）。*/
int  control_param_check(uint16_t id, float v);

/* m1（模式页，2026-11-26）：快照用的"输出方向"，取值 TEC_DIR_*（control_manual.h）：
 * 0 暂停 / 1 制冷 / 2 制热 / 3 通道开着但不是模式页设的（网页 / 台架的旧命令）。
 * 自动模式下：冷源那一路由规则开着 → 制冷；热源那一路由规则开着 → 制热（WP-ZONE）。ch = 1 / 2。*/
uint8_t control_tec_dir(uint8_t ch);

#ifdef TCS_UNIT_TEST
/* 测试专用：不经过 poll 直接置锁存，用于验证"锁存门控"独立于状态机（R1 复核 R-14）。
 * 只在单测构建可见，生产固件不编入。*/
void control_test_trip(uint8_t bit);
/* WP-ZONE 单测钩子：直接摆某个分区的模拟体温 / 整个阀字节（经命令只能一步步加减、逐个切换）。*/
void control_test_zone_set(int zone, uint16_t t);
void control_test_valve_set(uint8_t valve);
#endif

#ifdef __cplusplus
}
#endif
#endif /* TCS_CONTROL_H */
