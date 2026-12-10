# -*- coding: utf-8 -*-
"""m207oor.py <日志> — 只读：电学量相关日志的时间线——"out of range"（被纯化挡掉的读数）与 "not supported"（停发）
按 10 分钟桶计数，并列出停发事件前后的几条 M207 行。"""
import collections
import io
import re
import sys

t = io.open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()
ts = re.compile(r'^[IWED] \((\d+)\)')
oor = []
unsup = []
vals = collections.Counter()
for i, l in enumerate(t):
    m = ts.match(l)
    if not m:
        continue
    ms = int(m.group(1))
    if 'out of range' in l and ('TCACTCUR' in l or 'TCACTVOL' in l):
        oor.append((ms, i, l))
        mm = re.search(r'ch(\d) (TCACT\w+) out of range \(([-\d.]+)\)', l)
        if mm:
            vals[(mm.group(1), mm.group(2), mm.group(3))] += 1
    if 'not supported' in l:
        unsup.append((ms, i, l))
print('日志时长 %.1f 分钟；out-of-range %d 条；not-supported %d 条' % (max(int(ts.match(l).group(1)) for l in t if ts.match(l)) / 60000.0, len(oor), len(unsup)))
print('读数分布（通道, 参数, 值）: 条数')
for k, v in sorted(vals.items(), key=lambda kv: -kv[1])[:12]:
    print('   ch%s %s %s : %d' % (k[0], k[1], k[2], v))
b = collections.Counter()
for ms, i, l in oor:
    b[ms // 600000] += 1
print('out-of-range 按 10 分钟桶：')
print('   ' + ' '.join('%d:%d' % (k, b[k]) for k in sorted(b)))
for ms, i, l in unsup[:6]:
    print('--- 停发 @%.1f 分钟' % (ms / 60000.0))
    for j in range(max(0, i - 2), min(len(t), i + 2)):
        print('   ' + t[j][:230])
