/* test_m207_elec.c — M207 电学量轮询（m1"模式"页，用户 2026-11-26 定的新功能）
 *
 * 需求：模式页显示每路 TEC 的功率 = |实际输出电压| × 实际输出电流。模块认这两条只读状态
 *（厂商参数字典 TCx:TCACTVOL / TCx:TCACTCUR；真机 2026-11-26 实测：
 *   TC1:TCACTVOL=0.023、TC1:TCACTCUR=0.000、TC2:TCACTVOL=0.020、TC2:TCACTCUR=-0.000）。
 * 实现（m207_core.c）：把四条查询轮着问，只借温度轮询的空档；应答窗必须早于下一次温度
 * 轮询结束；电学查询的超时 / 被拒不计链路失败；连续 3 次拿不到就判"不支持"并停发。
 * 2026-12-02（2e77c3a）节奏改为限速轮转：同一条至少隔 800ms（M207_ELEC_POLL_TICKS=16 拍），
 * 应答窗 100ms（M207_ELEC_REPLY_TICKS=2 拍）；实测每 20 拍（1s）发一条、四条轮转 →
 * 每个值约 4s 刷新一次，仍在 5s 陈旧判据（M207_ELEC_STALE_MS）内。
 * 2026-12-10（用户："M207 返回 TEC 的数据经常未知"）：真机桥日志坐实 TC2:TCACTCUR 在输出关着时
 *   约 15~25% 的应答是 -0.001，原来按坏值丢掉 → 该值停更一个轮转周期 → 过 5s 画"功率未知"。
 *   改：0 附近（|I| ≤ 0.01A）的负电流按 0 收下；没应答的那一条原样重问一次；连续没应答不再
 *   永久停发而是退避 30s（只有模块回码拒绝才停发）；坏值应答算"模块应了"；陈旧判据 5s → 10s。
 *
 * 判别性：这些用例在加轮询之前的 m207_core.c 上编译不过（m207_elec_get /
 * m207_elec_supported 不存在）；用例 8 专抓"把别的帧的回码记到电学查询头上"；
 * 用例 9 / 10 在 2026-12-10 修改前的 m207_core.c 上失败（停发 / 不重问 / 闪未知）。
 */
#include <math.h>
#include "m207_tb.h"

/* 带格式化说明的断言（测试台自带的 TB_CHECK 只收两个参数）*/
#define CHECK(cond, ...) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); printf(" (line %d)\n", __LINE__); fflush(stdout); } \
} while (0)

#define E0 "TC1:TCACTVOL?"
#define E1 "TC1:TCACTCUR?"
#define E2 "TC2:TCACTVOL?"
#define E3 "TC2:TCACTCUR?"

static int is_elec(const char *f)
{
    return !strcmp(f, E0) || !strcmp(f, E1) || !strcmp(f, E2) || !strcmp(f, E3);
}
static int is_temp_poll(const char *f)
{
    return strlen(f) == 14 && f[3] == ':' && !strcmp(f + 4, "TCACTTEMP?");
}
static int elec_count_since(int idx)
{
    int c = 0;
    for (int i = idx; i < TB.ntx; i++) if (is_elec(TB.tx[i].f)) c++;
    return c;
}

/* 1. 正常值、负电压、负零；取值接口；坏参数 */
static void test_elec_values(void)
{
    m207_elec_t e;
    tb_init();
    TB.m.volt[1] = 8.234f; TB.m.cur[1] = 3.104f;
    TB.m.volt[2] = -0.023f;
    TB.m.cur[2] = -0.0f;                         /* 真机：TC2:TCACTCUR=-0.000 */
    TB_CHECK(tb_wait_online(120), "online");
    CHECK(m207_elec_supported() == 1, "not yet decided counts as supported");
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 0 && e.fresh == 0, "unknown before the first reply");
    CHECK(e.age_ms == 0xFFFFFFFFu, "age unknown before the first reply");
    tb_run(80);                                  /* 4 s：四条轮转一圈（每 20 拍一条 × 4）后四值齐备 */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1, "TC1 voltage + current valid");
    CHECK(fabsf(e.volt - 8.234f) < 2e-3f, "TC1 voltage 8.234 V (got %f)", (double)e.volt);
    CHECK(fabsf(e.cur - 3.104f) < 2e-3f, "TC1 current 3.104 A (got %f)", (double)e.cur);
    CHECK(e.age_ms < 10000u, "TC1 data age under the 10 s stale limit (each value refreshed about every 3.5 s; got %lu)",
          (unsigned long)e.age_ms);
    CHECK(fabsf(fabsf(e.volt) * e.cur - 25.54f) < 0.05f, "TC1 power = |V| x I = 25.5 W");
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1, "TC2 valid");
    CHECK(fabsf(e.volt + 0.023f) < 2e-3f, "TC2 negative voltage kept (got %f)", (double)e.volt);
    CHECK(e.cur == 0.0f && !signbit(e.cur), "TC2 '-0.000' -> +0.0 (negative zero eaten)");
    CHECK(fabsf(e.volt * e.cur) == 0.0f, "TC2 power 0.0 W (no '-0.0' anywhere)");
    CHECK(m207_elec_get(0, &e) == -1 && m207_elec_get(3, &e) == -1, "bad channel rejected");
    CHECK(m207_elec_get(1, NULL) == -1, "NULL out rejected");
    CHECK(m207_elec_supported() == 1, "still supported with an answering module");
}

/* 2. 节奏：温度轮询 250ms 一步不让；电学量限速轮转（每条至少隔 800ms、每值约 4s 刷新，
 *    仍在 5s 陈旧判据内）；电学查询的 100ms 应答窗不伸进温度轮询。 */
static void test_elec_cadence(void)
{
    static const char *const q[4] = { E0, E1, E2, E3 };
    int cnt[4] = { 0, 0, 0, 0 }, lastsame[4] = { -1, -1, -1, -1 };
    int t = 0, last = -1, maxgap = 0, nelec = 0, tight = 0, maxsame = 0, minsame = 1 << 30, n0, i, j;
    tb_init();
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(60);                                  /* 复联查询与模块状态查询发完 */
    n0 = TB.ntx;
    tb_run(200);                                 /* 10 s */
    for (i = n0; i < TB.ntx; i++) {
        const char *f = TB.tx[i].f;
        int tk = (int)TB.tx[i].tick;
        if (is_temp_poll(f)) {
            t++;
            if (last >= 0 && tk - last > maxgap) maxgap = tk - last;
            last = tk;
        } else if (is_elec(f)) {
            int kn = -1;
            nelec++;
            /* 它的应答截止（发出后 2 拍 = 100ms）必须早于下一次温度轮询 */
            for (int k = i + 1; k < TB.ntx; k++) if (is_temp_poll(TB.tx[k].f)) { kn = (int)TB.tx[k].tick; break; }
            if (kn >= 0 && kn - tk < 3) tight++;
            for (j = 0; j < 4; j++)
                if (!strcmp(f, q[j])) {
                    int gap;
                    cnt[j]++;
                    if (lastsame[j] >= 0) {
                        gap = tk - lastsame[j];
                        if (gap > maxsame) maxsame = gap;
                        if (gap < minsame) minsame = gap;
                    }
                    lastsame[j] = tk;
                }
        }
    }
    /* 2026-12-02：轮询 500→250ms（每通道 2Hz）→ 10s = 40 次、间隔 5 拍 */
    CHECK(t == 40, "temperature polling at the new 250 ms rate: 40 polls in 10 s (got %d)", t);
    CHECK(maxgap == 5, "temperature polls stay 250 ms apart (largest gap %d ticks)", maxgap);
    CHECK(cnt[0] >= 2 && cnt[1] >= 2 && cnt[2] >= 2 && cnt[3] >= 2,
          "all four electrical queries polled regularly (10 s: %d/%d/%d/%d; ~4 s per value)", cnt[0], cnt[1], cnt[2], cnt[3]);
    CHECK(cnt[0] <= 4 && cnt[1] <= 4 && cnt[2] <= 4 && cnt[3] <= 4,
          "electrical polling keeps to the rate-limited rotation (10 s: %d/%d/%d/%d)", cnt[0], cnt[1], cnt[2], cnt[3]);
    CHECK(nelec > 0 && tight == 0, "no electrical query inside the 100 ms reply window before a temperature poll (%d)", tight);
    CHECK(minsame >= 16, "rate limit holds: no value refreshed faster than every 800 ms (fastest gap %d ticks)", minsame);
    CHECK(maxsame <= 85, "each value refreshed within the 10 s stale limit (slowest gap %d ticks)", maxsame);
}

/* 3. 模块不认（回 CMD:REPLY=2）：三次后停发；不算链路失败；=2 不得被当成传感器开路 */
static void test_elec_rejected(void)
{
    m207_elec_t e;
    tb_init();
    TB.m.elec_mode = 1;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(60);
    CHECK(elec_count_since(0) == 3, "module rejects the electrical queries: exactly 3 attempts (got %d)",
          elec_count_since(0));
    CHECK(m207_elec_supported() == 0, "marked unsupported");
    tb_run(400);                                 /* 再过 20 s */
    CHECK(elec_count_since(0) == 3, "no further attempts (no per-second retry / log spam)");
    CHECK(m207_online() == 1 && m207_stats_offline() == 0, "rejections are not a comm failure");
    CHECK(g_tcs.m207_sensor_open == 0, "CMD:REPLY=2 for an electrical query is NOT taken as sensor-open");
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 0 && e.fresh == 0, "nothing to show -> unknown");
    CHECK(m207_last_temp(1) > 0.0f, "temperature still sampled normally");
}

/* 4. 模块不应答（超时）：连续 3 次后退避 30s——不判"不支持"、不永久停发（2026-12-10：原来无应答
 *    3 次就停发到复联，一时丢帧就让功率一直"未知"）；退避期间不发；温度轮询一步不让。
 *    退避到点接着试，模块恢复应答后不用复联读数就回来。*/
static void test_elec_timeout(void)
{
    m207_elec_t e;
    int t = 0, last = -1, maxgap = 0, n0, n1, w;
    tb_init();
    TB.m.elec_mode = 2;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(60);
    n0 = TB.ntx;
    CHECK(elec_count_since(0) == 3, "no reply: 3 attempts, then a pause (got %d)", elec_count_since(0));
    CHECK(m207_elec_supported() == 1, "timeouts are NOT read as 'module does not support them'");
    tb_run(200);                                 /* 10 s：退避期内 */
    CHECK(elec_count_since(0) == 3, "no attempts during the 30 s pause");
    for (int i = n0; i < TB.ntx; i++)
        if (is_temp_poll(TB.tx[i].f)) {
            t++;
            if (last >= 0 && (int)TB.tx[i].tick - last > maxgap) maxgap = (int)TB.tx[i].tick - last;
            last = (int)TB.tx[i].tick;
        }
    CHECK(t == 40 && maxgap == 5, "temperature polling never waits for an electrical reply (%d polls, gap %d)",
          t, maxgap);
    tb_run(480);                                 /* 再 24 s：退避（约 30s）到点，又开始发 */
    CHECK(elec_count_since(0) >= 4 && elec_count_since(0) <= 6,
          "polling resumes after the pause, then pauses again (got %d attempts)", elec_count_since(0));
    CHECK(m207_elec_supported() == 1, "still not 'unsupported' after repeated timeouts");
    CHECK(m207_online() == 1 && m207_stats_offline() == 0, "electrical timeouts are not a comm failure");
    CHECK(g_tcs.m207_sensor_open == 0, "no false sensor-open from electrical timeouts");
    TB.m.elec_mode = 0;                          /* 模块恢复应答 */
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f;
    n1 = elec_count_since(0);
    w = 1500;                                    /* 最多 75 s：等下一个退避周期过去 */
    while (w-- > 0 && !(m207_elec_get(1, &e) == 0 && e.valid)) tb_tick();
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1 && fabsf(e.volt - 8.0f) < 1e-3f,
          "reads come back without a reconnect once the module answers again");
    CHECK(elec_count_since(0) > n1, "(setup) queries were sent again");
}

/* 5. 坏值不入缓存：负电流、超量程 */
static void test_elec_bad_values(void)
{
    m207_elec_t e;
    int n0;
    tb_init();
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(80);                                  /* 4 s：四条轮转一圈，TC1 的两条都拿到 */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1, "(setup) good values cached");
    TB.m.cur[1] = -0.5f;                         /* 电流恒为正：负值是坏值 */
    tb_run(60);
    CHECK(m207_elec_get(1, &e) == 0 && fabsf(e.cur - 3.0f) < 1e-3f,
          "negative current ignored, last good value kept (got %f)", (double)e.cur);
    TB.m.volt[1] = 1.0e9f;                       /* 明显超量程 */
    tb_run(60);
    CHECK(m207_elec_get(1, &e) == 0 && fabsf(e.volt - 8.0f) < 1e-3f,
          "out-of-range voltage ignored, last good value kept (got %f)", (double)e.volt);
    CHECK(m207_elec_supported() == 1 && m207_online() == 1, "bad values do not count as failures");
    /* 真机 2026-12-10：TC2 的电流在输出关着时读到 -0.001（不是负零）——按 0 收下，算一次读数 */
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f;
    TB.m.volt[2] = 0.020f; TB.m.cur[2] = 1.0f;
    tb_run(100);                                /* TC2 电流先入缓存一个 1.0（这样"没丢"才看得出来）*/
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1 && fabsf(e.cur - 1.0f) < 1e-3f, "(setup) TC2 current 1.0 cached");
    TB.m.cur[2] = -0.001f;                      /* 真机：输出关着时的读数 */
    tb_run(100);
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1 && e.cur == 0.0f && !signbit(e.cur),
          "current -0.001 (real module, output off) is taken as 0.0 A, not dropped (got %f)", (double)e.cur);
    /* 坏值应答算"模块应了"：不计失败、不退避——另一路的查询照常节奏 */
    TB.m.cur[1] = -0.5f; TB.m.volt[1] = 1.0e9f;  /* TC1 的两个值一直是坏值 */
    n0 = TB.ntx;
    tb_run(400);                                 /* 20 s */
    CHECK(elec_count_since(n0) >= 20, "bad values are answers: no pause, polling keeps its cadence (20 s: %d)",
          elec_count_since(n0));
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1, "the other channel is still read normally");
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 0 && e.fresh == 1,
          "a channel whose values are all bad reads unknown once stale");
    CHECK(m207_elec_supported() == 1 && m207_online() == 1, "bad values never mean 'unsupported' / a comm failure");
    /* 四个值全是坏值：也不累计失败、不退避（坏值 = 模块应了，不是没应答）*/
    TB.m.cur[2] = -0.5f; TB.m.volt[2] = 1.0e9f;
    n0 = TB.ntx;
    tb_run(400);                                 /* 20 s */
    CHECK(elec_count_since(n0) >= 20, "all-bad values are answers too: still no pause (20 s: %d)",
          elec_count_since(n0));
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f; TB.m.volt[2] = 0.020f; TB.m.cur[2] = 0.0f;
    tb_run(120);
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1 && m207_elec_get(2, &e) == 0 && e.valid == 1,
          "reads recover as soon as good values come back");
}

/* 6. 数据龄：停更后龄继续增长，太旧按未知（旧值仍可读、fresh 保持）。
 * 2026-12-02：电学量限速轮转、每值约 4s 刷新 → 陈旧判据 3s 放宽到 5s。
 * 2026-12-10：5s → 10s——5s 时只要丢一次应答、或一个值连着两次没拿到，功率就闪"未知"。*/
static void test_elec_stale(void)
{
    m207_elec_t e;
    uint32_t age0;
    int run;
    tb_init();
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(80);                                  /* 4 s：四条轮转一圈，TC1 的两条都拿到 */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1, "(setup) valid");
    age0 = e.age_ms;
    TB.m.elec_mode = 2;                          /* 之后不应答 */
    tb_run(30);                                  /* 停更 1.5 s */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1 && e.fresh == 1, "still valid 1.5 s after updates stop");
    run = (int)((7000u - age0) / 50u);           /* 走到龄约 7 s（丢一整轮应答的时长）*/
    tb_run(run);
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1 && e.fresh == 1,
          "still valid with a data age of about 7 s (one lost rotation; age %lu)", (unsigned long)e.age_ms);
    tb_run(80);                                  /* 再 4 s：龄约 11 s */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 0 && e.fresh == 1, "older than 10 s -> unknown");
    CHECK(e.age_ms > 10000u, "age keeps growing past the 10 s stale limit (%lu)", (unsigned long)e.age_ms);
    CHECK(e.volt == 8.0f && e.cur == 3.0f, "last values still readable for diagnostics");
}

/* 7. 复联后重新试 */
static void test_elec_retry_after_reconnect(void)
{
    m207_elec_t e;
    int n0, w;
    tb_init();
    TB.m.elec_mode = 1;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(60);
    CHECK(m207_elec_supported() == 0, "(setup) unsupported");
    n0 = elec_count_since(0);
    TB.m.silent = 1;
    w = 200;
    while (m207_stats_offline() == 0 && w-- > 0) tb_tick();
    TB.m.silent = 0;
    TB.m.elec_mode = 0;                          /* 换了一块认这两条的模块 */
    w = 150;
    while (!m207_online() && w-- > 0) tb_tick();
    TB_CHECK(m207_online(), "back online");
    tb_run(80);                                  /* 4 s：轮转一圈，TC2 的两条（第 3、4 发）都拿到 */
    CHECK(elec_count_since(0) > n0, "electrical polling resumes after reconnect");
    CHECK(m207_elec_supported() == 1, "unsupported flag cleared on reconnect");
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1, "values read after reconnect");
}

/* 8. 与别的帧交错：电学查询在途时，本拍的发送名额给了别的帧（这里是被模块拒绝的控制台帧），
 *    那一帧的回码不得记到电学查询头上——在途的电学等待作废，回码照旧按"无查询在途的回码"留痕。*/
static void test_elec_not_blamed_for_others(void)
{
    int u0, found, guard;
    tb_init();
    TB.m.elec_mode = 2;                          /* 电学查询本身不应答（走超时）*/
    TB_CHECK(tb_wait_online(120), "online");
    /* 不先跑 60 拍：不应答时三次超时在头 3 秒内就会判"不支持"。上电后立刻开始交错。*/
    CHECK(m207_elec_supported() == 1, "(setup) still trying");
    u0 = (int)m207_stats_unexpected();
    found = 0;
    for (guard = 0; guard < 600 && found < 5; guard++) {
        tb_tick();
        if (TB.ntx && is_elec(TB.tx[TB.ntx - 1].f) && TB.tx[TB.ntx - 1].tick == TB.tick) {
            (void)m207_send_raw("ABC");          /* 下一拍上线路：那一拍的名额被它占走；模块回 CMD:REPLY=6 */
            found++;
        }
    }
    tb_run(8);
    CHECK(found == 5, "(setup) interleaved %d rejected console frames with in-flight electrical queries", found);
    CHECK((int)m207_stats_unexpected() - u0 == 5,
          "each rejected console frame is accounted as unexpected, not blamed on the electrical query (got %d)",
          (int)m207_stats_unexpected() - u0);
    CHECK(m207_elec_supported() == 1, "a frame rejected for other reasons is not an electrical failure");
    CHECK(m207_online() == 1 && g_tcs.m207_sensor_open == 0, "interleaving causes no false sensor-open / offline");
}

/* ---- 用例 9 / 10（2026-12-10）的小工具 ---- */
/* 从待送达队列里拿掉含 sub 的应答（= 那一条应答丢了）；返回拿掉了几条 */
static int drop_pending(const char *sub)
{
    int n = 0;
    for (int i = 0; i < TB.npend; ) {
        if (strstr(TB.pend[i].s, sub)) {
            TB.pend[i] = TB.pend[TB.npend - 1];
            TB.npend--;
            n++;
        } else i++;
    }
    return n;
}
static int next_elec_idx(int from)
{
    for (int i = from; i < TB.ntx; i++) if (is_elec(TB.tx[i].f)) return i;
    return -1;
}
/* 走到下一条电学帧发出为止（最多 max 拍）；期间每拍查 TC1 的读数，"取到过但按未知"记进 *bad。
 * 返回那条帧在 TX 记录里的下标；-1 = 没等到 */
static int run_until_elec(int max, int *bad)
{
    int from = TB.ntx, idx = -1;
    m207_elec_t e;
    while ((idx = next_elec_idx(from)) < 0 && max-- > 0) {
        tb_tick();
        (void)m207_elec_get(1, &e);
        if (e.fresh && !e.valid) (*bad)++;
    }
    return idx;
}

/* 9. 真机场景（2026-12-10 的桥日志）：TC2 输出关着，TCACTCUR 的读数在 -0.001 与 0.000 之间抖，
 *    一度连着都是 -0.001。原来每个 -0.001 都按坏值丢掉 → 该值停更一个轮转周期、过 5s 画"未知"；
 *    连着 3 次还会被判成"不支持"停发。现在：60s 里 TC2 的读数一直有效、也不停发。*/
static void test_elec_near_zero_negative_current(void)
{
    m207_elec_t e;
    int bad = 0, n, had = 0, flip = 0;
    tb_init();
    TB.m.volt[1] = 0.023f; TB.m.volt[2] = 0.020f;
    TB.m.cur[2] = -0.001f;
    TB_CHECK(tb_wait_online(120), "online");
    for (n = 0; n < 1200; n++) {                 /* 60 s */
        tb_tick();
        /* 前 20 s 每次都是 -0.001；之后每问一次 TC2 电流就换一次读数（-0.001 / 0.000 交替）*/
        if (n >= 400 && TB.ntx && !strcmp(TB.tx[TB.ntx - 1].f, E3) && TB.tx[TB.ntx - 1].tick == TB.tick)
            TB.m.cur[2] = (flip = !flip) ? -0.001f : 0.0f;
        (void)m207_elec_get(2, &e);
        if (n == 300) had = e.fresh;             /* 上线 15 s：四个值早该齐了 */
        if (e.fresh && !e.valid) bad++;
    }
    CHECK(had == 1, "TC2 voltage AND current are read even while every current reply is -0.001");
    CHECK(bad == 0, "TC2 reads stay valid while its current flickers around zero (got %d ticks 'unknown')", bad);
    CHECK(m207_elec_supported() == 1 && m207_online() == 1,
          "negative-near-zero current is never 'unsupported' / a comm failure");
    CHECK(m207_elec_get(2, &e) == 0 && e.valid == 1 && fabsf(e.volt - 0.020f) < 2e-3f,
          "TC2 voltage still read normally");
}

/* 10. 没应答的那一条原样重问一次（最多一次）：丢一次应答 → 下一条电学帧就是它、仍守 800ms 限速，
 *    拿到后照旧轮转；连着两次没拿到 → 不再重问，轮转走。两种情况 TC1 的读数都不闪"未知"。*/
static void test_elec_retry_same_query(void)
{
    m207_elec_t e;
    int bad = 0, i1, i2, i3;
    tb_init();
    TB.m.volt[1] = 8.0f; TB.m.cur[1] = 3.0f;
    TB_CHECK(tb_wait_online(120), "online");
    tb_run(100);                                 /* 5 s：四个值都已入缓存 */
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1, "(setup) TC1 valid");
    do { i1 = run_until_elec(120, &bad); } while (i1 >= 0 && strcmp(TB.tx[i1].f, E1));
    CHECK(i1 >= 0, "(setup) a TC1 current query went out");
    CHECK(drop_pending("TC1:TCACTCUR=") == 1, "(setup) its reply is lost");
    i2 = run_until_elec(120, &bad);
    CHECK(i2 >= 0 && !strcmp(TB.tx[i2].f, E1), "after a lost reply the same query is asked again (got %s)",
          i2 >= 0 ? TB.tx[i2].f : "-");
    CHECK(i2 >= 0 && (int)TB.tx[i2].tick - (int)TB.tx[i1].tick >= 16,
          "the re-ask keeps the 800 ms rate limit (%d ticks)",
          i2 >= 0 ? (int)TB.tx[i2].tick - (int)TB.tx[i1].tick : -1);
    i3 = run_until_elec(120, &bad);
    CHECK(i3 >= 0 && !strcmp(TB.tx[i3].f, E2), "an answered re-ask is not repeated: the rotation moves on (got %s)",
          i3 >= 0 ? TB.tx[i3].f : "-");
    CHECK(bad == 0, "TC1 reads never turn 'unknown' after one lost reply (%d ticks)", bad);
    /* 这一条连着两次没拿到 */
    do { i1 = run_until_elec(120, &bad); } while (i1 >= 0 && strcmp(TB.tx[i1].f, E1));
    CHECK(i1 >= 0 && drop_pending("TC1:TCACTCUR=") == 1, "(setup) first reply lost");
    i2 = run_until_elec(120, &bad);
    CHECK(i2 >= 0 && !strcmp(TB.tx[i2].f, E1) && drop_pending("TC1:TCACTCUR=") == 1,
          "re-asked once (got %s); that reply is lost too", i2 >= 0 ? TB.tx[i2].f : "-");
    i3 = run_until_elec(120, &bad);
    CHECK(i3 >= 0 && !strcmp(TB.tx[i3].f, E2), "no second re-ask: the rotation moves on (got %s)",
          i3 >= 0 ? TB.tx[i3].f : "-");
    do { i1 = run_until_elec(120, &bad); } while (i1 >= 0 && strcmp(TB.tx[i1].f, E1));
    tb_run(3);                                   /* 它的应答到了 */
    CHECK(bad == 0, "TC1 reads stay valid through two lost replies in a row, until the next good read (%d ticks)", bad);
    CHECK(m207_elec_get(1, &e) == 0 && e.valid == 1 && fabsf(e.cur - 3.0f) < 1e-3f,
          "(setup) and the next good read did arrive");
    CHECK(m207_elec_supported() == 1 && m207_online() == 1, "lost replies are not 'unsupported' / a comm failure");
    /* 迟到的应答（超时判定之后才到）：照样入缓存，并把排下的那次重问取消掉 */
    TB.m.cur[1] = 3.5f;
    do { i1 = run_until_elec(120, &bad); } while (i1 >= 0 && strcmp(TB.tx[i1].f, E1));
    CHECK(i1 >= 0, "(setup) a TC1 current query went out");
    i2 = -1;
    for (int j = 0; j < TB.npend; j++) if (strstr(TB.pend[j].s, "TC1:TCACTCUR=")) i2 = j;
    CHECK(i2 >= 0, "(setup) its reply is queued");
    if (i2 >= 0) TB.pend[i2].due += 2u;         /* 推到截止拍之后 */
    tb_run(3);                                   /* 截止拍已过（记了一次没应答），迟到的那条刚送达 */
    CHECK(m207_elec_get(1, &e) == 0 && fabsf(e.cur - 3.5f) < 1e-3f, "the late reply is cached (got %f)", (double)e.cur);
    i3 = run_until_elec(120, &bad);
    CHECK(i3 >= 0 && !strcmp(TB.tx[i3].f, E2), "a reply that arrives late cancels the queued re-ask (got %s)",
          i3 >= 0 ? TB.tx[i3].f : "-");
    CHECK(bad == 0, "(wrap) TC1 reads never turned 'unknown' in this test (%d ticks)", bad);
}

int main(void)
{
    test_elec_values();
    test_elec_cadence();
    test_elec_rejected();
    test_elec_timeout();
    test_elec_bad_values();
    test_elec_stale();
    test_elec_retry_after_reconnect();
    test_elec_not_blamed_for_others();
    test_elec_near_zero_negative_current();
    test_elec_retry_same_query();
    return tb_done("test_m207_elec");
}
