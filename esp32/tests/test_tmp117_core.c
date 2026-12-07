/* test_tmp117_core.c — TMP117 采样内核（tmp117_core.c）主机用例
 *
 * S-G e2：M13-F-04（dt 用真实毫秒）、M13-F-08（DEVID 不符不得当体温源）、M13-F-02（写配置、
 * 周期回读校验、转换周期与采样对齐）。寄存器语义取自 TI TMP117 数据手册 SNOSD2D
 * （Table 7-3 寄存器表、Table 7-6 配置寄存器字段、Table 7-7 连续转换模式下的转换周期）。
 *
 * 假器件（文件内实现）记录每一次寄存器读/写；"不在总线上"= 所有事务失败。
 * 标 [红] 的用例在未修的内核（提交 F0：行为保持的抽取）上失败。
 */
#include <stdio.h>
#include <string.h>
#include "tmp117_service.h"
#include "tmp117_core.h"
#include "param_registry.h"
#include "control.h"
#include "post.h"

static int g_pass, g_fail;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); } \
} while (0)

/* ================= 假器件 ================= */
#define FAKE_REG_TEMP   0x00
#define FAKE_REG_CONFIG 0x03
#define FAKE_REG_DEVID  0x0F

static struct {
    int      present;        /* 0=不在总线上 */
    uint16_t devid;
    uint16_t config;
    int16_t  temp_raw;
    int      cfg_stuck;      /* 1=配置寄存器写不动（器件不认）*/
    /* 访问日志：按时间顺序记录读与写 */
    struct { uint8_t is_wr, reg; uint16_t val; } log[8192];
    int nlog;
} F;

static uint16_t fake_get(uint8_t reg)
{
    if (reg == FAKE_REG_TEMP)   return (uint16_t)F.temp_raw;
    if (reg == FAKE_REG_CONFIG) return F.config;
    if (reg == FAKE_REG_DEVID)  return F.devid;
    return 0xEEEE;
}
static int f_read(void *ctx, uint8_t reg, uint8_t out[2])
{
    uint16_t v;
    (void)ctx;
    if (!F.present) {                        /* 不在总线上：记下这次尝试，然后 NACK */
        if (F.nlog < (int)(sizeof F.log / sizeof F.log[0])) {
            F.log[F.nlog].is_wr = 0; F.log[F.nlog].reg = reg; F.log[F.nlog].val = 0xEEEE; F.nlog++;
        }
        return -1;
    }
    v = fake_get(reg);
    if (F.nlog < (int)(sizeof F.log / sizeof F.log[0])) {
        F.log[F.nlog].is_wr = 0; F.log[F.nlog].reg = reg; F.log[F.nlog].val = v; F.nlog++;
    }
    out[0] = (uint8_t)(v >> 8);
    out[1] = (uint8_t)v;
    return 0;
}
static int f_write(void *ctx, uint8_t reg, uint16_t val)
{
    (void)ctx;
    if (!F.present) return -1;
    if (F.nlog < (int)(sizeof F.log / sizeof F.log[0])) {
        F.log[F.nlog].is_wr = 1; F.log[F.nlog].reg = reg; F.log[F.nlog].val = val; F.nlog++;
    }
    /* 只实现配置寄存器的写；EEPROM 锁存（出厂即锁），别的寄存器写了也无效 */
    if (reg == FAKE_REG_CONFIG && !F.cfg_stuck) F.config = val;
    return 0;
}
static int fake_count(int is_wr, uint8_t reg)
{
    int c = 0;
    for (int i = 0; i < F.nlog; i++)
        if (F.log[i].is_wr == is_wr && F.log[i].reg == reg) c++;
    return c;
}

/* ================= 测试台 ================= */
static tmp117_core_t C;
static uint32_t now_ms;

static int16_t c_to_raw(float c) { return (int16_t)(c / TMP117_LSB_C + (c >= 0.0f ? 0.5f : -0.5f)); }

static void t_reset(int present, float temp_c)
{
    memset(&F, 0, sizeof F);
    F.present = present;
    F.devid = 0x0117;
    F.config = 0x0220;                        /* 手册：出厂复位值 */
    F.temp_raw = c_to_raw(temp_c);
    now_ms = 0;
    control_init(NULL);                       /* 清报警位 */
    g_tcs.body_temp = 0.0f;                   /* 上电初值：没有样本时体温为 0、不就绪 */
    g_tcs.body_sensor_ok = 0;
    post_arm_commit(POST_ARM_UNARMED_ABSENT); /* 默认不布防 */
    tmp117_core_init(&C, &(tmp117_io_t){ .read_reg = f_read, .write_reg = f_write }, NULL);
}
static void t_tick(void)
{
    now_ms += tmp117_core_period_ms(&C);      /* 任务按内核给的周期排下一拍 */
    tmp117_core_tick(&C, now_ms);
}
static void t_run(int n) { while (n-- > 0) t_tick(); }

/* ================= 表征用例（抽取前后都应通过）================= */

/* C1. 器件不在总线上：1s（10 拍）后掉线沿；未布防只记沿不报警；真值为"不就绪" */
static void test_absent_unarmed(void)
{
    t_reset(0, 36.5f);
    t_run(9);
    CHECK(tmp117_core_ok(&C) == 1, "absent: 9 errors still ok");
    t_tick();
    CHECK(tmp117_core_ok(&C) == 0, "absent: 10th error trips");
    CHECK(C.lost_edges == 1, "absent: one lost edge");
    CHECK(g_tcs.body_sensor_ok == 0, "absent: body_sensor_ok is 0");
    CHECK(g_tcs.body_temp == 0.0f, "absent: body_temp stays 0");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 0, "absent + unarmed: no alarm");
    CHECK(tmp117_core_period_ms(&C) == 1000u, "absent: cadence drops to 1s");
}

/* C2. 布防后同一故障要报警（H743 同语义）*/
static void test_absent_armed(void)
{
    t_reset(0, 36.5f);
    post_arm_commit(POST_ARM_ARMED_ONLINE);
    t_run(10);
    CHECK(tmp117_core_ok(&C) == 0 && tcs_alarm_active(ALM_BODY_SENSOR) == 1,
          "absent + armed: ALM_BODY_SENSOR raised");
}

/* C3. 正常采样：首拍即有体温、真值就绪；均值窗 8 */
static void test_normal_sampling(void)
{
    t_reset(1, 36.5f);
    /* 均值窗用例把周期校验关掉（60s 一次）： otherwise 每秒有一拍读配置不读温度，样本序列不确定 */
    tmp117_core_init(&C, &(tmp117_io_t){ .read_reg = f_read, .write_reg = f_write },
                     &(tmp117_cfg_t){ 100u, 1000u, 5000u, 60000u, 1000u });
    t_tick();                                /* 第 1 拍：核对身份 */
    CHECK(g_tcs.body_sensor_ok == 0 && C.stat_samples == 0, "boot tick 1: identity check, no sample yet");
    t_tick();                                /* 第 2 拍：写配置 */
    t_tick();                                /* 第 3 拍：回读核对 */
    CHECK(g_tcs.body_sensor_ok == 0 && C.stat_samples == 0, "boot tick 3: config verified, no sample yet");
    t_tick();                                /* 第 4 拍：第一个样本 */
    CHECK(g_tcs.body_sensor_ok == 1, "present: body_sensor_ok after first sample");
    CHECK(g_tcs.body_temp > 36.49f && g_tcs.body_temp < 36.51f, "present: body_temp = 36.5");
    CHECK(C.stat_samples == 1, "present: one sample in window");
    for (int i = 0; i < 12; i++) { F.temp_raw = c_to_raw(36.0f + 0.1f * (float)i); t_tick(); }
    /* 窗口 8：最后 8 个样本 36.4..37.1，均值 36.75（量化误差 < 0.01）*/
    CHECK(g_tcs.body_temp > 36.73f && g_tcs.body_temp < 36.77f, "present: 8-sample moving mean");
}

/* C4. 合理性：越界 / 跳变样本拒收并计错（H6.7；首样本也查范围 M06-F-09）
 * 2026-12-02 窗口 25~45°C 改 15~42°C（2e77c3a，用户裁定）：旧的越界探针 20.0 已合法，
 * 换 12.0（<15 仍越界）；同时钉住 20.0 在新窗口下必须被接受（窗口若改回去会被抓）。*/
static void test_plausibility(void)
{
    t_reset(1, 12.0f);
    t_run(10);
    CHECK(g_tcs.body_sensor_ok == 0 && g_tcs.body_temp == 0.0f, "first sample out of range: never used");
    t_reset(1, 20.0f);
    t_run(4);                                 /* 身份 → 写配置 → 回读 → 第一个样本 */
    CHECK(g_tcs.body_sensor_ok == 1 && g_tcs.body_temp > 19.99f,
          "first sample 20.0 is in range under the 15~42 window (2026-12-02)");
    t_reset(1, 36.5f);
    t_run(4);                                /* 身份 → 写配置 → 回读 → 第一个样本 */
    F.temp_raw = c_to_raw(40.0f);             /* 一拍跳 3.5°C：>2°C/s */
    t_tick();
    CHECK(g_tcs.body_temp > 36.49f && g_tcs.body_temp < 36.51f, "jump sample dropped");
    CHECK(C.stat_err == 1, "jump sample counted as error");
    CHECK(C.id_fail_cnt == 0 && C.cfg_bad_cnt == 0, "normal boot: no identity or config complaints");
    F.temp_raw = c_to_raw(36.6f);
    t_tick();
    CHECK(g_tcs.body_temp > 36.54f && g_tcs.body_temp < 36.56f, "small step accepted");
}

/* C5. 失联后回来：3 个成功样本恢复数据流；节拍回到 500ms（2026-12-02 采样 10Hz→2Hz）*/
static void test_recover(void)
{
    t_reset(1, 36.5f);
    t_run(3);
    F.present = 0;
    t_run(10);
    CHECK(tmp117_core_ok(&C) == 0, "recover: lost");
    F.present = 1;
    t_run(2);
    CHECK(tmp117_core_ok(&C) == 0, "recover: 2 oks still down");
    t_tick();
    CHECK(tmp117_core_ok(&C) == 1 && C.recover_edges == 1, "recover: 3rd ok recovers");
    CHECK(tmp117_core_period_ms(&C) == 500u, "recover: cadence back to 500ms (2Hz, 2026-12-02)");
}

/* C6. 配置字比对（手册 Table 7-6 / 7-7）：只比可读写字段，状态位不参与 */
static void test_cfg_word(void)
{
    static volatile uint16_t word = TMP117_CFG_WORD;
    CHECK(word == 0x00A0u, "cfg word: CC, CONV=001(125ms), AVG=01(8)");
    CHECK(tmp117_cfg_matches(TMP117_CFG_WORD) == 1, "cfg: our word matches");
    CHECK(tmp117_cfg_matches(0x0220u) == 0, "cfg: factory reset (CONV=1s) does not match");
    CHECK(tmp117_cfg_matches(0x20A0u) == 1, "cfg: Data_Ready status bit ignored");
    CHECK(tmp117_cfg_matches(0xF0A3u) == 1, "cfg: all status bits + Soft_Reset + bit0 ignored");
    CHECK(tmp117_cfg_matches(0x02A0u) == 0, "cfg: CONV=101 (bit 9) is a config field, not a status bit");
    CHECK(tmp117_cfg_matches(0x04A0u) == 0, "cfg: shutdown mode does not match");
    CHECK(tmp117_cfg_matches(0x00A4u) == 0, "cfg: therm mode does not match");
    CHECK(tmp117_cfg_matches(0x0120u) == 0, "cfg: CONV=000 differs (kept explicit)");
}

#if TCS_SIM_ENABLED
/* C7.（仅注入构建编入）假体温直入均值窗、恒 ok，不产生 I2C 事务；关掉假源后走真 I2C 路径 */
static void test_sim_injection(void)
{
    t_reset(0, 0.0f);                         /* 器件不在总线上 */
    tmp117_core_sim_set(&C, 37.0f);
    t_run(12);
    CHECK(tmp117_core_ok(&C) == 1 && g_tcs.body_sensor_ok == 1, "sim: forced value is always ok");
    CHECK(g_tcs.body_temp > 36.99f && g_tcs.body_temp < 37.01f, "sim: body_temp = forced value");
    CHECK(tmp117_core_sim_active(&C) == 1, "sim: active flag");
    CHECK(F.nlog == 0, "sim: no I2C traffic while forced");
    tmp117_core_sim_disable(&C);
    t_run(10);
    CHECK(tmp117_core_ok(&C) == 0, "sim off: absent device -> lost");
}
#endif

/* ===== 修复用例开始 ===== */
/* R1 [红] M13-F-04：失联降频到 1s 后，dt 必须按真实时间算。
 * 拍号是循环计数：失联降频到 1s 后一拍是 1s，按拍数算却只当 0.1s。
 * 2026-12-02 采样 10Hz→2Hz 后：失联 14 拍 = 10×500ms + 4×1s ≈ 9s（按拍数只有 1.4s），
 * 加开机 7×500ms 全程 ≈12.5s。回来时体温变了 5°C（≈0.56°C/s，合理）：
 * 按真实时间允许 18°C，按拍数只允许 2.8°C——后者会把合理样本当跳变拒收。 */
static void test_r_dt_is_real_time(void)
{
    t_reset(1, 36.0f);
    t_run(7);                                /* 开机三拍 + 至少 3 个有效样本 */
    CHECK(g_tcs.body_temp > 35.99f && g_tcs.body_temp < 36.01f, "dt: valid before unplug");
    F.present = 0;
    t_run(14);                                /* 失联 14 拍 = 10×500ms + 4×1s ≈ 9s 真实时间 */
    CHECK(tmp117_core_ok(&C) == 0, "dt: lost");
    CHECK(now_ms >= 11000u && now_ms <= 14000u,
          "dt: about 12.5s of real time have passed (7 boot ticks + 10 lost ticks @500ms + 4 @1s)");
    F.present = 1;
    F.temp_raw = c_to_raw(41.0f);
    uint32_t e0 = C.stat_err, n0 = C.stat_samples;
    int guard = 4;                           /* 防御性上限：2e77c3a 后配置校验是同拍第二事务，
                                              * 不再有"只读配置"的拍——回来后第一拍就应有样本 */
    while (C.stat_samples == n0 && guard-- > 0) t_tick();
    CHECK(C.stat_samples == n0 + 1 && C.stat_err == e0,
          "M13-F-04: the sample after a 5s loss (14 ticks) is judged over real time, not over ticks");
    t_run(10);
    CHECK(g_tcs.body_temp > 40.97f && g_tcs.body_temp < 41.03f,
          "M13-F-04: body temp follows the real temperature after recovery");
}

/* R2 [红] M13-F-08：0x48 上不是 TMP117（DEVID 不符）→ 不得当体温源，也不往里写一个字节 */
static void test_r_wrong_device_rejected(void)
{
    t_reset(1, 36.8f);
    F.devid = 0x0116;                         /* 不是 TMP117 的 0x0117 */
    post_arm_commit(POST_ARM_ARMED_ONLINE);
    t_run(12);
    CHECK(g_tcs.body_temp == 0.0f, "M13-F-08: a device with a wrong DEVID is never used as body temp");
    CHECK(g_tcs.body_sensor_ok == 0, "M13-F-08: body_sensor_ok stays 0");
    CHECK(fake_count(0, FAKE_REG_TEMP) == 0, "M13-F-08: its temperature register is never even read");
    CHECK(tcs_alarm_active(ALM_BODY_SENSOR) == 1, "M13-F-08: armed -> ALM_BODY_SENSOR");
    int bad = 0;
    for (int i = 0; i < F.nlog; i++)
        if (F.log[i].is_wr || F.log[i].reg != FAKE_REG_DEVID) bad++;
    CHECK(bad == 0, "M13-F-08: the only traffic is reading DEVID — nothing is written to an unknown device");
    CHECK(fake_count(0, FAKE_REG_DEVID) >= 1 && fake_count(0, FAKE_REG_DEVID) <= 3,
          "M13-F-08: a present-but-wrong device is re-checked at a slow rate (5s), not every tick");
}

/* R3 M13-F-08：换成正确的器件后恢复采样 */
static void test_r_wrong_device_then_right_one(void)
{
    t_reset(1, 36.8f);
    F.devid = 0x1234;
    t_run(12);
    CHECK(g_tcs.body_sensor_ok == 0, "swap: not ok while wrong device");
    F.devid = 0x0117;
    int guard = 80;                           /* 身份复核最多 5s；之后写配置 + 3 个好样本 */
    while (g_tcs.body_sensor_ok == 0 && guard-- > 0) t_tick();
    CHECK(g_tcs.body_sensor_ok == 1, "swap: right device -> sampling resumes");
    CHECK(g_tcs.body_temp > 36.79f && g_tcs.body_temp < 36.81f, "swap: body temp is the real one");
}

/* R4 [红] M13-F-02：身份通过后写一次配置（连续转换、CONV=125ms、AVG=8），且只写一次 */
static void test_r_config_written_once(void)
{
    t_reset(1, 36.5f);
    t_run(20);
    CHECK(fake_count(1, FAKE_REG_CONFIG) == 1, "M13-F-02: config register written exactly once");
    CHECK(F.nlog >= 2 && F.log[0].is_wr == 0 && F.log[0].reg == FAKE_REG_DEVID
          && F.log[1].is_wr == 1 && F.log[1].reg == FAKE_REG_CONFIG && F.log[1].val == 0x00A0u,
          "M13-F-02: DEVID read first, then CONFIG := 0x00A0");
    CHECK(F.log[2].is_wr == 0 && F.log[2].reg == FAKE_REG_CONFIG,
          "M13-F-02: the write is read back and checked before any temperature is used");
    CHECK(F.config == 0x00A0u, "M13-F-02: device now converts every 125ms with x8 averaging");
}

/* R5 M13-F-02：只碰配置寄存器——EEPROM / 门限寄存器一个字节都不写 */
static void test_r_only_config_register_written(void)
{
    t_reset(1, 36.5f);
    t_run(200);
    int bad = 0;
    for (int i = 0; i < F.nlog; i++)
        if (F.log[i].is_wr && F.log[i].reg != FAKE_REG_CONFIG) bad++;
    CHECK(bad == 0, "M13-F-02: no register other than CONFIG is ever written");
}

/* R6 [红] M13-F-02：运行中配置被改成关断模式（温度寄存器冻结、I2C 照常应答）
 * (a) 器件肯认重写：周期校验（2e77c3a 起 5s）发现 → 重写并核对 → 自愈，不惊动健康机
 * (b) 器件不认重写：温度一直不来 → 10 拍后掉线（不假装恢复）；重写每秒至多一次 */
static void test_r_config_corruption_detected(void)
{
    /* (a) */
    t_reset(1, 36.5f);
    t_run(5);
    F.config = 0x04A0;                        /* MOD=01 关断（总线噪声把它改了）*/
    int guard = 15;
    while (F.config != TMP117_CFG_WORD && guard-- > 0) t_tick();
    CHECK(F.config == TMP117_CFG_WORD, "M13-F-02: corrupted config detected within 5s and rewritten");
    CHECK(fake_count(1, FAKE_REG_CONFIG) == 2, "M13-F-02: (a) exactly one rewrite");
    t_run(10);
    CHECK(g_tcs.body_sensor_ok == 1, "M13-F-02: (a) a self-healing glitch never trips the health machine");

    /* (b) */
    t_reset(1, 36.5f);
    t_run(5);                                /* 开机正常：第一次写被接受并核对通过 */
    CHECK(F.config == TMP117_CFG_WORD, "(b) normal boot first");
    F.cfg_stuck = 1;                         /* 从现在起器件不认写 */
    F.config = 0x04A0;
    int w0 = fake_count(1, FAKE_REG_CONFIG);
    /* 2e77c3a 后拍长 500ms、cfg_check 5s：12 拍 = 6s，含一次完整"发现（第 13 拍校验到期，
     * 5500ms 距上次重写已远超 cfg_rewrite_ms=1s → 允许重写）→ 下一拍立即写"，之后每 1s
     * 至多再写一次（写→回读→节流到点→再写）。 */
    t_run(12);
    CHECK(fake_count(1, FAKE_REG_CONFIG) - w0 >= 1,
          "M13-F-02: (b) rewrite attempted immediately after detection");
    CHECK(fake_count(1, FAKE_REG_CONFIG) - w0 <= 6,
          "M13-F-02: (b) rewrite never hammered: at most once per second (cfg_rewrite_ms) in the 6s window");
    guard = 12;
    while (tmp117_core_ok(&C) && guard-- > 0) t_tick();
    CHECK(g_tcs.body_sensor_ok == 0, "M13-F-02: (b) stuck shutdown config -> not-ok, no fake recovery");
    CHECK(C.lost_edges == 1, "M13-F-02: (b) one lost edge");
}

/* R7 M13-F-02：上电时器件不在、之后接上——身份每拍都查（恢复要快），接上后几拍内恢复 */
static void test_r_absent_then_appears(void)
{
    t_reset(0, 36.5f);
    t_run(12);
    CHECK(tmp117_core_ok(&C) == 0, "late: lost while absent");
    CHECK(fake_count(0, FAKE_REG_DEVID) == 12, "late: DEVID probed every tick while the device is absent");
    F.present = 1;
    int guard = 8;
    while (!g_tcs.body_sensor_ok && guard-- > 0) t_tick();
    CHECK(g_tcs.body_sensor_ok == 1, "late: device appears -> sampling within a few ticks");
    CHECK(F.config == TMP117_CFG_WORD, "late: device configured before its temperature is used");
}

/* R8 M13-F-02：每拍一次温度事务；配置校验由 2e77c3a 改为"同拍第二次事务"、每 5s 一次，
 * 不再顶掉当拍的温度读——50s 全程：温度读恰 97 次（100 拍 − 3 拍开机流程），
 * 配置读 10 次（1 次开机回读 + 9 次周期校验 @6500/11500/…/46500ms）。 */
static void test_r_one_transaction_per_tick(void)
{
    t_reset(1, 36.5f);
    int n0 = F.nlog;
    t_run(100);                               /* 50s（拍长 500ms）*/
    CHECK(F.nlog - n0 <= 110,
          "cadence: one temperature transaction per tick, plus <=10 same-tick config checks");
    CHECK(fake_count(0, FAKE_REG_TEMP) == 97,
          "cadence: temperature read on every sampling tick (100 ticks minus 3 boot ticks) — the config check no longer takes the sample's slot");
    CHECK(fake_count(0, FAKE_REG_CONFIG) == 10,
          "cadence: CONFIG checked about every 5s (1 boot read-back + 9 periodic checks in 50s)");
    CHECK(C.stat_samples >= 95, "cadence: temperature still sampled on every tick");
}
/* ===== 修复用例结束 ===== */

int main(void)
{
    test_absent_unarmed();
    test_absent_armed();
    test_normal_sampling();
    test_plausibility();
    test_recover();
    test_cfg_word();
#if TCS_SIM_ENABLED
    test_sim_injection();
#endif
    test_r_dt_is_real_time();
    test_r_wrong_device_rejected();
    test_r_wrong_device_then_right_one();
    test_r_config_written_once();
    test_r_only_config_register_written();
    test_r_config_corruption_detected();
    test_r_absent_then_appears();
    test_r_one_transaction_per_tick();
    printf("test_tmp117_core: PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

/* param_registry.c 的目标机桩（主机用例不碰 EEPROM 镜像）*/
int eeprom_ready(void) { return 0; }
int eeprom_read_image(uint8_t *img) { (void)img; return -1; }
