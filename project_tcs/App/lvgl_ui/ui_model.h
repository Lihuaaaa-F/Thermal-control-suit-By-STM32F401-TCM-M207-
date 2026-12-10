/**
 * ui_model.h — 界面的纯逻辑：连接视图 / 状态胶囊 / 横幅选型 / 确认反馈 / 主页差分
 *
 * 零 LVGL、零 HAL：输入是主循环喂进来的原始事实（ui_in_t），输出是可直接画的结构。
 * 这样"主控断了屏幕该显示什么""点确认后该提示什么"能在主机上单测（tests/test_ui_model.c），
 * 不再靠上板用眼睛猜。绘图在 tui*.c / ui_common.c。
 */
#ifndef UI_MODEL_H
#define UI_MODEL_H

#include <stdint.h>
#include <stddef.h>
#include "tcs_proto.h"       /* ALM_* */

#ifdef __cplusplus
extern "C" {
#endif

/* ====== 输入：每拍喂进来的原始事实 ====== */
#define UI_LINK_STALE_MS   500u          /* 这么久没有主控快照 = 主控断开（与 g_tcs.esp_link_ok 同口径）*/
#define UI_LINK_NEVER      0xFFFFFFFFu   /* 上电后从未收到快照 */

typedef struct {
    uint32_t now_ms;
    uint32_t snap_age_ms;                /* 距最近一帧快照的毫秒数；UI_LINK_NEVER = 从未收到 */
    uint32_t snap_seq;                   /* 最近一帧快照的序号（确认反馈靠它判断"来过新帧"）*/
    uint8_t  m207_online;                /* 以下三项取自最近一帧快照：只在主控在线时有意义 */
    uint8_t  body_ok;
    uint8_t  sensor_open;
    uint16_t alarm;
    uint8_t  mode;                       /* 0 手动 / 1 自动 */
    uint8_t  fan, tec1, tec2;            /* 执行器开关（同样只在主控在线时有意义）*/
    float    tc1_act, tc2_act, body;    /* 两路水温与体温读数 */
    uint8_t  estop_local;               /* 屏端已记下急停（本地锁存，或报警位里有——含主控回传的）*/
    uint8_t  estop_peer;                /* 最近一帧主控快照里有急停位 = 主控已执行 */
    /* S 线 i3（条目 11）：链路不新鲜、且"被版本校验拒掉的快照"计数还在涨 = 主控在发帧、屏不收，
     * 多半是两端协议版本不配对。由 tui.c 用 ui_vr_mismatch() 算出后填进来（纯逻辑）。*/
    uint8_t  ver_mismatch;
    /* m1"模式"页（2026-11-26）：两路 TEC 的输出方向与电学量，取自主控快照（0x20 / 0x21）。
     * 方向是协议值 TCS_TEC_DIR_*（0 暂停 1 制冷 2 制热 3 开着但不是模式页设的）；只在主控在线时有意义。*/
    uint8_t  dir1, dir2;
    uint8_t  tec_valid;                 /* bit0 = TEC1 电压电流有效；bit1 = TEC2 */
    float    tec_v1, tec_i1;            /* V（制热为负）/ A */
    float    tec_v2, tec_i2;
    /* S 线 i3（2026-11-26；P1-09 收口）：该路 TEC 开关状态是否可信（快照 0x20.tec_known）。
     * bit0 = TEC1 bit1 = TEC2；0 = 主控的 M207 离线、无从得知——这一路显示"未知"，不显示"运行 / 停止"。
     * 默认（没填）是 0 = 未知：宁可少显示，不可把"不知道"画成"已关"。只在主控在线时有意义。*/
    uint8_t  tec_known;
    /* WP-PUMP（2026-12-07）：两路水泵，取自主控快照（0x20 偏移 39 / 0x21 的 TCS_D_PUMP）。
     * 同样只在主控在线时有意义；页面按"主控在不在"决定画状态还是画未知。*/
    uint8_t  pump_on;                    /* bit0 = 泵1 在转，bit1 = 泵2（主控回读的实际输出）*/
    uint8_t  pump_mode;                  /* bits0-1 = 泵1、bits2-3 = 泵2 的设置：TCS_PUMP_MODE_AUTO / ON / OFF */
    uint8_t  pump_warn;                  /* bit0 = 泵1、bit1 = 泵2：TEC 在转却被强制关（主控判定的告警）*/
    /* WP-ZONE（2026-12-09，老师新要求）：四个分区的体温（模拟值）与两路泵各自的四个分区阀（同样是模拟的开关）。
     * 取自主控快照末尾（协议 v4 的 0x20 / 0x21）。同样只在主控在线时有意义。
     * zone_tgt 来自屏端注册表镜像（参数 0x0B..0x0E：分区目标温度）；tank_hot 是水箱名字的记忆（见 ui_tank_remember）。*/
    float    zone[4];                      /* 分区 0..3（腋下 / 前胸 / 后背 / 手臂）的体温 */
    float    zone_tgt[4];                  /* 分区目标温度 */
    uint8_t  valve;                        /* bit0-3 = 泵1 的分区 0..3 阀，bit4-7 = 泵2；1 = 开 */
    uint8_t  tank_hot;                     /* bit0 = TEC1 这一路叫热水箱，bit1 = TEC2 */
    /* 2026-12-10（用户要求）：手动模式两路 TEC 的目标温度（参数 0x0F 制冷 / 0x10 制热的屏端镜像）。
     * 主控把它写进 M207 的设定温度；主页每张水箱卡的"设定"按水箱身份取这两个（ui_tank_target）。*/
    float    cool_tgt, heat_tgt;
} ui_in_t;

/* ====== 连接视图 ====== */
typedef enum { UI_LINK_UP = 0, UI_LINK_DOWN, UI_LINK_NEVER_SEEN } ui_link_t;
typedef enum { UI_SRC_OK = 0, UI_SRC_LOST, UI_SRC_UNKNOWN } ui_src_t;

typedef struct {
    ui_link_t link;      /* 主控（ESP32）链路 */
    ui_src_t  module;    /* 温控模块 + 水温探头：任一不正常即 LOST */
    ui_src_t  body;      /* 体温传感器 */
    uint32_t  down_ms;   /* 主控不在时已断开多久；从未收到 = 开机至今 */
    uint8_t   stale;     /* 1 = 屏上数值是陈旧数据（应转灰，不能当实时值看）*/
} ui_link_view_t;

ui_link_view_t ui_link_view(const ui_in_t *in);

/* 状态胶囊：文案 + 灯色 */
typedef enum { UI_LED_GREEN = 0, UI_LED_GRAY, UI_LED_YELLOW, UI_LED_RED } ui_led_t;

void ui_status_ctrl  (const ui_link_view_t *lv, char *text, size_t cap, ui_led_t *led);
void ui_status_module(const ui_link_view_t *lv, char *text, size_t cap, ui_led_t *led);

/* ====== 横幅 ====== */
typedef enum {
    UI_BN_NONE = 0,
    UI_BN_LINK_LOST,     /* 主控连接中断：本地判定，压过一切（其余状态都不可信）*/
    UI_BN_ESTOP_UNSENT,  /* 急停已记下但没送到主控（链路断着）：比"连接中断"本身更要紧 */
    UI_BN_ESTOP,         /* 急停：主控已执行，必须人工解除 */
    UI_BN_ESTOP_PENDING, /* 急停指令已发出，主控快照里还没有这一位 */
    UI_BN_OVERTEMP,      /* 超温：必须人工解除 */
    UI_BN_PUMP_WARN,     /* WP-PUMP：TEC 运行时水泵被强制关——切回自动 / 打开后自己消失，确认不掉 */
    UI_BN_AUTO,          /* 体温 / 模块 / 探头：源恢复后自动恢复 */
    UI_BN_INFO,          /* 提示级：未布防时传感器不在、参数校验失败 */
    UI_BN_SERVICE,       /* S 线 i3：有后台服务没能启动（ALM_SERVICE）——确认不掉，要断电重启 */
    UI_BN_VER_MISMATCH,  /* S 线 i3：主控固件与屏的协议版本不配对（屏在收帧、但全被版本校验拒掉）*/
} ui_bn_kind_t;

/* S 线 i3（条目 11）：版本拒收计数的变化跟踪（纯逻辑，tests/test_ui_mismatch.c 直接编）。
 * 每拍喂一次最新计数；返回 1 = 计数在 UI_VR_WINDOW_MS 之内涨过（链路不新鲜期间"还在涨"）。*/
typedef struct {
    uint32_t last_cnt;       /* 上一次看到的计数 */
    uint32_t last_change_ms; /* 计数最近一次变化的时刻 */
    uint8_t  have;           /* 是否已经有基准（首拍只建基准，不下结论）*/
} ui_vr_t;
uint8_t ui_vr_mismatch(ui_vr_t *v, uint32_t cnt, uint32_t now_ms);

typedef enum { UI_BN_TAP_NONE = 0, UI_BN_TAP_ACK, UI_BN_TAP_HINT } ui_bn_tap_t;

typedef struct {
    ui_bn_kind_t kind;
    uint8_t      red;            /* 1 红底（需要人处理）；0 黄底（会自己好 / 提示）*/
    ui_bn_tap_t  tap;            /* 点击行为：发确认 / 只给提示 / 无 */
    char         title[40];      /* 第一行（UTF-8：一个汉字 3 字节，别按字数开小了）*/
    char         detail[80];     /* 第二行：告诉使用者现在怎样、接下来会怎样 */
    uint8_t      extra;          /* 除本条外还有几条报警 */
} ui_banner_t;

/* 选一条最该给使用者看的横幅。没有任何要提示的 → kind = UI_BN_NONE。*/
void ui_banner_select(const ui_in_t *in, const ui_link_view_t *lv, ui_banner_t *out);
/* 点击横幅后浮出的提示语 */
const char *ui_banner_tap_hint(const ui_banner_t *b);

/* ====== 点击"解除 / 恢复"后的反馈 ====== */
#define UI_ACK_SETTLE_MS  450u          /* 点击后至少等这么久（≥2 个快照周期）再下结论 */
#define UI_ACK_TIMEOUT_MS 800u          /* 这么久还没来任何新快照 = 主控没回话 */

typedef struct {
    uint8_t  waiting;
    uint32_t sent_ms;
    uint32_t seq_at_send;        /* 发送时的快照序号：变了才说明"主控处理过了"*/
} ui_ack_t;

typedef enum {
    UI_ACK_WAIT = 0,             /* 还在等主控回话 */
    UI_ACK_ALL_CLEAR,            /* 报警全部解除 */
    UI_ACK_PARTIAL,              /* 有残留（still 里是没解除的位）*/
    UI_ACK_NO_REPLY,             /* 主控没回话（链路断）*/
} ui_ack_result_t;

void            ui_ack_start(ui_ack_t *a, const ui_in_t *in);
ui_ack_result_t ui_ack_poll(ui_ack_t *a, const ui_in_t *in, uint16_t *still);
/* 放弃等待（切页、关弹窗时）：之后不再出任何提示 */
void            ui_ack_cancel(ui_ack_t *a);
/* 没解除的报警位 → 人话原因（"体温传感器仍失联"）；没有可解释的位返回 NULL */
const char *ui_ack_reason(uint16_t still, const ui_link_view_t *lv);

/* ====== 主页差分：哪些块需要重画 ====== */
typedef struct {
    ui_link_t link;
    ui_src_t  module;
    ui_src_t  body;
    uint8_t   mode;
    uint8_t   fan;
    uint8_t   tec1;
    uint8_t   tec2;
    uint8_t   estop;             /* 急停已记下（主控断了也算）：急停键变灰 */
    uint8_t   tec_known;         /* S 线 i3：bit0 = TEC1 bit1 = TEC2 的开关状态可信；主控不在时为 0 */
    uint8_t   pump_warn;         /* WP-PUMP：bit0 = 泵1、bit1 = 泵2 强关告警（主页胶囊画红）；主控不在时为 0 */
    uint8_t   pump1, pump2;      /* WP-PUMP：两路水泵在转（主页"泵开 / 泵关"胶囊）；主控不在时为 0（画"泵？"）*/
    uint8_t   tank_hot;          /* WP-ZONE：水箱名字的记忆（ui_in_t.tank_hot 原样带过来）；主控不在时沿用上一次的 */
} ui_home_t;

#define UI_H_LINK   (1u << 0)   /* 顶栏状态条（主控 / 模块两枚胶囊一起重画）*/
#define UI_H_MODULE (1u << 1)   /* 模块在线态：水箱数值 "--.-"、TEC 胶囊 */
#define UI_H_BODY   (1u << 2)   /* 体温传感器态：体温卡样式 */
#define UI_H_MODE   (1u << 3)
#define UI_H_FAN    (1u << 4)
#define UI_H_TEC1   (1u << 5)
#define UI_H_TEC2   (1u << 6)
#define UI_H_ESTOP  (1u << 7)
#define UI_H_TECK   (1u << 8)   /* S 线 i3：某一路 TEC 的开关状态在"可信 / 未知"之间变了：TEC 胶囊重画 */
#define UI_H_PUMP   (1u << 9)   /* WP-PUMP：某一路水泵的开关 / 强关告警变了：泵胶囊重画（页面自己看是哪一路）*/
#define UI_H_NAME   (1u << 10)  /* WP-ZONE：某一路水箱改叫冷水箱 / 热水箱了：卡标题重画 */

void     ui_home_state(const ui_in_t *in, const ui_link_view_t *lv, ui_home_t *out);
uint32_t ui_home_diff(const ui_home_t *was, const ui_home_t *now);   /* 位或：UI_H_* */

/* ====== m1"模式"页（用户 2026-11-26 定的新功能）======
 * 首页的模式键改成"显示当前模式、点击进模式页"；模式页上手动模式两路 TEC 各点"制冷 / 暂停 / 制热"，
 * 手动 / 自动两页都显示功率。这里只做判定与文案，画在 tui_p4_mode.c。 */

/* 首页模式键：文字恒为当前模式（"手动" / "自动"）；主控断开时不可点（文字由页面保持上一次的）*/
void ui_mode_key(uint8_t online, uint8_t mode, char *text, size_t cap, uint8_t *enabled);

typedef enum {
    UI_TD_UNKNOWN = 0,   /* 主控断开 / 没数据 */
    UI_TD_PAUSE,
    UI_TD_COOL,
    UI_TD_HEAT,
    UI_TD_EXT,           /* 通道开着，但不是"模式"页设的方向（网页 / 台架的旧命令）*/
} ui_tec_dir_t;

typedef struct {
    ui_link_t    link;
    uint8_t      manual;            /* 1 = 手动模式（主控在线时才有意义）*/
    uint8_t      safe;              /* 1 = 主控在安全态 / 急停 / 超温 / 模块或探头报警未解除 */
    uint8_t      estop;             /* 急停已记下：急停键变灰（主控断了也按屏端自己的记号画）*/
    ui_tec_dir_t dir[2];            /* 下标 0 = TEC1，1 = TEC2；主控断开 = UI_TD_UNKNOWN */
    uint8_t      elec_ok[2];        /* 1 = 该路电压电流有效（可以显示功率）*/
    uint8_t      keys_on;           /* 1 = 三个方向键可点（手动 + 主控在线 + 不在安全态）*/
    uint8_t      fan;               /* 风扇开关状态。2026-12-10 起手动模式下任何状态都能切（含 TEC 运行中、安全态里）：
                                     * 原先的 fan_locked（TEC 运行中不可关）随用户要求取消*/
} ui_mode_state_t;

#define UI_M_LINK   (1u << 0)   /* 链路在/不在：整页重画 */
#define UI_M_MODE   (1u << 1)   /* 手动 / 自动：版面不同 → 整页重建 */
#define UI_M_SAFE   (1u << 2)   /* 安全态变了：方向键能不能点跟着变 */
#define UI_M_ESTOP  (1u << 3)
#define UI_M_DIR1   (1u << 4)
#define UI_M_DIR2   (1u << 5)
#define UI_M_ELEC1  (1u << 6)
#define UI_M_ELEC2  (1u << 7)
#define UI_M_FAN    (1u << 8)

/* 协议里的方向值 → 枚举（大于 3 的都算"开着但不是模式页设的"）*/
ui_tec_dir_t ui_mode_dir_of(uint8_t d);
void         ui_mode_state(const ui_in_t *in, const ui_link_view_t *lv, ui_mode_state_t *out);
uint32_t     ui_mode_diff(const ui_mode_state_t *was, const ui_mode_state_t *now);   /* 位或：UI_M_* */

/* 方向键的样式。ch = 0/1 指定哪一路——每路只看自己的方向（2026-11-27 用户现场：
 * TEC1 暂停而 TEC2 制冷时，TEC1 的"制冷"键曾被另一路点亮；原实现两路共用一个循环）*/
#define UI_MD_BTN_NORMAL  0     /* 普通样式 */
#define UI_MD_BTN_ON      1     /* 当前生效的方向：高亮 */
#define UI_MD_BTN_OFF     2     /* 主控断开：置灰不可点 */
int ui_mode_btn_style(const ui_mode_state_t *s, int ch, ui_tec_dir_t btn);

/* 一行的状态文字："暂停" / "制冷中" / "制热中" / "输出中" / "未知" */
const char *ui_mode_dir_text(ui_tec_dir_t d);

/* 功率主数字（W，一位小数）与电压电流小字（各两位）。数据缺失或主控断开 → "未知"，返回 0 */
int ui_mode_power(const ui_in_t *in, const ui_mode_state_t *s, int ch,
                  char *power, size_t pcap, char *vi, size_t vcap);

/* 点方向键 / 风扇键之前先问：返回 NULL = 可以发；否则返回该提示的话（不发帧）
 * 风扇键（2026-12-10，用户要求"手动模式下所有情况都可以手动控制"）：只拦"主控不在"。TEC 运行中、
 * 安全态里都能切——主控的风扇联动只在 TEC 启动的那一沿开一次，之后以用户为准。
 * （模式页只有手动页有风扇键；首页风扇卡两页都在，另见 ui_home_fan_block）*/
const char *ui_mode_tap_block(const ui_mode_state_t *s);
const char *ui_mode_fan_block(const ui_mode_state_t *s);
/* r7f（独立复核 R7-06，2026-11-26）：首页风扇卡片点击前同样先问一句（链路不新鲜 → 提示、不发 0x15）。
 * 2026-12-10：自动模式下风扇是自动输出的一部分（主控拒绝切换，回 -2）→ 提示"由主控自动控制"。
 * 原先这两种情况都是照发帧、不等应答、不提示，用户看到的就是"点了没反应"。
 * 手动模式下所有状态都放行（含安全态：急停后风扇先开着，可以从这里关掉）。*/
const char *ui_home_fan_block(const ui_home_t *s);

/* 点"制冷 / 制热 / 暂停"之后：以主控回读的实际输出为准，不抢先高亮 */
typedef struct {
    uint8_t  waiting;
    uint32_t sent_ms;
    uint32_t seq_at_send;        /* 点击那一刻的快照序号：变了才说明来过新帧 */
    uint8_t  dir;                /* 要的方向（协议值 0 / 1 / 2）*/
} ui_mode_cmd_t;

typedef enum {
    UI_MC_WAIT = 0,
    UI_MC_DONE,                  /* 主控回读已经是这个方向 */
    UI_MC_NO_REPLY,              /* 主控没回话（链路断 / 没来新快照）*/
    UI_MC_SAFE,                  /* 安全态下不可操作 */
    UI_MC_NOT_MANUAL,            /* 不在手动模式 */
    UI_MC_REJECTED,              /* 其它原因没接受 */
} ui_mode_cmd_result_t;

void                  ui_mode_cmd_start(ui_mode_cmd_t *c, const ui_in_t *in, uint8_t dir);
ui_mode_cmd_result_t  ui_mode_cmd_poll(ui_mode_cmd_t *c, const ui_in_t *in, ui_tec_dir_t now);
const char           *ui_mode_cmd_hint(ui_mode_cmd_result_t r);

/* ====== WP-PUMP（2026-12-07）：模式页"水泵"标签页 ======
 * 两路水泵各三个键"自动 / 开 / 关"。与 TEC 方向键的三点不同：
 *   ① 不分手动 / 自动温控模式——水泵的自动跟"TEC 在转或这一路有阀开着"走（WP-ZONE 起），任何模式下都可以改；
 *   ② 急停 / 超温时主控在安全态、两泵先强制开；2026-12-10 起（用户要求）安全态里也能手动开关——进安全态的
 *      那一拍两泵先强制运行，用户点过哪一路，哪一路就按用户的设置走；
 *   ③ 没有方向，只有设置（AUTO / ON / OFF）与实际输出两件事：高亮跟设置，"运行 / 停止"跟实际输出。
 * 模式码与协议 TCS_PUMP_MODE_* 同值（0 自动 / 1 开 / 2 关）。画在 tui_p4_mode.c。 */
typedef struct {
    ui_link_t link;
    uint8_t   safe;              /* 1 = 安全类报警未解除（与 ui_mode_state_t.safe 同一口径）：主控若在安全态，两泵先强制开 */
    uint8_t   trip;              /* 1 = 急停 / 超温锁存中：阀键点了不发帧（ui_valve_tap_block）。泵键 2026-12-10 起不看它 */
    uint8_t   on[2];             /* 下标 0 = 泵1（TEC1），1 = 泵2（TEC2）：实际输出 */
    uint8_t   mode[2];           /* 当前设置：UI_PUMP_AUTO / ON / OFF */
    uint8_t   warn[2];           /* 1 = TEC 在转或有阀开着，却被强制关 */
} ui_pump_state_t;

#define UI_PUMP_AUTO TCS_PUMP_MODE_AUTO
#define UI_PUMP_ON   TCS_PUMP_MODE_ON
#define UI_PUMP_OFF  TCS_PUMP_MODE_OFF

#define UI_P_LINK   (1u << 0)   /* 链路在/不在：整页重画 */
#define UI_P_SAFE   (1u << 1)
#define UI_P_ON     (1u << 2)   /* UI_P_ON << ch */
#define UI_P_MODE   (1u << 4)   /* UI_P_MODE << ch */
#define UI_P_WARN   (1u << 6)   /* UI_P_WARN << ch */

void        ui_pump_state(const ui_in_t *in, const ui_link_view_t *lv, ui_pump_state_t *out);
uint32_t    ui_pump_diff(const ui_pump_state_t *was, const ui_pump_state_t *now);   /* 位或：UI_P_* */

/* 三个键的样式：当前设置那一个高亮；主控断开全部置灰 */
int ui_pump_btn_style(const ui_pump_state_t *s, int ch, int mode);

/* 实际输出的文字："运行" / "停止"；安全态下被主控强制开 = "强制运行"（设置停在"关"或"自动"时才这么写，
 * 设置是"开"时泵转就是设置的结果，仍写"运行"；用户在安全态里点了"关"，泵停了，就写"停止"）；
 * TEC 在转或有阀开着却被强制关 = "强关告警"；主控断开 = "未知" */
const char *ui_pump_state_text(const ui_pump_state_t *s, int ch);

/* 点水泵键之前先问：返回 NULL = 可以发；否则返回该提示的话（不发帧）。
 * 只拦"主控不在"（2026-12-10，用户要求：泵在手动页面里要能手动开关，急停后的安全态里也算）。
 * 原先急停 / 超温锁存下也拦（那时主控回 -2）；现在主控放行，这里不再拦。
 * 其余报警照旧不拦——发给主控裁决，被拒时 ui_pump_cmd_poll 说同一句话。*/
const char *ui_pump_tap_block(const ui_pump_state_t *s);

/* 点了之后：以主控回读的设置为准，不抢先高亮。结果与提示语沿用 ui_mode_cmd_result_t / ui_mode_cmd_hint
 * （不会出现 UI_MC_NOT_MANUAL：水泵不看温控模式）*/
typedef struct {
    uint8_t  waiting;
    uint8_t  ch;                 /* 0 = 泵1，1 = 泵2 */
    uint8_t  mode;               /* 要的设置 */
    uint32_t sent_ms;
    uint32_t seq_at_send;        /* 点击那一刻的快照序号：变了才说明来过新帧 */
} ui_pump_cmd_t;

void                  ui_pump_cmd_start(ui_pump_cmd_t *c, const ui_in_t *in, uint8_t ch, uint8_t mode);
ui_mode_cmd_result_t  ui_pump_cmd_poll(ui_pump_cmd_t *c, const ui_in_t *in, uint8_t mode_now);

/* ====== WP-ZONE（2026-12-09，老师新要求）：水箱 / 水泵的名字，分区体温与分区阀 ======
 * 水箱改叫冷水箱 / 热水箱：跟各自 TEC 的方向走——制冷的那一路叫冷水箱，制热的叫热水箱（"全局都改"）。
 * 暂停、未知、或"开着但不是模式页设的方向"时沿用上一次的名字（名字来回跳比不改更糟）；
 * 开机还没出现过方向时左卡冷水箱、右卡热水箱。泵随水箱叫冷水泵 / 热水泵。
 * hot 的 bit0 = TEC1（下标 0）叫热水箱，bit1 = TEC2（下标 1）。画在 tui_p0 / tui_p2 / tui_p4_mode。 */
#define UI_TANK_BOOT_HOT  0x02u
/* 自动模式待机时的名字：两路的角色——冷源那一路（TEC1）冷水箱、热源那一路（TEC2）热水箱。
 * 2026-12-10 晚（用户："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：自动模式两路同向，
 * 所以两块水箱的名字是同一个相位——都在制冷 → 都叫冷水箱；都在制热 → 都叫热水箱；都没开（待机）→
 * 停在最后一个相位，还没出现过相位就是这份（左冷右热）。相位记忆与手动记忆（ui_tank_remember）各记各的：
 * 手动时反着用过再切自动，不会被手动那次带偏；设定温度跟着显示的名字走（ui_tank_target），永远对得上。
 * 网页 app.js 的 namesForMode / tankTarget 是同一条规则。*/
#define UI_TANK_AUTO_HOT  0x02u
/* 喂进这一拍两路的方向（ui_mode_state_t.dir，主控在线且可信时才是冷 / 热），返回更新后的记忆 */
uint8_t     ui_tank_remember(uint8_t hot, ui_tec_dir_t dir1, ui_tec_dir_t dir2);
/* 自动模式的相位记忆：哪一路在制冷 → 0x00（两块都叫冷水箱）；哪一路在制热 → 0x03；其余不动 */
uint8_t     ui_tank_auto_remember(uint8_t auto_hot, ui_tec_dir_t dir1, ui_tec_dir_t dir2);
/* tui.c 每拍调这一个：自动模式才记相位，手动模式原样返回（手动时反着用过再切自动，名字不被带偏） */
uint8_t     ui_tank_auto_tick(uint8_t auto_hot, uint8_t auto_mode, ui_tec_dir_t dir1, ui_tec_dir_t dir2);
/* 这一刻该显示的名字：自动模式 = 相位记忆（auto_hot），手动模式 = 记忆（hot）。
 * tui.c 每拍先 remember / auto_tick、再问它 */
uint8_t     ui_tank_hot_show(uint8_t hot, uint8_t auto_mode, uint8_t auto_hot);
const char *ui_tank_name(uint8_t hot, int ch);       /* "冷水箱" / "热水箱" */
const char *ui_pump_name(uint8_t hot, int ch);       /* "冷水泵" / "热水泵" */
/* 曲线图例的两条水温线按物理水箱分、名字固定（2026-12-10 晚，用户要求；不跟 TEC 方向改名——自动模式两路同向时
 * 两张卡都叫冷水箱，图例再跟着改就有两条同名）。下标 0 = 贴身水箱（TC1 / TEC1 那一路），1 = 环境水箱（TC2 / TEC2）。
 * 只用在曲线页（tui_p2）；卡片、模式页、泵阀仍按上面的规则叫冷水箱 / 热水箱。网页 app.js 的曲线图例同一条规则。*/
const char *ui_curve_tank_name(int ch);              /* "贴身水箱" / "环境水箱" */

/* 主页每张水箱卡的"设定"（2026-12-10，用户要求"调参数应该直接改变 M207 对应的参数"）：
 * 这一层水箱当前的目标温度——主控写进 M207 设定温度的那个值。按这一块**显示的名字**取：
 *   叫热水箱 / 冷水箱（in->tank_hot，自动模式 = 相位、手动模式 = 记忆，见 ui_tank_hot_show）；
 *   自动模式的值 = UI_TGT_AUTO_HEAT / UI_TGT_AUTO_COOL（主控的安全常量，两路同向、同一个目标）；
 *   手动模式的值 = 参数——叫热水箱取 heat_tgt、叫冷水箱取 cool_tgt（in->cool_tgt / heat_tgt）。
 * 原先这里显示的是参数 0x01 / 0x02（tc1_set / tc2_set，默认 25.0），没有任何控制路径读它们，
 * 调参页也不再编辑它们——显示它们就是显示一个不生效的数。ch = 0 / 1。*/
#define UI_TGT_AUTO_COOL  15.0f     /* = 主控 control.h 的 TEC_COOL_TARGET_C（屏端 control.h 同值）*/
#define UI_TGT_AUTO_HEAT  45.0f     /* = 主控 control.h 的 TEC_HEAT_TARGET_C */
float       ui_tank_target(const ui_in_t *in, int ch);

/* 自动页（模拟页）与手动页的泵阀行共用的状态。
 * 分区 0..3 = 腋下 / 前胸 / 后背 / 手臂；泵 0 = 泵1（自动模式下的冷源那一路），泵 1 = 泵2。 */
typedef struct {
    ui_link_t link;
    uint8_t   trip;              /* 1 = 急停 / 超温锁存中（与 ui_pump_state_t.trip 同一口径）：主控在安全态、阀被规则全关，阀键点了不发帧 */
    uint8_t   valve[2][4];       /* [泵 0/1][分区 0..3]：1 = 开（主控回读）*/
    uint8_t   auto_mode;         /* 1 = 自动温控模式：阀由主控的分区规则接管（主控拒绝手动切阀）→ 阀键点了不发帧 */
    float     target[4];         /* 分区目标温度（参数 0x0B..0x0E 的镜像）*/
} ui_zone_state_t;

#define UI_Z_LINK  (1u << 0)
#define UI_Z_TRIP  (1u << 1)
#define UI_Z_VALVE (1u << 2)     /* 任何一个阀变了（页面自己看是哪个）*/
#define UI_Z_TGT   (1u << 3)     /* 目标温度变了 */
#define UI_Z_AUTO  (1u << 4)     /* 手动 / 自动换了：阀键能不能点跟着变 */

void        ui_zone_state(const ui_in_t *in, const ui_link_view_t *lv, ui_zone_state_t *out);
uint32_t    ui_zone_diff(const ui_zone_state_t *was, const ui_zone_state_t *now);   /* 位或：UI_Z_* */
const char *ui_zone_name(int z);                  /* "腋下" / "前胸" / "后背" / "手臂"；下标越界返回 "" */

/* 分区体温加减键之前先问：返回 NULL = 可以发；否则返回该提示的话（不发帧）。
 * 改的是主控内存里的模拟值，安全态下主控也接受——所以只拦"主控不在"。*/
const char *ui_zone_tap_block(const ui_zone_state_t *s);

/* 阀键的样式：主控断开置灰不可点；开 = 高亮（冷阀蓝、热阀红，颜色由页面按水箱名字取）；关 = 普通样式 */
#define UI_VB_OFF   0
#define UI_VB_ON    1
#define UI_VB_GRAY  2
int ui_valve_btn_style(const ui_zone_state_t *s, int pump, int z);

/* 点阀键之前先问：返回 NULL = 可以发；否则返回该提示的话（不发帧）。
 * 拦三件事：主控不在；急停 / 超温（主控一定在安全态，阀被规则强制全关，主控也拒绝）；
 * 自动温控模式（阀由主控的分区规则接管，主控拒绝手动切换——与网页同一口径）。
 * 模块 / 探头 / 体温报警不拦：发给主控裁决，被拒时 ui_valve_cmd_poll 给同一句话。*/
const char *ui_valve_tap_block(const ui_zone_state_t *s);

/* 自动页的阀状态块："冷阀开 / 冷阀关 / 热阀开 / 热阀关"；主控断开不知道 → "冷阀?" / "热阀?"。
 * lit：0 = 灰（关 / 未知），1 = 蓝（冷阀开），2 = 红（热阀开）。hot = 0 取泵1（冷）那一位，1 取泵2（热）。 */
typedef struct { const char *text; uint8_t lit; } ui_valve_chip_t;
void ui_valve_chip(const ui_zone_state_t *s, int hot, int z, ui_valve_chip_t *out);

/* 点了阀键之后：命令是"切换"，以主控回读为准（want 是点了之后应该变成的状态），不抢先高亮。
 * 结果与提示语沿用 ui_mode_cmd_result_t / ui_mode_cmd_hint：急停 / 超温锁存 → UI_MC_SAFE；
 * 点击之后主控被切到了自动模式 → UI_MC_NOT_MANUAL。 */
typedef struct {
    uint8_t  waiting;
    uint8_t  pump;                /* 0 = 泵1，1 = 泵2 */
    uint8_t  zone;                /* 0..3 */
    uint8_t  want;                /* 要的状态：0 关 / 1 开 */
    uint32_t sent_ms;
    uint32_t seq_at_send;         /* 点击那一刻的快照序号：变了才说明来过新帧 */
} ui_valve_cmd_t;

void                  ui_valve_cmd_start(ui_valve_cmd_t *c, const ui_in_t *in, uint8_t pump, uint8_t zone, uint8_t want);
ui_mode_cmd_result_t  ui_valve_cmd_poll(ui_valve_cmd_t *c, const ui_in_t *in, uint8_t valve_now);

#ifdef __cplusplus
}
#endif
#endif /* UI_MODEL_H */
