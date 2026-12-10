# -*- coding: utf-8 -*-
"""m207p.py <日志> — 只读：列出 [M207P] 统计行的原始样例（前 2 条、后 2 条）与 latency 分布（按 lat_max 归一化计数）。"""
import collections
import io
import re
import sys

t = io.open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()
p = [l for l in t if 'M207P' in l]
print('总行 %d，M207P 行 %d' % (len(t), len(p)))
for l in p[:2] + p[-2:]:
    print(l[:330])
c = collections.Counter()
for l in p:
    m = re.search(r'lat_avg=(\d+)ms.*?lat_max=(\d+)ms', l)
    if m:
        c[(int(m.group(1)), int(m.group(2)))] += 1
    else:
        c['nomatch'] += 1
for k, v in sorted(c.items(), key=lambda kv: -kv[1])[:12]:
    print('%6d  lat_avg/lat_max = %s' % (v, k))
# 其它 M207 告警种类
c2 = collections.Counter()
ex = {}
for l in t:
    if 'M207' in l and 'M207P' not in l:
        s = re.sub(r'^[IWED] \(\d+\) ', '', l)
        k = re.sub(r'-?\d+(\.\d+)?', '#', s)[:100]
        c2[k] += 1
        ex.setdefault(k, l[:260])
print('其它 M207 相关种类 %d' % len(c2))
for k, v in c2.most_common(14):
    print('%7d  %s' % (v, ex[k][:240]))
