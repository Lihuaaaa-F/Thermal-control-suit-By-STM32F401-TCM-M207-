/**
 * param_registry.c — 参数注册表实现（任务书 §3.3）
 *
 * 参数表 v1（id 永久分配）：tc1_set/tc2_set/body_hot/body_cold/hyst/mode/
 * tc_set_confirm/commissioned(0x08 布防模式：0=auto POST 过且源健康→布防，
 * 1=强制布防，2=强制不布防；H6 起 max=2，旧 0/1 值语义兼容)。
 * M207 底层参数（0x100+，PF_WEB 无 PF_SCREEN，D6）待文档后在此表追加——注册表驱动
 * 一切界面，届时网页自动出现新控件（M5 演示），屏端调参页自动不出现（无 PF_SCREEN）。
 *
 * 约束实现：param_set 内强制 body_cold < body_hot（写任一侧校验另一侧，违反拒写 -2）。
 */
#include "param_registry.h"
#include "proto.h"        /* proto_crc8 复用（EE CRC8）*/
#include <string.h>
#include <math.h>

/* ====== 写路径互斥（M10-F-03）======
 * param_set 的调用方分属多个任务（控制 / httpd / 链路回调 / 控制台），param_persist_flush 在 persist_worker、
 * param_persist_now 在控制台/控制任务。原先没有任何锁：
 *   A. 控制任务在落盘的 flash 写窗口里序列化完 → 别的任务改值并置脏 → 控制任务回来把脏位全清
 *      → 新值只在 RAM，复位即丢；
 *   B. 两个任务同时写 0x03 / 0x04，各自在对方写入前通过校验 → body_cold >= body_hot。
 * 现在 param_set 的校验 / 写入 / 侧效应在同一把（递归）互斥锁内。
 * 2026-11-28：落盘的 commit（NVS 写）挪到锁外——原先 persist_worker 持锁写 flash 时，控制任务在
 * control_manual_poll 里调 param_set 会被整段挡住（页满 GC 时数百毫秒），控制节拍失真。
 * 锁内只做"检查脏位 + 序列化一致视图 + 取代际"，commit 在锁外；提交回来只有代际未变才清脏
 * （提交期间有人改值 → 保留脏位，下一轮再写一次）。这就是 s_write_gen 的用途。
 * 广播回调在锁外调用（它可能再去读注册表、发帧，不能让它在锁里等）。
 * 递归：param_set 内部会调 param_serialize（同锁）；PC 单测是单线程，锁退化为空
 * ——保持本模块零 HAL 依赖（与 control.c 同样的纪律）。*/
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t s_reg_mux;
#define REG_LOCK()   do { if (s_reg_mux) xSemaphoreTakeRecursive(s_reg_mux, portMAX_DELAY); } while (0)
#define REG_UNLOCK() do { if (s_reg_mux) xSemaphoreGiveRecursive(s_reg_mux); } while (0)
#else
#define REG_LOCK()   ((void)0)
#define REG_UNLOCK() ((void)0)
#endif

/* 值变更代际：落盘 commit 在锁外，提交回来据此判断"提交的是不是最新视图"
 * （变了就保留脏位，下一轮再写；见文件头注释）。只在 param_set_impl 真正改值时自增。*/
static uint32_t s_write_gen;
/* 已经成功写进 NVS 的最大代际（单调）。锁外 commit 允许两个提交同时在飞：后取的锁可能先写，
 * 先序列化的旧镜像后到——如果照样落盘，盘上就是旧值且脏位已被新提交清掉（永不重写）。
 * 规则：gen 比已提交的代际旧 → 直接放弃这次写。*/
static uint32_t s_committed_gen;
static uint8_t  s_gen_inited;                /* 代际只在首次 init 复位（运行期重复 init 不清基准）*/
#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_commit_mtx;      /* commit 专用串行锁（非递归；不与注册表锁嵌套）*/
#endif

/* ====== 状态快照实例 ====== */
tcs_state_t g_tcs = {
    .tc1_act = 0.0f, .tc2_act = 0.0f, .body_temp = 0.0f,
    .tec1_on = 0, .tec2_on = 0, .fan_on = 0, .mode = 0,
    .alarm_bits = 0, .m207_online = 0, .body_sensor_ok = 0,
    .esp_link_ok = 0, .fw_ver = TCS_FW_VER_BCD,   /* 从 protocol/tcs_version.h 推导（X06-F-09；原先是手写的 0x010200）*/
};

/* ====== 参数表 v1（初值/[min,max]/step/flags 严格按任务书 §3.3 表）====== */
static param_desc_t s_params[] = {
    /* id    key            name             unit   type            flags                                              min   max   step  value */
    /* 2026-12-09（WP-ZONE）：水箱改叫冷水箱 / 热水箱（跟各自 TEC 的方向走）。设定温度绑在实物上，
     * 名字改称 "TECn 水箱设定温度"；id / key / 范围都不变。 */
    { 0x01, "tc1_set",      "TEC1 水箱设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST|PF_M207,              5.0f, 45.0f, 0.1f, 25.0f, 0 },
    { 0x02, "tc2_set",      "TEC2 水箱设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST|PF_M207,              5.0f, 45.0f, 0.1f, 25.0f, 0 },
    { 0x03, "body_hot",     "体温过热阈值",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      36.0f, 40.0f, 0.1f, 37.5f, 0 },
    { 0x04, "body_cold",    "体温过冷阈值",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      35.0f, 39.0f, 0.1f, 36.5f, 0 },
    { 0x05, "hyst",         "滞回回差",         "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      0.1f,  1.0f,  0.1f, 0.2f, 0 },
    { 0x06, "mode",         "控制模式",         "",   PARAM_TYPE_U8,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      0.0f,  1.0f,  1.0f, 0.0f, 0 },
    { 0x07, "tc_set_confirm", "高温二次确认阈值", "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_PERSIST,                                38.0f, 45.0f, 0.5f, 40.0f, 0 },
    { 0x08, "commissioned", "布防模式",     "",   PARAM_TYPE_U8,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST|PF_DANGER,            0.0f,  2.0f,  1.0f, 0.0f, 0 },
    /* ====== m1（模式页，2026-11-26）：两路 TEC 的手动输出。0=暂停 1=制冷 2=制热，上电一律暂停。
     * 不持久化（无 PF_PERSIST）、不带 PF_WEB（网页端这次不改）。输出映射在 control_manual.c。====== */
    { 0x09, "tec1_manual",  "TEC1 手动输出",   "",   PARAM_TYPE_U8,
      PF_RW|PF_SCREEN|PF_WEB,                                 0.0f,  2.0f,  1.0f, 0.0f, 0 },
    { 0x0A, "tec2_manual",  "TEC2 手动输出",   "",   PARAM_TYPE_U8,
      PF_RW|PF_SCREEN|PF_WEB,                                 0.0f,  2.0f,  1.0f, 0.0f, 0 },
    /* ====== WP-ZONE（2026-12-09，老师新要求）：四个分区体温的目标温度（真值就在这张表里）。
     * 0x0B 腋下、0x0C 前胸、0x0D 后背、0x0E 手臂。自动模式按"分区实际体温（模拟值）对目标"开关冷热阀：
     * 实际 > 目标 + 1.5 → 该区冷阀开、热阀关；实际 < 目标 − 1.0 → 热阀开、冷阀关；中间保持（zone_sim.h）。====== */
    { 0x0B, "zone1_tgt",    "腋下目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      31.0f, 40.0f, 0.1f, 36.5f, 0 },
    { 0x0C, "zone2_tgt",    "前胸目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      31.0f, 40.0f, 0.1f, 36.5f, 0 },
    { 0x0D, "zone3_tgt",    "后背目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      31.0f, 40.0f, 0.1f, 36.5f, 0 },
    { 0x0E, "zone4_tgt",    "手臂目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      31.0f, 40.0f, 0.1f, 36.5f, 0 },
    /* ====== 2026-12-10（用户要求）：手动模式两路 TEC 的目标温度 =====
     * 制冷 / 制热各一个，写进 M207 的设定温度（TCADJTEMP）——模块自己的 PID 按它控温。调参页第 2 页改它：
     * TEC 正在朝这个方向运行 → 当拍改写模块的设定（control_manual.c）；暂停中 → 下次启动时写入。
     * 范围：制冷 1.0..20.0（默认 1.0，用户定的"制冷改低到 1 度"）、制热 30.0..45.0（默认 45.0）——
     * 上下限让"制冷目标低于水温、制热目标高于水温"恒成立，方向不会因为调参而变反。
     * 自动模式不用这两个（冷源 / 热源仍是 control.h 的安全常量 15.0 / 45.0）。下一批参数从 0x11 续编。====== */
    { 0x0F, "cool_tgt",    "制冷目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                       1.0f, 20.0f, 0.1f,  1.0f, 0 },
    { 0x10, "heat_tgt",    "制热目标温度",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_SCREEN|PF_WEB|PF_PERSIST,                      30.0f, 45.0f, 0.1f, 45.0f, 0 },
    /* ====== H10 映射全表（v1.2 §2.5；所有权矩阵=模块 EEPROM 唯一真值，本地不持久）======
     * flags：PF_RW|PF_WEB|PF_M207（无 PF_SCREEN=屏不显红线；无 PF_PERSIST=不落本地 EEPROM）。
     * 值域/默认按《现行M207协议_v1.md》字典；危险参数加 PF_DANGER（网页二次确认）。
     * R5（ESP32）接真实传输：写=透传+50ms 读回校验，上电=模块读回镜像。 */
    /* --- TC1（0x100-0x10F）--- */
    { 0x100, "m207_kp",        "TC1 PID 比例",     "",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 100.0f, 0.1f, 0.4f, 0 },
    { 0x101, "m207_ki",        "TC1 PID 积分",     "s", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 9999.0f, 1.0f, 40.0f, 0 },
    { 0x102, "m207_kd",        "TC1 PID 微分",     "s", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 9999.0f, 0.01f, 0.1f, 0 },
    { 0x103, "m207_t1_otp_ht", "TC1 过温高阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, 30.0f, 0 },
    { 0x104, "m207_t1_otp_lt", "TC1 过温低阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, 15.0f, 0 },
    { 0x105, "m207_t1_otp_hy", "TC1 过温滞回",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 50.0f, 1.0f, 1.0f, 0 },
    { 0x106, "m207_t1_otpm",   "TC1 过温保护模式", "",  PARAM_TYPE_U8,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 2.0f, 1.0f, 0.0f, 0 },
    { 0x107, "m207_t1_ocp",    "TC1 过流保护阈值", "A",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 10.0f, 0.1f, 5.0f, 0 },
    { 0x108, "m207_t1_ovp",    "TC1 过压保护阈值", "V",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 24.0f, 0.1f, 9.0f, 0 },
    { 0x109, "m207_t1_rtoch",  "TC1 开路保护高",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 200.0f, 1.0f, 100.0f, 0 },
    { 0x10A, "m207_t1_rtocl",  "TC1 开路保护低",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 200.0f, 1.0f, -20.0f, 0 },
    { 0x10B, "m207_t1_mint",   "TC1 最低设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   -50.0f, 150.0f, 1.0f, -10.0f, 0 },
    { 0x10C, "m207_t1_maxt",   "TC1 最高设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   -50.0f, 200.0f, 1.0f, 120.0f, 0 },
    { 0x10D, "m207_t1_maxv",   "TC1 最大输出电压", "V",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 12.0f, 0.1f, 8.0f, 0 },
    { 0x10E, "m207_t1_vratio", "TC1 冷热电压比",   "",   PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.1f, 10.0f, 0.1f, 1.0f, 0 },
    { 0x10F, "m207_t1_step",   "TC1 温度步进",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.001f, 10.0f, 0.001f, 0.01f, 0 },
    /* --- TC2（0x110-0x11F，与 TC1 逐项镜像）--- */
    { 0x110, "m207_t2_kp",     "TC2 PID 比例",     "",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 100.0f, 0.1f, 0.4f, 0 },
    { 0x111, "m207_t2_ki",     "TC2 PID 积分",     "",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 9999.0f, 1.0f, 40.0f, 0 },
    { 0x112, "m207_t2_kd",     "TC2 PID 微分",     "",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.0f, 9999.0f, 0.01f, 0.1f, 0 },
    { 0x113, "m207_t2_otp_ht", "TC2 过温高阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, 30.0f, 0 },
    { 0x114, "m207_t2_otp_lt", "TC2 过温低阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, 15.0f, 0 },
    { 0x115, "m207_t2_otp_hy", "TC2 过温滞回",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 50.0f, 1.0f, 1.0f, 0 },
    { 0x116, "m207_t2_otpm",   "TC2 过温保护模式", "",  PARAM_TYPE_U8,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 2.0f, 1.0f, 0.0f, 0 },
    { 0x117, "m207_t2_ocp",    "TC2 过流保护阈值", "A",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 10.0f, 0.1f, 5.0f, 0 },
    { 0x118, "m207_t2_ovp",    "TC2 过压保护阈值", "V",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 24.0f, 0.1f, 9.0f, 0 },
    { 0x119, "m207_t2_rtoch",  "TC2 开路保护高",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 200.0f, 1.0f, 100.0f, 0 },
    { 0x11A, "m207_t2_rtocl",  "TC2 开路保护低",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 200.0f, 1.0f, -20.0f, 0 },
    { 0x11B, "m207_t2_mint",   "TC2 最低设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   -50.0f, 150.0f, 1.0f, -10.0f, 0 },
    { 0x11C, "m207_t2_maxt",   "TC2 最高设定温度", "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   -50.0f, 200.0f, 1.0f, 120.0f, 0 },
    { 0x11D, "m207_t2_maxv",   "TC2 最大输出电压", "V",  PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 12.0f, 0.1f, 8.0f, 0 },
    { 0x11E, "m207_t2_vratio", "TC2 冷热电压比",   "",   PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.1f, 10.0f, 0.1f, 1.0f, 0 },
    { 0x11F, "m207_t2_step",   "TC2 温度步进",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207,                                   0.001f, 10.0f, 0.001f, 0.01f, 0 },
    /* --- 系统/PCB（0x120-0x127）--- */
    { 0x120, "m207_pcb_otph",  "PCB 过温高阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, 60.0f, 0 },
    { 0x121, "m207_pcb_otpl",  "PCB 过温低阈值",   "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         -50.0f, 150.0f, 1.0f, -10.0f, 0 },
    { 0x122, "m207_pcb_otph2", "PCB 过温滞回",     "°C", PARAM_TYPE_F32,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 50.0f, 1.0f, 10.0f, 0 },
    { 0x126, "m207_com_addr",  "M207 串口地址",    "",   PARAM_TYPE_U8,
      PF_RW|PF_WEB|PF_M207|PF_DANGER,                         0.0f, 254.0f, 1.0f, 0.0f, 0 },
    /* 0x127 BTN（P1-13，正典 §2.5）：动作项，不是可写寄存器——实际执行走 CMD 0x15
     * TCS_CMD_M207_SAVE（网页"保存到模块"按钮 → 0x15 CMD 10）。值域取 0..1 而非
     * 正典 1/1：POST 参数表自检要求 min<max（同 0x134/0x135 的既有处理）。不带
     * PF_RW/PF_WEB/PF_M207——网页已有唯一按钮，也避免被 0x12 当成可写数值下发。*/
    { 0x127, "m207_pushlist",  "保存到模块",       "",   PARAM_TYPE_BTN,
      0,                                                      0.0f, 1.0f, 1.0f, 1.0f, 0 },
    /* --- 只读遥测段（0x130+，无 PF_RW；网页只显不出控件）--- */
    { 0x130, "m207_t1_otp_st", "TC1 过温保护结果", "",  PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 1.0f, 1.0f, 0.0f, 0 },
    { 0x131, "m207_t1_ocp_st", "TC1 过流保护结果", "",  PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 1.0f, 1.0f, 0.0f, 0 },
    { 0x132, "m207_t1_ovp_st", "TC1 过压保护结果", "",  PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 1.0f, 1.0f, 0.0f, 0 },
    { 0x133, "m207_t2_otp_st", "TC2 过温保护结果", "",  PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 1.0f, 1.0f, 0.0f, 0 },
    /* 只读身份量（U8 原始值）：区间 0..255——min=max=0 会触发 POST TABLE
     * 的 min<max 断言而永久 FAIL（2026-10-30 真机实证）。*/
    { 0x134, "m207_sys_model", "M207 型号",        "",   PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 255.0f, 1.0f, 0.0f, 0 },
    { 0x135, "m207_sys_ver",   "M207 固件版本",    "",   PARAM_TYPE_U8,
      PF_WEB|PF_M207,                                         0.0f, 255.0f, 1.0f, 0.0f, 0 },
};
#define PARAM_N_REGISTERED  ((int)(sizeof(s_params) / sizeof(s_params[0])))
/* X01-F-06：条数由初始化器决定，手写 50/51 的漂移从此不可能发生 */
_Static_assert(sizeof(s_params) / sizeof(s_params[0]) <= PARAM_CAPACITY,
               "registry table exceeds PARAM_CAPACITY");

/* 默认初值（与表 value 列同序；param_load_defaults 用）。
 * 不写死长度（2026-12-10）：带 [PARAM_N_REGISTERED] 的声明在少写初值时会把缺的补零放过去——加 0x0F / 0x10
 * 那次漏了两行，下面那条 _Static_assert 没响，后面所有参数的默认值整体错了一位（主机用例抓到的）。
 * 由初始化器定长，少写 / 多写一个都是编译错误。*/
static const float s_defaults[] = {
    25.0f, 25.0f, 37.5f, 36.5f, 0.2f, 0.0f, 40.0f, 0.0f,
    0.0f, 0.0f,                        /* m1：0x09 / 0x0A 手动输出，上电一律暂停 */
    36.5f, 36.5f, 36.5f, 36.5f,        /* WP-ZONE：0x0B..0x0E 分区目标温度，默认 36.5 */
    1.0f, 45.0f,                       /* 2026-12-10：0x0F 制冷目标（1.0）/ 0x10 制热目标（45.0）*/
    0.4f, 40.0f, 0.1f, 30.0f, 15.0f, 1.0f, 0.0f, 5.0f, 9.0f, 100.0f, -20.0f,
    -10.0f, 120.0f, 8.0f, 1.0f, 0.01f,
    0.4f, 40.0f, 0.1f, 30.0f, 15.0f, 1.0f, 0.0f, 5.0f, 9.0f, 100.0f, -20.0f,
    -10.0f, 120.0f, 8.0f, 1.0f, 0.01f,
    60.0f, -10.0f, 10.0f, 0.0f,
    1.0f,                              /* 0x127 m207_pushlist（BTN，初值无实际含义）*/
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
};
/* X01-F-06：默认值表与参数表必须逐项对齐（位置敏感，少一个就整体错位）*/
_Static_assert(sizeof(s_defaults) / sizeof(s_defaults[0]) ==
               sizeof(s_params) / sizeof(s_params[0]),
               "s_defaults size mismatch with s_params");

static param_hooks_t s_hooks;
static uint32_t s_armed_at_ms;    /* 首个脏参出现后由 flush 起算的 2s 防抖窗口 */
static uint8_t  s_flush_armed;
/* 模块侧受理结果（X02-F-05），与 s_params 同下标。不进 param_desc_t：那张表有 51 行位置初始化器，
 * 给结构体加字段会让每一行都报 -Wmissing-field-initializers。取值 param_apply_err()。*/
static uint8_t  s_apply_err[PARAM_N_REGISTERED];
/* 上电参数镜像是否完好（M09-F-06 的"可布防"条件之一）。初值 1：默认值自洽、首次上电不算坏；
 * param_deserialize_ex() 有记录被拒 / 整份拒绝 → 0；之后一次成功落盘 → 1（存进去的镜像已是好的）；
 * app_main 在 NVS 读失败时用 param_set_image_ok(0) 标坏。*/
static uint8_t  s_image_ok = 1;

/* ====== 基础 ====== */
void param_registry_init(const param_hooks_t *h)
{
    if (h) s_hooks = *h;
#ifdef ESP_PLATFORM
    if (!s_reg_mux) s_reg_mux = xSemaphoreCreateRecursiveMutex();   /* M10-F-03；失败则退化为不加锁 */
    if (!s_commit_mtx) s_commit_mtx = xSemaphoreCreateMutex();      /* 2026-11-28：commit 串行化 */
#endif
    REG_LOCK();
    /* 代际只在首次 init 复位：运行期重复 init 时若把 s_committed_gen 清零，在飞 commit
     * 回来会把单调基准顶回旧值，之后新代际全被判"过期"（永不落盘）。2026-11-28 复核。*/
    if (!s_gen_inited) { s_write_gen = 0; s_committed_gen = 0; s_gen_inited = 1; }
    param_load_defaults();
    s_image_ok = 1;
    memset(s_apply_err, 0, sizeof(s_apply_err));   /* X02-F-05：受理结果随注册表一起复位 */
    s_armed_at_ms = 0;
    s_flush_armed = 0;
    REG_UNLOCK();
}

int param_count(void) { return PARAM_N_REGISTERED; }

const param_desc_t *param_at(int idx)
{
    if (idx < 0 || idx >= PARAM_N_REGISTERED) return 0;
    return &s_params[idx];
}

param_desc_t *param_find(uint16_t id)
{
    for (int i = 0; i < PARAM_N_REGISTERED; i++)
        if (s_params[i].id == id) return &s_params[i];
    return 0;
}

const param_desc_t *param_find_by_key(const char *key)
{
    for (int i = 0; i < PARAM_N_REGISTERED; i++)
        if (strcmp(s_params[i].key, key) == 0) return &s_params[i];
    return 0;
}

float param_get(uint16_t id)
{
    param_desc_t *p = param_find(id);
    return p ? p->value : 0.0f;
}

void param_broadcast(param_desc_t *p, uint8_t src)
{
    (void)src;
    if (!p) return;
    if (s_hooks.on_broadcast) s_hooks.on_broadcast(p, src);
}

/* 类型写回：u8/u16 整数量化 */
static float type_quantize(const param_desc_t *p, float v)
{
    if (p->type == PARAM_TYPE_U8)  return (float)(uint8_t)v;
    if (p->type == PARAM_TYPE_U16) return (float)(uint16_t)v;
    return v;
}

/* 板级侧效应（X02-F-05 / M12-F-08）。返回 0 = 没有模块侧效应，或模块服务已受理；
 * 2 = 模块服务没受理（离线 / 队列满 / 忙）：值已经写进注册表（注册表是唯一真值），模块上还是旧值。
 * 结果同时留在 s_apply_err 上（取值 param_apply_err），广播回调（网页回执）据此如实回执。
 * redo = 同值重写：只把值再下发一次模块，不改模式镜像、不置脏。*/
static int side_effects(param_desc_t *p, uint8_t redo)
{
    int err = 0;
    if (p->flags & PF_M207) {
        if (p->id >= PARAM_ID_M207_BASE) {
            /* H10：映射表参数（0x100+）走通用模板通道 */
            if (s_hooks.on_m207_map_set) err = s_hooks.on_m207_map_set(p->id, p->value);
        } else {
            uint8_t ch = (p->id == PARAM_ID_TC1_SET) ? 1u : 2u;
            if (s_hooks.on_m207_set) err = s_hooks.on_m207_set(ch, p->value);
        }
    }
    s_apply_err[p - s_params] = (uint8_t)(err ? 2u : 0u);
    if (redo) return err ? 2 : 0;
    if (p->id == PARAM_ID_MODE) {
        g_tcs.mode = (uint8_t)p->value;
        if (s_hooks.on_mode_change) s_hooks.on_mode_change((uint8_t)p->value);
    }
    if (p->flags & PF_PERSIST) {
        p->dirty_persist = 1;
        s_flush_armed = 1;    /* 防抖窗口起点在首次 flush 调用时锁定 */
    }
    return err ? 2 : 0;
}

/* m1（模式页）：是不是内核自己把两路手动输出清回暂停——只可能是"值 0 + 来源 PARAM_SRC_KERNEL"。
 * 这样的写入不经任何校验：暂停永远是安全的那一侧（进安全态 / 急停 / 切自动时必须清得掉）。*/
static int param_kernel_pause(const param_desc_t *p, float v, uint8_t src)
{
    return (p->id == PARAM_ID_TEC1_MANUAL || p->id == PARAM_ID_TEC2_MANUAL)
           && v == 0.0f && src == PARAM_SRC_KERNEL;
}

/* 锁内的实现（外壳见下方 param_set()）：校验、写入、侧效应都在这里；*out 非空 = 值变了，外壳在锁外广播 */
static int param_set_impl(uint16_t id, float v, uint8_t src, param_desc_t **out)
{
    param_desc_t *p = param_find(id);
    *out = NULL;
    if (!p) return -1;
    if (!(p->flags & PF_RW)) return -1;

    /* R1 P1-05：NaN/Inf 必须在钳制之前拒绝——NaN 与任何数比较都为假，
     * 会穿过 clamp 写入注册表并持久化，之后 POST 参数表检查恒失败。*/
    if (!isfinite(v)) return -2;

    /* ===== m1（模式页，2026-11-26）：两路 TEC 手动输出（0x09 / 0x0A）的前置校验 =====
     * 这两个参数不钳制：取值不是 0 / 1 / 2 直接拒绝（PARAM_REJECT_RANGE）。
     * 非手动模式、安全态下拒绝——问 on_check 钩子（固件接的是 control_param_check），
     * 钩子给出的具体原因码（≤ -3）原样往上带，屏端据此提示。
     * 只有内核自己清回暂停（值 0、来源 PARAM_SRC_KERNEL）不经校验：暂停永远是安全的那一侧。*/
    if ((p->id == PARAM_ID_TEC1_MANUAL || p->id == PARAM_ID_TEC2_MANUAL) &&
        !param_kernel_pause(p, v, src)) {
        int rc;
        if (!(v >= p->min && v <= p->max) || v != (float)(uint8_t)v) return PARAM_REJECT_RANGE;
        if (s_hooks.on_check && (rc = s_hooks.on_check(p->id, v)) != 0)
            return (rc <= -3) ? rc : -2;
    }

    /* 2026-11-28：tc1_set / tc2_set 的"能否写"必须在**相等短路之前**问一次。
     * 这两个参数带 PF_M207，同值重写也会走 side_effects() 再下发一次 TCADJTEMP（M12-F-08）；
     * 只在下面那处（值真正变化时）校验，运行中写"和现在一样的 45"仍会把闭环目标改成 45。
     * 钩子（control_param_check）：自动模式拒绝；手动模式仅该通道暂停时放行。*/
    if ((p->id == PARAM_ID_TC1_SET || p->id == PARAM_ID_TC2_SET) && s_hooks.on_check) {
        int rc = s_hooks.on_check(p->id, v);
        if (rc != 0) return (rc <= -3) ? rc : -2;
    }

    /* clamp（任务书：越界返回 clamp 后值经 src 通道回显 → 返回 1 由调用方回显）*/
    float c = v;
    if (c < p->min) c = p->min;
    if (c > p->max) c = p->max;
    c = type_quantize(p, c);
    int clamped = (c != v);

    /* 相等短路：值没变就什么都不做（R1 修复 M05-F-19：原来仍广播，与"变更即推"不符）。
     * 例外（M12-F-08）：PF_M207 参数的同值重写仍要下发模块——注册表与模块可能已经不一致
     * （离线时写过 / 首次上电模块 EEPROM 是别的值），用户重写同一个值正是为了补发。只补发，不广播。*/
    if (c == p->value) {
        if (!(p->flags & PF_M207)) return clamped ? 1 : 0;
        return clamped ? 1 : side_effects(p, 1);
    }

    /* 跨参数约束：body_cold < body_hot（写任一侧校验另一侧，违反拒写）*/
    if (p->id == PARAM_ID_BODY_HOT && c <= param_get(PARAM_ID_BODY_COLD)) return -2;
    if (p->id == PARAM_ID_BODY_COLD && c >= param_get(PARAM_ID_BODY_HOT)) return -2;
    /* 板级写前校验（如：急停/超温锁存期间不得切自动）。所有写路径都经过这里——
     * 网页、屏幕、控制台、链路镜像，谁都不能绕过。
     * 2026-11-28：钩子给出的具体原因码（≤ -3）原样上带（-6 = 目标被状态机/手动方向持有）。*/
    if (s_hooks.on_check && !param_kernel_pause(p, c, src)) {
        int rc = s_hooks.on_check(p->id, c);
        if (rc != 0) return (rc <= -3) ? rc : -2;
    }

    p->value = c;
    s_write_gen++;                       /* 代际：锁外 commit 回来时判断视图是否已过期 */
    {
        int se = side_effects(p, 0);     /* X02-F-05：模块没受理（2）要盖过"clamp 生效"（1），如实上报 */
        *out = p;                        /* 值变了：外壳在锁外广播 */
        return se ? se : (clamped ? 1 : 0);
    }
}

int param_set(uint16_t id, float v, uint8_t src)
{
    param_desc_t *p = NULL;
    int rv;
    REG_LOCK();
    rv = param_set_impl(id, v, src, &p);
    REG_UNLOCK();
    if (p) param_broadcast(p, src);
    return rv;
}

uint8_t param_apply_err(uint16_t id)
{
    param_desc_t *p = param_find(id);
    return p ? s_apply_err[p - s_params] : 0u;
}

/* ====== EEPROM v2 序列化（纯函数，PC 单测 §5.1）====== */
/* 物理布局：记录区 0x04..0xF7 共 244B = 30 条 8B 记录；CRC 在 0xF8。
 * 任务书 count 字段口径 ≤31；30 < 31，取更严者 → >30 条返回 -1（防记录覆盖 CRC 区）。 */
int param_serialize(uint8_t img[EE_IMG_SIZE])
{
    int n = 0;
    memset(img, 0, EE_IMG_SIZE);
    img[0] = EE_MAGIC_V2;
    img[1] = EE_LAYOUT_VER;
    for (int i = 0; i < PARAM_N_REGISTERED; i++)
        if (s_params[i].flags & PF_PERSIST) n++;
    if (n > 30) return -1;
    img[2] = (uint8_t)n;
    img[3] = 0;               /* rfu */
    int o = 4;
    for (int i = 0; i < PARAM_N_REGISTERED; i++) {
        const param_desc_t *p = &s_params[i];
        if (!(p->flags & PF_PERSIST)) continue;
        uint32_t v32;
        if (p->type == PARAM_TYPE_F32) {
            float f = p->value;
            memcpy(&v32, &f, 4);
        } else {
            v32 = (uint32_t)p->value;
        }
        img[o]   = (uint8_t)(p->id & 0xFF);
        img[o+1] = (uint8_t)(p->id >> 8);
        img[o+2] = p->type;
        img[o+3] = 0;                    /* rfu */
        img[o+4] = (uint8_t)(v32);
        img[o+5] = (uint8_t)(v32 >> 8);
        img[o+6] = (uint8_t)(v32 >> 16);
        img[o+7] = (uint8_t)(v32 >> 24);
        o += 8;
    }
    img[EE_CRC_ADDR] = proto_crc8(img, EE_CRC_ADDR);
    return 0;
}

int param_deserialize_ex(const uint8_t *img, int *skipped)
{
    int nsk = 0;
    if (skipped) *skipped = 0;
    if (img[0] != EE_MAGIC_V2 || img[1] != EE_LAYOUT_VER) { s_image_ok = 0; return -1; }
    if (proto_crc8(img, EE_CRC_ADDR) != img[EE_CRC_ADDR]) { s_image_ok = 0; return -1; }
    int n = img[2];
    if (n > 30) { s_image_ok = 0; return -1; }
    param_load_defaults();               /* 先全默认，再用记录覆盖（缺记录=默认）*/
    const uint8_t *r = &img[4];
    for (int i = 0; i < n; i++, r += 8) {
        uint16_t id = (uint16_t)(r[0] | ((uint16_t)r[1] << 8));
        uint8_t  ty = r[2];
        uint32_t v32 = (uint32_t)r[4] | ((uint32_t)r[5] << 8)
                     | ((uint32_t)r[6] << 16) | ((uint32_t)r[7] << 24);
        param_desc_t *p = param_find(id);
        if (!p) continue;                /* 未知 id（旧固件残留）→ 跳过 */
        /* M10-F-04：原先只验 magic/ver/CRC8。同 magic/ver 但类型不同的镜像、或给不该持久化的参数
         * 伪造的记录，会把 U8 按位型解释成 F32 写进注册表。只认"类型对得上、本就持久化"的记录，
         * 其余跳过并计数（调用方据此报警）。*/
        if (ty != p->type || !(p->flags & PF_PERSIST)) { nsk++; continue; }
        float v;
        if (ty == PARAM_TYPE_F32) memcpy(&v, &v32, 4);
        else v = (float)v32;
        if (!isfinite(v)) { nsk++; continue; }
        if (v < p->min) v = p->min;      /* 防御：EEPROM 里被改坏的越界值 */
        if (v > p->max) v = p->max;
        p->value = v;
        if (p->id == PARAM_ID_MODE) g_tcs.mode = (uint8_t)v;
    }
    /* 跨参数约束（M10-F-04）：param_set 写入时强制 body_cold < body_hot，加载时却不查——
     * 两条 body 记录可以加载成 cold >= hot，绕过写时约束，控制判据落进矛盾区间。
     * 不满足就整份不采信（回默认），返回 -1。*/
    int cross_bad = (param_get(PARAM_ID_BODY_COLD) >= param_get(PARAM_ID_BODY_HOT));
    if (cross_bad) param_load_defaults();
    if (skipped) *skipped = nsk + (cross_bad ? 1 : 0);
    s_image_ok = (uint8_t)(cross_bad || nsk) ? 0u : 1u;   /* M09-F-06：有记录被拒 = 镜像不完好 */
    return cross_bad ? -1 : 0;
}

int param_deserialize(const uint8_t *img) { return param_deserialize_ex(img, NULL); }

void param_load_defaults(void)
{
    for (int i = 0; i < PARAM_N_REGISTERED; i++) {
        s_params[i].value = s_defaults[i];
        s_params[i].dirty_persist = 0;
    }
    g_tcs.mode = 0;                       /* F9：上电默认手动 */
}

static uint32_t s_persist_fail;

/* 锁外提交：img 是锁内序列化的一致视图，gen 是序列化那一刻的代际。
 * 提交成功且代际未变 → 清脏（镜像就是最新视图）；代际变了 → 不清脏，下一轮 flush 再写一次。
 * 并发：两个提交可以同时在飞（序列化都在锁内，commit 在锁外）。commit 专用锁串行化 flash 写，
 * 单调 s_committed_gen 拒绝"更旧的视图后落地"（否则盘上旧值 + 脏位已被新提交清掉 = 永久丢更新）。
 * 红队 2026-11-28 证伪的就是这个乱序（原实现只比 gen 不清脏，挡不住旧镜像覆盖新镜像）。*/
static int persist_commit(const uint8_t img[EE_IMG_SIZE], uint32_t gen)
{
    int rv = 0;
#ifdef ESP_PLATFORM
    if (s_commit_mtx) xSemaphoreTake(s_commit_mtx, portMAX_DELAY);
#endif
    if ((int32_t)(gen - s_committed_gen) < 0) goto out;   /* 更旧的视图：盘上已是更新的，放弃 */
    if (s_hooks.eeprom_commit && s_hooks.eeprom_commit(img) != 0) { rv = -1; goto out; }
    s_committed_gen = gen;
    REG_LOCK();
    if (s_write_gen == gen) {
        for (int i = 0; i < PARAM_N_REGISTERED; i++) s_params[i].dirty_persist = 0;
        s_flush_armed = 0;
        s_armed_at_ms = 0;
        s_image_ok = 1;                 /* 这次写进去的镜像是通过校验的值 */
    }
    REG_UNLOCK();
out:
#ifdef ESP_PLATFORM
    if (s_commit_mtx) xSemaphoreGive(s_commit_mtx);
#endif
    return rv;
}

int param_persist_now(void)
{
    uint8_t img[EE_IMG_SIZE];
    uint32_t gen;
    int dirty = 0;

    /* 序列化在锁内（一致视图），commit 在锁外（NVS 写不再挡住 control_poll 的 param_set）。*/
    REG_LOCK();
    for (int i = 0; i < PARAM_N_REGISTERED; i++)
        if (s_params[i].dirty_persist) { dirty = 1; break; }
    if (!dirty) { REG_UNLOCK(); return 1; }
    if (param_serialize(img) != 0) { REG_UNLOCK(); return -1; }
    gen = s_write_gen;
    REG_UNLOCK();

    return persist_commit(img, gen);
}

void param_persist_flush(uint32_t now_ms)
{
    uint8_t img[EE_IMG_SIZE];
    uint32_t gen;

    REG_LOCK();
    if (!s_flush_armed) { REG_UNLOCK(); return; }
    {
        int dirty = 0;
        for (int i = 0; i < PARAM_N_REGISTERED; i++)
            if (s_params[i].dirty_persist) { dirty = 1; break; }
        if (!dirty) {                  /* 红队 2026-11-28：armed 不等于 dirty（上电清脏不改 armed） */
            s_flush_armed = 0;
            s_armed_at_ms = 0;
            REG_UNLOCK();
            return;
        }
    }
    if (s_armed_at_ms == 0) {             /* 窗口起点 = 置脏后首个节拍 */
        s_armed_at_ms = now_ms ? now_ms : 1u;
        REG_UNLOCK();
        return;
    }
    if (now_ms - s_armed_at_ms < PARAM_PERSIST_DEBOUNCE_MS) { REG_UNLOCK(); return; }
    if (param_serialize(img) != 0) {
        /* R1 P1-04：失败不再每拍重试，改为退避到下一个窗口；
         * 连续失败由 control_poll 置 ALM_EEPROM，屏/网页可见。*/
        s_persist_fail++;
        s_armed_at_ms = now_ms ? now_ms : 1u;
        REG_UNLOCK();
        return;
    }
    gen = s_write_gen;
    REG_UNLOCK();

    if (persist_commit(img, gen) != 0) {
        REG_LOCK();
        s_persist_fail++;
        s_armed_at_ms = now_ms ? now_ms : 1u;
        REG_UNLOCK();
        return;
    }
    s_persist_fail = 0;
}

uint32_t param_persist_fail_count(void) { return s_persist_fail; }

/* 上电恢复的结果要不要报 ALM_EEPROM（X04-F-07）。
 * load_not_found = NVS 里没有镜像（首次上电）；deser_ok = param_deserialize 的结果（读失败时传 0）。
 * 首次上电是正常现象，不报；读失败 / 镜像校验不过意味着用户的设定已经丢了，必须报。*/
uint8_t param_boot_image_ok(void) { return s_image_ok; }
void param_set_image_ok(uint8_t ok) { s_image_ok = ok ? 1u : 0u; }

uint8_t param_restore_alarm_needed(uint8_t load_not_found, uint8_t deser_ok)
{
    return (load_not_found || deser_ok) ? 0u : 1u;
}
