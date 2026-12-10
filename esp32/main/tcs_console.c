/**
 * tcs_console.c — ESP32 console REPL 实现（R1e）
 *
 * `p` 子命令派发（任务书命名）：p list / p set <id|key> <v> / p save。
 * 其余命令直呼 param/control/m207/tmp117/fan 公共 API，不旁路任何写路径。
 * 官方查证：检索 components.espressif.com 2026-10-26，esp_console 即官方控制台件；REPL 用官方 esp_console（linenoise/argtable 官方件）；自研仅为命令表与派发；实现参考 IDF examples/system/console/basic
 */
#include "tcs_console.h"
#include "websocket.h"      /* ws_selftest：网页端点自检 */
#include "tcs_snap.h"       /* tcs_snap_mute：linkmute 取证 */
#include "tcs_bootrec.h"    /* X04-F-03 / R5-13：status 的"本次 / 上次"字段 */
#include "param_registry.h"
#include "nvs_store.h"
#include "control.h"
#include "control_service.h"
#include "m207_service.h"
#include "tmp117_service.h"
#include "fan_service.h"
#include "link_task.h"   /* M11-F-10：linkstat 打故障分桶 */
#include "driver/gpio.h"
#include "esp_timer.h"      /* R1 复核 R-13：cmd_gedge 用 esp_timer_get_time，必须显式包含 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>           /* WP-ZONE：zone set 的 lroundf */
#include "esp_system.h"
#include "esp_log.h"
#include "esp_console.h"
#include "driver/uart.h"   /* ltx 屏链自检 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ====== p 子命令（list 默认）====== */
static int cmd_p(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "save") == 0) {
        int rc = param_persist_now();
        printf("p save -> %d (0=committed 1=no dirty -1=fail)\n", rc);
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "set") == 0) {
        if (argc < 4) { printf("usage: p set <id|key> <val>\n"); return 1; }
        uint16_t id = (uint16_t)strtoul(argv[2], NULL, 0);
        if (id == 0) {
            const param_desc_t *d = param_find_by_key(argv[2]);
            if (!d) { printf("bad id/key\n"); return 1; }
            id = d->id;
        }
        float v = strtof(argv[3], NULL);
        int rc = param_set(id, v, PARAM_SRC_CONSOLE);
        printf("p set 0x%04X = %.3f -> rc=%d (0=ok 1=clamped -1=bad -2=constraint)\n",
               (unsigned)id, (double)param_get(id), rc);
        return 0;
    }
    /* list（默认）*/
    printf("%-7s %-14s %-6s %10s %9s %9s\n", "id", "key", "unit", "value", "min", "max");
    for (int i = 0; i < param_count(); i++) {
        const param_desc_t *d = param_at(i);
        printf("0x%04X %-14s %-6s %10.3f %9.2f %9.2f\n",
               (unsigned)d->id, d->key, d->unit, (double)d->value,
               (double)d->min, (double)d->max);
    }
    return 0;
}

/* WP-PUMP：泵模式的文字名（status 三档都打；pump 命令只在台架档）*/
static const char *pump_mode_name(uint8_t m)
{
    return (m == PUMP_MODE_ON) ? "on" : (m == PUMP_MODE_OFF) ? "off" : "auto";
}

#if CONFIG_TCS_DIAG
static int cmd_mode(int argc, char **argv)
{
    if (argc < 2) { printf("mode 0|1 (now %u)\n", (unsigned)g_tcs.mode); return 1; }
    long m = strtol(argv[1], NULL, 0);
    if (m != 0 && m != 1) { printf("mode 0|1\n"); return 1; }
    int rc = param_set(PARAM_ID_MODE, (float)m, PARAM_SRC_CONSOLE);
    printf("mode=%u rc=%d\n", (unsigned)m, rc);
    return 0;
}

static int cmd_tec(int argc, char **argv)
{
    if (argc < 3) { printf("tec <ch 1|2> <on 0|1>\n"); return 1; }
    int ch = atoi(argv[1]), on = atoi(argv[2]);
    if ((ch != 1 && ch != 2) || (on != 0 && on != 1)) { printf("tec <ch 1|2> <on 0|1>\n"); return 1; }
    control_manual_tec((uint8_t)ch, (uint8_t)on);
    printf("tec %d=%d", ch, on);
    if (on && m207_tec_gate_get())
        printf("（被 TEC 禁开闸拦下：诊断档上电默认不许 TEC 出力，tecgate 0 放开）");
    else
        printf(" (SAFE 期拒绝)\n");
    return 0;
}

/* TEC 禁开闸（诊断档；WP-ZONE 验收，2026-12-10）：用户不在现场、全程不许 TEC 出力的测试用。
 * 上电默认落下：任何让 TEC 输出的请求（tec / mode / zone / 屏与网页的键）在 M207 服务入口被丢弃并计数。
 * tecgate 0 是唯一的放开方式；上电 / 复位后重新落下。*/
static int cmd_tecgate(int argc, char **argv)
{
    if (argc >= 2) {
        int on = atoi(argv[1]);
        if (on != 0 && on != 1) { printf("tecgate [0|1]\n"); return 1; }
        (void)m207_tec_gate_set(on);
    }
    printf("tecgate=%u blocked=%lu (%s)\n", (unsigned)m207_tec_gate_get(),
           (unsigned long)m207_tec_gate_blocked(),
           m207_tec_gate_get() ? "TEC ON requests are dropped" : "TEC output allowed");
    return 0;
}

static int cmd_fan(int argc, char **argv)
{
    if (argc < 2) { printf("fan <0-100> (now %u%%)\n", (unsigned)fan_get_duty()); return 1; }
    int p = atoi(argv[1]);
    if (p < 0 || p > 100) { printf("fan 0-100\n"); return 1; }
    if (control_state() == CTRL_SAFE && p < 100) {
        /* 2026-12-10：安全态里风扇由 control 按用户的风扇开关驱动（屏 / 网页的开关在手动模式下可以关），
         * 这里直接改占空比会被 500ms 的重申打回去，所以不放开。*/
        printf("SAFE 期拒绝降档：安全态按用户的风扇开关驱动（屏 / 网页的风扇开关在手动模式下可以关）\n");
        return 1;
    }
    fan_set_duty((uint8_t)p);
    printf("fan duty=%u%%\n", (unsigned)fan_get_duty());
    return 0;
}

/* WP-PUMP：台架命令（与 mode/tec/fan 同一口径：直接手动控制只在台架档；交付档由屏手动页 / 网页
 * 经 control_apply_cmd 走权威链）。写操作默认 10s TTL，到期自动回自动。
 * 2026-12-10：安全态不再拒绝——进安全态那一拍两泵先强制运行，之后用户点过哪一路就按用户设的走（control_manual_pump）。*/
static void pump_print_one(uint8_t ch)
{
    printf("p%u=%s/%s%s", (unsigned)ch,
           (ch == 1 ? g_tcs.pump1_on : g_tcs.pump2_on) ? "ON" : "OFF",
           pump_mode_name(control_pump_mode(ch)),
           (control_pump_warn() & (ch == 1 ? 1u : 2u)) ? "(WARN)" : "");
}

static int cmd_pump(int argc, char **argv)
{
    if (argc < 2) {
        printf("pump [1|2|all] [auto|on|off] [ttl_s]  (now ");
        pump_print_one(1); printf(" "); pump_print_one(2);
        printf(" state=%d)\n", (int)control_state());
        return 0;
    }

    uint8_t sel = 0;   /* bit0=ch1 bit1=ch2 */
    if (strcmp(argv[1], "all") == 0) sel = 3;
    else if (strcmp(argv[1], "1") == 0) sel = 1;
    else if (strcmp(argv[1], "2") == 0) sel = 2;
    else { printf("pump <1|2|all> <auto|on|off> [ttl_s]\n"); return 1; }

    if (argc < 3) {
        if (sel & 1) { pump_print_one(1); printf("\n"); }
        if (sel & 2) { pump_print_one(2); printf("\n"); }
        return 0;
    }

    uint8_t mode;
    if (strcmp(argv[2], "auto") == 0) mode = PUMP_MODE_AUTO;
    else if (strcmp(argv[2], "on") == 0) mode = PUMP_MODE_ON;
    else if (strcmp(argv[2], "off") == 0) mode = PUMP_MODE_OFF;
    else { printf("pump mode: auto|on|off\n"); return 1; }

    uint32_t ttl_ms = 0;
    if (mode != PUMP_MODE_AUTO) {
        int s = (argc >= 4) ? atoi(argv[3]) : 10;
        if (s < 1) s = 1;
        if (s > 60) s = 60;
        ttl_ms = (uint32_t)s * 1000u;
    }

    int rc = 0;
    if (sel & 1) {
        int r = control_manual_pump(1, mode, ttl_ms);
        printf("pump1 %s ttl=%lus -> %d\n", pump_mode_name(mode), (unsigned long)(ttl_ms / 1000u), r);
        if (r != 0) rc = r;
    }
    if (sel & 2) {
        int r = control_manual_pump(2, mode, ttl_ms);
        printf("pump2 %s ttl=%lus -> %d\n", pump_mode_name(mode), (unsigned long)(ttl_ms / 1000u), r);
        if (r != 0) rc = r;
    }
    return (rc == 0) ? 0 : 1;
}
#endif /* CONFIG_TCS_DIAG：直接手动控制仅台架（PROD 由屏/网页经权威链）*/

#if CONFIG_TCS_SIM
static int cmd_body(int argc, char **argv)
{
    if (argc < 2) { printf("body <°C|off> (sim=%u)\n", (unsigned)tmp117_sim_active()); return 1; }
    if (strcmp(argv[1], "off") == 0) {
        tmp117_sim_disable();
        printf("body sim OFF (real I2C path)\n");
    } else {
        float v = strtof(argv[1], NULL);
        tmp117_sim_set(v);
        printf("body sim %.2f\n", (double)v);
    }
    return 0;
}

/* S 线 i3（M09-F-09 的注入档口径）：把某一路水温钉在给定值。注入在生效的那一路，卡死判据豁免
 * （control_ops.stuck_exempt ← main.c），"逐位不变"是注入值的本性，不是传感器卡死。
 * 只写对外读数，不碰模块、不发帧；PROD 不编译。*/
static int cmd_water(int argc, char **argv)
{
    if (argc < 3) {
        printf("water <ch 1|2> <°C|off>  (sim=0x%X；off 也可单独用： water off)\n",
               (unsigned)m207_sim_water_active());
        return 1;
    }
    if (strcmp(argv[1], "off") == 0) {          /* water off：两路都关 */
        m207_sim_water_off(0);
        printf("water sim OFF (both channels)\n");
        return 0;
    }
    int ch = atoi(argv[1]);
    if ((ch != 1 && ch != 2)) { printf("water <ch 1|2> <°C|off>\n"); return 1; }
    if (strcmp(argv[2], "off") == 0) {
        m207_sim_water_off((uint8_t)ch);
        printf("water ch%d sim OFF (sim=0x%X)\n", ch, (unsigned)m207_sim_water_active());
        return 0;
    }
    float v = strtof(argv[2], NULL);
    m207_sim_water((uint8_t)ch, v);
    printf("water ch%d sim %.2f (sim=0x%X)\n", ch, (double)v, (unsigned)m207_sim_water_active());
    return 0;
}
#endif /* CONFIG_TCS_SIM：R1 修复 P0-06，PROD 不编译注入命令 */

static int cmd_estop(int argc, char **argv)
{
    (void)argc; (void)argv;
    tcs_emergency_stop();
    printf("ESTOP: TCSW x0 + fan on + mode=manual + ALM_ESTOP (ack to clear)\n");
    return 0;
}

static int cmd_ack(int argc, char **argv)
{
    (void)argc; (void)argv;
    tcs_alarm_ack();
    printf("ack: alarm=0x%04X armed=%u state=%d\n",
           (unsigned)g_tcs.alarm_bits, (unsigned)control_service_armed(),
           (int)control_state());
    return 0;
}

/* ——以下两条只在台架/现场档编入（生产档没有这两个命令，也没有对应实现）—— */
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
static int cmd_webtest(int argc, char **argv)
{
    /* `webtest dump`：另把 /api/ 各接口的响应体和收到的 WS 帧原文转储到控制台（电脑端回放进浏览器用）*/
    int dump = (argc >= 2 && strcmp(argv[1], "dump") == 0);
    return ws_selftest(dump);
}

/* linkmute：一条命令把两端都静默。
 * 2026-11-24 两条线各写了一版同名命令（U 线：快照停发；S 线：链路层不收不发），
 * 合并时合成这一条，两件事一起做：
 *   - 快照生产者停发（tcs_snap_mute）：静默期内 0x20/0x21/设备信息一帧都不进发送队列；
 *   - 链路层不收不发（link_mute_ms）：应答帧也不出，屏那边发来的字节直接丢弃并计数。
 * 不拔线就能诱导"断链 → 恢复"，两端各自验证自己的断链显示与自愈。*/
static int cmd_linkmute(int argc, char **argv)
{
    if (argc < 2) {
        printf("linkmute <0-3600 秒>（现在：链路%s，已丢弃接收 %lu 字节；0 = resume）\n",
               link_muted() ? "静默中" : "正常", (unsigned long)link_mute_rxdrop());
        return 1;
    }
    int sec = atoi(argv[1]);
    if (sec < 0 || sec > 3600) { printf("linkmute 0-3600\n"); return 1; }
    link_mute_ms((uint32_t)sec * 1000u);
    tcs_snap_mute((uint32_t)sec);
    printf("linkmute %d s (0 = resume)\n", sec);
    /* m1（模式页，用户 2026-11-26 裁决）：静默期间屏发来的帧不进链路层——满 3 秒主控按
     * "屏链路断开 = 急停"进安全态（link_loss_guard），恢复后要在屏上确认解除。事先说一声。*/
    if (sec >= 3)
        printf("  note: mute >= 3 s triggers the link-loss ESTOP (user ruling 2026-11-26); acknowledge on the display after resume\n");
    return 0;
}
#endif

static int cmd_status(int argc, char **argv)
{
    (void)argc; (void)argv;
    char brec[176];                    /* tcs_bootrec_status 的输出上限远小于此 */
    char gate[48] = "";
    tcs_bootrec_status(brec, sizeof brec);
#if CONFIG_TCS_DIAG
    /* 诊断档行尾带 TEC 禁开闸的状态：现场每读一次 status 就能看到闸是不是还落着。
     * tecsw=XY = g_tcs.tecN_on（X = TEC1、Y = TEC2）：命令与回显混用的那个字段——控制下命令时它先变成命令值，
     * M207 服务每次收到 TCSW? 应答再把它改成模块回显（每通道每秒回读多次）。
     * 所以"模块的开关是不是真的关着"要等 1 秒以上再读它，别在下命令之后立刻读（2026-12-10 首轮上机踩过：
     * 启动沿之后读到的是命令值 1，被误判成"出了力"）；"这一帧开有没有被闸丢掉"看 blk 有没有加 1。*/
    snprintf(gate, sizeof gate, " tecgate=%u blk=%lu tecsw=%u%u", (unsigned)m207_tec_gate_get(),
             (unsigned long)m207_tec_gate_blocked(), (unsigned)g_tcs.tec1_on, (unsigned)g_tcs.tec2_on);
#endif
    printf("tc1=%.2f tc2=%.2f body=%.2f(ok=%u) fan=%u%% "
           "p1=%u/%s p2=%u/%s warn=%u "   /* WP-PUMP：泵 运行/模式 与强关告警（只读遥测，三档都打）*/
           "mode=%u m207=%u "
           "alarm=0x%04X armed=%u state=%d sim=%u latch=0x%02X heap=%u up=%us rst=%d%s%s\n",
           (double)g_tcs.tc1_act, (double)g_tcs.tc2_act, (double)g_tcs.body_temp,
           (unsigned)g_tcs.body_sensor_ok, (unsigned)fan_get_duty(),
           (unsigned)g_tcs.pump1_on, pump_mode_name(control_pump_mode(1)),
           (unsigned)g_tcs.pump2_on, pump_mode_name(control_pump_mode(2)),
           (unsigned)control_pump_warn(),
           (unsigned)g_tcs.mode, (unsigned)g_tcs.m207_online,
           (unsigned)g_tcs.alarm_bits, (unsigned)control_service_armed(),
           (int)control_state(), (unsigned)tmp117_sim_active(),
           (unsigned)control_safety_latched(),      /* R-10：现场能看出"为什么还锁着" */
           (unsigned)esp_get_minimum_free_heap_size(),
           /* 2026-11-24 现场：ESP32 运行 1264s 时自行复位一次，复位原因无法事后取证
            * （启动日志在 USB 串口重枚举期间丢失）。这里带上运行时长与复位原因
            * （esp_reset_reason_t：0 UNKNOWN 1 POWERON 2 EXT 3 SW 4 PANIC 5 INT_WDT 6 TASK_WDT
            *   7 WDT 8 DEEPSLEEP 9 BROWNOUT 10 SDIO 11 USB 12 JTAG 13 EFUSE 14 PWR_GLITCH
            *   15 CPU_LOCKUP）。
           * 2026-11-25（X04-F-03 / R5-13）行尾追加，键=值：
           *   本次——rst=（上面那个）、up=（上面那个）；
           *   上次——prst=上一轮是被什么复位原因启动的（-1 = 没有上一轮的记录：冷上电 / 首次运行 /
           *            记录被改写）、pup=上一轮运行了多久、palm= / plat=上一轮最后一次刷新时的
           *            报警位 / 安全锁存、pseq=上一轮的启动序号；
           *            "上一轮是怎么结束的"看本轮的 rst=。
           *   nvalm=随安全锁存落盘的报警位快照（锁存变化那一刻），cd=1 表示 flash 里留着上一次异常的
           *   core dump。全部由 tcs_bootrec.c 提供。*/
           (unsigned)(esp_timer_get_time() / 1000000LL), (int)esp_reset_reason(), brec, gate);
    return 0;
}

static int cmd_perf(int argc, char **argv)
{
    (void)argc; (void)argv;
    m207_qstats_t mq;                     /* M12-F-14：队列 / 发送侧计数一次取全 */
    m207_stats_queue(&mq);
    printf("[perf] m207 nak=%u vok=%u rsend=%u off=%u wdrop=%u qdrop=%u unexpected=%u "
           "superseded=%u txdrop=%lu linedrop=%u save_ok=%u save_rej=%u | "
           "ctrl pollmax=%luus polls=%lu armed=%u\n",
           (unsigned)m207_stats_nak(), (unsigned)m207_stats_verify_ok(),
           (unsigned)m207_stats_resend(), (unsigned)m207_stats_offline(),
           (unsigned)m207_stats_wdrop(), (unsigned)mq.qdrop,
           (unsigned)m207_stats_unexpected(),      /* M12-F-14：原来这里只打印字面量 rx?unexpected；现在是真实计数 */
           (unsigned)mq.superseded, (unsigned long)mq.txdrop, (unsigned)mq.linedrop,
           (unsigned)mq.save_ok, (unsigned)mq.save_rej,
           (unsigned long)control_service_poll_max_us(),
           (unsigned long)control_service_polls(),
           (unsigned)control_service_armed());
    static char lst[2048];            /* 输出缓冲（~16 任务×64B）*/
    vTaskGetRunTimeStats(lst);        /* 首份运行时统计表（第八章 测量门）*/
    printf("Task            Abs Time     CPU%%\n%s", lst);
    vTaskList(lst);
    printf("Task            State Prio  Stack  Num\n%s", lst);
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
    /* X03-F-11：各任务栈余量（uxTaskGetStackHighWaterMark）。ESP-IDF 这一版的返回值是**字节**，
     * 不是标准 FreeRTOS 文档里的"字"（task.h 原文 in bytes；xTaskCreate 的栈参也是字节，同单位）。
     * 取的是任务跑起来之后的最小剩余量——"栈最小"的 tcs_snap 与链路 / 控制 / M207 / 网页几个
     * 常驻任务一眼可比。任务没起来（启动失败 / 本档没编）打 "-"。只读，不改优先级与栈大小。
     * vTaskList 的 Stack 列也是这个数，但和状态 / 优先级挤在一张表里，现场读不方便、也不好 grep。*/
    {
        static const char *const names[] = {
            "tcs_snap", "tcs_link", "ctrl_svc", "m207_svc", "tcs_ws", "tmp117_svc", "p_persist"
        };
        printf("[perf] hwm(bytes):");
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            TaskHandle_t h = xTaskGetHandle(names[i]);
            if (h) printf(" %s=%u", names[i], (unsigned)uxTaskGetStackHighWaterMark(h));
            else   printf(" %s=-", names[i]);
        }
        printf("\n");
    }
#endif /* CONFIG_TCS_DIAG || CONFIG_TCS_SIM：X03-F-11 栈水位 */
    return 0;
}

#if CONFIG_TCS_DIAG
static int cmd_m207(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[1], "raw") != 0) {
        printf("usage: m207 raw <MODULE:PARAM...>  (例: m207 raw TC1:TCERRORSTATUS?)\n");
        return 1;
    }
    int rc = m207_send_raw(argv[2]);
    printf("m207 raw '%s' -> rc=%d (0=已入队；应答行见下方 reply/CMD:REPLY 日志)\n",
           argv[2], rc);
    return 0;
}
#endif /* CONFIG_TCS_DIAG：R1 复核 R-01，PROD 不得保留可直写 TCSW 的通道 */

/* 引脚白名单（R1 修复 M08-F-02）：原实现放开 GPIO0–48，`ledblink 26` 会对
 * Flash(26–32)/Octal PSRAM(33–37) 做 gpio_config。
 * R1 复核 R-02：42 是风扇 PWM（LEDC 通道），gpio_config 会把 pad 从 LEDC 摘下且不复原，
 * 之后风扇恒 OFF（含 SAFE 态）——所以白名单只留 38/48 两个板载 RGB 脚。*/
static int gpio_allowed(int g)
{
    return (g == 38 || g == 48);
}

static int cmd_ledblk(int argc, char **argv)
{
    if (argc < 2) { printf("ledblk <gpio>（对白名单脚发 WS2812 全黑帧）\n"); return 1; }
    int g = atoi(argv[1]);
    if (!gpio_allowed(g)) { printf("gpio not allowed (38/48)\n"); return 1; }
    fan_ws2812_black_frame(g);
    printf("ledblk %d sent (WS2812 black frame)\n", g);
    return 0;
}

static int cmd_ledblink(int argc, char **argv)
{
    if (argc < 2) { printf("ledblink <gpio>（低/高各 300ms 闪 3 次，用眼睛定位灯脚）\n"); return 1; }
    int g = atoi(argv[1]);
    if (!gpio_allowed(g)) { printf("gpio not allowed (38/48)\n"); return 1; }
    gpio_config_t io = { .pin_bit_mask = 1ULL << g, .mode = GPIO_MODE_INPUT_OUTPUT,
                         .pull_up_en = 0, .pull_down_en = 0, .intr_type = GPIO_INTR_DISABLE };
    gpio_config(&io);
    for (int i = 0; i < 3; i++) {
        gpio_set_level(g, 0); vTaskDelay(pdMS_TO_TICKS(300));
        gpio_set_level(g, 1); vTaskDelay(pdMS_TO_TICKS(300));
    }
    printf("ledblink %d done (3 pulses)\n", g);
    return 0;
}

static int cmd_ledtest(int argc, char **argv)
{
    if (argc < 2) { printf("ledtest <gpio>（红闪 700ms 再灭，验证帧时序+引脚）\n"); return 1; }
    int g = atoi(argv[1]);
    if (!gpio_allowed(g)) { printf("gpio not allowed (38/48)\n"); return 1; }
    fan_ws2812_ledtest(g);
    printf("ledtest %d done\n", g);
    return 0;
}

/* 屏链物理自检（2026-10-30）：UART1 连发 100 个 0x55（H743 侧应收到 55 序列）*/
static int cmd_linkstat(int argc, char **argv)
{
    (void)argc; (void)argv;
    link_stats_t st;
    link_stats_get(&st);
    /* M11-F-10：一次打出全部故障桶（注入已知故障后应只有对应桶增长）
     * echo（2026-11-25 口径，R5-01）：本端发出的帧被回送、按方向位丢弃的帧数——只在接线/串扰
     * 异常或 linkloop 1 时增长；arq：comm 层 link_ok（0 = 有一帧等 ACK 重传耗尽）；
     * wdir：方向位说是屏、但屏不会发的消息号（坏帧或两端版本不匹配，不是回声）。*/
    printf("link rx_b=%lu rx_f=%lu crc=%lu len=%lu gap=%lu dup=%lu retry=%lu "
           "txqdrop=%lu uartdrop=%lu echo=%lu evict=%lu verg=%lu ver=%u ackbad=%lu "
           "arq=%u wdir=%lu txwdir=%lu txfail=%lu",
           (unsigned long)st.rx_bytes, (unsigned long)st.rx_frames,
           (unsigned long)st.crc_err, (unsigned long)st.len_err,
           (unsigned long)st.gap_resets, (unsigned long)st.dup,
           (unsigned long)st.retry, (unsigned long)st.txq_drop,
           (unsigned long)st.uart_txdrop, (unsigned long)st.echo_drop,
           (unsigned long)st.pending_evict, (unsigned long)st.proto_mismatch,
           (unsigned)st.peer_ver,   /* M11-F-09：对端报的协议版本（0 = 还没收到过 STATUS）*/
           (unsigned long)st.ack_bad,   /* X01-F-03：status != OK 的应答数 */
           (unsigned)st.arq_ok, (unsigned long)st.wrongdir, (unsigned long)st.tx_wrongdir,
           (unsigned long)st.tx_fail);
    printf("\n");
    /* echo 按消息号分计（R5-01）：11=参数镜像 13=请求注册表 20/21=快照/增量 22=设备信息 90=应答 */
    printf("link echo_by: 11=%lu 13=%lu 20+21=%lu 22=%lu 90=%lu\n",
           (unsigned long)st.echo_param, (unsigned long)st.echo_getreg,
           (unsigned long)st.echo_snap, (unsigned long)st.echo_info,
           (unsigned long)st.echo_ack);
    return 0;
}

/* 屏链物理层台架命令 gedge / linkrepin / ltx：只进 DIAG 档（S 线 C01，2026-11-24）。
 * 它们和 H743 的 pinscan / pinrel / txwave 是同一类东西——探引脚、重下发引脚映射、往屏链路
 * 发测试码型。此前三档都编译，交付固件的 help 里就能看到；按 AD-5"两端同构三档"划到 DIAG。*/
#if CONFIG_TCS_DIAG
static int cmd_gedge(int argc, char **argv)
{
    if (argc < 2) { printf("gedge <gpio> [ms]\n"); return 1; }
    int g = atoi(argv[1]);
    int ms = (argc > 2) ? atoi(argv[2]) : 1000;
    /* M08-F-11：原先 ms 上限 5000 且循环体纯忙等，同核 idle 任务饿死 3 s 就被任务看门狗
     * （PANIC=y）复位。现在上限 2000，并且每轮让出 1 个 tick。
     * 代价：轮询间隔 = 1 个 tick，只数得清比它慢的边沿；要数快边沿得改用 GPIO 中断。*/
    if (g < 0 || g > 48 || ms < 1 || ms > 2000) { printf("range: gpio0-48 ms1-2000\n"); return 1; }
    int last = gpio_get_level(g);
    int n = 0;
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < (int64_t)ms * 1000) {
        int v = gpio_get_level(g);
        if (v != last) { n++; last = v; }
        vTaskDelay(1);
    }
    printf("gedge gpio%d %dms edges=%d level=%d\n", g, ms, n, last);
    return 0;
}
#endif /* CONFIG_TCS_DIAG：gedge */

/* linkbuf 是只读统计（发送队列有没有积压），三档都留。*/
static int cmd_linkbuf(int argc, char **argv)
{
    (void)argc; (void)argv;
    size_t n = 0;
    /* R1 修复 M08-F-14：删未用变量 st 与重复的第二次调用（ESP32 唯一构建告警）*/
    esp_err_t r = uart_get_buffered_data_len(UART_NUM_1, &n);
    printf("linkbuf buffered=%u err=%d\n", (unsigned)n, (int)r);
    return 0;
}

#if CONFIG_TCS_DIAG
static int cmd_linkrepin(int argc, char **argv)
{
    (void)argc; (void)argv;
    esp_err_t r1 = uart_set_pin(UART_NUM_1, 17, 18, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    uart_flush_input(UART_NUM_1);
    printf("linkrepin set_pin=%d flushed\n", (int)r1);
    return 0;
}
#endif /* CONFIG_TCS_DIAG：gedge / linkrepin / ltx */

#if CONFIG_TCS_SIM || CONFIG_TCS_DIAG
static int cmd_linkloop(int argc, char **argv)
{
    if (argc < 2 || (strcmp(argv[1], "0") != 0 && strcmp(argv[1], "1") != 0)) {
        printf("linkloop <0|1>（1=芯片内部 TX 接 RX，本端发什么收什么；用来验证方向闸门：echo 应增长、rx_f/dup 不动、不得出现参数写入）\n");
        return 1;
    }
    esp_err_t r = link_loopback((uint8_t)atoi(argv[1]));
    printf("linkloop %s -> %s\n", argv[1], esp_err_to_name(r));
    return r == ESP_OK ? 0 : 1;
}
#endif

#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
/* mstat — 模块保护状态与读数抖动的只读出口（S 线 i3，条目 8；X04-F-05 的读数先靠它拿）：
 *   两路各一行：TCERRORSTATUS / TCOTPSTATUS 原值、故障位掩码与位名、数据龄；
 *   再一行：体温 / 水温读数"逐位不变"的最长连续时长（含当前这一段）——量 TEC 开着时的读数抖动（F2 §4.3）。
 * 只读：不报警、不进安全态、不动执行器。交付档不编译（verify_prod_clean 的禁入清单里查"读数抖动"）。*/
static int cmd_mstat(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (uint8_t ch = 1; ch <= 2; ch++) {
        m207_mod_status_t st;
        char bits[80];
        size_t o = 0;
        if (m207_module_status(ch, &st) != 0) {
            printf("TC%u: status unavailable (bad channel)\n", (unsigned)ch);
            continue;
        }
        bits[0] = 0;
        if (st.fault_mask) {
            for (int b = 0; b < 7; b++) {
                if (!(st.fault_mask & (1u << b))) continue;
                int n = snprintf(bits + o, sizeof bits - o, "%s%s", o ? "|" : "",
                                 m207_fault_bit_name((uint8_t)b));
                if (n > 0) o += (size_t)n;
            }
        } else {
            snprintf(bits, sizeof bits, "none");
        }
        char otp[16], age[24];
        if (st.otpstat == 0xFFFFu) snprintf(otp, sizeof otp, "?");
        else                       snprintf(otp, sizeof otp, "%u(0x%02X)",
                                            (unsigned)st.otpstat, (unsigned)(st.otpstat & 0xFFu));
        if (st.age_ms == 0xFFFFFFFFu) snprintf(age, sizeof age, "?");
        else                          snprintf(age, sizeof age, "%lums", (unsigned long)st.age_ms);
        printf("TC%u errstat=%u(0x%02X) otpstat=%s fault=0x%02X(%s) age=%s valid=%u\n",
               (unsigned)ch, (unsigned)st.errstat, (unsigned)(st.errstat & 0xFFu), otp,
               (unsigned)st.fault_mask, bits, age, (unsigned)st.valid);
    }
    {
        /* 卡死判据的三个输入：最长连续"逐位不变"时长（含正在进行的这一段）。
         * R8-06：两路水温分开报（TC1 / TC2）。原先只有一路 water max、TC1/TC2 共用统计，
         * 读的人分不清是哪一路冻着（F2 第四节第 3 点要的是"TEC 开着的那一路读数动不动"）。*/
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        printf("stuck: body max=%lums water TC1 max=%lums water TC2 max=%lums (longest bit-identical run, current one included)\n",
               (unsigned long)control_stuck_max_ms(1u, now),
               (unsigned long)control_stuck_max_ms(2u, now),
               (unsigned long)control_stuck_max_ms(3u, now));
    }
    printf("note: TCERRORSTATUS 含上电锁存位（模块断电才清）——fault!=0 不等于此刻有故障；本命令只读\n");
    return 0;
}
#endif /* CONFIG_TCS_DIAG || CONFIG_TCS_SIM */

#if CONFIG_TCS_DIAG
static int cmd_ltx(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint8_t pat[100];
    memset(pat, 0x55, sizeof(pat));
    int n = uart_write_bytes(UART_NUM_1, pat, sizeof(pat));
    printf("ltx: wrote %d bytes 0x55 to UART1(GPIO17)\n", n);
    return 0;
}
#endif /* CONFIG_TCS_DIAG：ltx */

/* WP-ZONE（2026-12-10，老师新要求）：分区模拟体温 / 目标 / 分区阀。
 * 三档都能只读打印——屏上显示的就是这一份（control_zone_view 与快照同源）；
 * 写操作只在台架（CONFIG_TCS_DIAG）：没有屏也要能把分区摆成"要冷 / 要热"来验自动模式；
 * PROD 由屏 / 网页经权威链（命令 20..36）改。zone set 走的是与按键同一条路径（一步 0.1°C）。*/
static int cmd_zone(int argc, char **argv)
{
    zone_view_t zv;
    int i;
    control_zone_view(&zv);
    if (argc < 2) {
        printf("zone t=");
        for (i = 0; i < 4; i++) printf("%s%.1f", i ? "/" : "", (double)zv.temp_c[i]);
        printf(" tgt=");
        for (i = 0; i < 4; i++) printf("%s%.1f", i ? "/" : "", (double)param_get(PARAM_ID_ZONE_TGT(i)));
        printf(" valve=P1:");
        for (i = 0; i < 4; i++) putchar(tcs_valve_get(zv.valve, 1, i) ? '1' : '0');
        printf(" P2:");
        for (i = 0; i < 4; i++) putchar(tcs_valve_get(zv.valve, 2, i) ? '1' : '0');
        printf(" (0x%02X) sim=%u state=%d mode=%u)\n", (unsigned)zv.valve,
               (unsigned)((zv.zflags & TCS_ZFLAG_SIM) ? 1u : 0u), (int)control_state(),
               (unsigned)g_tcs.mode);
        return 0;
    }
#if CONFIG_TCS_DIAG
    if (strcmp(argv[1], "reset") == 0) {
        int r = control_zone_reset();
        printf("zone reset -> %d\n", r);
        return r ? 1 : 0;
    }
    if (strcmp(argv[1], "set") == 0 && argc >= 4) {
        int z = atoi(argv[2]) - 1;
        int want, guard = 0;
        if (z < 0 || z > 3) { printf("zone set <1-4> <30.0-42.0>\n"); return 1; }
        want = (int)lroundf((float)atof(argv[3]) * 10.0f);
        if (want < ZONE_T_MIN) want = ZONE_T_MIN;
        if (want > ZONE_T_MAX) want = ZONE_T_MAX;
        for (;;) {                        /* 一步 0.1°C，与按键 / 网页同一条路径 */
            int cur;
            control_zone_view(&zv);
            cur = (int)lroundf(zv.temp_c[z] * 10.0f);
            if (cur == want || ++guard > 200) break;
            if (control_zone_step(z, cur < want) != 0) break;
        }
        control_zone_view(&zv);
        printf("zone%d = %.1f (want %.1f)\n", z + 1, (double)zv.temp_c[z], (double)want / 10.0);
        return ((int)lroundf(zv.temp_c[z] * 10.0f) == want) ? 0 : 1;
    }
    if (strcmp(argv[1], "valve") == 0 && argc >= 4) {
        int p = atoi(argv[2]), z = atoi(argv[3]) - 1;
        int r;
        if ((p != 1 && p != 2) || z < 0 || z > 3) { printf("zone valve <1|2> <1-4>\n"); return 1; }
        r = control_zone_valve_toggle(p, z);
        printf("zone valve P%d.%d -> %d%s\n", p, z + 1, r,
               (r == -2) ? " (拒绝：自动模式下阀归规则，或急停 / 超温锁存)" : "");
        return r ? 1 : 0;
    }
    printf("zone [set <1-4> <°C> | valve <1|2> <1-4> | reset]（台架）\n");
    return 1;
#else
    (void)argv;
    printf("zone：只读（要改请用屏 / 网页）\n");
    return 1;
#endif
}


static int cmd_reset(int argc, char **argv)
{
    (void)argc; (void)argv;
    /* R1 修复 M08-F-13：复位前强制落盘，2s 防抖窗口内的参数变更不再丢 */
    int rv = param_persist_now();
    printf("persist rv=%d; soft reset in 1s\n", rv);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return 0;
}

int tcs_console_start(void)
{
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.max_cmdline_length = 128;
    repl_cfg.prompt = "tcs";

    esp_console_dev_usb_serial_jtag_config_t jcfg =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();

    esp_console_repl_t *repl = NULL;
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&jcfg, &repl_cfg, &repl);
    if (err != ESP_OK) {
        ESP_LOGE("CON", "repl new fail %s", esp_err_to_name(err));
        return -1;
    }

    esp_console_register_help_command();
    const esp_console_cmd_t cmds[] = {
        { .command="p", .help="参数：p list(默认) | p set <id|key> <v> | p save",
          .hint="<list|set|save>", .func=cmd_p, .argtable=NULL },
#if CONFIG_TCS_DIAG
        /* 直接手动控制只在台架存在（与 H743 BENCH 档一致；PROD 由屏/网页经权威链操作）*/
        { .command="mode", .help="mode 0|1（手动/自动；台架）", .hint="<0|1>",
          .func=cmd_mode, .argtable=NULL },
        { .command="tec", .help="tec <ch 1|2> <on 0|1>（台架）", .hint="<ch> <on>",
          .func=cmd_tec, .argtable=NULL },
        { .command="tecgate", .help="tecgate [0|1]：TEC 禁开闸（诊断档上电默认落下：让 TEC 开的请求一律丢弃并计数；0=放开）", .hint="[0|1]",
          .func=cmd_tecgate, .argtable=NULL },
        { .command="fan", .help="fan <0-100>（占空比%，低=开；台架）", .hint="<pct>",
          .func=cmd_fan, .argtable=NULL },
        { .command="pump", .help="pump [1|2|all] [auto|on|off] [ttl_s]（双水泵三态；写操作默认 10s 回自动；台架）",
          .hint="[ch] [mode] [ttl]", .func=cmd_pump, .argtable=NULL },
#endif /* CONFIG_TCS_DIAG */
#if CONFIG_TCS_SIM
        { .command="body", .help="body <°C|off>（体温注入，E-21/22；仅 SIM 构建）", .hint="<v|off>",
          .func=cmd_body, .argtable=NULL },
        { .command="water", .help="water <ch 1|2> <°C|off>（恒定水温注入；注入在生效的那一路卡死判据豁免；仅 SIM 构建）", .hint="<ch> <v|off>",
          .func=cmd_water, .argtable=NULL },
#endif
        { .command="estop", .help="急停", .hint=NULL,
          .func=cmd_estop, .argtable=NULL },
        { .command="ack", .help="报警人工确认清除", .hint=NULL,
          .func=cmd_ack, .argtable=NULL },
        { .command="status", .help="状态一行", .hint=NULL,
          .func=cmd_status, .argtable=NULL },
#if CONFIG_TCS_DIAG
        { .command="zone", .help="zone：分区模拟体温 / 目标 / 分区阀（只读）；台架另可 zone set <1-4> <°C> | zone valve <1|2> <1-4> | zone reset",
          .hint=NULL, .func=cmd_zone, .argtable=NULL },
#else
        { .command="zone", .help="分区模拟体温 / 目标 / 分区阀（只读）", .hint=NULL,
          .func=cmd_zone, .argtable=NULL },
#endif
#if CONFIG_TCS_DIAG || CONFIG_TCS_SIM
        { .command="webtest", .help="网页端点自检：回环 GET 9 个端点 + WebSocket 回环自检；webtest dump 另把 /api/ 各接口的响应体与收到的帧原文转储到控制台（台架/现场档）", .hint="[dump]",
          .func=cmd_webtest, .argtable=NULL },
        { .command="linkmute", .help="linkmute <秒>：链路静默（不收不发，快照也停发），用来诱导断链再恢复；0=恢复；静默>=3s 触发断链急停", .hint="<0-3600>",
          .func=cmd_linkmute, .argtable=NULL },
        { .command="mstat", .help="模块保护状态与读数抖动（只读）：TCERRORSTATUS / TCOTPSTATUS 原值、故障位掩码与位名、数据龄；体温 / 水温（TC1、TC2 各一路）读数逐位不变的最长连续时长", .hint=NULL,
          .func=cmd_mstat, .argtable=NULL },
#endif
#if CONFIG_TCS_DIAG
        { .command="m207", .help="m207 raw <帧>（台架直查/注入；自动补 \r）", .hint="raw <frame>",
          .func=cmd_m207, .argtable=NULL },
#endif
        { .command="ledblk", .help="ledblk <gpio>（WS2812 全黑帧）", .hint="<gpio>",
          .func=cmd_ledblk, .argtable=NULL },
        { .command="ledblink", .help="ledblink <gpio>（闪 3 次定位灯脚）", .hint="<gpio>",
          .func=cmd_ledblink, .argtable=NULL },
        { .command="ledtest", .help="ledtest <gpio>（红闪→黑，可视自证）", .hint="<gpio>",
          .func=cmd_ledtest, .argtable=NULL },
        { .command="perf", .help="服务统计+vTaskList（诊断/仿真档另打各任务栈水位 hwm）", .hint=NULL,
          .func=cmd_perf, .argtable=NULL },
        { .command="linkstat", .help="链路 RX 字节/帧计数（真机方向判定）", .hint=NULL,
      .func=cmd_linkstat, .argtable=NULL },
    { .command="linkbuf", .help="UART1 驱动缓冲字节数", .hint=NULL,
      .func=cmd_linkbuf, .argtable=NULL },
#if CONFIG_TCS_DIAG
    { .command="linkrepin", .help="重下发 UART1 引脚映射并清 RX", .hint=NULL,
      .func=cmd_linkrepin, .argtable=NULL },
    { .command="gedge", .help="gedge <gpio> [ms]（引脚边沿探测，不重配；ms 上限 2000）", .hint="<gpio> [ms]",
      .func=cmd_gedge, .argtable=NULL },
    { .command="ltx", .help="屏链自检：UART1 连发 100B 0x55", .hint=NULL,
          .func=cmd_ltx, .argtable=NULL },
#endif /* CONFIG_TCS_DIAG：linkrepin / gedge / ltx */
#if CONFIG_TCS_SIM || CONFIG_TCS_DIAG
    { .command="linkloop", .help="linkloop <0|1>：芯片内部 TX→RX 回环（回声源，验证回声防护）", .hint="<0|1>",
          .func=cmd_linkloop, .argtable=NULL },
#endif
        { .command="reset", .help="软复位", .hint=NULL,
          .func=cmd_reset, .argtable=NULL },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        err = esp_console_cmd_register(&cmds[i]);
        if (err != ESP_OK)
            ESP_LOGW("CON", "register %s fail %s", cmds[i].command, esp_err_to_name(err));
    }
    err = esp_console_start_repl(repl);
    if (err != ESP_OK) {
        ESP_LOGE("CON", "repl start fail %s", esp_err_to_name(err));
        return -1;
    }
    ESP_LOGI("CON", "console REPL up (USB-Serial-JTAG; help = commands)");
    return 0;
}
