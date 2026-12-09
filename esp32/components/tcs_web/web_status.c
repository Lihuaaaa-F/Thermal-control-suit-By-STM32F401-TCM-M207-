/**
 * web_status.c — 见 web_status.h。
 * 纯逻辑：除 cJSON/协议头外不 include 任何 ESP 头文件（临界区宏在主机上退化为空）。
 */
#include "web_status.h"
#include "control.h"       /* SAFETY_BIT_*、CTRL_SAFE（HAL 无关的枚举/宏）*/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
#define WEB_LOCK()   taskENTER_CRITICAL(&s_log_mux)
#define WEB_UNLOCK() taskEXIT_CRITICAL(&s_log_mux)
#else
#define WEB_LOCK()   ((void)0)
#define WEB_UNLOCK() ((void)0)
#endif

/* ============ 状态快照 ============ */

/* 浮点 → 两位小数的有理数：18.47f 在 JSON 里就是 18.47，而不是 18.4699993133545 */
static double r2(float v)
{
    if (!isfinite(v)) return 0.0;
    double x = (double)v;
    return (double)(int64_t)(x >= 0.0 ? x * 100.0 + 0.5 : x * 100.0 - 0.5) / 100.0;
}

#define ADDN(field, val) do { \
    if (!cJSON_AddNumberToObject(root, (field), (double)(val))) return -1; \
} while (0)

int web_status_fill_json(const web_status_t *s, cJSON *root)
{
    if (!s || !root) return -1;
    ADDN("ts",        s->ts_ms);
    ADDN("tc1",       r2(s->tc1_act));
    ADDN("tc2",       r2(s->tc2_act));
    ADDN("body",      r2(s->body));
    ADDN("age",       s->age_ms);
    ADDN("tc1_set",   r2(s->tc1_set));
    ADDN("tc2_set",   r2(s->tc2_set));
    ADDN("tec1",      s->tec1 ? 1 : 0);
    ADDN("tec2",      s->tec2 ? 1 : 0);
    ADDN("fan",       s->fan ? 1 : 0);
    /* WP-PUMP：双水泵（on 归一成 0/1；mode 0 自动 / 1 强制开 / 2 强制关；warn 位掩码）*/
    ADDN("pump1",      s->pump1 ? 1 : 0);
    ADDN("pump2",      s->pump2 ? 1 : 0);
    ADDN("pump1_mode", s->pump1_mode);
    ADDN("pump2_mode", s->pump2_mode);
    ADDN("pump_warn",  s->pump_warn);
    /* WP-ZONE：四个分区的体温（模拟值；与水温 / 体温同一口径取两位小数）、分区阀与分区标志（原值直发）。
     * 目标温度是参数 0x0B..0x0E，走 reg / pv，不在这里。*/
    {
        cJSON *za = cJSON_AddArrayToObject(root, "zone");
        int i;
        if (!za) return -1;
        for (i = 0; i < 4; i++) {
            if (!cJSON_AddNumberToObject(za, "item", r2(s->zone[i]))) return -1;
        }
    }
    ADDN("valve",   s->valve);
    ADDN("zflags",  s->zflags);
    ADDN("mode",      s->mode ? 1 : 0);
    ADDN("state",     s->state);
    ADDN("alarm",     s->alarm);
    ADDN("latch",     s->latch);
    ADDN("armed",     s->armed);
    ADDN("m207",      s->m207 ? 1 : 0);
    ADDN("body_ok",   s->body_ok ? 1 : 0);
    ADDN("sens_open", s->sens_open ? 1 : 0);
    ADDN("screen",    s->screen ? 1 : 0);
    ADDN("tec_dir",   s->tec_dir);
    ADDN("tec1_ok",   s->tec1_ok ? 1 : 0);
    ADDN("tec1_v",    s->tec1_v);
    ADDN("tec1_i",    s->tec1_i);
    ADDN("tec2_ok",   s->tec2_ok ? 1 : 0);
    ADDN("tec2_v",    s->tec2_v);
    ADDN("tec2_i",    s->tec2_i);
    ADDN("screen_fw", s->screen_fw);
    ADDN("up_s",      s->up_s);
    ADDN("reset",     s->reset);
    ADDN("heap",      s->heap);
    return 0;
}

int web_status_changed(const web_status_t *a, const web_status_t *b)
{
    if (!a || !b) return 1;
    /* 水温/体温按发出去的两位小数比：原始 float 的末位抖动不算变化。
     * age_ms 与 up_s 不参与：它们本来就在走，算进去等于每拍都"变了"。*/
    return (r2(a->tc1_act) != r2(b->tc1_act) || r2(a->tc2_act) != r2(b->tc2_act) ||
            r2(a->body) != r2(b->body) ||
            a->tc1_set != b->tc1_set || a->tc2_set != b->tc2_set ||
            a->tec1 != b->tec1 || a->tec2 != b->tec2 || a->fan != b->fan ||
            a->pump1 != b->pump1 || a->pump2 != b->pump2 ||
            a->pump1_mode != b->pump1_mode || a->pump2_mode != b->pump2_mode ||
            a->pump_warn != b->pump_warn ||
            r2(a->zone[0]) != r2(b->zone[0]) || r2(a->zone[1]) != r2(b->zone[1]) ||   /* WP-ZONE：分区体温（模拟值，只在人点 +/- 时变）*/
            r2(a->zone[2]) != r2(b->zone[2]) || r2(a->zone[3]) != r2(b->zone[3]) ||
            a->valve != b->valve || a->zflags != b->zflags ||
            a->mode != b->mode || a->state != b->state ||
            a->alarm != b->alarm || a->latch != b->latch || a->armed != b->armed ||
            a->m207 != b->m207 || a->body_ok != b->body_ok ||
            a->sens_open != b->sens_open || a->screen != b->screen ||
            a->tec_dir != b->tec_dir || a->screen_fw != b->screen_fw ||
            a->tec1_ok != b->tec1_ok || a->tec2_ok != b->tec2_ok ||
            a->tec1_v != b->tec1_v || a->tec1_i != b->tec1_i ||
            a->tec2_v != b->tec2_v || a->tec2_i != b->tec2_i);
}

/* ============ 事件日志 ============ */

static web_log_t       s_ring[WEB_LOG_N];
/* WP-ZONE：两路 TEC 上一次见到的方向（0 = 开机后还没出现过 / 1 制冷 / 2 制热），水箱 / 水泵 / 阀的名字据此取。
 * 写它的可能是 WS 推送任务（diff_log）与 httpd 任务（网页命令日志）：都是单字节写同一个值，不需要锁。*/
static uint8_t         s_tank_dir[2];
static uint32_t        s_total;     /* 已写入总条数；环内下标 = 绝对序号 % WEB_LOG_N */

void web_log_reset(void)
{
    WEB_LOCK();
    memset(s_ring, 0, sizeof(s_ring));
    s_tank_dir[0] = s_tank_dir[1] = 0;              /* WP-ZONE：开机（或模拟器复位）后回到"左冷右热"的默认 */
    s_total = 0;
    WEB_UNLOCK();
}

uint32_t web_log_total(void)
{
    WEB_LOCK();
    uint32_t t = s_total;
    WEB_UNLOCK();
    return t;
}

/* 把 src 拷进 cap 字节的目标，最多 cap-1 字节，且不劈开 UTF-8 字符（按起始字节定长）*/
static void utf8_copy(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (src[n]) {
        unsigned char c = (unsigned char)src[n];
        size_t len = (c < 0x80) ? 1u : ((c & 0xE0) == 0xC0) ? 2u
                   : ((c & 0xF0) == 0xE0) ? 3u : ((c & 0xF8) == 0xF0) ? 4u : 1u;
        if (n + len >= cap) break;              /* 放不下整个字符：停在上一个字符边界 */
        size_t copied = 0;
        while (copied < len && src[n + copied]) { dst[n + copied] = src[n + copied]; copied++; }
        if (copied < len) break;                /* 源串在字符中间结束（残缺尾部）：整字符丢弃 */
        n += copied;
    }
    dst[n] = '\0';
}

void web_log_add(uint32_t ts_ms, char lvl, const char *ev, const char *msg)
{
    web_log_t e;
    memset(&e, 0, sizeof(e));
    e.ts_ms = ts_ms;
    e.lvl = (uint8_t)(lvl ? lvl : 'i');
    utf8_copy(e.ev,  sizeof(e.ev),  ev);
    utf8_copy(e.msg, sizeof(e.msg), msg);
    WEB_LOCK();
    s_ring[s_total % WEB_LOG_N] = e;
    s_total++;
    WEB_UNLOCK();
}

void web_log_addf(uint32_t ts_ms, char lvl, const char *ev, const char *fmt, ...)
{
    char msg[WEB_LOG_MSG_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    /* vsnprintf 按字节截断，可能留下半个汉字：交给 utf8_copy 收尾到字符边界 */
    char clean[WEB_LOG_MSG_MAX];
    utf8_copy(clean, sizeof(clean), msg);
    web_log_add(ts_ms, lvl, ev, clean);
}

int web_log_get(uint32_t abs_idx, web_log_t *out)
{
    if (!out) return -1;
    int rv = -1;
    WEB_LOCK();
    if (abs_idx < s_total && s_total - abs_idx <= WEB_LOG_N) {
        *out = s_ring[abs_idx % WEB_LOG_N];
        rv = 0;
    }
    WEB_UNLOCK();
    return rv;
}

int web_log_last(web_log_t *out)
{
    WEB_LOCK();
    uint32_t total = s_total;
    WEB_UNLOCK();
    return total ? web_log_get(total - 1u, out) : -1;
}

/* ---- 差分 → 事件 ---- */

/* 0→1 记一条 lvl 级事件，1→0 记一条 info 级"恢复"事件。返回新增条数。*/
static unsigned edge(uint32_t ts, char lvl, const char *ev_on, const char *msg_on,
                     const char *ev_off, const char *msg_off, int was, int now)
{
    if (!was && now) { web_log_add(ts, lvl, ev_on,  msg_on);  return 1; }
    if (was && !now) { web_log_add(ts, 'i', ev_off, msg_off); return 1; }
    return 0;
}

/* ====== WP-ZONE：水箱 / 水泵 / 阀的名字（见 web_status.h 的说明）====== */
const char *web_tank_prefix(uint8_t tec_dir, int ch)
{
    uint8_t d;
    if (ch != 1 && ch != 2) return "水";
    d = (uint8_t)((ch == 1) ? (tec_dir & 0x0Fu) : ((tec_dir >> 4) & 0x0Fu));
    if (d == 1u || d == 2u) s_tank_dir[ch - 1] = d;     /* 只有真的方向才更新；暂停 / 未知沿用上一次 */
    d = s_tank_dir[ch - 1];
    if (d == 0u) d = (ch == 1) ? 1u : 2u;               /* 开机默认：TEC1 冷水箱、TEC2 热水箱 */
    return (d == 1u) ? "冷水" : "热水";
}

/* WP-ZONE：分区阀的实际输出沿（'i'，与 TEC / 泵的沿同粒度）。阀不一定由人开关——自动模式下由分区规则
 * 开关、急停 / 超温的安全态全关，都是状态自己走的。一拍里几个阀一起变记成一条（"冷水阀2 开；热水阀1 关"）；
 * 超过 3 个只列前 3 个再写"等 N 个"：日志一行只有 WEB_LOG_MSG_MAX 字节，宁可自己收短，不靠截断。
 * 阀的叫法随它那一路的水箱：冷水箱那一泵的阀叫冷水阀，热水箱那一泵的叫热水阀。返回新增条数。*/
static unsigned valve_edges(uint32_t ts, const web_status_t *prev, const web_status_t *now)
{
    char msg[WEB_LOG_MSG_MAX];
    size_t used = 0;
    int listed = 0, total = 0;
    for (int p = 0; p < 2; p++) {
        for (int z = 0; z < 4; z++) {
            const int shift = p * 4 + z;
            const int was = (prev->valve >> shift) & 1u, is = (now->valve >> shift) & 1u;
            int len;
            if (was == is) continue;
            total++;
            if (listed >= 3) continue;
            len = snprintf(msg + used, sizeof(msg) - used, "%s%s阀%d %s", listed ? "；" : "",
                           web_tank_prefix(now->tec_dir, p + 1), z + 1, is ? "开" : "关");
            if (len > 0 && (size_t)len < sizeof(msg) - used) used += (size_t)len;
            listed++;
        }
    }
    if (!total) return 0;
    if (total > listed) snprintf(msg + used, sizeof(msg) - used, " 等%d个", total);
    web_log_add(ts, 'i', "valve", msg);
    return 1;
}


unsigned web_status_diff_log(const web_status_t *prev, const web_status_t *now)
{
    if (!prev || !now || prev->ts_ms == 0) return 0;
    uint32_t ts = now->ts_ms;
    unsigned n = 0;
    /* 按对使用者的重要程度排序：同一拍里急停/超温排最前 */
    n += edge(ts, 'a', "estop_on",     "急停触发：TEC 全部停止，风扇全速",
                   "estop_off",    "急停已解除",
              prev->latch & SAFETY_BIT_ESTOP, now->latch & SAFETY_BIT_ESTOP);
    n += edge(ts, 'a', "overtemp_on",  "水温过高：已停止加热",
                   "overtemp_off", "水温回落，超温已解除",
              prev->alarm & ALM_OVERTEMP, now->alarm & ALM_OVERTEMP);
    n += edge(ts, 'a', "safe_in",      "进入安全态",
                   "safe_out",     "退出安全态",
              prev->state == CTRL_SAFE, now->state == CTRL_SAFE);
    n += edge(ts, 'w', "body_lost",    "体温传感器失联",
                   "body_ok",      "体温传感器恢复",
              !prev->body_ok, !now->body_ok);
    n += edge(ts, 'w', "m207_offline", "温控模块通信中断",
                   "m207_online",  "温控模块回线",
              !prev->m207, !now->m207);
    n += edge(ts, 'w', "sens_open",    "水温探头断线",
                   "sens_closed",  "水温探头恢复",
              prev->sens_open, now->sens_open);
    n += edge(ts, 'w', "screen_down",  "屏幕链路断开（主控继续独立运行）",
                   "screen_up",    "屏幕已连接",
              !prev->screen, !now->screen);     /* 1→0 记"断开"：入参取反 */
    /* WP-PUMP / WP-ZONE：强关告警沿（'w'，与上面各故障沿同组）。模式切换（自动/强开/强关）不在这里记：
     * 网页发的泵命令在命令处留痕（websocket.c 的"网页：冷水泵 强制关"），这里再记会一条动作两条日志；
     * 屏幕发的泵命令与屏幕发的 TEC / 风扇命令同一口径——不另记意图，只记实际输出的沿。
     * 告警的口径（WP-ZONE 起）：强制关，但对应 TEC 在运行**或这一路至少一个分区阀开着**。
     * 水泵随水箱叫冷水泵 / 热水泵（名字跟各自 TEC 的方向走）。*/
    for (int ch = 1; ch <= 2; ch++) {
        char on[WEB_LOG_MSG_MAX], off[WEB_LOG_MSG_MAX];
        snprintf(on, sizeof on, "%s泵强制关，但 TEC%d 在运行或阀开着",
                 web_tank_prefix(now->tec_dir, ch), ch);
        snprintf(off, sizeof off, "%s泵强关告警解除", web_tank_prefix(now->tec_dir, ch));
        n += edge(ts, 'w', (ch == 1) ? "pump1_warn_on" : "pump2_warn_on", on,
                        (ch == 1) ? "pump1_warn_off" : "pump2_warn_off", off,
                  (prev->pump_warn >> (ch - 1)) & 1u, (now->pump_warn >> (ch - 1)) & 1u);
    }
    if (prev->mode != now->mode) {
        web_log_add(ts, 'i', "mode", now->mode ? "切换到自动模式" : "切换到手动模式");
        n++;
    }
    /* 两路 TEC 的输出沿：水箱随方向叫冷水箱 / 热水箱（WP-ZONE）。关的那一下方向多半已经回到"暂停"，
     * 名字用的是上一次见到的方向（web_tank_prefix 记着）。*/
    for (int ch = 1; ch <= 2; ch++) {
        const int was = (ch == 1) ? prev->tec1 : prev->tec2, is = (ch == 1) ? now->tec1 : now->tec2;
        char msg[40];
        if (was == is) continue;
        snprintf(msg, sizeof msg, "%s箱 TEC %s", web_tank_prefix(now->tec_dir, ch), is ? "开" : "关");
        web_log_add(ts, 'i', is ? (ch == 1 ? "tec1_on" : "tec2_on") : (ch == 1 ? "tec1_off" : "tec2_off"), msg);
        n++;
    }
    n += edge(ts, 'i', "fan_on",  "风扇 开",          "fan_off",  "风扇 关",
              prev->fan, now->fan);
    /* WP-PUMP：泵的实际输出沿（'i'，与 TEC/风扇沿同粒度）。泵不一定由人开停——自动模式跟随
     * TEC 或阀、安全态强制运行，都是状态自己走的，只有这里能如实记下"泵几时转/停"。名字随水箱。*/
    for (int ch = 1; ch <= 2; ch++) {
        const int was = (ch == 1) ? prev->pump1 : prev->pump2, is = (ch == 1) ? now->pump1 : now->pump2;
        char msg[40];
        if (was == is) continue;
        snprintf(msg, sizeof msg, "%s泵 %s", web_tank_prefix(now->tec_dir, ch), is ? "开" : "关");
        web_log_add(ts, 'i', is ? (ch == 1 ? "pump1_on" : "pump2_on") : (ch == 1 ? "pump1_off" : "pump2_off"), msg);
        n++;
    }
    n += valve_edges(ts, prev, now);                 /* WP-ZONE：分区阀的输出沿 */
    return n;
}

/* ---- 日志 → JSON ---- */

static const char *lvl_name(uint8_t lvl)
{
    return (lvl == 'a') ? "alarm" : (lvl == 'w') ? "warn" : "info";
}

size_t web_log_json(uint32_t from, uint32_t to, char *buf, size_t cap)
{
    if (!buf || cap == 0 || to <= from) return 0;
    uint32_t total;
    WEB_LOCK();
    total = s_total;
    WEB_UNLOCK();
    if (to > total) to = total;
    if (from + WEB_LOG_N < total) from = total - WEB_LOG_N;   /* 早于环里最旧的：抬到最旧 */
    if (to <= from) return 0;

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    if (!root || !arr) { cJSON_Delete(root); cJSON_Delete(arr); return 0; }
    size_t out = 0;
    do {
        if (!cJSON_AddStringToObject(root, "t", "log") ||
            !cJSON_AddItemToObject(root, "list", arr)) break;
        for (uint32_t k = from; k < to; k++) {
            web_log_t e;
            /* 极小概率：构建期间被新事件挤出环。区间不完整就不能当成功发出去——
             * 调用方据此不推进游标，下一拍重来（独立复核 P2-4）。*/
            if (web_log_get(k, &e) != 0) break;
            cJSON *it = cJSON_CreateObject();
            /* 任何一步分配失败都整体作废：缺了字段的半条、少了几条的半包都不能发 */
            if (!it || !cJSON_AddNumberToObject(it, "ts", e.ts_ms) ||
                !cJSON_AddStringToObject(it, "lvl", lvl_name(e.lvl)) ||
                !cJSON_AddStringToObject(it, "ev", e.ev) ||
                !cJSON_AddStringToObject(it, "msg", e.msg) ||
                !cJSON_AddItemToArray(arr, it)) {
                cJSON_Delete(it);
                break;
            }
        }
        if (cJSON_GetArraySize(arr) != (int)(to - from)) break;   /* 上面任何一处 break 都走到这 */
        char *j = cJSON_PrintBuffered(root, 64u + (size_t)(to - from) * WEB_LOG_ENTRY_MAX, 0);
        if (!j) break;
        size_t len = strlen(j);
        if (len < cap) { memcpy(buf, j, len + 1); out = len; }   /* 连结尾 NUL 一起拷 */
        cJSON_free(j);
    } while (0);
    cJSON_Delete(root);
    return out;
}

/* ---- 屏链路统计 + 热点凭据 → JSON ---- */

const char *const web_link_keys[WEB_LINK_N] = {
    "rx_bytes", "rx_frames", "crc_err", "len_err", "gap_resets", "dup",
    "retry", "txq_drop", "uart_txdrop", "echo_drop", "pending_evict", "proto_mismatch",
};

size_t web_link_json(const uint32_t cnt[WEB_LINK_N], const char *ssid, const char *pass,
                     const char *url, char *buf, size_t cap)
{
    if (!buf || cap == 0 || !cnt || !ssid || !pass || !url) return 0;
    cJSON *root = cJSON_CreateObject();
    if (!root) return 0;
    size_t out = 0;
    do {
        if (!cJSON_AddStringToObject(root, "t", "link")) break;
        size_t k;
        for (k = 0; k < WEB_LINK_N; k++)
            if (!cJSON_AddNumberToObject(root, web_link_keys[k], (double)cnt[k])) break;
        if (k != WEB_LINK_N) break;
        if (!cJSON_AddStringToObject(root, "ssid", ssid) ||
            !cJSON_AddStringToObject(root, "pass", pass) ||
            !cJSON_AddStringToObject(root, "url", url)) break;
        char *j = cJSON_PrintBuffered(root, (int)cap, 0);
        if (!j) break;
        size_t len = strlen(j);
        if (len < cap) { memcpy(buf, j, len + 1); out = len; }   /* 装不下（含结尾 NUL）就回 0，不回半包 */
        cJSON_free(j);
    } while (0);
    cJSON_Delete(root);
    return out;
}

/* ---- 参数表 → reg 消息 ---- */

double web_num_short(float v)
{
    /* 依次试 1..9 位有效数字，取第一个能还原成同一个 float 的写法：
     *   0.1f（作为 double 是 0.100000001490116…）→ "0.1"；25.0f → "25"；1234567.0f → "1234567"。
     * 固定位数不行：%.6g 会把 1234567 写成 1.23457e+06，%g 不限位又会带出 float32 的尾数。*/
    if (!isfinite((double)v)) return 0.0;          /* 与 st 的口径一致：非有限数一律 0 */
    char b[32];
    for (int p = 1; p <= 9; p++) {
        snprintf(b, sizeof b, "%.*g", p, (double)v);
        if ((float)strtod(b, NULL) == v) break;
    }
    return strtod(b, NULL);
}

int web_registry_fill_json(const param_desc_t *const *ps, int n, cJSON *root)
{
    if (!ps || n < 0 || !root) return -1;
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return -1;
    /* 挂到 root 上之后 arr 归 root 所有（调用方删 root 时一起释放）；没挂上去才由这里释放 */
    if (cJSON_AddStringToObject(root, "t", "reg") == NULL ||
        cJSON_AddItemToObject(root, "list", arr) == 0) {
        cJSON_Delete(arr);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const param_desc_t *p = ps[i];
        if (!p) continue;                           /* 调用方给了空位：跳过，不出空对象 */
        cJSON *it = cJSON_CreateObject();
        if (!it) return -1;
        int ok = cJSON_AddNumberToObject(it, "id",    p->id) != NULL &&
                 cJSON_AddNumberToObject(it, "type",  p->type) != NULL &&
                 cJSON_AddNumberToObject(it, "flags", p->flags) != NULL &&
                 cJSON_AddNumberToObject(it, "min",   web_num_short(p->min)) != NULL &&
                 cJSON_AddNumberToObject(it, "max",   web_num_short(p->max)) != NULL &&
                 cJSON_AddNumberToObject(it, "step",  web_num_short(p->step)) != NULL &&
                 cJSON_AddNumberToObject(it, "def",   web_num_short(p->value)) != NULL &&   /* 当前值 */
                 cJSON_AddStringToObject(it, "key",  p->key  ? p->key  : "") != NULL &&
                 cJSON_AddStringToObject(it, "name", p->name ? p->name : "") != NULL &&
                 cJSON_AddStringToObject(it, "unit", p->unit ? p->unit : "") != NULL;
        if (ok) ok = (cJSON_AddItemToArray(arr, it) != 0);   /* 进了 arr 之后 it 归 arr 所有 */
        if (!ok) { cJSON_Delete(it); return -1; }            /* 没进 arr：由这里释放 */
    }
    return 0;
}

size_t web_registry_json(const param_desc_t *const *ps, int n, char *buf, size_t cap)
{
    if (!buf || cap == 0) return 0;
    cJSON *root = cJSON_CreateObject();
    if (!root) return 0;
    size_t out = 0;
    if (web_registry_fill_json(ps, n, root) == 0) {
        char *j = cJSON_PrintBuffered(root, (int)(cap < 16384u ? cap : 16384u), 0);
        if (j) {
            size_t len = strlen(j);
            if (len < cap) { memcpy(buf, j, len + 1); out = len; }
            cJSON_free(j);
        }
    }
    cJSON_Delete(root);
    return out;
}

/* ====== /api/ota 的 m 取值（M14-F-13）====== */
int web_ota_mode_value(const char *v)
{
    if (!v) return -1;
    if (strcmp(v, "0") == 0) return 0;
    if (strcmp(v, "1") == 0) return 1;
    return -1;
}

/* S 线 i3（条目 10；M14-F-13 在 WS 侧的同类问题）：浏览器发 {"t":"ota","m":1.5} 时，cJSON 的 valueint
 * 把 1.5 截成 1 → 当成回滚执行；m 缺失 / 字符串 "1" / true / false 也都落到"不是 1 就当 0"（拷贝 + 重启）。
 * 这里与 HTTP 侧同一口径：只认精确的整数 0（拷贝 + 切换）/ 1（回滚），其余一律 -1——
 * 调用方回 {"t":"err","code":"bad_m",…}，两种模式都不触发。 */
int web_ota_mode_json(const cJSON *m)
{
    double d;
    if (!m || !cJSON_IsNumber(m)) return -1;   /* 缺字段 / 字符串 / true / null / 数组 / 对象 */
    d = m->valuedouble;
    if (d == 0.0) return 0;
    if (d == 1.0) return 1;
    return -1;                                  /* 1.5 / 2 / -1 / 0.001 … */
}

/* r7f（独立复核 R7-07，2026-11-26）：OTA / 回滚触发前要求输出已停（两路 TEC 的命令意图都是关）。
 * 拷贝与回滚都会重启设备：重启期间模块保持断电前的状态，重启后自动模式按体温自己恢复——
 * 加热途中升级等于把 TEC 留在一个没人看的闭环里。两道入口（/api/ota、WS 的 ota 帧）都先问这一句，
 * 不满足就如实回 outputs_on、不触发、不重启；也不"先自动急停"（那会在升级后留一个要人工确认的急停）。*/
int web_ota_outputs_stopped(int tec1_cmd_on, int tec2_cmd_on)
{
    return (!tec1_cmd_on && !tec2_cmd_on) ? 1 : 0;
}
