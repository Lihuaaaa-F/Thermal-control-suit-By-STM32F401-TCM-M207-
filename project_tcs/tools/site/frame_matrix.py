#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""frame_matrix.py — 帧矩阵取证（WP-ZONE，2026-12-10；显示安全第 ⑤ 道的主机侧）

每页 × 各种状态各抓一帧真机画面。状态靠台架档的冻结输入摆出来（ui_inject：只在屏上画，不向主控发任何
命令）；调参页的"最长 / 最短数值"用走查命令 200+i / 210+i（直接写屏端注册表镜像，不发帧）；翻页只用
走查命令（g_ui_cmd 3 / 4 / 5 / 11 / 13 / 17），**不注入任何点击**——所以本工具从结构上碰不到执行器。

场景名 = <页>__<状态>。页：home / tune_p1 / tune_p2 / chart / conn / mode_manual / mode_auto。
状态（都在下面的 STATES 里，叠加在"主控在线、模块在"的基准输入上）：
  ok          左冷右热、常规数值、手动模式            auto        自动模式
  flip        冷热名字翻转（TEC1 制热、TEC2 制冷）      max         最长数值（负号、三位功率、99.99 V · 9.99 A、
                                                                 强关告警、四区 42.0 / 目标 40.0、八阀全开）
  bn_estop    急停锁存横幅       bn_overtemp 超温横幅     bn_body     体温探头失联横幅
  bn_m207     模块失联横幅       bn_pumpwarn 强关告警横幅 bn_eeprom   参数校验失败横幅
  bn_sensor   探头开路横幅       bn_mismatch 两端协议不配对横幅
  ctrl_down   主控断开（横幅 + 各页的"未知"画法）       never       上电后从未连上（全 0）
  real        不冻结，屏上此刻真实的输入（留档用）
调参页的 max：四行交替取范围两端（最长 / 最短数值同屏）。

用法：TCS_ELF=build-bench/tcs_main.elf python project_tcs/tools/site/frame_matrix.py [--out 目录] [--only 子串,子串] [--list]
每帧约 50 秒（探针读整屏慢）。结束时解除冻结、回首页。调参页的端点值只是屏端镜像，主控在线时下一轮
参数镜像（约 50 秒内）会把它打回去；不在线时就一直留着——交付档没有这些命令，不影响用户。
"""
import argparse
import os
import struct
import subprocess
import sys
import time

import site_common as sc
import ui_inject

CMD_HOME, CMD_TUNE, CMD_CHART, CMD_CONN, CMD_MODE, CMD_TUNE_PAGE = 13, 3, 4, 5, 17, 11

# 基准输入：主控在线、模块在、体温探头在；左冷右热（tank_hot = 0x02）
BASE = dict(snap_age_ms=100, snap_seq=5, m207_online=1, body_ok=1, sensor_open=0, alarm=0,
            tec_known=3, dir1=1, dir2=2, tec_valid=3, tec_v1=-12.1, tec_i1=3.2, tec_v2=-11.8, tec_i2=2.9,
            tc1_act=15.2, tc2_act=44.8, body=36.6, zone=[36.5, 37.1, 36.9, 36.5], zone_tgt=[36.5] * 4,
            valve=0x18, pump_on=1, pump_mode=0, tank_hot=2, fan=1, mode=0)
ALM = dict(BODY=0x0001, M207=0x0002, ESTOP=0x0004, OVERTEMP=0x0008, EEPROM=0x0010, SENSOR_OPEN=0x0020)
OFF = dict(m207_online=0, tec_known=0, tec_valid=0, tec_v1=0.0, tec_i1=0.0, tec_v2=0.0, tec_i2=0.0)

STATES = {
    "ok": {},
    "auto": dict(mode=1),
    "flip": dict(tank_hot=1, dir1=2, dir2=1, tc1_act=44.8, tc2_act=15.2, tec_v1=-11.8, tec_i1=2.9,
                 tec_v2=-12.1, tec_i2=3.2, valve=0x81),
    "max": dict(tc1_act=-10.0, tc2_act=99.9, body=-10.0, zone=[42.0] * 4, zone_tgt=[40.0] * 4, valve=0xFF,
                tec1=1, tec2=1, tec_v1=-99.99, tec_i1=9.99, tec_v2=-99.99, tec_i2=9.99,
                pump_on=0, pump_mode=0x0A, pump_warn=3),
    "bn_estop": dict(alarm=ALM["ESTOP"], estop_local=1, estop_peer=1, tec1=0, tec2=0, fan=1, pump_on=3, mode=0),
    "bn_overtemp": dict(alarm=ALM["OVERTEMP"], estop_local=0, tec1=0, tec2=0, tc2_act=48.5),
    "bn_body": dict(alarm=ALM["BODY"], body_ok=0),
    "bn_m207": dict(alarm=ALM["M207"], **OFF),
    "bn_pumpwarn": dict(pump_warn=3, pump_on=0, pump_mode=0x0A, tec1=1, tec2=1),
    "bn_eeprom": dict(alarm=ALM["EEPROM"]),
    "bn_sensor": dict(alarm=ALM["SENSOR_OPEN"], sensor_open=1),
    "bn_mismatch": dict(snap_age_ms=9000, ver_mismatch=1, **OFF),
    "ctrl_down": dict(snap_age_ms=9000, **OFF),
}

# (页, 进页的走查命令) —— 模式页要先回首页再进（ui_goto 每次整页重建）
PAGES = {
    "home": [CMD_HOME],
    "tune_p1": [CMD_TUNE],
    "tune_p2": [CMD_TUNE, CMD_TUNE_PAGE],
    "chart": [CMD_CHART],
    "conn": [CMD_CONN],
    "mode_manual": [CMD_HOME, CMD_MODE],
    "mode_auto": [CMD_HOME, CMD_MODE],
}

# 页 × 状态。横幅在每页的画法不同（有的页整体下移），所以关键页各抓一遍；全量是 60 多帧。
MATRIX = [
    "home__ok", "home__auto", "home__flip", "home__max", "home__never", "home__ctrl_down", "home__bn_mismatch",
    "home__bn_estop", "home__bn_overtemp", "home__bn_body", "home__bn_m207", "home__bn_pumpwarn", "home__bn_eeprom",
    "home__bn_sensor", "home__real",
    "tune_p1__ok", "tune_p1__max", "tune_p1__bn_estop", "tune_p1__ctrl_down",
    "tune_p2__ok", "tune_p2__max", "tune_p2__bn_estop", "tune_p2__ctrl_down",
    "chart__ok", "chart__flip", "chart__ctrl_down",
    "conn__ok",
    "mode_manual__ok", "mode_manual__max", "mode_manual__flip", "mode_manual__bn_estop", "mode_manual__bn_pumpwarn",
    "mode_manual__ctrl_down", "mode_manual__never",
    "mode_auto__ok", "mode_auto__max", "mode_auto__flip", "mode_auto__bn_estop", "mode_auto__bn_overtemp",
    "mode_auto__bn_m207", "mode_auto__ctrl_down",
]
# 调参页 max：四行交替取两端（行 i：偶数行取最大、奇数行取最小）
EXTREME = {"tune_p1__max": (200, 210), "tune_p2__max": (204, 214)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(str(sc.SITE_DIR), "frames_zone"))
    ap.add_argument("--only", default="")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    if a.list:
        print("\n".join(MATRIX))
        return 0
    os.makedirs(a.out, exist_ok=True)
    only = [s for s in a.only.split(",") if s]
    todo = [s for s in MATRIX if not only or any(o in s for o in only)]
    mb = sc.load_mb()
    A = {n: mb.nm_addr(n) for n in ("g_ui_cmd",)}
    log = []

    def cmd(n):
        mb.pr_write(A["g_ui_cmd"], struct.pack("<I", n))
        time.sleep(1.7)

    def shot(name):
        p = os.path.join(a.out, name + ".png")
        subprocess.run([sys.executable, "tools/fb_dump.py", p], capture_output=True, check=True)
        return p

    t0 = time.time()
    try:
        ui_inject.release(mb)
        for name in todo:
            page, state = name.split("__")
            if state == "real":
                ui_inject.release(mb)
            else:
                kw = dict(BASE)
                if state == "never":
                    kw = {}
                else:
                    kw.update(STATES[state])
                if page == "mode_auto":
                    kw["mode"] = 1
                ui_inject.freeze(mb, **kw)
            for c in PAGES[page]:
                cmd(c)
            ex = EXTREME.get(name)
            if ex:
                for i in range(4):
                    cmd(ex[i % 2] + i)
            shot(name)
            log.append(name)
            print("[frame_matrix] %-24s %s  (%.0fs)" % (name, time.strftime("%H:%M:%S"), time.time() - t0), flush=True)
    finally:
        ui_inject.release(mb)
        cmd(CMD_HOME)
    print("[frame_matrix] 抓了 %d 帧 → %s" % (len(log), a.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
