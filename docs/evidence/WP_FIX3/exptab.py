# -*- coding: utf-8 -*-
"""exptab.py — 把 exp_elec_sched 的输出整理成一张紧凑表（场景 / 电学量帧 / TEC1 与 TEC2 的龄峰 / 未知占比）。"""
import io
import re
import sys

t = io.open(sys.argv[1], encoding='utf-8', errors='replace').read().splitlines()
rows = []
i = 0
while i < len(t):
    l = t[i]
    if l.startswith('S') and i + 1 < len(t):
        m = re.search(r'电学量帧\s+(\d+)(（停发）)?', l)
        m2 = re.findall(r'龄峰\s+(\d+) 未知\s+([\d.]+)%\(\s*(\d+) 段\) 无值\s+([\d.]+)%', t[i + 1])
        if m and len(m2) == 2:
            rows.append((l.split()[0], l.split(' ', 1)[1].split('  ')[0][:26], int(m.group(1)), bool(m.group(2)), m2[0], m2[1]))
        i += 2
    else:
        i += 1
print('场景 | 电学量帧/1000s | TEC1 龄峰ms 未知% 段数 无值% | TEC2 龄峰ms 未知% 段数 无值%')
for r in rows:
    print('%s %s | %d%s | %s %s%% %s段 %s%% | %s %s%% %s段 %s%%' % (
        r[0], r[1], r[2], '（停发）' if r[3] else '', r[4][0], r[4][1], r[4][2], r[4][3], r[5][0], r[5][1], r[5][2], r[5][3]))
