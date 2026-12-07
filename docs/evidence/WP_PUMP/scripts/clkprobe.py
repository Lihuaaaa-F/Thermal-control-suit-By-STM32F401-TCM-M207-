# -*- coding: utf-8 -*-
"""clkprobe.py — 只读核对屏端时钟：CPU 实际频率（DWT 周期计数）、HAL 毫秒计数的实际速率、HAL 认为的 SystemCoreClock。
每次读 probe-rs 起进程，起点 ta；真正读到内存的时刻 = ta + a（a 相同），所以同一轮里各读数之间的"电脑时间差"
用 ta 之差即可（a 抵消）。只读 3 个变量，不写任何东西。"""
import sys
import time

sys.path.insert(0, r'D:\Espressif\ws\tcs\project_tcs\tools\site')
import site_common as sc  # noqa: E402

sys.stdout.reconfigure(encoding="utf-8")
mb = sc.load_mb()
A = {n: mb.nm_addr(n) for n in ('SystemCoreClock', 'uwTick')}
CYCCNT = 0xE0001004            # DWT_CYCCNT 的固定地址（ITM/DWT 区域）


def rd(addr):
    ta = time.time()
    v = mb.pr_read('b32', addr, 1)[0]
    return ta, v


ta, scc = rd(A['SystemCoreClock'])
print('SystemCoreClock（HAL 认为的 CPU 时钟）= %d Hz' % scc)
rounds = []
for i in range(4):
    t1, c1 = rd(CYCCNT)
    t2, k1 = rd(A['uwTick'])
    time.sleep(1.2)
    t3, c2 = rd(CYCCNT)
    t4, k2 = rd(A['uwTick'])
    dc = (c2 - c1) & 0xFFFFFFFF
    dk = (k2 - k1) & 0xFFFFFFFF
    dt_c = t3 - t1
    dt_k = t4 - t2
    rounds.append((dc / dt_c, dk / dt_k))
    print('第 %d 轮：CPU = %.3f MHz（ΔCYC=%u / %.3fs）；uwTick = %.1f Hz（Δ=%u / %.3fs）'
          % (i + 1, dc / dt_c / 1e6, dc, dt_c, dk / dt_k, dk, dt_k))
f = sorted(r[0] for r in rounds)[len(rounds) // 2]
k = sorted(r[1] for r in rounds)[len(rounds) // 2]
print('中位数：CPU = %.1f MHz；uwTick = %.1f Hz（HAL 设定 1000 Hz）→ 屏端的"1 ms" = %.3f ms 实际时间'
      % (f / 1e6, k, 1000.0 / k))
