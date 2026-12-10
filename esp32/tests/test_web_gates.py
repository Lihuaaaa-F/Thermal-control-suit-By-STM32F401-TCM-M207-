#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""test_web_gates.py — 网页控制台 / OTA 加固的源码门禁（S 线 S-G e3b）

门禁内容：X03-F-12（OTA 单实例）、M08-F-12（镜像长度）、M08-F-13（重启前落盘）、
M14-F-13（/api/ota 的 m）、M14-F-11（WS 控制帧）、M14-F-12（WS 客户端表与 socket 名额）、
M10-F-06（口令不进日志 + 正典声明）。

这些修复落在与 IDF 绑定的代码里（httpd 的路由标志、客户端表、拷贝任务、日志格式串），主机单测够不着；
用"读源码、逐字核对"来把关，和单测一起进 run_m207_tests.sh。只依赖标准库。
每条门禁对应一个具体条目；未修的源文件跑它是红的（见 docs/results/S_G_e3b_结果.md）。

用法：python -I esp32/tests/test_web_gates.py [--esp-root <目录>]
      默认读本文件所在的 esp32/。--esp-root 指向别的目录时从那里读（演示"修前红"：指向基座提交的导出）。
"""
import io
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ESP = os.path.normpath(os.path.join(HERE, ".."))
_args = sys.argv[1:]
if len(_args) == 2 and _args[0] == "--esp-root":
    ESP = os.path.normpath(_args[1])
elif _args:
    sys.exit("usage: test_web_gates.py [--esp-root <dir>]")
REPO = os.path.normpath(os.path.join(ESP, ".."))
FAIL = 0


def read(base, *rel):
    """读文本文件并统一成 LF；不存在返回空串（门禁据此报红，而不是抛异常）。"""
    p = os.path.join(base, *rel)
    if not os.path.isfile(p):
        return ""
    with io.open(p, encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r\n", "\n")


def strip_comments(src):
    """剥掉 C 风格注释（跳过字符串字面量里的内容）。"""
    out = []
    i = 0
    in_str = False
    n = len(src)
    while i < n:
        c = src[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(src[i + 1])
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            in_str = True
            out.append(c)
            i += 1
            continue
        if src.startswith("/*", i):
            e = src.find("*/", i + 2)
            i = n if e < 0 else e + 2
            out.append(" ")
            continue
        if src.startswith("//", i):
            e = src.find("\n", i)
            i = n if e < 0 else e
            continue
        out.append(c)
        i += 1
    return "".join(out)


def function_body(src, signature):
    """取从 signature 起到配平的右花括号为止的函数；找不到返回空串。"""
    i = src.find(signature)
    if i < 0:
        return ""
    j = src.find("{", i)
    depth = 0
    for k in range(j, len(src)):
        if src[k] == "{":
            depth += 1
        elif src[k] == "}":
            depth -= 1
            if depth == 0:
                return src[i:k + 1]
    return src[i:]


def define_int(src, name):
    """取 `#define <name> <整数>` 的值；没有返回 None。"""
    m = re.search(r"#define\s+%s\s+\(?\s*(\d+)\b" % re.escape(name), src)
    return int(m.group(1)) if m else None


def check(cond, name):
    global FAIL
    # 失败信息里可能引用了源文件中的中文注释：转成 ASCII 再打印（cp1252 的管道下直接 print 会抛异常）
    safe = name.encode("ascii", "backslashreplace").decode("ascii")
    print(("  ok   " if cond else "  FAIL ") + safe)
    if not cond:
        FAIL += 1


W = "components/tcs_web"
httpd = strip_comments(read(ESP, W, "http_server.c"))
ws = strip_comments(read(ESP, W, "websocket.c"))
ws_h = read(ESP, W, "include", "websocket.h")
main_c = strip_comments(read(ESP, "main", "main.c"))
ota_pure = strip_comments(read(ESP, "main", "ota_pure.c"))
softap_raw = read(ESP, "components", "tcs_wifi", "softap.c")
softap = strip_comments(softap_raw)
selftest = read(ESP, W, "web_selftest_ws.c")

# ---------------------------------------------------------------- X03-F-12：OTA 单实例
print("[gate] X03-F-12 OTA copy: one instance at a time; copy buffer on the heap; busy -> 409")
copy_task = function_body(main_c, "static void ota_copy_task(")
trigger = function_body(main_c, "esp_err_t app_ota_trigger(")
check(trigger != "" and "ota_gate_try_enter()" in trigger and "ESP_ERR_INVALID_STATE" in trigger,
      "app_ota_trigger takes the gate first and reports ESP_ERR_INVALID_STATE when busy")
check("esp_err_t app_ota_trigger(" in main_c and "void app_ota_trigger(" not in main_c,
      "app_ota_trigger returns esp_err_t (it used to return void)")
check("atomic_compare_exchange_strong" in ota_pure and "atomic_bool" in ota_pure,
      "the gate is an atomic_bool compare-and-swap (main/ota_pure.c)")
check(not re.search(r"static\s+uint8_t\s+buf\s*\[", copy_task),
      "ota_copy_task has no static shared buffer")
check("heap_caps_malloc(" in copy_task and "free(buf)" in copy_task,
      "copy buffer comes from the heap and is freed")
leave_idx = copy_task.rfind("leave:")
check(leave_idx > 0 and "ota_gate_leave()" in copy_task[leave_idx:],
      "every exit that does not restart releases the gate (leave: label)")
check(copy_task.count("vTaskDelete(NULL)") == 1 and "esp_restart();" in copy_task,
      "single exit point for all non-restart paths")
h_ota = function_body(httpd, "static esp_err_t h_api_ota(")
check('"409 Conflict"' in h_ota and "ESP_ERR_INVALID_STATE" in h_ota,
      "POST /api/ota answers 409 when another OTA is in progress")
check('"started\\":false' in h_ota, "POST /api/ota no longer claims started:true unconditionally")
ws_recv = function_body(ws, "esp_err_t ws_on_recv(")
check("ESP_ERR_INVALID_STATE" in ws_recv and "server_busy" in ws_recv,
      'WS {"t":"ota"} answers server_busy when another OTA is in progress')

# ---------------------------------------------------------------- M08-F-12：镜像长度
print("[gate] M08-F-12 OTA image length: segment chain followed with bounds checks; no out-of-bounds header indexing")
check(not re.search(r"uint8_t\s+hdr\s*\[\s*256\s*\]", main_c),
      "main.c no longer reads one 256-byte header buffer")
check("ota_image_len(" in main_c and "static uint32_t ota_image_size(" not in main_c,
      "main.c takes the length from ota_image_len (main/ota_pure.c)")
img_len = function_body(ota_pure, "int ota_image_len(")
check(img_len != "" and "part_size - off < OTA_SEG_HDR_LEN" in img_len
      and "len > part_size - off" in img_len,
      "segment header and segment data are bounds-checked before every read")
check("OTA_IMG_ETOOLONG" in img_len and "hdr[23]" in img_len,
      "checksum block / SHA-256 fit is checked; hash presence taken from header byte 23")

# ---------------------------------------------------------------- M08-F-13：重启前落盘
# 参数常规落盘是 2 秒防抖 + 500ms 冲洗；reset / OTA 重启前不强制写一次，窗口内改的参数就丢了。
# 三条重启路径都核对：落盘调用恰好一次、在 esp_restart() 之前、失败也不拦着重启。
print("[gate] M08-F-13 every restart path (reset / OTA copy / OTA rollback) persists params first")
console_c = strip_comments(read(ESP, "main", "tcs_console.c"))


def _persist_before_restart(body, name):
    p = body.find("param_persist_now()")
    r = body.find("esp_restart()")
    ok = p >= 0 and r >= 0 and p < r and body.count("param_persist_now()") == 1
    if ok:
        seg = body[p:r]
        ok = not re.search(r"\b(return|goto|break)\b", seg)   # 落盘失败也要重启
    check(ok, name)


_persist_before_restart(function_body(console_c, "static int cmd_reset("),
                        "cmd_reset persists params (once) before esp_restart, and restarts even if it fails")
_persist_before_restart(copy_task,
                        "ota_copy_task persists params (once) before esp_restart, and restarts even if it fails")
_persist_before_restart(trigger,
                        "app_ota_trigger rollback persists params (once) before esp_restart, and restarts even if it fails")

# ---------------------------------------------------------------- M14-F-13：/api/ota 的 m
print("[gate] M14-F-13 POST /api/ota: m taken with httpd_query_key_value and matched exactly; otherwise 400")
check('strstr(q, "m=1")' not in h_ota, 'no strstr(q, "m=1")')
check('httpd_query_key_value(q, "m", val, sizeof(val))' in h_ota and "web_ota_mode_value(val)" in h_ota,
      "m is taken by key and judged by web_ota_mode_value")
check("HTTPD_400" in h_ota and "bad_m" in h_ota, "missing or malformed m -> 400")

# ---------------------------------------------------------------- 条目 10（S 线 i3）：WS 的 ota m 同一口径
print("[gate] i3 WS {\"t\":\"ota\",\"m\":…}: m judged by web_ota_mode_json (exact 0 / 1); otherwise err bad_m")
_i = ws.find('strcmp(ts, "ota")')
ws_ota_txt = ws[_i:_i + 1800] if _i >= 0 else ""     # 取这一段到下一个分支为止（宽一点没关系）
check("web_ota_mode_json(m)" in ws_ota_txt, "ws ota takes m through web_ota_mode_json")
check("valueint" not in ws_ota_txt,
      "no cJSON valueint on the ws ota path (it truncated 1.5 to 1 = rollback)")
check("bad_m" in ws_ota_txt, "malformed m -> err code bad_m (neither mode triggers)")
check("web_ota_mode_value(" not in ws_ota_txt.replace("web_ota_mode_json(", ""),
      "the ws path uses the json variant, not the query-string one")
# ---------------------------------------------------------------- r7f R7-07：OTA 触发前要求输出已停
print("[gate] R7-07 OTA / rollback: both TEC commands must be off before the trigger")
check("web_ota_outputs_stopped((int)control_tec_cmd(1), (int)control_tec_cmd(2))" in h_ota
      and h_ota.index("web_ota_outputs_stopped(") < h_ota.index("app_ota_trigger(m)"),
      "/api/ota checks web_ota_outputs_stopped(control_tec_cmd(1), control_tec_cmd(2)) before app_ota_trigger")
check('"outputs_on"' in h_ota.replace('\\', '') and "409" in h_ota,
      "/api/ota answers 409 with reason=outputs_on (not started, no restart)")
_ws_ota = ws[ws.index('strcmp(ts, "ota") == 0'):]
check("web_ota_outputs_stopped((int)control_tec_cmd(1), (int)control_tec_cmd(2))" in _ws_ota
      and _ws_ota.index("web_ota_outputs_stopped(") < _ws_ota.index("app_ota_trigger(rb)"),
      "the WS ota frame checks web_ota_outputs_stopped(...) before app_ota_trigger")
check('"outputs_on"' in _ws_ota.replace('\\', ''), "the WS ota frame answers code=outputs_on")

# ---------------------------------------------------------------- M14-F-11：WS 控制帧
print("[gate] M14-F-11 WS control frames: httpd answers PING/CLOSE itself (route flag), app handler never sees them")
_ws_uri = re.search(r"\{[^{}]*?\.uri\s*=\s*\"/ws\"[^{}]*?\}", httpd, re.S)
ws_uri = _ws_uri.group(0) if _ws_uri else ""
check(ws_uri != "" and ".is_websocket = true" in ws_uri, "the /ws route is a websocket route")
check(".handle_ws_control_frames = false" in ws_uri,
      "/ws leaves control frames to httpd (PING -> PONG, CLOSE -> CLOSE); "
      "if set back to true nothing answers PING (the app does not implement it)")
check(".ws_post_handshake_cb = ws_on_open" in ws_uri,
      "/ws registers clients in ws_post_handshake_cb (without it: 101 but no data, 2026-11-24)")
check(not re.search(r"\.type\s*=\s*HTTPD_WS_TYPE_(PONG|CLOSE)", ws),
      "the app handler does not build its own PONG/CLOSE frames (would duplicate httpd's answer)")
check('ws_send_masked(fd, OP_PING, "hb")' in selftest and "op == OP_PONG" in selftest,
      "on-device selftest checks PING -> PONG with the same payload (webtest)")

# ---------------------------------------------------------------- M14-F-12：客户端表与 socket 名额
print("[gate] M14-F-12 WS client table: table full -> server_busy + close; capacities agree with httpd and lwip")
ws_register = function_body(ws, "static int ws_register(")
check(ws_register != "" and "server_busy" in ws_register and "ws_drop(fd)" in ws_register,
      "ws_register answers server_busy and closes the session when the table is full")
ws_max = define_int(ws_h, "WS_MAX_CLIENTS")
httpd_max = define_int(ws_h, "WS_HTTPD_MAX_SOCKETS")
lwip = None
for _rel in (("sdkconfig.defaults",), ("sdkconfig.site",)):      # 现场档的 sdkconfig.site 不入库；都没有就用 IDF 默认值
    _m = re.search(r"^CONFIG_LWIP_MAX_SOCKETS=(\d+)", read(ESP, *_rel), re.M)
    if _m:
        lwip = int(_m.group(1))
        break
if lwip is None:
    lwip = 10                                                   # components/lwip/Kconfig: LWIP_MAX_SOCKETS default 10
check(ws_max is not None and httpd_max is not None, "WS_MAX_CLIENTS and WS_HTTPD_MAX_SOCKETS are declared in websocket.h")
check(ws_max is not None and httpd_max is not None and ws_max + 2 <= httpd_max,
      "WS_MAX_CLIENTS (%s) + 2 slots for plain HTTP <= WS_HTTPD_MAX_SOCKETS (%s)" % (ws_max, httpd_max))
check(httpd_max is not None and httpd_max + 3 <= lwip,
      "WS_HTTPD_MAX_SOCKETS (%s) + 3 httpd-internal sockets <= CONFIG_LWIP_MAX_SOCKETS (%s)" % (httpd_max, lwip))
check("_Static_assert(WS_MAX_CLIENTS + 2 <= WS_HTTPD_MAX_SOCKETS" in ws
      and "_Static_assert(WS_HTTPD_MAX_SOCKETS + 3 <= CONFIG_LWIP_MAX_SOCKETS" in ws,
      "both capacity rules are compile-time assertions in websocket.c")
check("cfg.max_open_sockets = WS_HTTPD_MAX_SOCKETS;" in httpd,
      "web_start sets max_open_sockets explicitly to the asserted value")

# ---------------------------------------------------------------- M10-F-06：口令不进日志 + 正典声明
print("[gate] M10-F-06 AP password never reaches the serial log; the canon says it is not a secret and NVS is unencrypted")
_log_stmts = [m.group(0) for m in re.finditer(r"ESP_LOG[IWED]\s*\([^;]*;", softap)]


def _args_only(stmt):
    """去掉格式串（含相邻字面量拼接，如 "a" IPSTR "b"），只留实参部分。"""
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', stmt)


check(len(_log_stmts) > 0, "softap.c logs the AP-up line")
check("pass=%s" not in softap, "softap.c has no pass=%s log")
check("pass=***" in softap, "the AP-up log line prints pass=***")
check(not any(re.search(r"\bpass\b", _args_only(s)) for s in _log_stmts),
      "no log call in softap.c passes the password variable as an argument")
canon = None
_docs = os.path.join(REPO, "docs")
if os.path.isdir(_docs):
    _cands = [f for f in os.listdir(_docs) if f.startswith(u"现行规格说明书_v") and f.endswith(".md")]
    if _cands:
        _cands.sort(key=lambda fn: [int(x) for x in re.findall(r"\d+", fn.rsplit("_v", 1)[-1])])
        canon = read(REPO, "docs", _cands[-1])          # 版本号最高的一份就是现行正典
check(canon is not None, "canon spec found (docs: xianxing guigeshuomingshu, highest version)")
check(canon is not None and u"口令非机密" in canon and u"NVS 不加密" in canon,
      "canon: the AP password is not a secret; NVS is not encrypted")
check(canon is not None and u"产线" in canon and u"后续项" in canon,
      "canon: production encryption is listed as a follow-up item that needs the production line")

# ---------------------------------------------------------------- R9-01 / R9-04：断链期间网页"解除"如实回绝
# 口径（用户 2026-11-26）：急停只能在屏上确认。屏链路断开期间网页 ack 只会"先成功、下一拍闪回"，
# 每点一次还白写两次 NVS（ack 清位 + 断链重锁）。这里核对：handle_cmd 在调用 control_apply_cmd_src
# **之前**拦住 ALARM_ACK，回 link_down，阈值与《断链 3 秒 = 急停》同一处（TCS_LINK_LOST_ESTOP_MS）。
print("[gate] R9-01/R9-04 alarm ack from the web is refused while the screen link is down (code=link_down)")
_cmd = function_body(ws, "static void handle_cmd(")
check(_cmd != "", "handle_cmd found in websocket.c")
_refuse = _cmd.find('"code\\":\\"link_down')
_apply = _cmd.find("control_apply_cmd_src(")
check(_refuse > 0, "handle_cmd sends a link_down refusal")
check(_apply > 0 and 0 < _refuse < _apply,
      "the refusal is placed before control_apply_cmd_src (nothing is cleared, nothing is persisted)")
check("TCS_CMD_ALARM_ACK" in _cmd[:_apply] if _apply > 0 else False,
      "the refusal only covers TCS_CMD_ALARM_ACK")
check("link_peer_age_ms(&peer_age)" in _cmd and "TCS_LINK_LOST_ESTOP_MS" in _cmd,
      "the refusal uses the same 3 s link-loss threshold as the estop guard")
check("link_loss_guard.h" in read(ESP, W, "websocket.c"),
      "websocket.c includes link_loss_guard.h (single source for the threshold)")
check(u"急停只能在屏上确认" in read(ESP, W, "websocket.c"),
      "the refusal message says the estop can only be confirmed on the screen")

# ---------------------------------------------------------------- WP-PUMP / WP-ZONE：网页命令白名单 1..10 + 12..17 + 20..36
# 泵三态（12..17）与分区体温 / 阀（20..36）进白名单；11（屏侧观测超温的停机请求）继续只给屏链路；
# 18/19（风扇显式开关）属于另一项被搁置的裁决，未裁决前前端不得出现。白名单收紧 / 放宽都要过这道门。
print("[gate] web cmd whitelist: 1..10 plus pump tri-state 12..17 plus zone 20..36; 11 / 18 / 19 stay out")
_cmd = function_body(ws, "static void handle_cmd(")
check(_cmd != "", "handle_cmd found in websocket.c")
check("json_int_range(c, 1.0, 10.0, &cv)" in _cmd and "json_int_range(c, 12.0, 17.0, &cv)" in _cmd
      and "json_int_range(c, 20.0, 36.0, &cv)" in _cmd,
      "handle_cmd admits exactly 1..10, 12..17 and 20..36; 11 / 18 / 19 fall through every range")
check("json_int_range(c, 11" not in _cmd and "json_int_range(c, 18" not in _cmd and "json_int_range(c, 19" not in _cmd,
      "no json_int_range admits 11 (screen-only overtemp stop) or 18/19 (fan switches, undecided)")
check(u"1..10、12..17 或 20..36" in read(ESP, W, "websocket.c"),
      "the bad_cmd message states all three admitted ranges (1..10、12..17 或 20..36)")
check("TCS_CMD_P1_AUTO" in _cmd and "TCS_CMD_P2_OFF" in _cmd,
      "pump log branch is keyed on the protocol constants, not bare literals")
check("TCS_CMD_ZONE_RESET" in _cmd,
      "the zone-reset log branch is keyed on the protocol constant")
check("web_log_addf" in _cmd,
      "accepted commands (incl. pumps) leave a web_cmd event log entry")
# 花括号配平：handle_cmd 的函数体必须一路到 push_ack 为止。2026-12-10 改白名单时补丁多留了一个 "}"，
# 函数在 ESP_LOGI 之前就结束了——主机编译不到 websocket.c，是 ESP32 从零构建才报出来的；这道门把它提前。
check("push_ack((int)cv, rv, (uint32_t)ref, fd);" in _cmd and 'ESP_LOGI(TAG, "ws cmd=' in _cmd,
      "handle_cmd still runs to its own push_ack / log line (braces balance after the last edit)")
_ok = list(range(1, 11)) + list(range(12, 18)) + list(range(20, 37))
_datac = re.findall(r'data-c="(\d+)"', read(ESP, W, "web_files", "index.html"))
check(_datac != [] and all(int(x) in _ok for x in _datac),
      "index.html data-c commands stay within 1..10 + 12..17 + 20..36 (no 11, no 18/19)")

# ---------------------------------------------------------------- WP-ZONE：网页端的分区面板与改名（2026-12-10，老师新要求）
# 分区体温 / 阀只在目标板上由 gather() 取（主机单测测不到 websocket.c）；水箱 / 水泵的名字跟各自 TEC 的方向走，
# 网页上不许再出现"贴身 / 环境"的旧叫法；控制状态多了一个 4（制冷 + 制热）。
print("[gate] WP-ZONE: zone panel wired, names follow the TEC direction, state 4 has a label")
_gather = function_body(ws, "static void gather(")
check("control_zone_view(&zv);" in _gather and "s->zone[i] = zv.temp_c[i];" in _gather
      and "s->valve  = zv.valve;" in _gather and "s->zflags = zv.zflags;" in _gather,
      "gather() takes zone temps / valves / flags from control_zone_view (the same snapshot the screen gets)")
_html = read(ESP, W, "web_files", "index.html")
_js = read(ESP, W, "web_files", "app.js")
_wsc = read(ESP, W, "web_status.c")
# 2026-12-10 深夜（用户："曲线中还是按照贴身水箱和环境水箱来分曲线就不会有命名问题"）：改名只对曲线图例放开——
# index.html 的两个图例按钮、app.js 的 series 那一行。这两处必须正好带着两个名字、顺序不能反（tc1 = 贴身、tc2 = 环境）；
# 除此之外（泵、TEC 行、注释都算）旧叫法照旧不许出现。固件里的名字不放开。
_old_names = (u"贴身水箱", u"环境水箱", u"贴身 TEC", u"环境 TEC", u"贴身水泵", u"环境水泵")
for _name, _src in (("websocket.c", ws), ("web_status.c", _wsc)):
    _old = [o for o in _old_names if o in _src]
    check(not _old, "%s carries no old tank/pump names (WP-ZONE rename)%s" % (_name, (": " + " / ".join(_old)) if _old else ""))

def _split_legend(src, marks):
    """按行拆成（图例行, 其余各行）"""
    hit = [l for l in src.split("\n") if any(m in l for m in marks)]
    rest = "".join(l + "\n" for l in src.split("\n") if not any(m in l for m in marks))
    return hit, rest


_leg_h, _rest_h = _split_legend(_html, ('id="lg-tc1"', 'id="lg-tc2"'))
_leg_j, _rest_j = _split_legend(_js, ("series: [",))
check(len(_leg_h) == 2 and any('id="lg-tc1"' in l and u"贴身水箱" in l and u"环境水箱" not in l for l in _leg_h)
      and any('id="lg-tc2"' in l and u"环境水箱" in l and u"贴身水箱" not in l for l in _leg_h),
      "index.html curve legend buttons are fixed: legend-tc1 = 贴身水箱, legend-tc2 = 环境水箱")
check(len(_leg_j) == 1 and u"'贴身水箱'" in _leg_j[0] and u"'环境水箱'" in _leg_j[0]
      and _leg_j[0].find(u"贴身水箱") < _leg_j[0].find(u"环境水箱"),
      "app.js chart series names are fixed: tc1 = 贴身水箱, tc2 = 环境水箱")
check("txt($('lg-tc1')" not in _js and "txt($('lg-tc2')" not in _js,
      "app.js never renames the curve legend buttons (renderNames leaves them alone)")
for _name, _src in (("index.html", _rest_h), ("app.js", _rest_j)):
    _old = [o for o in _old_names if o in _src]
    check(not _old, "%s carries no old tank/pump names outside the curve legend (WP-ZONE rename)%s"
          % (_name, (": " + " / ".join(_old)) if _old else ""))
for _needle in ('id="zones"', 'id="btn-zone-reset" data-c="36"', 'data-c="12"', 'data-c="17"',
                'id="name-tc1"', 'id="name-tc2"', 'id="name-pump1"', 'id="name-pump2"'):
    check(_needle in _html, "index.html has %s (zone panel / dynamic names)" % _needle)
check("function buildZones(" in _js and "function renderZones(" in _js and "function rememberTanks(" in _js
      and "function renderNames(" in _js, "app.js builds and renders the zone panel; tank names follow tec_dir")
check("'腋下', '前胸', '后背', '手臂'" in _js and "[0x0B, 0x0C, 0x0D, 0x0E]" in _js,
      "zone names and target parameter ids match param_registry.c (0x0B..0x0E)")
check(re.search(r"const STATE = \['待机', '制冷', '制热', '安全态', '[^']+'\]", _js) is not None,
      "the device page has a label for state 4 (cooling + heating at the same time)")
check("if (d1 === 1 || d1 === 2) tankDir[0] = d1;" in _js and "const tankDir = [1, 2];" in _js,
      "the web remembers the last real direction and boots left-cold / right-hot (same rule as web_tank_prefix)")
check("if (d == 1u || d == 2u) s_tank_dir[ch - 1] = d;" in _wsc and "if (d == 0u) d = (ch == 1) ? 1u : 2u;" in _wsc,
      "web_tank_prefix uses the same rule (only real directions update; default left-cold / right-hot)")

print("===================")
if FAIL == 0:
    print("test_web_gates: PASS")
    sys.exit(0)
print("test_web_gates: FAIL (%d)" % FAIL)
sys.exit(1)
