/**
 * control.c — 联动控制状态机实现（任务书 §3.6）
 *
 * 自动模式迁移表（WP-ZONE，2026-12-10，老师新要求；当晚按用户"两个 TEC 只能一起加热或制冷，
 * 不能一正一反"改成两路同向）：
 *   每 500ms：四个分区的模拟体温 对 各自目标（参数 0x0B..0x0E）→ 冷热阀（zone_sim.h 的纯逻辑）→ 相位
 *   冷阀有开着的 → 制冷相位：TEC1、TEC2 都设 15.0 + TCSW=1（两泵随 TEC 开），热阀全关
 *   没有冷阀、热阀有开着的 → 制热相位：两路都设 45.0 + TCSW=1；都没有 → 两路关
 *   冷热都要时制冷优先（要热的区等冷阀都关了再轮到）；两路永不一冷一热：IDLE / COOL / HEAT
 *   制冷 ↔ 制热换向：两路先关、再按新方向开（auto_stop_both）
 *   风扇全自动：有自动输出就开，都没有就关（自动模式下没有风扇键，网页的切换被拒）
 *   泵自动 = 该路 TEC 在转 或 该路至少一个阀开着（手动页点开阀，泵也会转）
 *   任意 : 传感器丢失 / M207 失联 → SAFE（TCSW=0 + 风扇开 + 两泵强制开 + ALM）；阀保持原状
 *          （2026-12-10 用户要求：进安全态那一拍按安全侧先开；之后用户在手动模式下动过的风扇 / 泵以用户为准）
 *   任意 : 过温（tc1_act 或 tc2_act > 48°C）→ SAFE，不受布防门控（P0-01；TC2 见 r7f R7-08）；阀全关
 *   任意 : 水温读数卡死（源自报健康，但读数逐位不变 ≥10min 且 TEC 已开同样久）→ SAFE，不受布防门控
 *          （M09-F-09 / X04-F-06，见下方"卡死值活性判据"；体温那一路的卡死判据随本次改版停用）
 *   急停 → SAFE + 阀全关 + 模式回手动
 *   SAFE : 通信类故障（体温/M207/探头/卡死）源健康 2s → 自动退出；急停/超温 → 人工确认后退出
 *   退出 : 手动模式复原故障前的风扇；仅"体温传感器一个源、且是 2s 自愈退出"时复原 TEC2；
 *          自动模式不复原，输出当拍由分区规则重新定（见 leave_safe）
 *   切到自动 : 两路手动输出回暂停、其余开着的也关，输出交给规则；退出自动 : 自动开着的那两路关、风扇关
 *
 * 2026-12-10 之前的迁移表（留作对照；用例 tests/test_control_esp32.c 的 WP-ZONE 段起换成了新规则）：
 *   IDLE : body > body_hot+hyst → TC1 设 15.0 + TCSW=1 + 风扇开 → COOL
 *   IDLE : body < body_cold−hyst → TC1 设 45.0 + TCSW=1 + 风扇开 → HEAT
 *   COOL : body < body_hot−hyst → TCSW=0 + 风扇关 → IDLE
 *   HEAT : body > body_cold+hyst → TCSW=0 + 风扇关 → IDLE
 *   滞回算例（默认参数 37.5/36.5/0.2）：>37.7 进制冷、<37.3 退制冷；<36.3 进制热、>36.7 退制热。
 *   单点体温阈值参数（body_hot / body_cold / hyst）原样留在表里，不再驱动任何输出。
 */
#include "control.h"
#include "param_registry.h"
#include "post.h"
#include <string.h>       /* 卡死判据按位比较读数（memcpy）*/
#include "control_manual.h"   /* m1（模式页）：手动两路 TEC 输出映射 */

_Static_assert(PUMP_MODE_AUTO == TCS_PUMP_MODE_AUTO &&
               PUMP_MODE_ON   == TCS_PUMP_MODE_ON   &&
               PUMP_MODE_OFF  == TCS_PUMP_MODE_OFF,
               "pump mode codes must match protocol/tcs_proto.h");

/* 安全锁存并发：ESP32 上是跨任务（control/link/httpd/console）读改写，需临界区；
 * PC 单测是单线程，锁退化为空——保持 control.c 零 HAL/零 FreeRTOS 依赖（既有测试架构）。*/
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"      /* N-04：落盘串行化用 mutex */
#include "esp_log.h"           /* 通信类自动恢复留痕（只此一处日志）*/
static portMUX_TYPE s_safety_mux = portMUX_INITIALIZER_UNLOCKED;
#define SAFETY_LOCK()   taskENTER_CRITICAL(&s_safety_mux)
#define SAFETY_UNLOCK() taskEXIT_CRITICAL(&s_safety_mux)
/* X03-F-02：报警位 bitmask 的 |= / &= 是读改写，control/m207/link/httpd 多任务并发，
 * 用独立 spinlock 收敛（不与 SAFETY_LOCK 嵌套：进入 ALM 段前不持有 SAFETY_LOCK）。*/
static portMUX_TYPE s_alm_mux = portMUX_INITIALIZER_UNLOCKED;
#define ALM_LOCK()      taskENTER_CRITICAL(&s_alm_mux)
#define ALM_UNLOCK()    taskEXIT_CRITICAL(&s_alm_mux)
#else
#define SAFETY_LOCK()   ((void)0)
#define SAFETY_UNLOCK() ((void)0)
#define ALM_LOCK()      ((void)0)
#define ALM_UNLOCK()    ((void)0)
#endif

/* WP-ZONE：分区体温 / 阀的并发。写者有三个任务（控制任务跑自动规则、链路任务收屏的 0x15、httpd 收网页、
 * 控制台），读者还有快照任务（每 200ms 取一份副本发屏）。单独一把自旋锁，不与上面两把嵌套。*/
#ifdef ESP_PLATFORM
static portMUX_TYPE s_zone_mux = portMUX_INITIALIZER_UNLOCKED;
#define ZONE_LOCK()   taskENTER_CRITICAL(&s_zone_mux)
#define ZONE_UNLOCK() taskEXIT_CRITICAL(&s_zone_mux)
#else
#define ZONE_LOCK()   ((void)0)
#define ZONE_UNLOCK() ((void)0)
#endif

/* ====== WP-PUMP：双水泵（2026-12-07 用户裁决；当晚从旧线分支手工移植到 S 线）======
 * 策略是纯逻辑（pump_policy.c，主机可测）：每通道 自动 / 强制开 / 强制关，
 * 优先级 安全态 > 强开 > 强关 > 自动；自动 = 跟随对应 TEC，TEC 关后延停 PUMP_RUNON_MS。
 * 这里只做接线：每拍 pump_tick（先于所有早退路径）、TEC 开之前先把泵开起来、
 * 安全态两泵强制运行。泵输出唯一写点 out_pump_ch（同步 g_tcs + 钩子）。
 * 强制关而对应 TEC 在运行只告警（g_tcs.pump_warn），不停 TEC——用户裁决。*/
#ifdef ESP_PLATFORM
#define PUMP_LOG(...)  ESP_LOGI("pump", __VA_ARGS__)
#define PUMP_ERR(...)  ESP_LOGE("pump", __VA_ARGS__)
#else
#define PUMP_LOG(...)  ((void)0)
#define PUMP_ERR(...)  ((void)0)
#endif
static pump_ch_t s_pump[2];
static uint32_t  s_pump_ttl_until[2];   /* 0=常驻；>0=到期回自动（console 的临时手动）*/
static uint8_t   s_pump_warn_prev;
static uint32_t  s_pump_err_log_ms[2];  /* 写失败日志限速（每路至多 1 秒一条）*/

static control_ops_t s_ops;
static ctrl_state_t  s_state = CTRL_IDLE;
static uint32_t      s_last_eval;
static uint8_t       s_boot_ms_base_set;
static uint32_t      s_boot_ms;
static volatile uint8_t s_estop_latch;   /* 仅作急停显示/语义；硬门控见 s_safety_latch（N-05：跨任务写，加 volatile）*/
/* m1（模式页，2026-11-26）：别的任务（链路 / 网页 / 控制台）提出"两路手动输出回暂停"——急停、
 * 切到自动。只登记请求，由 control_poll 在控制任务里执行：手动输出的状态只在一个任务里改。*/
static volatile uint8_t s_manual_reset_req;

/* ====== WP-ZONE（2026-12-10，老师新要求）：分区体温（模拟值）与分区阀 =====
 * 纯逻辑在 zone_sim.h。这里放状态、锁（ZONE_LOCK）和跨任务的入口（control_zone_*）。
 * 模拟体温与阀只放内存：上电四区 36.5°C、阀全关。*/
static zone_sim_t s_zone;
/* 自动模式下两路 TEC 是不是"分区规则开着"的：下标 0 = 冷源那一路（TEC1），1 = 热源那一路（TEC2）。
 * 只有控制任务（auto_release / auto_channel）改。*/
static uint8_t s_auto_on[2];
static uint8_t s_auto_engaged;       /* 1 = 已经做过"进自动模式的第一拍"（两路全关、交给规则）*/
/* 自动模式当前的相位（ZONE_PHASE_*）：0 待机 / 1 两路都在制冷 / 2 两路都在制热。只有控制任务改。*/
static uint8_t s_auto_phase;

/* ====== 2026-12-10（用户要求：手动模式下所有情况都能手动控制风扇与泵）======
 * 急停 / 故障进安全态的那一拍，风扇和两泵仍按安全侧先开（带走余热）；之后用户在屏上点一下，
 * 就以用户为准——锁存期间每 500ms 的重申（enter_safe → safe_outputs）不再把它改回去；
 * 解除时也带出去（leave_safe）。手动 TEC 运行中同样以用户为准（control_manual.c 的 fan_link）。
 *   s_fan_manual_valid / s_fan_manual_on：用户动过风扇开关。进安全态的**进入沿**清掉（safe_forget_manual，
 *     那一拍按安全侧先开）；上电是 0。
 *   s_pump_user[i]：用户在安全态里把这一路泵设成了 开 / 关。同样在进入沿清掉；"回自动"也清掉
 *     （= 交还给规则，安全态的规则就是强制运行）；出了安全态不再起作用。*/
static uint8_t  s_fan_manual_valid;
static uint8_t  s_fan_manual_on;
static uint8_t  s_pump_user[2];

/* SAFE 期间记忆故障前输出（语义见下方"安全态进入/退出"注释）*/
#define CTRL_SAFE_REASSERT_MS   500u   /* 锁存期间重申 TCSW=0 / 风扇全开的间隔（不随节拍变密）*/
static uint8_t  s_fan_before_safe;     /* 进 SAFE 前的风扇 */
static uint8_t  s_tec2_before_safe;    /* 进 SAFE 前的 TEC2 */
static uint8_t  s_auto_before_safe;    /* 进 SAFE 前是自动模式 */
static uint8_t  s_restore_tec2_ok;     /* 本轮 SAFE 只因体温传感器引起，可复原 TEC2 */
static uint8_t  s_exit_by_recover;     /* 本轮锁存是被"2s 自愈"清空的（人工确认退出时为 0）*/
static uint32_t s_safe_assert_ms;      /* 上次重申安全输出的时刻 */

/* 安全锁存：位含义见 control.h。上电默认"源全恢复"，由 control_poll 每拍刷新。
 * volatile：写侧在临界区，读侧（执行器门控/ack/读 API）裸读，必须每次重取（R1 复核 R-09）。*/
static volatile uint8_t s_safety_latch;
static uint8_t s_safety_ok = 0xFF;

/* 传感器类源（除急停外）的集合。ack 清急停要求"需要的那几个"全部恢复：
 * 已布防 = 三个都要；未布防 = 不含体温源（见 safety_ack_latched）。*/
#define SAFETY_SENSOR_MASK (SAFETY_BIT_OVERTEMP | SAFETY_BIT_BODY_LOST | SAFETY_BIT_M207_LOST)

/* 2026-11-19（实测阻碍）：通信类故障（体温/M207 失联、探头开路）不是安全事件，
 * 源持续健康 2s 就自动清锁存——否则每次线缆抖动都要人工 ack，实测无法连续跑。
 * 急停与超温**不**在此列，仍必须人工确认（安全红线不变）。*/
#define COMM_AUTO_RECOVER_MS   2000u
#define SAFETY_COMM_MASK       ((uint8_t)(SAFETY_BIT_BODY_LOST | SAFETY_BIT_M207_LOST | SAFETY_BIT_STUCK))
static uint32_t s_comm_ok_since;

/* 落盘的锁存位：STUCK 只在运行时成立，不跨复位（理由见 control.h 的 SAFETY_BIT_STUCK）*/
#define SAFETY_PERSIST_MASK     ((uint8_t)~SAFETY_BIT_STUCK)
#define CTRL_STUCK_WINDOW_MS    30000u  /* 体温卡死窗口：300 拍 × 100ms（审查方案 M09-F-09 的 N=300）*/
#define CTRL_STUCK_WATER_WINDOW_MS 600000u   /* 水温卡死窗口：10 分钟。为什么比体温长得多，见下面的说明 */

/* ====== 卡死值活性判据（M09-F-09 / X04-F-06，审查方案 AD-2）======
 * 合理性滤波只查范围与变化率：恒定值永远"合理"。于是——
 *   体温（TMP117）读数冻结 → 自动模式永远停在 HEAT/COOL，水按 45°C / 15°C 目标一直开；
 *   水温（M207 TCACTTEMP）冻结 → 48°C 硬切断对它完全失效；冻结的若正是模块自己的探头，
 *     模块闭环也一起失明，输出不再有界——这才是真正的"无边界加热"。
 * 判据：源自报健康（体温 ok / 模块在线且探头未开路），但读数**逐位**不变满一个窗口，
 *   且 TEC 已连续开满同一个窗口（两者取较晚者：刚开 TEC 时给被控对象留出响应时间）。
 *   R8-03（独立复核 r8f，2026-11-26）：“两者取较晚者”对**体温**是硬口径——体温这一路的预冻判据已撤掉
 *     （30 秒窗口与健康读数的稳态段同量级，自动进 HEAT 的当拍就可能误进 SAFE）；水温保留预冻（见下）。
 *   - 体温：只在自动模式的 HEAT / COOL 下判——那里是这个读数在驱动决策；手动模式下体温读数不驱动任何输出。
 *   - 水温：TC1 开着就判（自动、手动都算；手动模式下 48°C 硬切断同样依赖这个读数），
 *     但窗口是 10 分钟（CTRL_STUCK_WATER_WINDOW_MS），不是 30 秒。2026-11-26 真机实测（F2，TEC 未开）：
 *     健康的 TCACTTEMP 逐位不变的连续段经常超过 30 秒——风扇关的 3 分钟里两路各 1 段（最长 33 秒），
 *     风扇 100% 的 10 分钟里共 3 段（最长 53 秒）。按 30 秒判，正常恒温时就会误报进安全态。
 *     10 分钟 ≈ 实测最长段的 11 倍。代价：水温冻结要 10 分钟才被发现；每不到 10 分钟"动一下"的冻结读数判不出来。
 *     TEC 开着时的读数抖动还没有实测（用户做 TEC 实测时量，方法见 docs/evidence/S_线/F2_水温读数逐位不变的连续时长.txt）。
 *   源不健康期间不累计（离线 / 探头开路走既有失联路径，不重复报）。
 * 进 SAFE，不受布防门控。报警位借用 ALM_BODY_SENSOR / ALM_SENSOR_OPEN：屏与网页只对已知位出文案，
 *   新增位在两端都不可见（界面文件不在本批次）。这两位在两端都归"自动恢复类"，所以 STUCK 也按
 *   通信类自愈：涉事通道的读数重新开始变化后 2s 清锁存；读数一直不变就一直留在 SAFE。
 *   （代价：时冻时动的传感器每次"动一下"最多换来一个窗口的输出，见结果文档风险一节。）
 * 真机旁证：docs/evidence/S_线/F2_水温读数逐位不变的连续时长.txt。
 *   （更正：e3a 批次曾引 B10 为"健康读数不会 30 秒逐位不变"——B10 是每分钟一个样本，只能说明
 *     相邻两分钟多半不同，推不出 30 秒这一级；F2 用 2–4 Hz 连续采样，结论相反。）*/
/* WP-ZONE（2026-12-10）：体温这一路的判据停用——自动模式不再读体温（按分区模拟体温开关阀），真实体温读数
 * 不驱动任何输出，"读数冻住 = 控制回路失明"对它不再成立；模拟体温是常数，更不能判（判了 TEC 一开 30 秒
 * 就进安全态）。feed 照旧（mstat 的"最长连续时长"还读它）。上面关于"体温 30 秒窗口"的说明是 2026-12-10
 * 之前的口径，留作对照；两路水温的判据一字未动。*/
typedef struct {
    uint32_t bits;         /* 最近一个**不同**的读数（按位比较；不用 ==，NaN 也算变化）*/
    uint32_t last_change;  /* 读数最近一次变化的时间；0 = 没有样本（源不健康期间复位）*/
} stuck_src_t;

static stuck_src_t s_stuck_body, s_stuck_tc1;
static stuck_src_t s_stuck_tc2;        /* r7f（R7-08）：TC2 那一路的水温读数——独立水体时它没有任何别的保护在看 */
static volatile uint8_t s_stuck_chn;   /* 本轮 STUCK 锁存由谁引起：bit0=体温 bit1=TC1 水温 bit2=TC2 水温（随锁存位一起清）*/
static uint32_t   s_tec_on_since[2];   /* TCx 有效命令最近一次 0→1 的时间（out_tec_sw 里记）*/
static uint8_t    s_tec_cmd_on[2];       /* TEC 命令意图（只有 out_tec_sw 写；取值 control_tec_cmd，X03-F-08）*/
static uint32_t   s_water_pre_ms[2];   /* R9-03：水温预冻挂起的起始时刻（0 = 没挂起）；按通道 TC1/TC2 */
static uint32_t   s_poll_now_ms;       /* 最近一拍的时间戳：out_tec_sw 在拍外被调时用它给 TEC 开沿计时*/
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
/* S 线 i3（条目 8）：读数"逐位不变"的最长连续时长（[0] 体温、[1] TC1 水温、[2] TC2 水温）。
 * mstat 用它量 TEC 开着时的读数抖动（F2 第四节第 3 点）；只读导出，不参与任何判据。交付档不编译。
 * R8-06：TC2 单独一路。原先 TC1/TC2 共用 [1]，两路水温混在一起——mstat 的 water max 只会
 * 报"先收尾的那一段"，另一路冻着也看不出来。*/
static uint32_t   s_stuck_max_ms[3];
#endif

static void stuck_feed(stuck_src_t *c, float v, uint32_t now_ms, uint8_t src_ok, uint8_t idx)
{
    uint32_t b;
    if (!src_ok) {                       /* 源不健康：从头再来，恢复后要有完整的一个窗口 */
        c->last_change = 0;
        return;
    }
    memcpy(&b, &v, sizeof(b));
    if (!c->last_change || b != c->bits) {
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
        if (c->last_change && now_ms > c->last_change &&
            (now_ms - c->last_change) > s_stuck_max_ms[idx])      /* 一段收尾：记最长 */
            s_stuck_max_ms[idx] = now_ms - c->last_change;
#endif
        c->bits = b;
        c->last_change = now_ms ? now_ms : 1u;   /* 0 是"时间基准未建立"，不能当时间戳 */
    }
}

/* 读数是"活"的：最近一个窗口内变过 */
static uint8_t stuck_live(const stuck_src_t *c, uint32_t now_ms)
{
    return (uint8_t)(c->last_change && (uint32_t)(now_ms - c->last_change) < CTRL_STUCK_WINDOW_MS);
}

/* 卡死成立：读数逐位不变满一个窗口，且 TEC 从那之后（或同时）一直开着。
 * 没有样本（源不健康期间 last_change 被复位）不算卡死——离线走失联路径，不是"读数冻结"。*/
static uint8_t stuck_is(const stuck_src_t *c, uint32_t now_ms, uint32_t on_since)
{
    if (!c->last_change || stuck_live(c, now_ms) || !on_since) return 0;
    return (uint8_t)((uint32_t)(now_ms - on_since) >= CTRL_STUCK_WINDOW_MS);
}

/* 水温卡死的窗口比体温长（2026-11-26，真机实测之后改的；理由见上面"卡死值活性判据"一段）。
 * stuck_is() 仍按 30 秒把一遍（样本存在、TEC 开沿、30 秒没变），再要求距读数最后一次变化已满
 * CTRL_STUCK_WATER_WINDOW_MS。调用方保证 stuck_is(&s_stuck_tc1, …) 已经成立（last_change 非 0）。*/
static uint8_t stuck_water_is(const stuck_src_t *c, uint32_t now_ms)
{
    return (uint8_t)((uint32_t)(now_ms - c->last_change) >= CTRL_STUCK_WATER_WINDOW_MS);
}

/* r7f（独立复核 R7-04，2026-11-26）：TEC 开沿那一刻读数如果**已经**冻满一个窗口，直接算卡死，不再等 30 秒。
 * 那 30 秒的本意是"刚开 TEC 时给被控对象留出响应时间"；读数在 TEC 开之前就冻住时并没有可等的响应，
 * 等下去只是让 48°C 硬切断和卡死判据一起失明（真机场景：探头在 TEC 没开的时候就冻住了）。
 * 写法上只用无符号差值：等价于"TEC 开沿时距读数最后一次变化已满 win"，又避开两个时间戳的排序问题。
 * R8-03（独立复核 r8f，2026-11-26）：只给**水温**两路用（win = CTRL_STUCK_WATER_WINDOW_MS）。体温不用：
 * 它的窗口只有 30 秒，健康读数在稳态本来就可能冻满 30 秒，开沿当拍会误报（用例 K9b）。*/
static uint8_t stuck_prefrozen(const stuck_src_t *c, uint32_t now_ms, uint32_t on_since, uint32_t win)
{
    if (!c->last_change || !on_since) return 0;
    return (uint8_t)((uint32_t)(now_ms - c->last_change)
                     >= (uint32_t)(win + (uint32_t)(now_ms - on_since)));
}

/* R9-03（独立复核 R9，2026-11-26）：水温预冻不再"开 TEC 当拍"就下结论，改成 30 秒确认窗。
 * 旧写法（stuck_prefrozen 直接成立就判卡死）在"TEC 关、热稳态"的台架上不会误报，但保温水箱 / 恒温室里
 * 0.01°C 分辨率下连续 10 分钟逐位不变完全可能——命中时的表现是"按制热就报水温探头断线"，
 * 用户会去拔插探头，是最坏的一类误导（R9-03）。
 * 现在的口径：开沿时预冻成立 → 挂起（s_water_pre_ms），窗口内读数动过一次立刻撤销；
 * 一次都没动（且冻结总时长仍满它自己的 10 分钟窗口）才判卡死。保留 R7-04 的本意
 * （不把盲窗拖满 10 分钟），代价只是这 30 秒。i = 0/1 对应 TC1/TC2。*/
static uint8_t stuck_water_prefrozen(uint8_t i, const stuck_src_t *c, uint32_t now_ms)
{
    if (!s_tec_cmd_on[i] || !c->last_change) { s_water_pre_ms[i] = 0; return 0; }
    if (stuck_live(c, now_ms)) { s_water_pre_ms[i] = 0; return 0; }   /* 读数动过一次 → 撤销 */
    if (!s_water_pre_ms[i]) {
        if (!stuck_prefrozen(c, now_ms, s_tec_on_since[i], CTRL_STUCK_WATER_WINDOW_MS)) return 0;
        s_water_pre_ms[i] = now_ms ? now_ms : 1u;
    }
    return (uint8_t)((uint32_t)(now_ms - s_water_pre_ms[i]) >= CTRL_STUCK_WINDOW_MS);
}

/* 涉事通道的读数是否都已重新开始变化（STUCK 自愈与 ack 的依据）*/
static uint8_t stuck_recovered(uint32_t now_ms, uint8_t chn)
{
    if ((chn & 1u) && !stuck_live(&s_stuck_body, now_ms)) return 0;
    if ((chn & 2u) && !stuck_live(&s_stuck_tc1,  now_ms)) return 0;
    if ((chn & 4u) && !stuck_live(&s_stuck_tc2,  now_ms)) return 0;   /* r7f R7-08：TC2 那一路 */
    return 1;
}

/* S 线 i3（M09-F-09 的注入档口径，2026-11-26）：该路的注入源是否在生效（ch 1 = 体温，2 = 水温）。
 * 注入值是人给的常数，"逐位不变"是它的本性，不代表传感器卡死——不豁免的话，仿真 / 自检 / 现场档里
 * 恒定注入 + TEC 开 → 体温 30 秒（水温 10 分钟）必进安全态，打断台架流程。
 * 判据由装配方给（control_ops_t.stuck_exempt；main.c 接注入源，交付档恒 0），控制核不依赖任何注入实现。
 * 生效 / 失效各打一次 W 级日志（注入期间每拍都成立，不能每拍打）。*/
static uint8_t stuck_src_injected(uint8_t ch)
{
    static uint8_t s_logged;                 /* bit0 = 体温，bit1 = 水温 */
    uint8_t m = (uint8_t)(1u << (ch - 1u));
    uint8_t r = (uint8_t)((s_ops.stuck_exempt && s_ops.stuck_exempt(ch)) ? 1u : 0u);
    if (r && !(s_logged & m)) {
        s_logged |= m;
#ifdef ESP_PLATFORM
        ESP_LOGW("ctrl", "stuck check exempt on %s: the reading comes from an injection (constant by design); "
                         "real sensors stay checked", ch == 1u ? "body" : "water");
#endif
    } else if (!r && (s_logged & m)) {
        s_logged &= (uint8_t)~m;
#ifdef ESP_PLATFORM
        ESP_LOGI("ctrl", "stuck check back on %s", ch == 1u ? "body" : "water");
#endif
    }
    return r;
}

/* r7f（独立复核 R7-08，2026-11-26）：两路水温都参与超温硬切断与"是否已经降温"的判据。
 * 仓库里 TC1 / TC2 现在叫"冷水箱 / 热水箱"（名字跟各自 TEC 的方向走；WP-ZONE 2026-12-10 之前写作
 * "贴身水箱 / 环境水箱"），各有一路 TCACTTEMP 探头。原先所有
 * 超温 / 退出 / 确认 / 自愈的判据只看 tc1_act——TC2 若是一路独立水体（用户确认接线之前按独立处理），
 * 手动让 TC2 制热时主控侧没有任何超温保护，只剩模块自带保护（保护位的语义还没有逐位上机核实）。
 * 与 TC1 完全同一口径（48°C，不受布防门控）。用例：tests/test_control_esp32.c 的 K22–K23。*/
static uint8_t water_overtemp(void)
{
    return (uint8_t)(g_tcs.tc1_act > ALM_OVERTEMP_HARD_C || g_tcs.tc2_act > ALM_OVERTEMP_HARD_C);
}

/* 涉事通道：锁存里有 STUCK 才有意义。调用方持有 SAFETY_LOCK（lat 就是锁里读出的那份）*/
static uint8_t stuck_chn_latched(uint8_t lat)
{
    return (uint8_t)((lat & SAFETY_BIT_STUCK) ? s_stuck_chn : 0u);
}

/* N-04：落盘串行化。trip 与 ack 可能在不同任务并发，直接各自写 NVS 会用旧值覆盖新值。
 * 这里用一把 mutex 串行化"读最新 latch + 写盘"，且**每次写当前值**，所以最后一次写入
 * 必然是最新状态。临界区内不做 NVS（阻塞），只在读 latch 时短暂进临界区。 */
#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_persist_mtx;

/* 待落盘标记：trip 只置它，不写 flash。见 control_safety_persist()。
 * 单字节写在 32 位 MCU 上原子；safety_persist_now() 在取 latch 之前先清，保证清除期间
 * 新到的 trip 会重新置位（最多多写一次，不会漏写）。*/
static volatile uint8_t s_safety_persist_pending;
/* 第一次置 pending 的时刻（control_poll 的时基）。用于"旁路槽一直排不空"的兜底：
 * m207 任务死了/卡住时，pending 超过 500ms 仍然要落盘，否则锁存跨复位丢失。*/
static uint32_t s_safety_persist_since_ms;

static void safety_persist_now(void)
{
    uint8_t v;
    if (!s_ops.safety_persist) { s_safety_persist_pending = 0; return; }   /* 没注入落盘：清掉，别每次进 SAFE 白跑 */
    if (s_persist_mtx && xSemaphoreTake(s_persist_mtx, portMAX_DELAY) != pdTRUE) return;  /* 取不到锁：pending 留着 */
    s_safety_persist_pending = 0;               /* 先清再取：取到的是"至少包含此刻"的视图 */
    SAFETY_LOCK();
    v = s_safety_latch & SAFETY_PERSIST_MASK;   /* STUCK 不落盘 */
    SAFETY_UNLOCK();
    s_ops.safety_persist(v);
    if (s_persist_mtx) xSemaphoreGive(s_persist_mtx);
}
#else
static volatile uint8_t s_safety_persist_pending;
static uint32_t s_safety_persist_since_ms;

static void safety_persist_now(void)
{
    uint8_t v;
    if (!s_ops.safety_persist) { s_safety_persist_pending = 0; return; }
    s_safety_persist_pending = 0;
    SAFETY_LOCK();
    v = s_safety_latch & SAFETY_PERSIST_MASK;
    SAFETY_UNLOCK();
    s_ops.safety_persist(v);
}
#endif

/* ====== 安全锁存原语（R1：P0-01/P0-04/P0-08）====== */
static void safety_trip(uint8_t bit)
{
    uint8_t changed;
    SAFETY_LOCK();
    changed = (uint8_t)((s_safety_latch & bit) == 0);
    s_safety_latch |= bit;
    SAFETY_UNLOCK();
    /* 除体温传感器之外的任何危险源（急停 / 超温 / 模块）一置位，模块侧状态就不再可信：
     * 本轮 SAFE 不得复原 TEC2。在这里统一作废，调用方（poll、cmd 8/11、M207 任务里的
     * 超温置位）不必各自记，也不必等到下一拍。*/
    if (bit & (uint8_t)~SAFETY_BIT_BODY_LOST) s_restore_tec2_ok = 0;
    /* R9-04（独立复核 R9，2026-11-26）：只在"落盘视图真的变了"时置位。STUCK 不在 SAFETY_PERSIST_MASK
     * 里，一个只含 STUCK 的 trip 原先也会把同一个值（不变量）再写一遍 NVS——操作员连点"解除"时
     * ack+重锁的写放大就是这么来的（每对 2 次写；10 Hz 一小时 72k 次，8 字节 blob 也在磨损均衡下）。
     * 2026-11-28：只置"待落盘"，不在这里写 flash。control_safety_persist() 还要等 m207 旁路槽排空
     * （m207_lane_step 每拍只发一路，两路同时超温时第二路要下一拍才发出）。*/
    if (changed && (bit & SAFETY_PERSIST_MASK)) {
        if (!s_safety_persist_pending) s_safety_persist_since_ms = s_poll_now_ms;
        s_safety_persist_pending = 1;
    }
}

/* 关断命令交给执行通道之后，把待落盘的锁存写进 NVS。幂等；没有待写内容时立即返回。
 * 2026-11-28 第二路复核：`safe_outputs()`/`m207_tec_force()` 只是登记旁路槽，真正发帧在
 * m207 任务（每拍一路）。所以这里必须等 lanes_idle；
 * 兜底：旁路一直排不空（m207 任务死了）时，pending 超过 500ms 仍写，避免锁存跨复位丢失。*/
void control_safety_persist(void)
{
    if (!s_safety_persist_pending) return;
    if (s_ops.lanes_idle && !s_ops.lanes_idle()) {
        if (s_poll_now_ms && (uint32_t)(s_poll_now_ms - s_safety_persist_since_ms) < 500u) return;
    }
    safety_persist_now();
}

static void safety_set_ok(uint8_t bit, uint8_t ok)
{
    SAFETY_LOCK();
    if (ok) s_safety_ok |= bit;
    else    s_safety_ok &= (uint8_t)~bit;
    SAFETY_UNLOCK();
}

static uint8_t commissioned(void);   /* 定义在下方"控制节拍"附近；这里只做前置声明 */

/* 人工确认：只清"源已恢复"的位；急停额外要求其余源全部恢复且无其它锁存。
 * 2026-11-25（S 线，交付固件真机发现）：解除急停所需的"其余源"按布防态取——
 *   已布防：体温、模块、水温三个源都要恢复（原口径不变）；
 *   未布防：不含体温源。设备从开机起就没有体温探头时本来就允许手动运行（规格："未布防只记沿"），
 *   若仍要求体温源恢复，急停在这类设备上永远解除不了——而锁存存在 NVS，断电重启也出不来。
 *   "已布防后探头丢了"不受影响：那时 SAFETY_BIT_BODY_LOST 已经锁存，它自己要等探头恢复才清，
 *   所以下面"无其它锁存"这一条会挡住急停的解除。
 * 判别性用例：tests/test_control_esp32.c 的 N1–N4（N1/N3/N4 的解除断言在旧实现上必红）。*/
static void safety_ack_latched(void)
{
    uint8_t lat, ok, drop, after, need, view_changed;
    /* 布防态在锁外读：post 三态机有自己的状态，不在安全锁里调别的模块。*/
    need = (uint8_t)(commissioned() ? SAFETY_SENSOR_MASK
                                    : (SAFETY_SENSOR_MASK & (uint8_t)~SAFETY_BIT_BODY_LOST));
    SAFETY_LOCK();
    lat = s_safety_latch;
    ok  = s_safety_ok;
    drop = (uint8_t)(lat & ok & (uint8_t)~SAFETY_BIT_ESTOP);
    after = (uint8_t)(lat & (uint8_t)~drop);   /* R-07：用"清位后"判断急停，避免两次 ack */
    if ((after & (uint8_t)~SAFETY_BIT_ESTOP) == 0 && (ok & need) == need) {
        drop |= (uint8_t)(after & SAFETY_BIT_ESTOP);
    }
    s_safety_latch = (uint8_t)(lat & (uint8_t)~drop);
    if (!(s_safety_latch & SAFETY_BIT_STUCK)) s_stuck_chn = 0;   /* 涉事通道随锁存位一起清 */
    view_changed = (uint8_t)(((lat ^ s_safety_latch) & SAFETY_PERSIST_MASK) != 0u);
    SAFETY_UNLOCK();
    /* R9-04：清掉的只有 STUCK（不落盘）时不产生 NVS 写——写进去的值和原来逐位一样。*/
    if (drop && view_changed) safety_persist_now();      /* N-04：写当前值，不会用旧快照覆盖并发 trip */
}

/* ====== 内部输出封装（同步 g_tcs 快照 + 钩子）====== */
static void out_fan(uint8_t on)
{
    g_tcs.fan_on = on ? 1u : 0u;
    if (s_ops.fan_set) s_ops.fan_set(on);
}

/* WP-PUMP：泵输出唯一写点。g_tcs 由 control 拥有（驱动只碰硬件）。
 * 写失败：与风扇失败路径一致——如实记 OFF，下一拍重试。*/
static void out_pump_ch(uint8_t ch, uint8_t on)
{
    uint8_t want = on ? 1u : 0u;
    uint8_t *bit = (ch == 1) ? &g_tcs.pump1_on : &g_tcs.pump2_on;
    if (*bit == want) return;

    int rc = 0;
    if (s_ops.pump_set) rc = s_ops.pump_set(ch, want);
    if (rc != 0) {
        *bit = 0;
        int i = (int)ch - 1;
        uint32_t now = s_poll_now_ms;
        if (s_pump_err_log_ms[i] == 0 ||
            (uint32_t)(now - s_pump_err_log_ms[i]) >= 1000u) {
            s_pump_err_log_ms[i] = now ? now : 1u;
            PUMP_ERR("ch%u set %u failed (retry next tick)", (unsigned)ch,
                     (unsigned)want);
        }
        return;
    }
    *bit = want;
    PUMP_LOG("ch%u %s", (unsigned)ch, want ? "ON" : "OFF");
}

static void pump_tick_ch(uint8_t ch, uint32_t now, uint8_t tec_on,
                         uint8_t safety)
{
    int i = (int)ch - 1;

    /* console 的临时手动（TTL）到期 → 回自动。屏 / 网页设置 ttl=0 常驻。*/
    if (s_pump_ttl_until[i] &&
        (int32_t)(now - s_pump_ttl_until[i]) >= 0) {
        s_pump_ttl_until[i] = 0;
        s_pump[i].mode = PUMP_MODE_AUTO;
        s_pump_user[i] = 0;                    /* 回自动 = 交还给规则（安全态里就是重新强制运行）*/
        if (i == 0) g_tcs.pump1_mode = PUMP_MODE_AUTO;
        else        g_tcs.pump2_mode = PUMP_MODE_AUTO;
        PUMP_LOG("ch%u TTL expired -> AUTO", (unsigned)ch);
    }

    /* 2026-12-10（用户要求）：安全态里用户动过的那一路不再强制——泵按用户设的 自动 / 开 / 关 走。
     * 判据放在 TTL 处理之后：TTL 到点会把这一路交还给规则（清掉记号），同一拍就该按规则走
     * （安全态 = 强制运行）；由调用方先算好的话，到点的那一拍用的还是旧记号，强制开要晚一拍。*/
    uint8_t want = pump_ch_step(&s_pump[i], now, tec_on, (uint8_t)(safety && !s_pump_user[i]));
    out_pump_ch(ch, want);
}

static void pump_tick(uint32_t now)
{
    uint8_t safety = (uint8_t)((s_state == CTRL_SAFE) || (s_safety_latch != 0)
                               || (s_estop_latch != 0));
    /* WP-ZONE：泵自动 = 该路 TEC 在转 或 该路至少一个阀开着（老师定的规则）——所以模拟页点加减让阀打开时
     * 泵会真的转；手动页点开阀也一样。阀是模拟开关，这里只是把它算进"要水"：强制关而该路在要水
     * （TEC 在转或有阀开）只告警，不停 TEC（用户裁决不变）。*/
    pump_tick_ch(1, now, (uint8_t)(g_tcs.tec1_on || control_zone_any(ZONE_PUMP_COLD)), safety);
    pump_tick_ch(2, now, (uint8_t)(g_tcs.tec2_on || control_zone_any(ZONE_PUMP_HOT)), safety);

    uint8_t warn = (uint8_t)((s_pump[0].warn ? 1u : 0u) |
                             (s_pump[1].warn ? 2u : 0u));
    g_tcs.pump_warn = warn;
    if (warn != s_pump_warn_prev) {
        if (warn & 1u) PUMP_ERR("WARN pump1 FORCE_OFF while TEC1 running");
        if (warn & 2u) PUMP_ERR("WARN pump2 FORCE_OFF while TEC2 running");
        s_pump_warn_prev = warn;
    }
}

/* 安全态 / 急停强制两泵运行。延停不在这里动：它由 pump_ch_step 按"TEC 由开变关"的那一步起算、
 * 安全态期间照走（2026-12-10，用户：急停恢复后泵不该自己开着）——TEC 本来就没在转，解除后两泵立即停；
 * 急停切断了正在跑的 TEC，解除后只补完剩余的延停。幂等：锁存期间每 500ms 重申时会再进来。*/
static void pumps_force_on(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_pump_user[i]) continue;             /* 2026-12-10：用户在安全态里动过这一路，以用户为准 */
        s_pump[i].out = 1;
        out_pump_ch((uint8_t)(i + 1), 1);
    }
}

static void out_tec_sw_ex(uint8_t ch, uint8_t on, uint8_t force)
{
    /* 安全门控的唯一收敛点：锁存期间任何"开"都压成 0（P0-04 的在途状态机覆写在此失效）。
     * 单字节读在 32 位 MCU 上原子；最坏情况是晚一拍看到 trip，而 trip 由 poll 同拍处理。 */
    if (on && s_safety_latch) on = 0;
    {
        /* 有效命令的 0→1 沿：卡死判据要用"TEC 实际开了多久"（锁存期间被压成 0 的"开"不算开过）*/
        uint8_t i = (ch == 2) ? 1u : 0u;
        if (on && !s_tec_cmd_on[i]) s_tec_on_since[i] = s_poll_now_ms ? s_poll_now_ms : 1u;
        s_tec_cmd_on[i] = on ? 1u : 0u;
    }
    if (ch == 1) g_tcs.tec1_on = on ? 1u : 0u;
    else         g_tcs.tec2_on = on ? 1u : 0u;
    /* WP-PUMP：泵先于 TEC——TEC 要开时自动 / 强制开的泵立即开起来；强制关的保持关并置告警。
     * 这里传 safety_on=0：锁存期间"开"已在上面被压成 0，走不到这一行。*/
    if (on) pump_tick_ch(ch, s_poll_now_ms, 1, 0);
    /* 执行通道：安全关断（force=1）有专门的通道就走它；其余一律普通命令队列 */
    if (force && s_ops.tec_force) s_ops.tec_force(ch, on);
    else if (s_ops.tec_sw) s_ops.tec_sw(ch, on);
}

static void out_tec_sw(uint8_t ch, uint8_t on) { out_tec_sw_ex(ch, on, 0); }

/* TEC 开关状态是否"已知"（P1-09）：模块在线才可信；离线期间 tec*_on 只是本端的命令意图 */
static uint8_t tec_known_now(void)
{
    return (uint8_t)(g_tcs.m207_online ? 0x03u : 0x00u);
}

uint8_t control_tec_known(void) { return tec_known_now(); }

/* 命令意图与模块回显是两个量（X03-F-08）。此前只有 g_tcs.tecN_on 一个字段：控制写命令意图，
 * M207 服务在回 TCSW? 时写模块回显——"控制已判定关闭、执行器实际还开着"时它说哪个都不对。
 *   control_tec_cmd()：命令意图，只有 out_tec_sw() 写（锁存期间被压成 0 的"开"也算"关"）。
 *   control_tec_act()：模块回显 = 独立字段 s_tec_act_on（i3 起只有 control_tec_echo_set 写，M207 服务在
 *   回 TCSW? 时调它；此前读的是与命令混用的 g_tcs.tecN_on）。
 * 复联判据（m207_go_online 里"命令是关就补发 TCSW=0"）应当读 cmd；快照两个字段都带是 tcs_snap.c 的事。*/
uint8_t control_tec_cmd(uint8_t ch) { return (ch == 2) ? s_tec_cmd_on[1] : s_tec_cmd_on[0]; }

/* 模块回显（i3，2026-11-26；P1-09 收口）：独立的字段，只有 M207 服务收到 TCSW? 应答时经
 * control_tec_echo_set() 写。此前 control_tec_act() 读的是 g_tcs.tecN_on——控制每写一次命令就把它
 * 改成命令值，"回显"名不副实：快照里的 tec_act 会在模块还没回话时就跟着命令变，屏分不清
 * "要它关"和"它确实关了"。g_tcs.tecN_on 保持原样（命令与回显混用，旧消费者仍读它）。*/
static uint8_t    s_tec_act_on[2];       /* TEC 模块回显（只有 control_tec_echo_set 写；取值 control_tec_act）*/
uint8_t control_tec_act(uint8_t ch) { return (ch == 2) ? s_tec_act_on[1] : s_tec_act_on[0]; }
void control_tec_echo_set(uint8_t ch, uint8_t on)
{
    if (ch == 1)      s_tec_act_on[0] = on ? 1u : 0u;
    else if (ch == 2) s_tec_act_on[1] = on ? 1u : 0u;
}

static int out_tec_temp(uint8_t ch, float v)
{
    /* 返回模块服务是否受理：0 = 已受理；非 0 = 离线 / 队列满 / 忙 / 被拒。
     * 调用方必须先看到 0 才能发 TCSW=1（原先 (void) 丢掉返回值，模块没收下目标也照样通电）。*/
    if (s_ops.tec_temp) return s_ops.tec_temp(ch, v);
    return -1;
}

/* m1（模式页）：control_manual 的输出经这三条回到上面的封装——安全门控（out_tec_sw 把锁存期间的
 * "开"压成 0）与 g_tcs 同步仍只有这一个收敛点。*/
static void mo_tec_sw(uint8_t ch, uint8_t on) { out_tec_sw(ch, on); }
static int mo_tec_temp(uint8_t ch, float v)  { return out_tec_temp(ch, v); }
static void mo_fan_set(uint8_t on)             { out_fan(on); }

static void goto_state(ctrl_state_t st)
{
    if (s_state == st) return;
    s_state = st;
    if (s_ops.on_state) s_ops.on_state(st);
}

/* r7f（独立复核 R7-02 ①，2026-11-26）：上电读到急停锁存 → 模式无条件置回手动，并立刻落盘。
 * 为什么：急停把模式切回手动原先走普通写路径（置脏 → 2 秒防抖 + 500ms 冲洗才落盘），急停锁存却是
 * 立刻落盘的；这 2.5 秒内掉电重启，NVS 里就是"自动模式 + 急停锁存"——人工点一次"解除"，状态机当拍
 * 按体温把 TEC 重新开起来，用户没有重新切过自动（不变量 I1）。这里不等防抖：写不进（返回 < 0）时脏位
 * 还在，persist_worker 会按防抖重试；而且每次上电读到急停锁存都会再置一次。急停路径里那一次同步落盘
 * 见 tcs_emergency_stop_src（②）。用例：tests/test_control_esp32.c 的 R7-02a…e。*/
static void estop_boot_force_manual(void)
{
    (void)param_set(PARAM_ID_MODE, 0.0f, PARAM_SRC_KERNEL);
    (void)param_persist_now();                  /* r7f R7-02 ① */
}

void control_init(const control_ops_t *ops)
{
    if (ops) s_ops = *ops;
    s_state = CTRL_IDLE;
    s_last_eval = 0;
    s_boot_ms_base_set = 0;
    s_estop_latch = 0;
    /* SAFE 记忆量随 init 复位：上电恢复的锁存没有"故障前输出"，退出后一律全关 */
    s_fan_before_safe = 0;
    s_tec2_before_safe = 0;
    s_auto_before_safe = 0;
    s_restore_tec2_ok = 0;
    s_exit_by_recover = 0;
    s_safe_assert_ms = 0;
    s_fan_manual_valid = 0;            /* 2026-12-10：上电没有"用户的手动设定" */
    s_fan_manual_on = 0;
    s_pump_user[0] = s_pump_user[1] = 0;
    /* 卡死判据从头开始：上电没有"读数多久没变""TEC 开了多久"可言 */
    memset(&s_stuck_body, 0, sizeof(s_stuck_body));
    memset(&s_stuck_tc1, 0, sizeof(s_stuck_tc1));
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
    s_stuck_max_ms[0] = s_stuck_max_ms[1] = s_stuck_max_ms[2] = 0;   /* S 线 i3：最长连续时长从这次上电算起 */
#endif
    memset(&s_stuck_tc2, 0, sizeof(s_stuck_tc2));   /* r7f R7-08：TC2 那一路 */
    s_stuck_chn = 0;
    memset(s_tec_on_since, 0, sizeof(s_tec_on_since));
    memset(s_tec_cmd_on, 0, sizeof(s_tec_cmd_on));
    memset(s_water_pre_ms, 0, sizeof(s_water_pre_ms));   /* R9-03：预冻确认窗从头开始 */
    memset(s_tec_act_on, 0, sizeof(s_tec_act_on));   /* i3：模块回显从头开始，上电还没有回读过 */
    s_poll_now_ms = 0;
    s_safety_persist_pending = 0;    /* 2026-11-28：init = 干净起点（锁存本身由 safety_load 决定）*/
    s_safety_persist_since_ms = 0;
    control_manual_init(&(control_manual_ops_t){ mo_tec_sw, mo_tec_temp, mo_fan_set });   /* m1 */
    s_manual_reset_req = 0;                                                              /* m1 */
    zone_sim_init(&s_zone);                 /* WP-ZONE：四区 36.5°C、阀全关（只在内存里）*/
    s_auto_on[0] = s_auto_on[1] = 0;
    s_auto_engaged = 0;
    /* WP-PUMP：模式只在 RAM 里，上电一律自动；输出去掉上电默认 OFF（main 的 boottest 先把引脚置关）*/
    pump_ch_init(&s_pump[0]);
    pump_ch_init(&s_pump[1]);
    s_pump_ttl_until[0] = 0;
    s_pump_ttl_until[1] = 0;
    s_pump_warn_prev = 0;
    s_pump_err_log_ms[0] = 0;
    s_pump_err_log_ms[1] = 0;
    g_tcs.pump1_on = 0;
    g_tcs.pump2_on = 0;
    g_tcs.pump1_mode = PUMP_MODE_AUTO;
    g_tcs.pump2_mode = PUMP_MODE_AUTO;
    g_tcs.pump_warn = 0;
    g_tcs.alarm_bits = 0;
    g_tcs.tec_known = tec_known_now();  /* P1-09：模块还没上线就是"未知"，不是"已关" */
    /* N-04：落盘串行化用 mutex（只在首次 init 时创建；失败则退化为不加锁）*/
#ifdef ESP_PLATFORM
    if (!s_persist_mtx) s_persist_mtx = xSemaphoreCreateMutex();
#endif
    /* P0-08：先读回持久化锁存，再据此同步 ALM 显示位——复位不得解除安全态。
     * R-05：0xFF = 读回失败/坏记录（"未知"），保守处理为急停锁存 + SAFE，等人工确认；
     *       只有 NVS 明确 NOT_FOUND（首次上电）才返回 0。*/
    {
        uint8_t lat = s_ops.safety_load ? s_ops.safety_load() : 0;
        if (lat == 0xFF) {
            lat = SAFETY_BIT_ESTOP;    /* 未知即按最坏情况处理 */
        }
        s_safety_latch = (uint8_t)(lat & SAFETY_PERSIST_MASK);   /* 旧固件写进去的 STUCK 位读回即丢 */
    }
    s_safety_ok = 0xFF;
    if (s_safety_latch & SAFETY_BIT_ESTOP)      { s_estop_latch = 1; g_tcs.alarm_bits |= ALM_ESTOP; }
    if (s_safety_latch & SAFETY_BIT_OVERTEMP)   g_tcs.alarm_bits |= ALM_OVERTEMP;
    if (s_safety_latch & SAFETY_BIT_BODY_LOST)  g_tcs.alarm_bits |= ALM_BODY_SENSOR;
    if (s_safety_latch & SAFETY_BIT_M207_LOST)  g_tcs.alarm_bits |= ALM_M207;
    if (s_safety_latch) s_state = CTRL_SAFE;   /* 绕过 on_state：ops 可能尚未装配回调 */
    /* r7f（独立复核 R7-02 ①）：读到急停锁存 → 模式无条件回手动并立刻落盘，理由见 estop_boot_force_manual */
    if (s_safety_latch & SAFETY_BIT_ESTOP) estop_boot_force_manual();
}

void tcs_alarm_raise(uint16_t bit)
{
    ALM_LOCK();
    g_tcs.alarm_bits |= bit;
    ALM_UNLOCK();
}

uint8_t tcs_alarm_active(uint16_t bit)
{
    uint16_t v;
    ALM_LOCK();
    v = g_tcs.alarm_bits;
    ALM_UNLOCK();
    return (v & bit) ? 1u : 0u;
}

static void alarm_clear_bits(uint16_t mask)
{
    ALM_LOCK();
    g_tcs.alarm_bits &= (uint16_t)~mask;
    ALM_UNLOCK();
}

/* ====== 安全态进入/退出 ======
 * SAFE 期间记下故障前的输出，退出时复原（U 线 B3）：
 *   - 手动模式的风扇：故障前开着，解除后不该被关掉（原来一律 out_fan(0)）；
 *   - 自动模式不复原：故障前的风扇是状态机按体温开的，而退出后状态机从 IDLE 重新起步，
 *     若这时体温已回到滞回带内，就没有谁再去关它（2026-11-24 独立复核 P1-1：风扇常开）。
 *     所以退出当拍直接评估一次，输出由状态机按当前体温定；
 *   - TEC2（手动通道）：只有"体温传感器"一个危险源、模块全程在线、并且是 2s 自愈退出时
 *     才复原。模块通信/探头类故障期间模块侧状态未知；人工确认退出只说明"此刻源是好的"
 *     （最短 3 个好样本≈0.3s），不够格让 TEC 自动重开；
 *   - 急停会把自动切成手动：故障前的风扇是状态机开的而不是人选的，这时不复原。
 * 上电恢复的锁存没有"故障前"可言（s_state 在 control_init 里直接置 SAFE，
 * 不经 enter_safe），以上记忆量保持 0 → 退出后输出全关。*/
static void safe_outputs(void)
{
    out_tec_sw_ex(1, 0, 1);                     /* P1-09：安全关断走专门的通道，不占普通队列 */
    out_tec_sw_ex(2, 0, 1);
    /* 安全态风扇先按安全侧全开；用户在安全态里动过开关之后就按用户的（2026-12-10，见文件头）*/
    out_fan(s_fan_manual_valid ? s_fan_manual_on : 1u);
    pumps_force_on();                 /* WP-PUMP：安全态两泵强制运行（带走余热 / 余冷）；用户动过的那一路除外 */
    /* WP-ZONE：急停 / 超温的安全态阀全关（老师定的规则）。通信类故障（体温 / M207 / 探头 / 卡死）的
     * 安全态阀保持原状——那几种会 2 秒自愈，评估本来就停着，退出当拍规则重新摆。幂等（重申时会再进来）。*/
    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) {
        ZONE_LOCK();
        zone_sim_valves_close(&s_zone);
        ZONE_UNLOCK();
    }
    goto_state(CTRL_SAFE);
}

/* 只在进入沿记忆：SAFE 期间再次 enter_safe 时输出已被关掉，不能当成"故障前状态" */
static void safe_remember_outputs(void)
{
    s_fan_before_safe  = control_manual_fan_pref();   /* m1：风扇被联动开着时，记的是用户原来的选择 */
    s_tec2_before_safe = g_tcs.tec2_on;
    /* m1（模式页）：TEC2 是模式页设的方向开着的 → 进安全态时参数已清回暂停，自愈退出时也不复原
     *（用户裁决：安全优先，确认解除后不得自己恢复输出）。下面 B3 的复原只留给网页 / 台架的旧命令。*/
    if (control_manual_dir(2) != TEC_DIR_PAUSE) s_tec2_before_safe = 0;
    s_auto_before_safe = (uint8_t)(g_tcs.mode != 0);
    s_restore_tec2_ok  = (uint8_t)((s_safety_latch & (uint8_t)~SAFETY_BIT_BODY_LOST) == 0);
    s_exit_by_recover  = 0;
}

/* 进安全态的进入沿（2026-12-10）：清掉先前的手动设定——急停 / 故障的这一拍按安全侧先开风扇和两泵
 * （用户的话："进入急停后风扇自动开启，但是我可以通过开关主页的按钮来关掉风扇"）。
 * 锁存期间每 500ms 的重申不走这里（s_state 已是 SAFE），用户在安全态里后设的值留得住。
 * 两个入口都要调：故障类走 enter_safe()，急停走 tcs_emergency_stop_src()（它直接调 safe_outputs）。*/
static void safe_forget_manual(void)
{
    s_fan_manual_valid = 0;
    s_fan_manual_on = 0;
    s_pump_user[0] = 0;
    s_pump_user[1] = 0;
}

static void enter_safe(void)
{
    if (s_state != CTRL_SAFE) {
        safe_remember_outputs();
        safe_forget_manual();
    }
    safe_outputs();
    control_safety_persist();      /* 关断先发出，再写 NVS（2026-11-28，见 safety_trip 注释）*/
    /* m1（模式页，用户 2026-11-26）：进安全态 = 两路手动输出回暂停、风扇联动解除——确认解除后
     * 不得自己恢复输出。幂等：锁存期间每 500ms 重申会再进来，参数已是 0 就什么都不做。
     * 风扇：进安全态的那一拍由 safe_outputs 按安全侧先开；用户之后在安全态里动过开关的，
     * 解除时 leave_safe 以用户的为准（2026-12-10）。*/
    control_manual_reset(0);
}

static void auto_evaluate(uint32_t now_ms);

static void leave_safe(uint32_t now_ms)
{
    uint8_t auto_now = (uint8_t)(g_tcs.mode != 0);
    if (auto_now) {
        out_fan(0);                 /* 风扇归状态机管：先归零，本函数末尾当拍评估 */
    } else {
        /* 故障前是自动、现在是手动 = 急停把设备切成了手动：不复原风扇。
         * 用户在安全态里动过开关：以用户的为准（2026-12-10）*/
        out_fan(s_fan_manual_valid ? s_fan_manual_on
                                   : (uint8_t)((s_auto_before_safe && !auto_now) ? 0u : s_fan_before_safe));
    }
    if (s_restore_tec2_ok && s_exit_by_recover) out_tec_sw(2, s_tec2_before_safe);
    s_restore_tec2_ok = 0;
    s_exit_by_recover = 0;
    s_last_eval = now_ms - CTRL_EVAL_MS;      /* 让评估节拍闸放行：当拍就评估 */
    goto_state(CTRL_IDLE);
    if (auto_now) auto_evaluate(now_ms);
}

/* 退出 SAFE 所需的"源恢复"：已布防 = 体温 + 模块 + 水温；未布防 = 模块 + 水温。
 * 2026-11-25（S 线）：未布防时体温探头缺失不计入——规格"未布防只记沿"，这类设备本来就允许手动运行；
 * 口径与 safety_ack_latched 一致（那边的"无其它锁存"会挡住"已布防后探头丢了"的情况）。
 * 退出后在自动模式下的保护另有其人：下方 M06-F-06"没有有效体温样本不得启动自动冷热输出"。*/
static uint8_t safe_sources_recovered(void)
{
    if (commissioned() && !g_tcs.body_sensor_ok) return 0;
    if (!g_tcs.m207_online) return 0;
    if (g_tcs.m207_sensor_open) return 0;   /* 复核 B4：探头开路不算"源恢复" */
    if (water_overtemp()) return 0;         /* r7f R7-08：两路水温都算（原来看 tc1_act）*/
    return 1;
}

void tcs_alarm_ack(void)
{
    uint8_t lat;
    uint8_t stuck_chn;      /* STUCK 涉事通道：bit0=体温 bit1=水温；锁存里没有 STUCK 则为 0 */
    /* 先按"当前"源状态刷新（不依赖上一拍缓存）：操作员降温后立即 ack 也应生效。*/
    safety_set_ok(SAFETY_BIT_OVERTEMP, (uint8_t)!water_overtemp());   /* r7f R7-08：两路水温 */
    safety_set_ok(SAFETY_BIT_BODY_LOST, g_tcs.body_sensor_ok);
    safety_set_ok(SAFETY_BIT_M207_LOST, (uint8_t)(g_tcs.m207_online && !g_tcs.m207_sensor_open));
    /* 卡死（STUCK）：按涉事通道"读数是否重新开始变化"刷新。活性是窗口概念，依赖 control_poll 的
     * 样本跟踪，拍外没有自己的时钟，所以时间戳取最近一拍。*/
    {
        SAFETY_LOCK();
        stuck_chn = stuck_chn_latched(s_safety_latch);
        SAFETY_UNLOCK();
        safety_set_ok(SAFETY_BIT_STUCK, stuck_recovered(s_poll_now_ms, stuck_chn));
    }
    /* P0：再按"源已恢复"清安全锁存；ALM 显示位跟随锁存，不能比锁存更早消失。*/
    safety_ack_latched();
    /* N-05：一次性取锁存快照，后续显示位判断都用它——避免"锁外读-判-清"与并发 trip 交错，
     * 把刚置上的 ALM 位清掉。*/
    SAFETY_LOCK();
    lat = s_safety_latch;
    stuck_chn = stuck_chn_latched(lat);     /* 与 lat 同一次快照：涉事通道和锁存位对得上 */
    SAFETY_UNLOCK();
    /* X03-F-02：一连串 &= 合成一个临界区，避免并发 raise 的位被中间态抹掉 */
    ALM_LOCK();
    if (!(lat & SAFETY_BIT_BODY_LOST) && !(stuck_chn & 1u) && g_tcs.body_sensor_ok)
        g_tcs.alarm_bits &= (uint16_t)~ALM_BODY_SENSOR;
    if (!(lat & SAFETY_BIT_M207_LOST) && g_tcs.m207_online)
        g_tcs.alarm_bits &= (uint16_t)~ALM_M207;
    /* 卡死借用的报警位：涉事通道读数还没恢复变化时不清——否则设备停在 SAFE 而屏上说不出原因。
     * R8-01（独立复核 r8f，2026-11-26）：通道归属按 bit1 / bit2 **两路都在**看。原先只认 bit1（TC1），
     * TC2-only 卡死时一次“解除”就把这一位清掉了：锁存仍在 SAFE（正确），屏/网页却一条横幅都不出、
     * 屏还回“已解除”。STUCK 不落盘 → 操作员通常接着断电重启，重启后仍冻着的 TC2 探头不再有保护。*/
    if (!(lat & SAFETY_BIT_M207_LOST) && !g_tcs.m207_sensor_open && !(stuck_chn & (2u | 4u)))
        g_tcs.alarm_bits &= (uint16_t)~ALM_SENSOR_OPEN;
    if (!(lat & SAFETY_BIT_OVERTEMP) && !water_overtemp())   /* r7f R7-08：两路水温 */
        g_tcs.alarm_bits &= (uint16_t)~ALM_OVERTEMP;
    if (!(lat & SAFETY_BIT_ESTOP)) {
        g_tcs.alarm_bits &= (uint16_t)~ALM_ESTOP;
        s_estop_latch = 0;
    }
    g_tcs.alarm_bits &= (uint16_t)~ALM_EEPROM;   /* EEPROM 报警仅提示性 */
    ALM_UNLOCK();
}

void tcs_emergency_stop_src(uint8_t src)
{
    s_estop_latch = 1;
    safety_trip(SAFETY_BIT_ESTOP);          /* P0-04：置锁存后，在途状态机的"开"被 out_tec_sw 压成 0 */
    tcs_alarm_raise(ALM_ESTOP);
    /* 故障前输出要在切手动**之前**记（记忆量里有"当时是不是自动模式"）*/
    if (s_state != CTRL_SAFE) {
        safe_remember_outputs();
        safe_forget_manual();               /* 进入沿：急停的这一拍风扇和两泵按安全侧先开（2026-12-10）*/
    }
    s_restore_tec2_ok = 0;                  /* 急停不复原 TEC（safety_trip 已作废，这里再写一次表明意图）*/
    s_exit_by_recover = 0;
    /* mode=手动（经 param_set 同一数据源路径，自动广播 0x11）。来源照实记：事件日志要能
     * 分清是网页、屏幕还是控制台按的急停（原先一律记成"控制台：控制模式 改为 0"）。*/
    (void)param_set(PARAM_ID_MODE, 0.0f, src);
    safe_outputs();
    /* 2026-11-28：锁存落盘挪到关断之后。原顺序在 safety_trip() 内部同步写 NVS（页满 GC 时数百 ms），
     * TCSW=0 还没入队——急停/超温的最坏关断延迟被一次 flash 写撑开。trip 现在只置"待落盘"，
     * 这里在执行器关断命令发出后才写。*/
    control_safety_persist();
    /* r7f（独立复核 R7-02 ②，2026-11-26）：模式 = 手动必须与急停锁存一起落盘，不能等 2 秒防抖 + 500ms 冲洗。
     * 急停后这 2.5 秒内掉电重启，NVS 里就是"自动 + 急停锁存"：人工点一次解除，状态机当拍就把 TEC 开回来。
     * 放在 safe_outputs() 之后：先把两路 TCSW=0 发出去，再做这次可能阻塞几十~几百毫秒的 NVS 写。
     * 值没变（已经是手动）时不产生写；写不进时脏位还在，persist_worker 会重试，上电还有 ① 兜底。*/
    (void)param_persist_now();                  /* r7f R7-02 ② */
    /* m1（模式页）：两路手动输出回暂停（输出上面已全停）。急停可能来自别的任务：只登记请求，
     * 由 control_poll 在控制任务里执行，见 s_manual_reset_req。*/
    s_manual_reset_req = 1;
}

void tcs_emergency_stop(void) { tcs_emergency_stop_src(PARAM_SRC_CONSOLE); }

/* 参数写入前的安全校验（main 把它接进 param_hooks_t.on_check，所有写路径都会经过）：
 * 急停或超温锁存期间不得切到自动模式。
 * "急停复位后不得自动重启"：锁存期间先把模式切成自动，解除的那一拍状态机就会重新开 TEC，
 * 等于绕过了"复位后要单独下启动指令"。所以"切自动"被挡在锁存之外——解除之后必须再明确切一次。
 * 通信类故障（体温/模块）的锁存不在此列：那是会自己好的故障，自动模式恢复后按体温接管。*/
int control_param_check(uint16_t id, float v)
{
    if (id == PARAM_ID_MODE && v != 0.0f
        && (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP))) return -2;
    /* 2026-11-28：tc1_set / tc2_set 不是闭环目标——自动目标固定为安全常量
     * TEC_COOL_TARGET_C / TEC_HEAT_TARGET_C，手动目标是参数 0x0F / 0x10（2026-12-10 起，见 control_manual.c），
     * 没有任何控制路径读这两个参数。它们带 PF_M207，写一次就直接改写模块 TCADJTEMP；
     * 而状态机只在 IDLE→COOL/HEAT 迁移时重申目标、手动只在方向变化时下发——
     * 于是"制冷（目标 15）时把设定拉到 45"会让模块目标变 45，控制侧仍认为在制冷。
     * 规则：自动模式一律拒绝；手动模式仅当**该通道已暂停**时允许（启动时会被参数目标覆盖，
     * 不会留在执行器上）。红队 2026-11-28：原实现只挡自动，手动运行中是同一个漏洞。
     * 2026-12-10：真正跟着调参走的两个目标（0x0F cool_tgt / 0x10 heat_tgt）不在此列——
     * 它们不带 PF_M207，写它们不动模块；手动 TEC 运行中 control_manual_poll 每拍比对，
     * 变了就当拍改写模块设定（control_manual.c 的 retarget），所以控制侧永远与模块一致。*/
    if (id == PARAM_ID_TC1_SET || id == PARAM_ID_TC2_SET) {
        uint8_t ch = (id == PARAM_ID_TC1_SET) ? 1u : 2u;
        if (g_tcs.mode != 0) return PARAM_REJECT_TARGET_LOCKED;
        if (control_manual_dir(ch) != TEC_DIR_PAUSE) return PARAM_REJECT_TARGET_LOCKED;
    }
    /* m1（模式页）：两路 TEC 手动输出参数——只在手动模式、且不在安全态时可写；拒绝带可区分的原因码
     *（屏端据此提示）。判据在 control_manual.c（纯逻辑，主机可测）。*/
    if (id == PARAM_ID_TEC1_MANUAL || id == PARAM_ID_TEC2_MANUAL)
        return control_manual_check(g_tcs.mode == 0, s_state == CTRL_SAFE, s_safety_latch != 0);
    return 0;
}

/* ====== 手动直控 ====== */
void control_manual_tec(uint8_t ch, uint8_t on)
{
    if (s_state == CTRL_SAFE) return;             /* 安全态优先于手动 */
    out_tec_sw(ch, on);
}

void control_manual_fan(uint8_t on)
{
    /* 2026-12-10（用户要求：手动模式下所有情况都能手动控制）：安全态不再拒绝——急停后风扇先按安全侧
     * 开着，用户可以从屏上把它关掉，锁存期间的重申不会改回去（safe_outputs 看这里的两个量）。
     * 手动 TEC 联动期间也不再每拍拉回：联动只在 TEC 启动的那一沿把风扇打开，之后用户说了算
     * （control_manual_fan_touched 撤掉"停 TEC 时自动复原"）。*/
    s_fan_manual_valid = 1;
    s_fan_manual_on = on ? 1u : 0u;
    control_manual_fan_touched();
    out_fan(on);
}

/* ====== WP-PUMP：手动三态 ===== */
int control_manual_pump(uint8_t ch, uint8_t mode, uint32_t ttl_ms)
{
    if (ch != 1 && ch != 2) return -1;
    if (mode > PUMP_MODE_OFF) return -1;
    /* 2026-12-10（用户要求）：安全态不再拒绝。进安全态的那一拍两泵仍先强制运行；用户点过哪一路，
     * 哪一路就按用户设的走（s_pump_user，pump_tick 与 pumps_force_on 都看它）。
     * "回自动"= 把这一路交还给规则——安全态的规则就是强制运行，所以自动清掉这个记号；
     * 不在安全态时这个记号没有用处，一并清掉。*/
    {
        int i = (int)ch - 1;
        s_pump_user[i] = (uint8_t)((s_state == CTRL_SAFE || s_safety_latch || s_estop_latch)
                                   && mode != PUMP_MODE_AUTO);
    }
    int i = (int)ch - 1;
    s_pump[i].mode = mode;
    s_pump_ttl_until[i] = ttl_ms ? (s_poll_now_ms + ttl_ms) : 0;
    if (ch == 1) g_tcs.pump1_mode = mode;
    else         g_tcs.pump2_mode = mode;
    PUMP_LOG("ch%u mode=%s ttl=%lums", (unsigned)ch,
             mode == PUMP_MODE_AUTO ? "AUTO" :
             (mode == PUMP_MODE_ON ? "FORCE_ON" : "FORCE_OFF"),
             (unsigned long)ttl_ms);
    return 0;
}

uint8_t control_pump_mode(uint8_t ch)
{
    if (ch != 1 && ch != 2) return 0xFF;
    return s_pump[ch - 1].mode;
}

uint8_t control_pump_warn(void)
{
    return g_tcs.pump_warn;
}

int control_apply_cmd_src(uint8_t cmd, uint8_t src)
{
    /* 复核 D1：SAFE 下手动执行器命令会被 control_manual_* 静默吞掉，原来仍回 0
     * → 网页/屏幕都显示"成功"。这里显式拒绝（-2），由调用方映射成 BUSY。
     * 2026-12-10（用户要求：手动模式下所有情况都能手动控制风扇与泵）：安全态里仍然拒绝的只剩
     * 四条 TEC 开关——急停 / 故障没解除之前 TEC 不得重新出力（安全红线）。风扇切换与六条泵命令
     * 放行，由 control_manual_fan / control_manual_pump 处理（进安全态那一拍先按安全侧开，之后以用户为准）。*/
    if (control_state() == CTRL_SAFE
        && (cmd == TCS_CMD_TEC1_ON || cmd == TCS_CMD_TEC1_OFF
            || cmd == TCS_CMD_TEC2_ON || cmd == TCS_CMD_TEC2_OFF)) {
        return -2;
    }
    int rv;
    /* WP-ZONE：分区体温加减 20..27 / 阀切换 28..35 / 回默认 36（命令码的合成见 protocol/tcs_proto.h）。
     * 分区体温任何时候都接受（含安全态）：改的是主控内存里的模拟量——急停 / 超温锁存期间评估本来就
     * 停着、阀被强制全关，改了也不会有输出。到范围端点回 1（调用方按 CLAMP 回）；阀在自动模式（阀归规则）
     * 与急停 / 超温锁存下回 -2（BUSY）。*/
    if (tcs_cmd_is_zone(cmd)) {
        if (cmd >= TCS_CMD_ZONE1_DOWN && cmd <= TCS_CMD_ZONE4_UP)
            return control_zone_step((cmd - TCS_CMD_ZONE1_DOWN) & 3, cmd >= TCS_CMD_ZONE1_UP);
        if (cmd >= TCS_CMD_V1_TOGGLE && cmd <= TCS_CMD_V8_TOGGLE)
            return control_zone_valve_toggle(cmd >= TCS_CMD_V5_TOGGLE ? 2 : 1,
                                             (cmd - TCS_CMD_V1_TOGGLE) & 3);
        if (cmd == TCS_CMD_ZONE_RESET) return control_zone_reset();
        return -1;
    }
    switch (cmd) {
    case TCS_CMD_TEC1_ON:       control_manual_tec(1, 1); return 0;
    case TCS_CMD_TEC1_OFF:      control_manual_tec(1, 0); return 0;
    case TCS_CMD_TEC2_ON:       control_manual_tec(2, 1); return 0;
    case TCS_CMD_TEC2_OFF:      control_manual_tec(2, 0); return 0;
    /* WP-PUMP：每泵 自动 / 开 / 关（屏模式页与网页都发这六个；常驻，ttl=0）*/
    case TCS_CMD_P1_AUTO:       return control_manual_pump(1, PUMP_MODE_AUTO, 0);
    case TCS_CMD_P1_ON:         return control_manual_pump(1, PUMP_MODE_ON, 0);
    case TCS_CMD_P1_OFF:        return control_manual_pump(1, PUMP_MODE_OFF, 0);
    case TCS_CMD_P2_AUTO:       return control_manual_pump(2, PUMP_MODE_AUTO, 0);
    case TCS_CMD_P2_ON:         return control_manual_pump(2, PUMP_MODE_ON, 0);
    case TCS_CMD_P2_OFF:        return control_manual_pump(2, PUMP_MODE_OFF, 0);
    case TCS_CMD_FAN_TOGGLE:
        /* 自动模式风扇全自动（有自动输出就开、没有就关，每 500ms 重申）——网页 / 旧命令在自动模式下
         * 切风扇，下一拍就被规则改回去，所以整个自动模式都明确拒绝（WP-ZONE，2026-12-10）。屏端点了会
         * 提示"自动模式下不能手动开关风扇"（不发帧）。
         * 2026-12-10（用户要求）：手动模式下所有情况都能切——安全态里、手动 TEC 联动期间都放行
         * （原先这两种情况回 -2，屏端又是发了帧不等应答，用户看到的就是"点了没反应"）。*/
        if (g_tcs.mode != 0) return -2;
        control_manual_fan(g_tcs.fan_on ? 0 : 1); return 0;
    /* 改模式：来源原样带进参数表（事件日志据此写"网页/屏幕/控制台"）；被安全校验拒绝
     * （急停/超温锁存期间切自动）时 param_set 返回 -2，这里如实往上带 */
    case TCS_CMD_MODE_AUTO:     rv = param_set(PARAM_ID_MODE, 1.0f, src); return rv < 0 ? rv : 0;
    case TCS_CMD_MODE_MANUAL:   rv = param_set(PARAM_ID_MODE, 0.0f, src); return rv < 0 ? rv : 0;
    case TCS_CMD_ESTOP:         tcs_emergency_stop_src(src); return 0;
    case TCS_CMD_ALARM_ACK:     tcs_alarm_ack(); return 0;
    case TCS_CMD_OVERTEMP_STOP:
        /* R2-N-01：屏观测到超温 → 请求停机。只锁 OVERTEMP + 停两条 TCSW，
         * 不置急停锁存、不改手动模式（与 cmd 8 语义分离）。
         * 2026-11-23 复核 D0：统一命令入口时这一段被删，cmd 11 落到 default→BAD_ID，
         * 屏侧 5Hz 重发且对端继续加热——P0 级回归，已补回并加单测。*/
        control_safety_trip(SAFETY_BIT_OVERTEMP);
        tcs_alarm_raise(ALM_OVERTEMP);
        out_tec_sw_ex(1, 0, 1);                  /* P1-09：停机请求的安全关断同样走专门通道 */
        out_tec_sw_ex(2, 0, 1);
        control_safety_persist();                /* 关断已发出，再落盘（见 safety_trip 注释） */
        return 0;
    default:                    return -1;
    }
}

int control_apply_cmd(uint8_t cmd) { return control_apply_cmd_src(cmd, PARAM_SRC_CONSOLE); }

void control_on_mode_change(uint8_t m)
{
    (void)m;   /* 手动进出不强制改输出；自动评估在下一拍 control_poll 接管 */
    /* m1（模式页）：切到自动 = 两路手动输出回暂停（第二路关，第一路交给自动状态机）。
     * 模式变更来自链路 / 网页 / 控制台任务：只登记，由 control_poll 在控制任务里执行。*/
    if (m != 0u) s_manual_reset_req = 1;
}

/* H6 动态布防：FMEA 判据由 post 三态机裁决（0x08=0 auto/1 强制布防/2 强制不布防；
 * UNARMED_ABSENT/ARMED_ONLINE/LOST_ALARM 见 post.h）。判据语义不变：
 * 未布防：传感器类异常只记状态沿，不上横幅不进 SAFE；布防：完整 FMEA。
 * ALM_OVERTEMP 与急停不受布防影响（安全红线不变）。 */
static uint8_t commissioned(void)
{
    return post_armed();
}

/* 自动模式的状态机，按 CTRL_EVAL_MS 节拍（任务本身的节拍见 control_service.c，比这密）。
 * control_poll 每拍调用；leave_safe 退出当拍也调一次，输出不必等到下一个评估周期。
 * 判据（WP-ZONE，2026-12-10）：分区模拟体温对分区目标 → 冷热阀 → 相位（两路 TEC 同向）→ 两路的开与关，
 * 细则见文件头和 zone_sim.h。*/
static uint8_t tec_is_on(uint8_t i)
{
    return (uint8_t)(i ? (g_tcs.tec2_on ? 1u : 0u) : (g_tcs.tec1_on ? 1u : 0u));
}

static ctrl_state_t auto_state_of(void)
{
    /* 两路同向（2026-12-10）：规则开着的那几路一定是同一个相位——都在制冷 → COOL，都在制热 → HEAT */
    if (!s_auto_on[0] && !s_auto_on[1]) return CTRL_IDLE;
    return (s_auto_phase == ZONE_PHASE_HEAT) ? CTRL_HEAT : CTRL_COOL;
}

/* 两路 TEC 里"开着"的都关、自动输出的记账清零、风扇关。三种场合：
 *   - 进自动模式的第一拍：不管之前是谁开的（手动的方向、网页 / 台架的旧命令、上一轮自动留下的），
 *     一律先关，输出交给分区规则——下一次评估按阀重新开；
 *   - 退出自动模式：自动开着的那两路关、风扇关（风扇是自动输出的一部分；自动模式下风扇键 / 网页的
 *     切换都动不了它，所以此刻开着一定是自动开的）。阀不动：手动模式下阀由手动页点；
 *   - 自动模式下体温样本无效（M06-F-06）：不许有任何自动输出。
 * 安全态里调它也无害（锁存期间"开"本来就发不出去，这里只发关）。阀从不在这里动。*/
static void auto_release(void)
{
    int i;
    for (i = 0; i < 2; i++) {
        s_auto_on[i] = 0;
        if (tec_is_on((uint8_t)i)) out_tec_sw((uint8_t)(i + 1u), 0);
    }
    s_auto_phase = ZONE_PHASE_IDLE;
    if (g_tcs.fan_on) out_fan(0);
    s_last_eval = s_poll_now_ms - CTRL_EVAL_MS;      /* 当拍就评估，不用再等半个周期 */
}

/* 两路都关、自动输出的记账清零。相位换向（制冷 ↔ 制热）时用：先都关掉，下面再按新方向、新目标开——
 * 不带着输出换向。风扇与评估节拍不动（风扇在 auto_evaluate 里本来就跟着输出走）。*/
static void auto_stop_both(void)
{
    int i;
    for (i = 0; i < 2; i++) {
        s_auto_on[i] = 0;
        if (tec_is_on((uint8_t)i)) out_tec_sw((uint8_t)(i + 1u), 0);
    }
}

/* 一路的开。要开而没开 → 先设目标、后开：目标没被模块受理就不开（离线 / 忙时下一次评估重试）。
 * 原先只保证入队顺序，(void) 丢掉返回值——目标没写进去，TCSW=1 照样发出，模块带着上一次的方向通电。
 * 已下发"开"、通道却被别处关了（安全态、模块复联重同步、网页旧命令）→ 如实记回"没开"，
 * 下一拍按"要开而没开"重新开（阀还开着，规则要它开）。
 * 关不在这里（2026-12-10 两路同向起）：规则不要了 = 相位回待机，换向 = 相位变了——两种都在
 * auto_evaluate 里由 auto_stop_both() 把两路一起关掉、记账清零，所以走到这里时 need = 0 的两路一定
 * 已经是关着的（"规则开着"只在非零相位下出现）。*/
static void auto_channel(uint8_t i, uint8_t need, float target_c)
{
    uint8_t ch = (uint8_t)(i + 1u);
    if (s_auto_on[i] && !tec_is_on(i)) s_auto_on[i] = 0;
    if (need && !s_auto_on[i]) {
        if (out_tec_temp(ch, target_c) == 0) {
            out_tec_sw(ch, 1);
            s_auto_on[i] = 1;
        }
    }
}

static void auto_evaluate(uint32_t now_ms)
{
    int16_t tgt[ZONE_N];
    uint8_t phase, fan, need;
    float target;
    int i;

    if (!s_auto_engaged) {                  /* 进自动模式（含从安全态回到自动）的第一拍 */
        s_auto_engaged = 1;
        auto_release();
    }
    if (now_ms - s_last_eval < CTRL_EVAL_MS) return;
    /* R1 修复 M09-F-04：固定节拍累加（原来直接赋 now_ms，499ms 早醒会跳掉一整拍 → 实际 1000ms）*/
    s_last_eval += CTRL_EVAL_MS;
    if (now_ms - s_last_eval >= CTRL_EVAL_MS) s_last_eval = now_ms;   /* 长时间停摆后重新对齐 */

    /* ① 分区规则 → 阀 → 相位。目标每拍从参数表现取（调参页 / 网页改了，下一次评估就生效）*/
    for (i = 0; i < ZONE_N; i++) tgt[i] = zone_target_tenths(param_get(PARAM_ID_ZONE_TGT(i)));
    ZONE_LOCK();
    (void)zone_sim_auto(&s_zone, tgt);
    phase = zone_sim_phase(&s_zone);
    ZONE_UNLOCK();

    /* ② 两路 TEC 同向（用户 2026-12-10："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：
     *    同一个相位、同一个目标——制冷相位两路都 15.0，制热相位两路都 45.0，待机两路都关。
     *    制冷 ↔ 制热换向：两路先关、再按新方向开（auto_stop_both）。*/
    if (phase != s_auto_phase) {
        if (s_auto_phase != ZONE_PHASE_IDLE) auto_stop_both();
        s_auto_phase = phase;
    }
    need = (uint8_t)(phase != ZONE_PHASE_IDLE);
    target = (phase == ZONE_PHASE_HEAT) ? TEC_HEAT_TARGET_C : TEC_COOL_TARGET_C;
    auto_channel(0, need, target);
    auto_channel(1, need, target);

    /* ③ 风扇全自动：只在要变的时候下发，不每拍重发（每拍的重申在 control_poll）*/
    fan = (uint8_t)((s_auto_on[0] || s_auto_on[1]) ? 1u : 0u);
    if (fan != (uint8_t)(g_tcs.fan_on ? 1u : 0u)) out_fan(fan);

    goto_state(auto_state_of());
}

/* ====== WP-ZONE：跨任务的入口（声明见 control.h）====== */
int control_zone_step(int zone, int up)
{
    int rv;
    ZONE_LOCK();
    rv = zone_sim_step(&s_zone, zone, up);
    ZONE_UNLOCK();
    return rv;
}

int control_zone_reset(void)
{
    ZONE_LOCK();
    zone_sim_reset(&s_zone);
    ZONE_UNLOCK();
    return 0;
}

int control_zone_valve_toggle(int pump, int zone)
{
    int rv;
    /* 自动模式：阀归分区规则（每 500ms 按模拟体温重摆一遍）——手动切换没有意义：越界的区下一拍就被规则
     * 改回去，中间带的区却会一直留着这个手点的阀（规则是"保持"），泵和 TEC 会为它转。→ 拒绝，与自动模式下
     * 拒绝切风扇同一个口径（屏 / 网页按 BUSY 回，屏上提示"只能在手动模式下调节"）。
     * 急停 / 超温锁存：阀被规则强制全关，手动切换没有意义 → 拒绝（屏端 / 网页按 BUSY 回，屏上不抢先高亮）。
     * 通信类故障的安全态会 2 秒自愈、阀保持原状，那里照常接受——与 protocol/tcs_proto.h 的命令表说明一致。*/
    if (g_tcs.mode != 0u) return -2;
    if (s_safety_latch & (uint8_t)(SAFETY_BIT_ESTOP | SAFETY_BIT_OVERTEMP)) return -2;
    ZONE_LOCK();
    rv = zone_sim_valve_toggle(&s_zone, pump, zone);
    ZONE_UNLOCK();
    return rv;
}

uint8_t control_zone_any(int pump)
{
    uint8_t v;
    ZONE_LOCK();
    v = zone_sim_any(&s_zone, pump);
    ZONE_UNLOCK();
    return v;
}

void control_zone_view(zone_view_t *out)
{
    int i;
    if (!out) return;
    ZONE_LOCK();
    for (i = 0; i < ZONE_N; i++) out->temp_c[i] = zone_temp_c(s_zone.t[i]);
    out->valve = s_zone.valve;
    out->zflags = zone_sim_flags();
    ZONE_UNLOCK();
}

/* ====== 每拍评估（任务每 100ms 调一次，见 control_service.c）====== */
void control_poll(uint32_t now_ms)
{
    s_poll_now_ms = now_ms;                /* out_tec_sw 在拍外被调时用它给 TEC 开沿计时 */
    g_tcs.tec_known = tec_known_now();     /* P1-09：快照用的缓存副本，最多晚一拍 */
    /* WP-PUMP：泵策略先于所有早退路径执行——安全态 / 手动 / 未布防各分支都不会漏掉延停与 TTL */
    pump_tick(now_ms);
    if (!s_boot_ms_base_set) {
        s_boot_ms = now_ms;
        s_boot_ms_base_set = 1;
        s_safe_assert_ms = now_ms - CTRL_SAFE_REASSERT_MS;   /* 见下方"锁存期间"注释 */
    }

    /* m1（模式页）：执行别的任务登记的"两路手动输出回暂停"（急停、切到自动）。
     * 安全态里不碰风扇——安全态风扇全开，解除时 leave_safe 另行复原。*/
    if (s_manual_reset_req) {
        s_manual_reset_req = 0;
        control_manual_reset(!(s_safety_latch || s_state == CTRL_SAFE));
    }

    /* R1 P1-04：参数落盘连续失败 → 可见报警（提示性，ack 可清）*/
    if (param_persist_fail_count() > 0) tcs_alarm_raise(ALM_EEPROM);

    /* 过热硬切断（任意模式、任意布防态）：先锁存，再由锁存统一门控执行器。
     * 修复 P0-01：原实现只 tcs_alarm_raise，TEC 继续按状态机输出（UI 却写"已停止加热"）。*/
    if (g_tcs.tc1_act > ALM_OVERTEMP_HARD_C) {
        tcs_alarm_raise(ALM_OVERTEMP);
        safety_trip(SAFETY_BIT_OVERTEMP);
        safety_set_ok(SAFETY_BIT_OVERTEMP, 0);
    } else if (g_tcs.tc2_act > ALM_OVERTEMP_HARD_C) {   /* r7f R7-08：TC2 那一路的水温同样硬切断 */
        tcs_alarm_raise(ALM_OVERTEMP);
        safety_trip(SAFETY_BIT_OVERTEMP);
        safety_set_ok(SAFETY_BIT_OVERTEMP, 0);
    } else {
        safety_set_ok(SAFETY_BIT_OVERTEMP, 1);
    }

    /* 卡死值活性判据（M09-F-09 / X04-F-06）：不受布防门控；与上面的过温硬切断同一位置、同一做法——
     * 先锁存，锁存块当拍进 SAFE。样本喂入放在锁存块之前：已经在 SAFE 里时也要继续跟踪，
     * "读数重新开始变化"是 STUCK 自愈与 ack 的依据。*/
    {
        uint8_t m207_src_ok = (uint8_t)(g_tcs.m207_online && !g_tcs.m207_sensor_open);
        uint8_t tc1_stuck, stuck_chn;        /* WP-ZONE：body_stuck 停用（体温读数不驱动任何输出）*/
        uint8_t tc2_stuck;                     /* r7f R7-08：TC2 那一路的水温 */
        stuck_feed(&s_stuck_body, g_tcs.body_temp, now_ms, g_tcs.body_sensor_ok, 0u);
        stuck_feed(&s_stuck_tc1, g_tcs.tc1_act, now_ms, m207_src_ok, 1u);
        stuck_feed(&s_stuck_tc2, g_tcs.tc2_act, now_ms, m207_src_ok, 2u);   /* r7f R7-08；R8-06：TC2 单独一路（idx=2），不再与 TC1 共用统计 */
        tc1_stuck  = (uint8_t)(s_tec_cmd_on[0] && stuck_is(&s_stuck_tc1, now_ms, s_tec_on_since[0]));   /* X03-F-08：读命令意图，不读回显 */
        tc1_stuck  = (uint8_t)(tc1_stuck && stuck_water_is(&s_stuck_tc1, now_ms));   /* 水温窗口 10 分钟（2026-11-26）*/
        tc2_stuck  = (uint8_t)(s_tec_cmd_on[1] && stuck_is(&s_stuck_tc2, now_ms, s_tec_on_since[1]));   /* r7f R7-08：TC2 命令开着 */
        tc2_stuck  = (uint8_t)(tc2_stuck && stuck_water_is(&s_stuck_tc2, now_ms));                     /* 同一水温窗口 */
        /* WP-ZONE（2026-12-10）：这里原先是 body_stuck =（自动模式 HEAT / COOL）且体温读数冻满 30 秒。
         * 自动模式改按分区模拟体温开关阀后，真实体温读数不驱动任何输出，这一路不再判卡死。*/
        /* r7f（独立复核 R7-04）：起步盲窗——TEC 开沿那一刻读数如果已经冻满自己的窗口，直接判卡死。
         * R8-03（独立复核 r8f，2026-11-26）：只保留给**水温**两路。体温这一路的预冻判据撤掉了：
         * 体温窗口只有 30 秒，健康读数在稳态本来就可能冻满 30 秒（F2 实测 30–53 秒），自动模式进
         * HEAT 的当拍就会误进 SAFE（报警还写“水温探头断线”）；而且它把 30 秒宽限——唯一给被控
         * 对象留响应时间的机会——从“开 TEC 后 30 秒”提前到了“开 TEC 那一拍”。水温的长窗口
         * （10 分钟）远大于健康读数的连续不变段，保留预冻不会误报，所以不动（K9c）。
         * R9-03（独立复核 R9，2026-11-26）：预冻改成 30 秒确认窗（stuck_water_prefrozen）——
         * 挂起后读数动过一次就撤销，一次都没动才判。*/
        tc1_stuck  = (uint8_t)(tc1_stuck
                               || (stuck_water_prefrozen(0u, &s_stuck_tc1, now_ms)
                                   && stuck_water_is(&s_stuck_tc1, now_ms)));
        tc2_stuck  = (uint8_t)(tc2_stuck
                               || (stuck_water_prefrozen(1u, &s_stuck_tc2, now_ms)
                                   && stuck_water_is(&s_stuck_tc2, now_ms)));
        /* （原先这里有两段，都只讲"体温先判出来时水温怎么记"：R9-02 的"同拍也冻满长窗口的水温一并记入"，
         * 以及它的退役说明。体温那一路的卡死判据停用后（WP-ZONE 2026-12-10）不存在"体温先判"这回事，
         * 两段随之退役；下面锁存期间"复查水温长窗口"的那一段（R9-02）同理删除——STUCK 只可能由水温
         * 自己判出来，涉事通道在 trip 那一拍就已经记全，复查成了永远的原样重写。）*/
        /* S 线 i3（M09-F-09 的注入档口径）：注入源在生效的那一路读数恒等于人给的值，不判卡死（排在预冻之后）。
         * 交付档装配方不接 stuck_exempt，行为不变。TC1 / TC2 同属"水温"注入源（现场档的 water 命令）。*/
        if (tc1_stuck  && stuck_src_injected(2u)) tc1_stuck  = 0;
        if (tc2_stuck  && stuck_src_injected(2u)) tc2_stuck  = 0;
        if (tc1_stuck || tc2_stuck) {
            tcs_alarm_raise(ALM_SENSOR_OPEN);           /* 两路水温共用借来的这一位 */
            SAFETY_LOCK();
            /* R8-02（独立复核 r8f，2026-11-26）：r7f R7-04 曾在这里用 30 秒短窗口（tc1_pre）把“体温先判出来时
             * 同拍也没动”的水温一并记进涉事通道。健康读数的稳态本来就会 30–53 秒逐位不变（真机 F2 实测），
             * 于是体温探头一次卡死之后，设备要等**正常不动**的水温动一下才肯退出 SAFE（ack 也不行），
             * 屏上报警还写错通道。现在只由水温自己的判据决定是否记入（长窗口 10 分钟，见 tc1_stuck /
             * tc2_stuck）：真冻住的那一路照样记；注入档的豁免也走 tc1_stuck（stuck_src_injected(2)）。*/
            s_stuck_chn |= (uint8_t)((tc1_stuck ? 2u : 0u) | (tc2_stuck ? 4u : 0u));
            SAFETY_UNLOCK();
            safety_trip(SAFETY_BIT_STUCK);
        }
        SAFETY_LOCK();
        stuck_chn = stuck_chn_latched(s_safety_latch);
        SAFETY_UNLOCK();
        safety_set_ok(SAFETY_BIT_STUCK, stuck_recovered(now_ms, stuck_chn));
    }

    /* 锁存期间：任何模式都不再评估，直接停在 SAFE，并按 CTRL_SAFE_REASSERT_MS 重申 TCSW=0。
     * P1-09（i3 收口，2026-11-26）：进入沿的关断与这里的重申都走 ops.tec_force → m207_tec_force：
     * 不占普通队列，模块离线也受理（服务侧记保持位，复联第一帧补发，先于普通队列放行）。
     * 离线期本处的重申不产生帧——它的作用是每 500ms 再敲一次安全关断通道，让服务侧的保持位
     * 一直是"有关断还没送到执行器"；读回到关之后服务侧自己解除保持。*/
    /* 通信类故障自动恢复（见 COMM_AUTO_RECOVER_MS 注释）。必须放在"锁存即返回"之前，
     * 且健康判据直接取 g_tcs（s_safety_ok 在锁存期间不刷新）。
     * 计时器只在"有锁存"期间累计：无锁存时清零，避免上次锁存的时间戳让下一次一进锁存
     * 就满足 2s（单测里连跑多段会踩到，现场表现为"刚跳 SAFE 又自己弹回"）。*/
    if (!s_safety_latch) s_comm_ok_since = 0;
    if (s_safety_latch) {
        uint8_t comm_ok = (uint8_t)(g_tcs.body_sensor_ok && g_tcs.m207_online
                                    && !g_tcs.m207_sensor_open
                                    && !water_overtemp());   /* r7f R7-08：两路水温 */
        /* 通信类位各看各的源：失联类看 comm_ok，STUCK 只看涉事通道的读数是否重新开始变化。
         * 锁存里没有 STUCK 时与原先逐位等价（ready 恒为"全部失联类位"或 0）。*/
        uint8_t stuck_chn;
        uint8_t ready;
        SAFETY_LOCK();
        stuck_chn = stuck_chn_latched(s_safety_latch);
        SAFETY_UNLOCK();
        ready = (uint8_t)((comm_ok ? (uint8_t)(SAFETY_BIT_BODY_LOST | SAFETY_BIT_M207_LOST) : 0u)
                          | (stuck_recovered(now_ms, stuck_chn) ? SAFETY_BIT_STUCK : 0u));
        if ((s_safety_latch & SAFETY_COMM_MASK) != 0
            && (uint8_t)(s_safety_latch & (uint8_t)~ready) == 0) {
            if (now_ms == 0) {
                /* 复核 B3：0 是"时间基准未建立"，不能当时间戳——否则 0-1 溢出成立即自愈 */
            } else if (!s_comm_ok_since) {
                s_comm_ok_since = now_ms;
            } else if ((uint32_t)(now_ms - s_comm_ok_since) >= COMM_AUTO_RECOVER_MS) {
                uint8_t emptied;          /* 这次自愈把锁存清空了（没有急停/超温留着）*/
                SAFETY_LOCK();
                s_safety_latch &= (uint8_t)~SAFETY_COMM_MASK;
                if (!(s_safety_latch & SAFETY_BIT_STUCK)) s_stuck_chn = 0;   /* 涉事通道随锁存位一起清 */
                emptied = (uint8_t)(s_safety_latch == 0);
                SAFETY_UNLOCK();
                alarm_clear_bits((uint16_t)(ALM_M207 | ALM_BODY_SENSOR | ALM_SENSOR_OPEN));
                safety_persist_now();
                s_comm_ok_since = 0;
                /* 清空后本拍就会走到 leave_safe：只有这种"自愈退出"才允许复原 TEC2 */
                s_exit_by_recover = emptied;
#ifdef ESP_PLATFORM
                ESP_LOGW("ctrl", "comm fault auto-recovered (%ums healthy; estop/overtemp stay manual)",
                         (unsigned)COMM_AUTO_RECOVER_MS);
#endif
                (void)COMM_AUTO_RECOVER_MS;
            }
        } else {
            s_comm_ok_since = 0;
        }
    }

    if (s_safety_latch) {
        /* 期间模块掉线 / 探头断线 / 冒出别的危险源 → 模块侧状态不再可信，退出后不复原 TEC2 */
        if (!g_tcs.m207_online || g_tcs.m207_sensor_open
            || (s_safety_latch & (uint8_t)~SAFETY_BIT_BODY_LOST)) {
            s_restore_tec2_ok = 0;
        }
        /* 进入沿立刻断输出；之后按 CTRL_SAFE_REASSERT_MS 重申（节拍是 100ms，重申仍是 500ms）。
         * 首拍 s_safe_assert_ms 已在时间基准建立时置成"过期"，保证上电恢复的锁存第一拍就断输出。*/
        if (s_state != CTRL_SAFE || (uint32_t)(now_ms - s_safe_assert_ms) >= CTRL_SAFE_REASSERT_MS) {
            s_safe_assert_ms = now_ms;
            enter_safe();
        }
        return;
    }

    /* F1/F2：传感器丢失 / M207 失联 → SAFE（含手动模式；M207 有 5s 上电宽限）
     * WP-A.5 commissioned：未布防（默认）→ 只记状态沿（上位机可查询），不置报警位
     * 不进 SAFE；布防后同一异常立即进完整 FMEA。 */
    /* M12-F-01：通道传感器断线（模块报 errcode=2、参数族隐藏）时 M207 仍"在线"，
     * tc1_act 只是冻结值——过温判据对它完全失效。按"温度源丢失"处理，与失联同级。*/
    uint8_t m207_src_lost = (uint8_t)((!g_tcs.m207_online) || g_tcs.m207_sensor_open);
    uint8_t m207_fault = (uint8_t)(m207_src_lost && (now_ms - s_boot_ms >= CTRL_BOOT_GRACE_MS));
    uint8_t sensor_fault = (!g_tcs.body_sensor_ok) || m207_fault;
    static uint8_t s_unarmed_fault_prev;
    if (sensor_fault && !commissioned()) {
        if (!s_unarmed_fault_prev) {
            s_unarmed_fault_prev = 1;   /* 沿标记（PC 单测/统计可见；日志由各传感器驱动侧打）*/
        }
    } else {
        s_unarmed_fault_prev = 0;
    }
    if (sensor_fault && commissioned()) {
        if (!g_tcs.body_sensor_ok) { tcs_alarm_raise(ALM_BODY_SENSOR); safety_trip(SAFETY_BIT_BODY_LOST); }
        if (m207_fault) {
            /* 语义分离（2026-11-16）：通信失联与探头开路是两种故障，报两句话。
             * SAFE 走同一条锁存（SAFETY_BIT_M207_LOST 表示"温度源不可用"）。*/
            if (!g_tcs.m207_online)     tcs_alarm_raise(ALM_M207);
            if (g_tcs.m207_sensor_open) tcs_alarm_raise(ALM_SENSOR_OPEN);
            safety_trip(SAFETY_BIT_M207_LOST);
        }
        enter_safe();
        return;
    }
    /* 源恢复位：供 ack 判定"能否清锁存"（未布防时也维护，避免急停 ack 被误阻）*/
    safety_set_ok(SAFETY_BIT_BODY_LOST, g_tcs.body_sensor_ok);
    safety_set_ok(SAFETY_BIT_M207_LOST, (uint8_t)(g_tcs.m207_online && !g_tcs.m207_sensor_open));

    if (s_state == CTRL_SAFE) {
        /* SAFE 退出：双恢复 + 人工确认（急停自持需 ack）*/
        if (safe_sources_recovered() && !s_estop_latch && tcs_alarm_active(ALM_BODY_SENSOR) == 0
            && tcs_alarm_active(ALM_M207) == 0 && tcs_alarm_active(ALM_SENSOR_OPEN) == 0
            && tcs_alarm_active(ALM_OVERTEMP) == 0    /* 复核 B4：显式依赖，别靠锁存门隐式兜底 */
            && tcs_alarm_active(ALM_ESTOP) == 0) {
            leave_safe(now_ms);      /* 复原故障前的风扇 / 手动 TEC2（见 enter_safe 上方注释）*/
        }
        return;
    }

    /* r7f（独立复核 R7-03，2026-11-26）：自动模式 COOL / HEAT 下风扇与状态机的输出联动，每拍重申一次。
     * 手动模式本来就有 control_manual_poll 的 fan_link 每拍重申；自动模式原先只在进 COOL / HEAT 那一拍
     * 开一次风扇——网页 / 屏上点一下风扇就把风扇关了，TEC 继续按状态机运行，直到下一次状态迁移，
     * 剩余保护只剩 48°C 硬切断和模块自身保护。放这里：安全态在上面已返回（TEC 命令必为 0）。
     * 只管状态机自己的 COOL / HEAT：自动 IDLE 下网页旧命令开的 TEC2 不在此列（F 模式页 D3 的已知项；
     * W2-20 的"TEC2 复原后风扇归状态机管"也保持不变）。*/
    if (!g_tcs.fan_on && g_tcs.mode != 0 && (s_auto_on[0] || s_auto_on[1])) out_fan(1);

    /* 手动模式：状态机旁路（输出保持人工值）*/
    if (g_tcs.mode == 0) {
        goto_state(CTRL_IDLE);
        /* WP-ZONE：刚从自动退回手动——自动开着的那两路 TEC 关、风扇关；阀保持原状，交给手动页。
         * 手动那边"方向键"管不了一种通道：规则开着的那一路在手动逻辑里是"不是模式页设的"，
         * 点"暂停"不会关它——所以退回手动时就把自动输出收干净，不让它变成没人管的输出。*/
        if (s_auto_engaged) {
            s_auto_engaged = 0;
            auto_release();
        }
        /* m1（模式页）：两路 TEC 按手动参数驱动（只在变化时下发）+ 风扇联动，见 control_manual.c */
        control_manual_poll();
        return;
    }

    /* WP-ZONE：进自动模式的第一拍——两路全关，输出交给分区规则（见 auto_release）*/
    if (!s_auto_engaged) {
        s_auto_engaged = 1;
        auto_release();
    }

    /* M06-F-06：没有有效体温样本时不得启动/继续自动冷热输出（未布防也一样）。
     * 上电默认 body_temp=0.0 曾是"合法样本"：auto 首个 500ms 评估就按 0°C 开 HEAT，
     * 传感器没接也照样加热。已输出的通道先归零、风扇停，再停在 IDLE 等样本。
     * WP-ZONE 起自动判据不读体温，这一条按原样留着当联锁：体温探头不在，自动模式不出力。*/
    if (!g_tcs.body_sensor_ok) {
        auto_release();                     /* 两路里开着的都关、风扇关 */
        goto_state(CTRL_IDLE);
        return;
    }

    auto_evaluate(now_ms);
}

ctrl_state_t control_state(void) { return s_state; }

uint32_t control_ms_from_us(int64_t us)
{
    /* 先把微秒截成 int32 再除是错的：开机 35 分 47 秒（2^31 µs）后它变成负数，毫秒时间戳
     * 从 2147483 直接跳到 4292789813——相当于倒退 71 分钟，此后回跳前记的时间戳做无符号
     * 差值全都"早已到期"（2s 自愈、5s 上电宽限立即成立）。必须用 64 位除。
     * （独立复核 P1-2，2026-11-24；原先写在 control_service.c 里，主机测不到。）*/
    return (uint32_t)((uint64_t)us / 1000u);
}

/* ====== 安全锁存/急停投递读侧（console/网页/诊断）====== */
uint8_t control_safety_latched(void) { return s_safety_latch; }
void    control_safety_trip(uint8_t bit) { safety_trip(bit); }

#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
/* S 线 i3（条目 8）：体温 / 水温读数"逐位不变"的最长连续时长（毫秒；含正在进行的这一段）。
 * which：1 = 体温、2 = TC1 水温、3 = TC2 水温（R8-06：两路水温分开统计，不再混在一起）。
 * 只给 mstat 读，不参与判据；交付档不编译。*/
uint32_t control_stuck_max_ms(uint8_t which, uint32_t now_ms)
{
    uint8_t i;
    const stuck_src_t *c;
    uint32_t mx;
    if (which < 1u || which > 3u) return 0;
    i = (uint8_t)(which - 1u);
    c = (which == 1u) ? &s_stuck_body : (which == 2u) ? &s_stuck_tc1 : &s_stuck_tc2;
    mx = s_stuck_max_ms[i];
    if (c->last_change && now_ms > c->last_change) {
        uint32_t cur = now_ms - c->last_change;
        if (cur > mx) mx = cur;
    }
    return mx;
}
#endif

/* m1（模式页）：快照用的"输出方向"（低半字节第一路、高半字节第二路）。
 *   通道关 → 暂停；自动模式第一路 → 状态机（COOL 制冷 / HEAT 制热）；
 *   手动模式 → 实际已下发的手动方向；通道开着但不是模式页设的（网页 / 台架的旧命令）→ TEC_DIR_EXT。*/
uint8_t control_tec_dir(uint8_t ch)
{
    uint8_t on, d;
    if (ch == 1u)      on = (uint8_t)(g_tcs.tec1_on ? 1u : 0u);
    else if (ch == 2u) on = (uint8_t)(g_tcs.tec2_on ? 1u : 0u);
    else               return TEC_DIR_PAUSE;
    /* i3（P1-09 收口，2026-11-26）：该通道的开关状态不可信（模块离线）→ 暂停。这时 g_tcs.tecN_on
     * 只是本端的命令意图，上一次的方向还在里面，但执行器实际在做什么无从得知。屏另据快照的
     * tec_known 位把这一路画成"未知"。M16；变异 C13。*/
    if (!(tec_known_now() & (uint8_t)(1u << (ch - 1u)))) return TEC_DIR_PAUSE;
    if (!on) return TEC_DIR_PAUSE;
    /* WP-ZONE + 两路同向（2026-12-10）：自动模式规则开着的那一路，方向 = 当前相位（两路一起制冷或
     * 一起制热）。不是规则开的（网页 / 台架的旧命令）照旧报下面的 EXT。*/
    if (g_tcs.mode != 0u) {
        if (s_auto_on[ch - 1u]) return (s_auto_phase == ZONE_PHASE_HEAT) ? TEC_DIR_HEAT : TEC_DIR_COOL;
    }
    d = control_manual_dir(ch);
    return (uint8_t)(d ? d : TEC_DIR_EXT);
}

#ifdef TCS_UNIT_TEST
void control_test_trip(uint8_t bit) { safety_trip(bit); }
/* WP-ZONE 单测钩子：直接摆某个分区的模拟体温 / 整个阀字节——经命令只能一步步加减、逐个切换，用例要的是
 * "摆出一个分区要冷 / 要热"和"阀全关"。带锁写；分区下标非法时什么都不做。只在单测构建可见。*/
void control_test_zone_set(int zone, uint16_t t)
{
    ZONE_LOCK();
    if (zone_idx_ok(zone)) s_zone.t[zone] = t;
    ZONE_UNLOCK();
}
void control_test_valve_set(uint8_t valve)
{
    ZONE_LOCK();
    s_zone.valve = valve;
    ZONE_UNLOCK();
}
#endif
