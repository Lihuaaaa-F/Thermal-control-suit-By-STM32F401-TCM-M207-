/* exp_elec_sched.c — 临时实验（不进门禁）：量电学量（TCACTVOL / TCACTCUR）在 M207 服务内核里的实际刷新间隔，
 * 以及"数据龄超过 M207_ELEC_STALE_MS → 屏上画未知"的时间占比。场景靠改假模块的应答到达拍与丢包率来造。
 * 编译与 m207core 用例同一套源文件（见 /tmp/tcsui/exp_elec.sh）。
 * 自己写一拍（照抄 m207_tb.h 的 tb_tick）：应答队列旁带一个"已按场景处理过"的标记，跟队列一起搬动，
 * 否则被推后的应答每一拍都会被再推后一次、永远到不了（前两版实验都栽在这里）。
 * 用法：exp_elec_sched.exe            全部场景各跑 1000 s
 *       exp_elec_sched.exe s <场景号>
 *       exp_elec_sched.exe t <电学量应答多等几拍> <温度应答多等几拍> [拍数]   逐拍 trace */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m207_tb.h"

typedef struct {
    const char *name;
    int temp_slow_pct;     /* 温度应答里这么大比例多等 temp_extra 拍 */
    int temp_extra;
    int elec_slow_pct;     /* 电学量应答里这么大比例多等 elec_extra 拍 */
    int elec_extra;
    int elec_drop_pct;     /* 电学量应答整体丢弃的比例 */
    int temp_drop_pct;     /* 温度应答整体丢弃的比例 */
    int cur_bad_pct;       /* TCACTCUR 应答里这么大比例回 -0.001（真机 2026-12-10：TEC 输出关着时 15%–25%）*/
} scen_t;

static const scen_t SC[] = {
    /* {名称, 温度慢%, 温度多等拍, 电学慢%, 电学多等拍, 电学丢%, 温度丢%, 电流坏值%} */
    {"S0 应答都在下一拍到",              0, 0,   0, 0, 0, 0},
    {"S1 温度应答 2 拍(100ms) 10%",     10, 1,   0, 0, 0, 0},
    {"S2 温度应答 2 拍(100ms) 30%",     30, 1,   0, 0, 0, 0},
    {"S3 温度应答恒 2 拍(100ms)",      100, 1,   0, 0, 0, 0},
    {"S4 温度应答恒 3 拍(150ms)",      100, 2,   0, 0, 0, 0},
    {"S5 电学量应答 20% 慢成 3 拍",      0, 0,  20, 2, 0, 0},
    {"S6 电学量应答恒 3 拍(150ms)",      0, 0, 100, 2, 0, 0},
    {"S7 电学量应答丢 2%",               0, 0,   0, 0, 2, 0},
    {"S8 电学量应答丢 5%",               0, 0,   0, 0, 5, 0},
    {"S9 温度30%慢2拍 + 电学丢2%",      30, 1,   0, 0, 2, 0},
    {"S10 温度应答丢 2%",                0, 0,   0, 0, 0, 2},
    {"S11 温度30%慢2拍 + 电学20%慢3拍", 30, 1,  20, 2, 0, 0},
    {"S12 温度30%慢 + 电学丢5%",        30, 1,   0, 0, 5, 0},
    {"S17 TCACTCUR 7% 回 -0.001",        0, 0,   0, 0, 0, 0, 7},     /* 真机日志估算的平均比例（434 条 / 177 分钟）*/
    {"S13 TCACTCUR 15% 回 -0.001",       0, 0,   0, 0, 0, 0, 15},
    {"S14 TCACTCUR 25% 回 -0.001",       0, 0,   0, 0, 0, 0, 25},
    {"S15 TCACTCUR 25% -0.001 + 电学丢2%", 0, 0, 0, 0, 2, 0, 25},
    {"S16 温度30%慢2拍 + TCACTCUR 25% -0.001", 30, 1, 0, 0, 0, 0, 25},
};
static unsigned char s_shaped[64];
static unsigned s_seed;
static const scen_t *s_sc;
static int s_trace;
static uint32_t s_n_temp_delayed, s_n_elec_delayed, s_n_elec_dropped, s_n_offline, s_n_elec_rx, s_n_cur_bad;
static uint32_t s_q_tick;            /* 最近一条电学查询的发出拍；0 = 没有在途 */

static int rnd100(void) { s_seed = s_seed * 1103515245u + 12345u; return (int)((s_seed >> 16) % 100u); }

static void shape_new(void)
{
    for (int i = 0; i < TB.npend; ) {
        if (s_shaped[i]) { i++; continue; }
        s_shaped[i] = 1;
        int is_temp = strstr(TB.pend[i].s, "TCACTTEMP=") != NULL;
        int is_elec = strstr(TB.pend[i].s, "TCACTVOL=") != NULL || strstr(TB.pend[i].s, "TCACTCUR=") != NULL;
        int drop = 0, extra = 0;
        if (is_temp) {
            if (s_sc->temp_drop_pct && rnd100() < s_sc->temp_drop_pct) drop = 1;
            else if (s_sc->temp_slow_pct && rnd100() < s_sc->temp_slow_pct) { extra = s_sc->temp_extra; s_n_temp_delayed++; }
        } else if (is_elec) {
            if (strstr(TB.pend[i].s, "TCACTCUR=") && s_sc->cur_bad_pct && rnd100() < s_sc->cur_bad_pct) {
                /* 真机看到的坏值：TEC 输出关着时模块对 TCACTCUR 回 -0.001（照常应答，只是值是负的）*/
                char *eq = strchr(TB.pend[i].s, '=');
                if (eq) snprintf(eq, sizeof TB.pend[i].s - (size_t)(eq - TB.pend[i].s), "=-0.001\r");
                s_n_cur_bad++;
            }
            else if (s_sc->elec_drop_pct && rnd100() < s_sc->elec_drop_pct) { drop = 1; s_n_elec_dropped++; }
            else if (s_sc->elec_slow_pct && rnd100() < s_sc->elec_slow_pct) { extra = s_sc->elec_extra; s_n_elec_delayed++; }
        }
        if (drop) {
            TB.pend[i] = TB.pend[TB.npend - 1];
            s_shaped[i] = s_shaped[TB.npend - 1];
            TB.npend--;
            s_shaped[TB.npend] = 0;
            continue;                      /* 换上来的那条已经标记过 */
        }
        TB.pend[i].due += (uint32_t)extra;
        i++;
    }
}

static void my_tick(void)
{
    TB.tick++;
    TB.now_ms += TB_TICK_MS;
    m207_core_tick_begin(TB.now_ms);
    for (int i = 0; i < TB.npend; ) {
        if (TB.pend[i].due <= TB.tick) {
            tb_rx_inject(TB.pend[i].s);
            if (strstr(TB.pend[i].s, "TCACTVOL=") || strstr(TB.pend[i].s, "TCACTCUR=")) {
                s_n_elec_rx++;
                if (s_trace) {
                m207_elec_t e;
                (void)m207_elec_get(1, &e);
                printf("    tick %4u  应答送达 %s（查询发出于 tick %u，隔 %u 拍）送达前 TC1 龄 %5u\n",
                       TB.tick, TB.pend[i].s, (unsigned)s_q_tick, (unsigned)(TB.tick - s_q_tick), (unsigned)e.age_ms);
                }
            }
            TB.pend[i] = TB.pend[TB.npend - 1];
            s_shaped[i] = s_shaped[TB.npend - 1];
            TB.npend--;
            s_shaped[TB.npend] = 0;         /* 腾出来的槽下次再用时算新条目 */
        } else i++;
    }
    int n0 = TB.ntx;
    if (TB.rxh != TB.rxt) {
        int n = TB.rxh >= TB.rxt ? TB.rxh - TB.rxt : (int)sizeof TB.rx - TB.rxt;
        m207_core_rx(TB.rx + TB.rxt, (size_t)n, TB.now_ms);
        TB.rxt = TB.rxh;
    }
    shape_new();                           /* rx 期间排入的 */
    m207_core_tick_end((int64_t)TB.now_ms * 1000);
    shape_new();                           /* 本拍发出后排入的 */
    if (TB.ntx > n0 && (strstr(TB.tx[TB.ntx - 1].f, "TCACTVOL?") || strstr(TB.tx[TB.ntx - 1].f, "TCACTCUR?")))
        s_q_tick = TB.tick;
    if (s_trace && (TB.ntx > n0 || !m207_online())) {
        m207_elec_t e;
        (void)m207_elec_get(1, &e);
        (void)m207_elec_get(2, &e);
        printf("tick %4u  %-16s online=%d elec_supported=%d\n", TB.tick,
               TB.ntx > n0 ? TB.tx[TB.ntx - 1].f : "-", m207_online(), m207_elec_supported());
    }
}

static void run(const scen_t *s)
{
    uint32_t last_new[3] = {0, 0, 0}, gap_max[3] = {0, 0, 0}, prev_age[3] = {0, 0, 0};
    uint32_t unknown[3] = {0, 0, 0}, never[3] = {0, 0, 0}, gap_sum[3] = {0, 0, 0}, age_max[3] = {0, 0, 0};
    int gaps[3] = {0, 0, 0}, started[3] = {0, 0, 0}, elec_tx = 0, gave_up_at = -1, unk_ep[3] = {0, 0, 0};
    int unk_prev[3] = {0, 0, 0};             /* 上一拍是不是"未知"（数连续段用；第一版错用了累计计数，段数永远是 1）*/
    const uint32_t N = 20000u;             /* 1000 s */
    s_sc = s;
    s_seed = 0x1234567u;
    s_n_temp_delayed = s_n_elec_delayed = s_n_elec_dropped = s_n_offline = s_n_elec_rx = s_n_cur_bad = 0;
    memset(s_shaped, 0, sizeof s_shaped);
    tb_init();
    while (!m207_online() && TB.tick < 400) my_tick();
    int n0 = TB.ntx;
    for (uint32_t k = 0; k < N; k++) {
        int was_unknown[3] = {0, unk_prev[1], unk_prev[2]};
        my_tick();
        if (!m207_online()) s_n_offline++;
        if (gave_up_at < 0 && !m207_elec_supported()) gave_up_at = (int)k;
        for (int ch = 1; ch <= 2; ch++) {
            m207_elec_t e;
            (void)m207_elec_get((uint8_t)ch, &e);
            if (!e.fresh) { never[ch]++; unk_prev[ch] = 0; continue; }
            if (!started[ch]) { started[ch] = 1; last_new[ch] = TB.now_ms; prev_age[ch] = e.age_ms; }
            else if (e.age_ms < prev_age[ch]) {
                uint32_t g = TB.now_ms - last_new[ch];
                last_new[ch] = TB.now_ms;
                if (g > gap_max[ch]) gap_max[ch] = g;
                gap_sum[ch] += g; gaps[ch]++;
            }
            prev_age[ch] = e.age_ms;
            if (e.age_ms > age_max[ch]) age_max[ch] = e.age_ms;
            unk_prev[ch] = e.valid ? 0 : 1;
            if (!e.valid) { unknown[ch]++; if (!was_unknown[ch]) unk_ep[ch]++; }
        }
    }
    for (int i = n0; i < TB.ntx; i++)
        if (strstr(TB.tx[i].f, "TCACTVOL?") || strstr(TB.tx[i].f, "TCACTCUR?")) elec_tx++;
    /* （2026-12-10 晚更正：第一版这一行多传了一个 s_n_elec_dropped，"电学慢 / 丢 / 离线拍"三栏错位了一格——
     * * "离线拍"一栏显示的其实是丢帧数；各场景的"未知%"在下一行，不受影响。）*/
    printf("%-36s 电学量帧 %4u%s 应答送达 %4u 温度慢 %5u | 电学慢 %5u 丢 %5u | 离线拍 %5u | 电流坏值 %5u\n",
           s->name, elec_tx, gave_up_at >= 0 ? "（停发）" : "      ", (unsigned)s_n_elec_rx, s_n_temp_delayed,
           s_n_elec_delayed, s_n_elec_dropped, s_n_offline, s_n_cur_bad);
    printf("%-36s TEC1 刷新均 %4u 峰 %5u 龄峰 %5u 未知 %4.1f%%(%3d 段) 无值 %3.0f%% | TEC2 刷新均 %4u 峰 %5u 龄峰 %5u 未知 %4.1f%%(%3d 段) 无值 %3.0f%%\n", "",
           gaps[1] ? gap_sum[1] / (uint32_t)gaps[1] : 0u, gap_max[1], age_max[1], 100.0 * (double)unknown[1] / (double)N, unk_ep[1], 100.0 * (double)never[1] / (double)N,
           gaps[2] ? gap_sum[2] / (uint32_t)gaps[2] : 0u, gap_max[2], age_max[2], 100.0 * (double)unknown[2] / (double)N, unk_ep[2], 100.0 * (double)never[2] / (double)N);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "t")) {
        scen_t s = {"trace", 0, 0, 0, 0, 0, 0};
        s_sc = &s;
        s.elec_extra = argc > 2 ? atoi(argv[2]) : 1;
        s.temp_extra = argc > 3 ? atoi(argv[3]) : 0;
        s.elec_slow_pct = s.elec_extra ? 100 : 0;
        s.temp_slow_pct = s.temp_extra ? 100 : 0;
        int n = argc > 4 ? atoi(argv[4]) : 60;
        s_trace = 1;
        tb_init();
        while (n-- > 0) my_tick();
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "s")) { run(&SC[atoi(argv[2])]); return 0; }
    for (size_t i = 0; i < sizeof SC / sizeof SC[0]; i++) run(&SC[i]);
    return 0;
}
