# -*- coding: utf-8 -*-
"""cal_delta.py — 标定"probe-rs read 进程从启动到真正读到内存"的延迟 a（lat_measure2.py 要用）。

原理：连着读 N 次屏端毫秒计数 uwTick（1ms 走一格）。每次读：进程起点 ta、读到的值 v、进程终点 tb。
真正读到的时刻 r 满足 ta ≤ r ≤ tb，而 v = r + off（off = 屏端时钟 − 电脑时钟，常数）。
  → off ∈ [v − tb, v − ta]，N 次取交集；a = r − ta = v − off − ta 随之有一个区间。
只读一个字，不碰设备别的东西。
"""
import sys
import time

SITE = r'D:\Espressif\ws\tcs\project_tcs\tools\site'
sys.path.insert(0, SITE)
import site_common as sc  # noqa: E402

N = int(sys.argv[1]) if len(sys.argv) > 1 else 16
mb = sc.load_mb()
addr = mb.nm_addr('uwTick')
S = []
for i in range(N):
    ta = time.time()
    v = mb.pr_read('b32', addr, 1)[0]
    tb = time.time()
    S.append((ta, v, tb))
    time.sleep(0.02)
lo = max(v - tb for ta, v, tb in S)
hi = min(v - ta for ta, v, tb in S)
durs = sorted(tb - ta for ta, v, tb in S)
print('probe-rs read duration: min %.3f  median %.3f  max %.3f  (n=%d)' % (durs[0], durs[len(durs) // 2], durs[-1], N))
if lo > hi:
    print('off interval EMPTY (clock mismatch / wrap): lo=%.3f hi=%.3f' % (lo, hi))
    sys.exit(1)
a_min = min((v - hi) - ta for ta, v, tb in S)
a_max = max((v - lo) - ta for ta, v, tb in S)
print('off (screen clock - PC clock): [%.3f, %.3f]  width %.3f s' % (lo, hi, hi - lo))
print('a (process start -> memory actually read): [%.3f, %.3f] s' % (a_min, a_max))
# 每次读相对"进程终点"的位置：读到之后到进程退出还剩多久
e_min = min(tb - (v - lo) for ta, v, tb in S)
e_max = max(tb - (v - hi) for ta, v, tb in S)
print('e (memory read -> process exit):            [%.3f, %.3f] s' % (e_min, e_max))
print('CAL_DELTA a_min=%.3f a_max=%.3f' % (a_min, a_max))
