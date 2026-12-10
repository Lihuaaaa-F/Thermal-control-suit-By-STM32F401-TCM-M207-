#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""test_m1_gates.py — m1"模式"页批次的源码门禁（只用标准库；python -I 运行）

守的是落在主机单测够不着的地方的接线（这些文件依赖 RTOS / IDF，主机编译不了），
逐字核对——与 S-G e2 的 test_m207_gates.py 同一做法。退出码 0 = 全部通过。
"""
import os
import sys

# 用 python -I 跑（隔离模式不认 PYTHONUTF8）：控制台可能是 cp1252 / gbk，统一按 UTF-8 输出
for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
ESP = os.path.dirname(HERE)                       # esp32/
CORE = os.path.join(ESP, "components", "tcs_core")
LINK = os.path.join(ESP, "components", "tcs_link")


def read(*parts):
    p = os.path.join(*parts)
    if not os.path.isfile(p):
        raise SystemExit("[m1gates] FAIL: 缺少 %s" % p)
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r\n", "\n")


def body_of(text, signature):
    """取以 signature 开头的函数的函数体（到第一个行首的 '}' 为止）。"""
    a = text.find(signature)
    if a < 0:
        return None
    b = text.find("\n}\n", a)
    return text[a:b + 3] if b > 0 else None


def main():
    fails = []

    # 1) 屏链路断开 3 秒 = 急停：control_service.c 的每个控制节拍必须问一次判定，
    #    判定要触发时必须走 tcs_emergency_stop_src（和急停命令同一条路径）。
    cs = read(CORE, "control_service.c")
    for needle in ('#include "link_loss_guard.h"', '#include "link_task.h"'):
        if needle not in cs:
            fails.append("control_service.c 缺 %s" % needle)
    task = body_of(cs, "static void control_task(void *arg)")
    if task is None or "control_poll(now_ms);" not in task:
        fails.append("control_service.c 找不到 control_task / control_poll(now_ms)")
    elif task.count("link_loss_check(now_ms);") != 1:
        fails.append("control_service.c 的控制节拍必须恰好调一次 link_loss_check(now_ms)")
    elif task.index("link_loss_check(now_ms);") < task.index("control_poll(now_ms);"):
        fails.append("link_loss_check 必须排在 control_poll 之后（先按最新锁存判'是否已在急停 / 超温的安全态'）")
    # 取定义（带紧随其后的 '{'），不会误取上方的前置声明
    chk = body_of(cs, "static void link_loss_check(uint32_t now_ms)\n{")
    if chk is None:
        fails.append("control_service.c 找不到 link_loss_check")
    else:
        if "link_peer_age_ms(&age)" not in chk:
            fails.append("link_loss_check 必须用 link_peer_age_ms 取'距最近一帧对端帧的毫秒数'")
        if ("link_loss_guard_step(&s_link_loss, seen, age, link_loss_already_safe(control_safety_latched()))"
                not in chk):
            fails.append("link_loss_check 必须把 是否连上过 / 对端帧龄 / 是否已在急停·超温的安全态 交给 link_loss_guard_step")
        # r7f（独立复核 R7-01）：already_safe 不得再按"状态机在安全态"算——模块失联 / 体温失联 / 读数卡死的
        # 安全态会 2 秒自愈，原先被当成"这次断开处理过了"，故障一自愈设备就在屏还断着时自己恢复输出。
        # 判定只许有一处调用，且实参必须逐字是上面那一行（改回 control_state() == CTRL_SAFE 即红）。
        if chk.count("link_loss_guard_step(") != 1:
            fails.append("link_loss_check 里 link_loss_guard_step 必须恰好调用一次（实参逐字核对，见上一条）")
        if "!= TCS_LINK_LOSS_ESTOP) return;" not in chk:
            fails.append("link_loss_check 只在判定为 TCS_LINK_LOSS_ESTOP 时继续")
        if chk.count("tcs_emergency_stop_src(PARAM_SRC_KERNEL);") != 1:
            fails.append("link_loss_check 触发时必须调一次 tcs_emergency_stop_src(PARAM_SRC_KERNEL)")
        if "SCREEN LINK LOST" not in chk:
            fails.append("link_loss_check 的日志必须写明原因（SCREEN LINK LOST）")
    # 1b) r7f（R7-01）/ R8-04："已在安全态"的判据本体在 link_loss_guard.c（主机用例 tests/test_control_manual.c
    #     的 L01b / L04 / L05，变异 mutation_control_manual.py 的 B07–B11）；这里逐字钉住它只认**急停**位。
    #     R8-04 把超温从这一位里去掉：超温可以在网页上确认掉，确认后屏仍断着，设备必须留着急停锁存。
    lg = read(CORE, "link_loss_guard.c")
    als = body_of(lg, "uint8_t link_loss_already_safe(uint8_t safety_latched)\n{")
    if als is None:
        fails.append("link_loss_guard.c 找不到 link_loss_already_safe")
    elif ("return (uint8_t)((safety_latched & (uint8_t)SAFETY_BIT_ESTOP) != 0u);"
          not in als):
        fails.append("link_loss_already_safe 必须只认 SAFETY_BIT_ESTOP（r7f / R7-01 + R8-04）")

    # 2) "对端帧"的计时起点在方向闸门之后：comm.c 只在 comm_note_peer 里记，
    #    comm_rx_feed_byte 里闸门调用在前、comm_note_peer 在后。
    cc = read(LINK, "comm.c")
    if cc.count("L->peer_ms = L->now_ms_fn ? L->now_ms_fn() : 0u;") != 1:
        fails.append("comm.c 记对端帧时刻的语句必须恰好 1 处")
    gate_call = "    if (comm_rx_gate(L, payload, plen)) return 0;\n"
    note_call = "    comm_note_peer(L);\n"
    if cc.count(gate_call) != 1 or cc.count(note_call) != 1:
        fails.append("comm.c 的闸门调用 / comm_note_peer 调用应当各恰好 1 处")
    elif cc.index(gate_call) > cc.index(note_call):
        fails.append("comm.c 必须先过方向闸门再记对端帧时刻")
    note = body_of(cc, "static void comm_note_peer(comm_link_t *L)")
    if note is None or "L->peer_ms =" not in note or "L->peer_seen = 1;" not in note:
        fails.append("comm.c 对端帧时刻必须记在 comm_note_peer 里（闸门之后唯一的入口）")

    # 3) link_task.c 把它如实转出（时基 = link_now_ms，与 control 任务同为 esp_timer）。
    lt = read(LINK, "link_task.c")
    fn = body_of(lt, "int link_peer_age_ms(uint32_t *age_ms)")
    if fn is None:
        fails.append("link_task.c 找不到 link_peer_age_ms")
    else:
        if "comm_peer_last_ms(&s_link, &last)" not in fn:
            fails.append("link_peer_age_ms 必须读 comm_peer_last_ms(&s_link, …)")
        if "link_now_ms() - last" not in fn:
            fails.append("link_peer_age_ms 的帧龄必须用 link_now_ms() 算")
        if "return 0;" not in fn:
            fails.append("link_peer_age_ms：从未收到对端帧必须返回 0")

    # 4) 新文件进了固件构建（不只是主机单测）。
    cm = read(CORE, "CMakeLists.txt")
    for src in ("control_manual.c", "link_loss_guard.c"):
        if '"%s"' % src not in cm:
            fails.append("tcs_core/CMakeLists.txt 没有编入 %s" % src)

    # 5) m1 第 3 层（协议 TCS_PROTO_VER 2）：主控把两路输出方向与电学量装进 0x20 / 0x21
    #    （esp32/main/tcs_snap.c 依赖 RTOS，主机编译不了）。
    import re
    snap = read(ESP, "main", "tcs_snap.c")
    for needle in (
        "tcs_tec_dir_pack(control_tec_dir(1), control_tec_dir(2))",   # 方向来自控制内核
        "m207_elec_get(ch, &e)",                                       # 电学量来自 M207 轮询缓存
        "e.valid ? tcs_elec_pack_v(e.volt) : TCS_ELEC_V_UNKNOWN",      # 取不到 / 太旧 → 未知
        "e.valid ? tcs_elec_pack_i(e.cur)  : TCS_ELEC_I_UNKNOWN",
        ".tec_dir = cy.tec_dir",                                       # 0x20 末尾的 9 字节
        ".tec1_v = cy.tec1_v", ".tec1_i = cy.tec1_i",
        ".tec2_v = cy.tec2_v", ".tec2_i = cy.tec2_i",
        "mask |= TCS_D_TEC_DIR", "mask |= TCS_D_ELEC",                 # 0x21 的两个新 mask 位
    ):
        if needle not in snap:
            fails.append("tcs_snap.c 缺：%s" % needle)
    m = re.search(r"uint8_t pl\[(\d+)\];\s*/\* 全字段", snap)
    if not m or int(m.group(1)) < 31:
        fails.append("tcs_snap.c 的 0x21 载荷缓冲必须放得下全字段（含 m1 的 9 字节，共 31 字节）")

    # 6) 屏端镜像：Core/Src/main.c 在 0x20 与 0x21 两个入口都把新字段落进镜像；POST 的 VER 自检项随版本号同改
    #    （main.c / post.c 依赖 HAL，主机编译不了；换算本身在 link_snap.h，由 tests/test_proto_m1.c 直接编）。
    H7 = os.path.normpath(os.path.join(ESP, "..", "project_tcs"))
    mainc = read(H7, "Core", "Src", "main.c")
    for needle in (
        "tcs_link_tec_set_dirs(&s_tec, s->tec_dir)",
        "tcs_link_tec_set_elec(&s_tec, s->tec1_v, s->tec1_i, s->tec2_v, s->tec2_i)",
        "if (mask & TCS_D_TEC_DIR) tcs_link_tec_set_dirs(&s_tec, d.tec_dir)",
        "if (mask & TCS_D_ELEC)    tcs_link_tec_set_elec(&s_tec, d.tec1_v, d.tec1_i, d.tec2_v, d.tec2_i)",
        "s_last_snap.tec_dir != s.tec_dir",                           # 输出方向变化 = 看得见的状态变化
    ):
        if needle not in mainc:
            fails.append("H743 Core/Src/main.c 缺：%s" % needle)
    if "(TCS_PROTO_VER == 4u)" not in read(H7, "App", "tcs", "post.c"):
        fails.append("屏端 POST 的 VER 自检项必须与 TCS_PROTO_VER 同步（== 4u）")

    # 7) S 线 i3（2026-11-26；P1-09 收口；协议 TCS_PROTO_VER 3）：0x20 末尾的 3 字节（命令意图 / 模块回显 /
    #    开关状态是否可信）从控制内核取、落进快照；屏端把它落进镜像，界面据 known 位把 M207 离线的那一路
    #    画成"未知"。这些文件依赖 RTOS / HAL，主机编译不了；判定与换算本身由 tests/test_m207_force.c、
    #    tests/test_control_esp32.c（K19）、project_tcs/tests/test_ui_known.c 直接编。
    for needle in (
        "c->tec_cmd   = (uint8_t)((control_tec_cmd(1) ? 1u : 0u) | (control_tec_cmd(2) ? 2u : 0u));",
        "c->tec_act   = (uint8_t)((control_tec_act(1) ? 1u : 0u) | (control_tec_act(2) ? 2u : 0u));",
        "c->tec_known = (uint8_t)(control_tec_known() & 0x03u);",          # 现取现算，不用晚一拍的缓存副本
        ".tec_cmd = cy.tec_cmd, .tec_act = cy.tec_act, .tec_known = cy.tec_known,",
    ):
        if needle not in snap:
            fails.append("tcs_snap.c 缺（i3）：%s" % needle)
    corec = read(CORE, "control.c")
    for needle in (
        "uint8_t control_tec_act(uint8_t ch) { return (ch == 2) ? s_tec_act_on[1] : s_tec_act_on[0]; }",  # 回显是独立字段
        "void control_tec_echo_set(uint8_t ch, uint8_t on)",
        "if (!(tec_known_now() & (uint8_t)(1u << (ch - 1u)))) return TEC_DIR_PAUSE;",                    # 状态未知 → 方向是暂停
    ):
        if needle not in corec:
            fails.append("tcs_core/control.c 缺（i3）：%s" % needle)
    m207c = read(ESP, "components", "tcs_m207", "m207_core.c")
    for needle in (
        "int m207_tec_force(uint8_t ch, uint8_t on)",                       # 安全关断通道：离线也受理
        "if (s_lane[ch].hold || !cmd_on || !echo_on) {",                    # 复联先补发关断：保持位 / 命令意图 / 回显
        "control_tec_echo_set((uint8_t)r.module, (uint8_t)(r.value != 0.0f));",  # M207 服务回 TCSW? 时写回显
    ):
        if needle not in m207c:
            fails.append("tcs_m207/m207_core.c 缺（i3）：%s" % needle)
    if ".tec_force = op_tec_force," not in read(ESP, "main", "main.c"):
        fails.append("esp32/main/main.c 没有接 .tec_force（SAFE 的关断退回普通队列，模块离线时送不到执行器）")
    for needle in ("tcs_link_tec_set_state(&s_tec, s->tec_cmd, s->tec_act, s->tec_known)",):
        if needle not in mainc:
            fails.append("H743 Core/Src/main.c 缺（i3）：%s" % needle)
    tuic = read(H7, "App", "lvgl_ui", "tui.c")
    p0c = read(H7, "App", "lvgl_ui", "tui_p0.c")
    for needle in ("s_in.tec_known = t.known",):
        if needle not in tuic:
            fails.append("H743 App/lvgl_ui/tui.c 缺（i3）：%s" % needle)
    for needle in ("if (module == UI_SRC_UNKNOWN || !known)", "UI_H_TECK"):
        if needle not in p0c:
            fails.append("H743 App/lvgl_ui/tui_p0.c 缺（i3）：首页 TEC 胶囊没有跟着开关状态是否可信走：%s" % needle)

    # 8) S 线 i3（P1-12 的另一半）：link_start / web_start 带返回值并进启动汇总——原来是 void 接口，
    #    启动汇总只能记成"未核实"，链路任务 / WS 推送任务没起来时照样打 all up。
    #    link_task.c 原样编译的主机用例在 tests/test_link_dir.c 末尾；web 侧依赖 httpd，只有这条源码门禁。
    linkc = read(LINK, "link_task.c")
    for needle in (
        "esp_err_t link_start(void)",
        "return ESP_ERR_NO_MEM;",                       # 任务没建成：带出去
        "uart_driver_delete(LINK_UART);",               # 并把 UART 驱动卸掉
    ):
        if needle not in linkc:
            fails.append("tcs_link/link_task.c 缺（i3）：%s" % needle)
    wsc = read(ESP, "components", "tcs_web", "websocket.c")
    for needle in ("esp_err_t ws_init(httpd_handle_t hd)", "return ESP_ERR_NO_MEM;"):
        if needle not in wsc:
            fails.append("tcs_web/websocket.c 缺（i3）：%s" % needle)
    httpc = read(ESP, "components", "tcs_web", "http_server.c")
    for needle in ("esp_err_t web_start(void)", "return ws_init(s_httpd);"):
        if needle not in httpc:
            fails.append("tcs_web/http_server.c 缺（i3）：%s" % needle)
    if httpc.count("ws_init(") != 1:
        fails.append("tcs_web/http_server.c：web_start 只能调一次 ws_init（调两次会起两个推送任务）")
    mainesp = read(ESP, "main", "main.c")
    for needle in ("svc_note(&svc, SVC_BIT_LINK, link_start());", "svc_note(&svc, SVC_BIT_WEB, web_start());"):
        if needle not in mainesp:
            fails.append("esp32/main/main.c 缺（i3）：%s" % needle)
    for stale in ("svc_unverified(&svc, SVC_BIT_LINK)", "svc_unverified(&svc, SVC_BIT_WEB)"):
        if stale in mainesp:
            fails.append("esp32/main/main.c 还在把 link / web 记成未核实：%s" % stale)
    if mainesp.count("link_start()") != 1:
        fails.append("esp32/main/main.c：link_start 只能调一次（重入会重复安装 UART 驱动）")

    # 9) S 线 i3（M09-F-09 的注入档口径）：注入源在生效的那一路不判卡死——hook 从 main.c 接，
    #    交付档不接（NULL）。同时钉住 control.c 里那四行变异锚点的原文（i3b 的约束）。
    if ".stuck_exempt = op_stuck_exempt," not in mainesp:
        fails.append("esp32/main/main.c 缺（i3）：没有把注入状态接进 control_ops.stuck_exempt")
    if "#if CONFIG_TCS_SIM" not in mainesp or "return m207_sim_water_active();" not in mainesp:
        fails.append("esp32/main/main.c 缺（i3）：op_stuck_exempt 必须在 CONFIG_TCS_SIM 档里按路问注入源")
    corec2 = read(CORE, "control.c")
    coreh2 = read(CORE, "control.h")
    for needle in (
        # WP-ZONE（2026-12-10）：体温那一路的卡死判据停用（自动模式不再读真实体温），它的注入豁免一并退役；
        # 水温两路的豁免留着（TC2 那一路原先漏钉，一起钉上）
        "        if (tc2_stuck  && stuck_src_injected(2u)) tc2_stuck  = 0;",
        "        if (tc1_stuck  && stuck_src_injected(2u)) tc1_stuck  = 0;",
    ):
        if needle not in corec2:
            fails.append("tcs_core/control.c 缺（i3）：%s" % needle)
    if "uint8_t (*stuck_exempt)(uint8_t ch);" not in coreh2:
        fails.append("tcs_core/control.h 缺（i3）：control_ops_t 没有 stuck_exempt")
    m207c2 = read(ESP, "components", "tcs_m207", "m207_core.c")
    for needle in ("void m207_sim_water(uint8_t ch, float c)", "uint8_t m207_sim_water_active(void)"):
        if needle not in m207c2:
            fails.append("tcs_m207/m207_core.c 缺（i3）：%s" % needle)
    con = read(ESP, "main", "tcs_console.c")
    for needle in ('{ .command="water",', "static int cmd_water(int argc, char **argv)"):
        if needle not in con:
            fails.append("esp32/main/tcs_console.c 缺（i3）：%s" % needle)
    # 变异锚点原文（i3b：这四行不许动）
    for anchor in (
        "tc1_stuck  = (uint8_t)(s_tec_cmd_on[0] && stuck_is(&s_stuck_tc1, now_ms, s_tec_on_since[0]));",
        "tc1_stuck  = (uint8_t)(tc1_stuck && stuck_water_is(&s_stuck_tc1, now_ms));",
        "#define CTRL_STUCK_WINDOW_MS    30000u",
        "#define CTRL_STUCK_WATER_WINDOW_MS 600000u",
    ):
        if corec2.count(anchor) != 1:
            fails.append("tcs_core/control.c 的变异锚点被改了（i3b 要求原文不动）：%s" % anchor)

    # 10) S 线 i3（条目 8）：mstat —— 模块保护状态与读数抖动的只读出口；最长连续时长在 control.c 里、
    #     实现体与导出都进 #if（交付档不编译），命令的帮助文本进 verify_prod_clean 的禁入清单。
    for needle in ("uint32_t control_stuck_max_ms(uint8_t which, uint32_t now_ms)",
                   "static uint32_t   s_stuck_max_ms[3];"):
        if needle not in corec2:
            fails.append("tcs_core/control.c 缺（i3）：%s" % needle)
    # R8-06：TC1 / TC2 两路水温分开统计（原先共用 [1]，mstat 的 water max 分不清是哪一路）
    if "stuck_feed(&s_stuck_tc2, g_tcs.tc2_act, now_ms, m207_src_ok, 2u)" not in corec2:
        fails.append("tcs_core/control.c 缺（R8-06）：TC2 水温没有单独的一路统计")
    if "uint32_t control_stuck_max_ms(uint8_t which, uint32_t now_ms);" not in coreh2:
        fails.append("tcs_core/control.h 缺（i3）：control_stuck_max_ms 没声明")
    for needle in ('{ .command="mstat",', "static int cmd_mstat(int argc, char **argv)"):
        if needle not in con:
            fails.append("esp32/main/tcs_console.c 缺（i3）：%s" % needle)
    vpc = read(ESP, os.pardir, "project_tcs", "tools", "site", "verify_prod_clean.py")
    if '"mstat":' not in vpc or "读数抖动" not in vpc:
        fails.append("verify_prod_clean.py 缺（i3）：mstat 的帮助文本没进禁入清单")

    # 11) S 线 i3（条目 11）：协议版本不配对——屏端单独计数 + 横幅换文案（行为仍是断链那套）。
    h7c = read(H7, "Core", "Src", "main.c")
    h7con = read(H7, "App", "tcs", "console.c")
    h7ls = read(H7, "App", "comm", "link_snap.h")
    h7tui = read(H7, "App", "lvgl_ui", "tui.c")
    h7uih = read(H7, "App", "lvgl_ui", "ui_model.h")
    h7uim = read(H7, "App", "lvgl_ui", "ui_model.c")
    if "s_snap_ver_reject++" not in h7c or "uint32_t tcs_link_snap_ver_rejects(void)" not in h7c:
        fails.append("H743 Core/Src/main.c 缺（i3）：被版本校验拒掉的快照没有单独计数")
    if "tcs_link_snap_ver_rejects(void);" not in h7ls:
        fails.append("H743 App/comm/link_snap.h 缺（i3）：版本拒收计数的读接口")
    if "vr=%lu" not in h7con or "tcs_link_snap_ver_rejects()" not in h7con:
        fails.append("H743 App/tcs/console.c 缺（i3）：stat 行没有打印 vr=")
    if "ui_vr_mismatch(&s_vr, tcs_link_snap_ver_rejects(), s_in.now_ms)" not in h7tui:
        fails.append("H743 App/lvgl_ui/tui.c 缺（i3）：没有把版本拒收计数喂给界面纯逻辑")
    for needle in ("UI_BN_VER_MISMATCH", "uint8_t ui_vr_mismatch(ui_vr_t *v, uint32_t cnt, uint32_t now_ms);"):
        if needle not in h7uih:
            fails.append("H743 App/lvgl_ui/ui_model.h 缺（i3）：%s" % needle)
    if "主控固件与屏不匹配" not in h7uim or "in->ver_mismatch" not in h7uim:
        fails.append("H743 App/lvgl_ui/ui_model.c 缺（i3）：版本不配对的横幅文案没有接上")

    # 12) S 线 i3（条目 7，X06-F-09 的余项）：README 不再声称某个固件版本号，指向唯一源
    rd = read(ESP, os.pardir, "README.md")
    if "protocol/tcs_version.h" not in rd:
        fails.append("README.md 缺（i3）：固件版本应以 protocol/tcs_version.h 为唯一源")
    if "现行版本 fw/网页 v" in rd:
        fails.append("README.md 还在声称某个现行固件版本号（改一处、全仓同步的机制会被它绕开）")

    # 13) S 线 i3（条目 12）：真机脚本的护栏进了仓库（site_lib.sh 的 guard / FLASH）+ 现场工具 README 有规则
    sl = read(H7, "tools", "site", "site_lib.sh")
    for needle in ("guard() {", "FLASH() {", "REBUILT", "**会先构建再烧**"):
        if needle not in sl:
            fails.append("project_tcs/tools/site/site_lib.sh 缺（i3）：%s" % needle)
    srd = read(H7, "tools", "site", "README.md")
    if "真机脚本的护栏" not in srd or "site_lib.sh" not in srd or "不改同一个工作树" not in srd:
        fails.append("project_tcs/tools/site/README.md 缺（i3）：真机脚本的规则没有写进现场工具页")

    # 14) S 线 i3（条目 5，M09-F-06）：布防语义写进规格；屏上"参数校验失败"横幅写清后果
    #     读的是现行正典（版本号最高的那一份；WP-ZONE 起为 v1.4、WP-UCON（2026-12-10 第二批）起为 v1.5——
    #     复制法，v1.2 的原文都在里面）
    spec = read(H7, os.pardir, "docs", "现行规格说明书_v1.5.md")
    if "自动布防的第三个条件" not in spec or "不会自动布防" not in spec or "参数存储故障期间没有传感器保护" not in spec:
        fails.append("规格说明书缺（i3）：M09-F-06 的布防语义（镜像坏 / NVS 写失败 ⇒ 不自动布防、无传感器保护）")
    if "重新设定后恢复保护" not in h7uim:
        fails.append("H743 App/lvgl_ui/ui_model.c 缺（i3）：参数存储故障的横幅没有写清后果")

    # 15) WP-ZONE（2026-12-10，老师新要求）：分区体温 / 阀接到快照、命令分发与控制台——这几处只在目标板上跑，
    #     主机测不到，逐字核对。快照任务没取分区副本 = 屏上四个分区一直是 36.5 / 阀全关；
    #     esp_on_cmd 不认返回值 1 = 到范围端点的那一下回成 BAD_ID（屏端按"未知命令"提示）。
    snapc = read(ESP, "main", "tcs_snap.c")
    for needle in ("control_zone_view(&c->zv);", "for (int i = 0; i < 4; i++) d->zone[i] = c->zv.temp_c[i];",
                   "d->valve  = c->zv.valve;", "d->zflags = c->zv.zflags;",
                   "if (now.zone[i] != s_last.zone[i]) mask |= TCS_D_ZONE;",
                   "if (now.valve != s_last.valve || now.zflags != s_last.zflags) mask |= TCS_D_VALVE;",
                   "uint8_t pl[48];", ".valve = cy.zv.valve, .zflags = cy.zv.zflags,"):
        if needle not in snapc:
            fails.append("esp32/main/tcs_snap.c 缺（WP-ZONE）：%s" % needle)
    mainc = read(ESP, "main", "main.c")
    _a = mainc.find("static void esp_on_cmd(")
    _b = mainc.find("static void esp_on_setparam(")
    oncmd = mainc[_a:_b] if (_a >= 0 and _b > _a) else ""     # 只看 esp_on_cmd 自己的函数体
    if not oncmd:
        fails.append("esp32/main/main.c 缺（WP-ZONE）：找不到 esp_on_cmd")
    # 顺序也要对：先分发、-2 → BUSY、1 → CLAMP、其它非 0 → BAD_ID、0 → OK。
    # "非 0" 那一支排在 cr == 1 之前 = CLAMP 不可达（端点那一下回成 BAD_ID）——2026-12-10 真出过，所以连顺序一起钉。
    # CLAMP 支与 st = TCS_ACK_CLAMP; 之间隔着注释，三段各自计数、不跨行拼。
    oncmd = oncmd.replace("\r\n", "\n")
    if oncmd:
        pos = []
        for needle in ("int cr = control_apply_cmd_src(cmd, PARAM_SRC_TOUCH);",
                       "if (cr == -2) {\n            st = TCS_ACK_BUSY;",
                       "} else if (cr == 1) {", "st = TCS_ACK_CLAMP;",
                       "} else if (cr != 0) {\n            st = TCS_ACK_BAD_ID;"):
            if oncmd.count(needle) != 1:
                fails.append("esp32/main/main.c 的 esp_on_cmd 缺或重复（WP-ZONE）：%r" % needle)
            pos.append(oncmd.find(needle))
        if all(p >= 0 for p in pos) and pos != sorted(pos):
            fails.append("esp32/main/main.c 的 esp_on_cmd（WP-ZONE）：分支顺序必须是 分发 → -2 BUSY → 1 CLAMP → 其它非 0 BAD_ID")
        if oncmd.count("cr != 0") != 1:
            fails.append("esp32/main/main.c 的 esp_on_cmd（WP-ZONE）：cr != 0 的分支必须只有一个（多一个在前 = CLAMP 不可达）")
    conc = read(ESP, "main", "tcs_console.c")
    for needle in ('{ .command="zone", .help="分区模拟体温 / 目标 / 分区阀（只读）"',
                   "static int cmd_zone(int argc, char **argv)", "control_zone_view(&zv);"):
        if needle not in conc:
            fails.append("esp32/main/tcs_console.c 缺（WP-ZONE）：%s" % needle)
    # 写操作只能在台架：PROD / 交付档的帮助文本不得带写入口
    if conc.count('zone set <1-4> <°C>') != 1 or conc.count("#if CONFIG_TCS_DIAG\n        { .command=\"zone\"") != 1:
        fails.append("esp32/main/tcs_console.c（WP-ZONE）：zone 的写入口必须整体在 CONFIG_TCS_DIAG 里")
    probec = read(ESP, "main", "r1e_probe.c")
    if "zone1 38.1 -> COOL" not in probec or 'expect_state(CTRL_HEAT, "36.299 -> HEAT")' in probec:
        fails.append("esp32/main/r1e_probe.c（WP-ZONE）：E-21 还按体温滞回向量判（自动模式已不读体温）")


    if fails:
        print("[m1gates] FAIL")
        for f in fails:
            print("  - " + f)
        return 1
    print("[m1gates] PASS (屏链路断开 3 秒 = 急停的接线：控制节拍 → 纯判定 → 急停路径；对端帧时刻在方向闸门之后；"
          "协议 ver3：主控快照带输出方向、电学量与 TEC 开关的命令 / 回显 / 是否可信，屏端落镜像并对未知的一路画未知)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
