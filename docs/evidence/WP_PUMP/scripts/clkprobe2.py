# -*- coding: utf-8 -*-
"""clkprobe2.py — 分辨"屏端 CPU 真的只有 ~400MHz"还是"probe-rs 每次接入让内核停 ~0.16s"：
两次读 DWT->CYCCNT 之间隔一段长的电脑时间（中间只有第二次读的那一次接入）。
  若时钟真是 400MHz：任何间隔下算出来都 ≈400MHz；
  若是接入让内核停 H 秒：算出来的频率随间隔拉长趋近真实时钟，损失的绝对时间不变（= H）。
只读，不写。"""
import sys
import time

sys.path.insert(0, r'D:\Espressif\ws\tcs\project_tcs\tools\site')
import site_common as sc  # noqa: E402

sys.stdout.reconfigure(encoding="utf-8")
mb = sc.load_mb()
CYCCNT = 0xE0001004


def rd(addr):
    ta = time.time()
    v = mb.pr_read('b32', addr, 1)[0]
    return ta, v


F_NOM = 480e6
t1, c1 = rd(CYCCNT)
prev_t, prev_c = t1, c1
for gap in (1.0, 3.0, 5.0, 1.0, 5.0):
    time.sleep(gap)
    t2, c2 = rd(CYCCNT)
    dt = t2 - prev_t
    dc = (c2 - prev_c) & 0xFFFFFFFF
    print('间隔 %.3fs：ΔCYC=%12u → 表观 %.1f MHz；按 480MHz 折算内核"没在走"的时间 = %.3f s'
          % (dt, dc, dc / dt / 1e6, dt - dc / F_NOM))
    prev_t, prev_c = t2, c2
