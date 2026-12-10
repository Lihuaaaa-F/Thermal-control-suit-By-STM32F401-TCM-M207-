/**
 * param_registry.h — 参数注册表 = 唯一数据源（任务书 §3.3 ★防返工核心）
 *
 * 一切界面（屏/网页/CLI）都从注册表生成；id 是协议/EEPROM 锚点，永不复用永不改义。
 * 本模块零 HAL 依赖（PC 单测直接编译）；板级副作用经 param_hooks_t 注入：
 *   - on_broadcast：屏脏区 + TCS_PARAM 链路帧（0x11）
 *   - on_m207_set ：PF_M207 温度参数下发 M207（异步）
 *   - on_mode_change：mode 变更通知 control
 *   - eeprom_commit：2s 防抖到点后的物理写（eeprom.c 实现；PC 测试桩计数）
 *
 * 硬编码红线：冷水箱（TC1；2026-12-10 前写作贴身水箱）设定温度上限 45°C 在表内 [min,max]；TEC 制热 45.0/制冷 15.0
 * 是安全常量（control.c），不进参数表。
 */
#ifndef PARAM_REGISTRY_H
#define PARAM_REGISTRY_H

#include <stdint.h>
#include <stddef.h>
#include "../../../protocol/tcs_version.h"   /* 版本唯一源（X06-F-09）：fw_ver 从它推导 */

#ifdef __cplusplus
extern "C" {
#endif

/* ====== 参数标志位 ====== */
typedef enum {
    PF_RW       = 0x01,
    PF_SCREEN   = 0x02,   /* 出现在触摸屏调参页（D6：M207 参数无此位）*/
    PF_WEB      = 0x04,   /* 出现在网页参数区 */
    PF_PERSIST  = 0x08,   /* EEPROM 持久化 */
    PF_M207     = 0x10,   /* 变更需下发 M207 */
    PF_DANGER   = 0x20,   /* 危险参数（网页二次确认；H10 v1.2 ✓ 列）*/
} param_flags_t;

/* 值类型（协议/EEPROM 共用编码）*/
#define PARAM_TYPE_F32   0
#define PARAM_TYPE_U8    1
#define PARAM_TYPE_U16   2
#define PARAM_TYPE_BTN   3   /* 动作项（P1-13：0x127）：只占注册表位置，写值由 CMD 承载 */

/* ====== 参数 id（永久分配，永不复用永不改义）====== */
#define PARAM_ID_TC1_SET        0x01
#define PARAM_ID_TC2_SET        0x02
#define PARAM_ID_BODY_HOT       0x03
#define PARAM_ID_BODY_COLD      0x04
#define PARAM_ID_HYST           0x05
#define PARAM_ID_MODE           0x06
#define PARAM_ID_SET_CONFIRM    0x07   /* 高温二次确认阈值 */
#define PARAM_ID_COMMISSIONED   0x08   /* 布防（WP-A.5）：0=未布防传感器报警只记日志，1=完整 FMEA */
/* ===== m1（模式页，2026-11-26 用户定的新功能）：两路 TEC 的手动输出 =====
 * 取值 0 = 暂停、1 = 制冷、2 = 制热；初值 0；不持久化（上电一律暂停）、不带 PF_WEB（网页端这次不改）。
 * 只在手动模式、非安全态下可写；写前校验见 param_set 的前置检查块，输出映射见 control_manual.c。*/
#define PARAM_ID_TEC1_MANUAL    0x09
#define PARAM_ID_TEC2_MANUAL    0x0A
/* ===== WP-ZONE（2026-12-09，老师新要求）：四个分区体温的目标温度（0x0B..0x0E 连号，下标 0..3）=====
 * 分区顺序：腋下 / 前胸 / 后背 / 手臂。31.0..40.0，默认 36.5，持久化。
 * 自动模式按"分区实际体温（模拟值）对目标"开关冷热阀（zone_sim.c）。*/
#define PARAM_ID_ZONE1_TGT      0x0B
#define PARAM_ID_ZONE_TGT(z)    (PARAM_ID_ZONE1_TGT + (z))     /* z = 0..3 */
#define PARAM_ID_ZONE_TGT_N     4
/* ===== 2026-12-10（用户要求）：手动模式两路 TEC 的目标温度 =====
 * 制冷 / 制热各一个，写进 M207 的设定温度（TCADJTEMP）——模块自己的 PID 按它控温（control_manual.c）。
 * 调参页第 2 页改它：TEC 正在运行就当拍改写模块的设定。
 * 制冷 1.0..20.0（默认 1.0）、制热 30.0..45.0（默认 45.0），持久化。自动模式不用这两个（仍是安全常量）。*/
#define PARAM_ID_COOL_TGT       0x0F
#define PARAM_ID_HEAT_TGT       0x10
#define PARAM_ID_M207_BASE      0x100  /* M207 底层参数段（文档到后启用，WP9）*/

/* m1（模式页）：内核自己把 0x09 / 0x0A 清回暂停时用的来源标记（内核只会写 0）。
 * 网页事件日志对不认识的来源记"系统"。*/
#define PARAM_SRC_KERNEL   6
/* m1（模式页）：param_set 对 0x09 / 0x0A 的拒绝原因码（屏端据此提示）。-2 仍是通用的约束拒绝。*/
#define PARAM_REJECT_NOT_MANUAL  (-3)   /* 不在手动模式 */
#define PARAM_REJECT_SAFE       (-4)    /* 安全态 / 急停 / 超温未解除 */
#define PARAM_REJECT_RANGE      (-5)    /* 取值不是 0 / 1 / 2 */
/* 该通道的目标由状态机（自动 15/45）或手动方向常量持有：写参数会直接改写模块 TCADJTEMP，
 * 而控制侧不会重申 → 拒绝。屏端按通用提示显示（rv < 0 且不是 -2）。*/
#define PARAM_REJECT_TARGET_LOCKED (-6)

#define PARAM_CAPACITY      64    /* 注册表数组容量（条数不再手写：见 param_registry.c 的 PARAM_N_REGISTERED 与 _Static_assert）*/
#define PARAM_EEPROM_MAX    31    /* EEPROM count 字段上限（u8 纪录数；物理布局另限 30，见 param_serialize）*/
#define PARAM_PERSIST_DEBOUNCE_MS  2000u

/* EEPROM v2 布局（§3.3）：0x00 magic=0xA6 | 0x01 ver=2 | 0x02 count | 0x03 rfu
 * | 0x04.. N×8B 记录{id u16le,type u8,rfu u8,value u32le} | 0xF8 CRC8(0x00..0xF7)
 * | 0xF9-0xFF 保留（自测字节 0xF6，写后恢复）*/
#define EE_IMG_SIZE     256
#define EE_MAGIC_V2     0xA6
#define EE_LAYOUT_VER   2
#define EE_CRC_ADDR     0xF8
#define EE_SELFTST_ADDR 0xF6

typedef struct {
    uint16_t    id;             /* 协议/EEPROM 锚点 */
    const char *key;            /* "tc1_set"，CLI/JSON 用 */
    const char *name;           /* UTF-8 中文显示名 */
    const char *unit;           /* "°C" / "" */
    uint8_t     type;           /* PARAM_TYPE_* */
    uint8_t     flags;          /* PF_* 组合 */
    float       min, max, step;
    float       value;          /* RAM 当前值 */
    uint8_t     dirty_persist;  /* 待写 EEPROM */
} param_desc_t;

/* ====== 只读状态快照（§3.3，不入写表）====== */
typedef struct {
    float    tc1_act, tc2_act;    /* M207 回读实际水温 °C */
    float    body_temp;           /* TMP117 滑动均值 °C */
    uint8_t  tec1_on, tec2_on;    /* TCSW 状态 */
    uint8_t  fan_on;
    uint8_t  mode;                /* 0手动 1自动（param mode 镜像）*/
    uint16_t alarm_bits;          /* §6.2 位定义 */
    uint8_t  m207_online;
    uint8_t  m207_sensor_open;    /* M12-F-01：M207 在线但通道传感器断线（模块 errcode=2）*/
    uint8_t  body_sensor_ok;
    uint8_t  esp_link_ok;
    uint32_t fw_ver;              /* BCD 0x010000 = v1.0.0 */
    uint8_t  tec_known;           /* P1-09：bit0=TC1 bit1=TC2；1=模块在线、开关状态可信，0=未知。
                                   * control_poll 每拍刷新（取值接口 control_tec_known()）。
                                   * 快照接线（0x20 设备信息）归 l1 批次。*/
    /* WP-PUMP（2026-12-07 用户裁决，2026-12-07 晚移植到 S 线）：双水泵。只有 control 写（out_pump_ch）。
     * on = 实际输出（逻辑 1=运行）；mode = 0 自动 / 1 强制开 / 2 强制关（RAM-only，上电回自动）；
     * warn = bit0=泵1 bit1=泵2：强制关但对应 TEC 在运行（只告警，不拦 TEC）。
     * 快照里打包成 0x20.pump 一个字节（protocol/tcs_proto.h 的 tcs_pump_byte）。*/
    uint8_t  pump1_on, pump2_on;
    uint8_t  pump1_mode, pump2_mode;
    uint8_t  pump_warn;
} tcs_state_t;

extern tcs_state_t g_tcs;

/* ====== 板级副作用注入（main 里装配；PC 测试不装=NULL 全跳过）====== */
typedef struct {
    void (*on_broadcast)(param_desc_t *p, uint8_t src);
    int  (*on_m207_set)(uint8_t ch, float v);          /* 返回 0=模块服务已受理；非 0=没受理（离线 -2 / 队列满或忙 -1）*/
    int  (*on_m207_map_set)(uint16_t pid, float v);    /* H10：0x100+ 映射表参数下发；返回值同上 */
    void (*on_mode_change)(uint8_t m);
    int  (*eeprom_commit)(const uint8_t *img);   /* 传整 256B 镜像（含 CRC），物理写 */
    uint8_t src_touch, src_console, src_web;     /* src 标记（回显来源用）*/
    /* 写前校验（U 线复核后新增，放在末尾：旧的位置初始化不受影响）：
     * 返回 0 放行，非 0 拒绝（param_set 回 -2，与跨参数约束同一个返回码）。
     * main 接的是 control_param_check：急停/超温锁存期间不得切到自动模式。*/
    int  (*on_check)(uint16_t id, float v);
} param_hooks_t;

/* src 约定值（回显"来源"字段）*/
#define PARAM_SRC_TOUCH   1
#define PARAM_SRC_CONSOLE 2
#define PARAM_SRC_WEB     3
#define PARAM_SRC_DEFAULT 4
#define PARAM_SRC_LINK    5   /* 来自链路对端（屏幕写参数）；用于抑制回推成环 */

void  param_registry_init(const param_hooks_t *h);   /* 建表+装配钩子+装默认值 */
int   param_count(void);                     /* 已注册参数条数 */
const param_desc_t *param_at(int idx);       /* 按序访问（注册表遍历/网页列表）*/
param_desc_t *param_find(uint16_t id);       /* O(N) 线性（N = PARAM_N_REGISTERED，现 51 项）*/
const param_desc_t *param_find_by_key(const char *key);

/**
 * 写参数唯一路径（触摸/网页/CLI 同走这里）。调用方分属多个任务：校验 / 写入 / 侧效应与落盘的
 * 序列化 / 清脏由注册表内部的一把递归互斥锁串行化（M10-F-03；PC 单测是单线程，锁退化为空）。
 * 原先这里写的是"F7 并发写天然串行化"，与事实相反。
 * clamp→相等短路→写→置脏→广播→返回 0。
 * 返回：0=ok；1=clamp 生效（回显 clamp 后值）；-1=坏 id；-2=约束拒绝
 *      （body_cold<body_hot 强制：写任一侧校验另一侧，违反拒写）。
 *      2 = 已记录、模块没受理（X02-F-05）：值进了注册表并已广播，但温控模块离线 / 忙——调用方不得
 *          当成功显示（屏幕链路回 BUSY，网页回执 ok=0）。PF_M207 参数的同值重写不再被相等短路：
 *          只补发模块、不广播（M12-F-08）。
 */
int   param_set(uint16_t id, float v, uint8_t src);
/* 最近一次写入里模块侧的结果（X02-F-05）：0=已受理 / 该参数没有模块侧效应；2=没受理（离线 / 忙）。
 * 广播回调（网页回执）据此如实回执。与参数表分开存放，不进 param_desc_t。*/
uint8_t param_apply_err(uint16_t id);
float param_get(uint16_t id);

/* 2s 防抖落盘：persist_worker（低优先级任务）每 500ms 调一次（M09-F-07，不在控制任务里）。
 * 有脏参且到点 → 序列化 → eeprom_commit。 */
void  param_persist_flush(uint32_t now_ms);
/* 立即固化（p save / 调参页保存按钮）。返回 0=已提交，1=无脏参，-1=commit 失败。 */
int   param_persist_now(void);
uint32_t param_persist_fail_count(void);   /* R1 P1-04：连续落盘失败次数 */
/* X04-F-07：上电恢复后要不要报 ALM_EEPROM（首次上电不报；NVS 读失败 / 镜像校验不过要报）*/
uint8_t param_restore_alarm_needed(uint8_t load_not_found, uint8_t deser_ok);
/* 上电参数镜像是否完好（M09-F-06）：自动布防的前置条件之一（ESP32 没有 H743 的六项 POST 电池，
 * 以"镜像完好 + 双源健康"替代"POST 过"）。默认值 / 首次上电 = 1；加载时有记录被拒 = 0；
 * 之后一次成功落盘 = 1。param_set_image_ok() 供 app_main 在 NVS 读失败时标坏。*/
uint8_t param_boot_image_ok(void);
void    param_set_image_ok(uint8_t ok);

/* 广播（param_set 内部已调；模式等非参数变更可手动调）*/
void  param_broadcast(param_desc_t *p, uint8_t src);

void  param_load_defaults(void);
/* 上电恢复：img 由 eeprom.c 读出；magic/ver/CRC 任一不符 → 默认值 + 返回 -1 */
int   param_deserialize(const uint8_t *img);
/* 同上，另报告跳过了几条记录（M10-F-04）：类型与本固件的参数表不符、参数本不持久化、值为 NaN/Inf
 * 的记录一律跳过并计数；两条 body 记录加载成 body_cold >= body_hot → 整份不采信（回默认）、返回 -1。*/
int   param_deserialize_ex(const uint8_t *img, int *skipped);

/* ====== EEPROM v2 序列化（纯函数，PC 单测 §5.1）====== */
/* 把全部 PF_PERSIST 参数打包成 256B 镜像（magic/ver/count/记录/CRC 全填）。
 * 返回 0=ok；-1=持久化参数 >30 条（0x04..0xF7 共 244B = 30 条物理上限，
 * 任务书 count 字段口径 ≤31，取更严者防 CRC 区被记录覆盖）。 */
int   param_serialize(uint8_t img[EE_IMG_SIZE]);

#ifdef __cplusplus
}
#endif
#endif /* PARAM_REGISTRY_H */
