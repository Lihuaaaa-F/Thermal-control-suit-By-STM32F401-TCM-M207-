# -*- coding: utf-8 -*-
"""lat_once.py — 单次探针读，量"主控泵输出变化 → 屏上像素变化"的上界 / 下界（对屏端扰动最小的方式）。

背景：probe-rs 每读一次内存，都会让 H743 内核停 H≈0.14~0.18 s（clkprobe2.py 实测），而且停顿在"真正读到内存"之前。
所以连续轮询会把屏端拖慢（约 40% 时间是停的），量出来的时延偏大。这里每次试验只读一次：
  1) 先读一行像素作"旧值"，等 1.5s 让屏端缓过来；
  2) 线程盯主控日志，记下目标日志行到达时刻 T_out；
  3) 在 T_out + offset 时刻起一个 probe-rs 读进程（起点 ta、终点 tb），读到的是"停顿开始那一刻"的画面。
     停顿在进程里的位置不知道：保守认为读到的画面反映的是 ta..tb 之间某一刻（不拿停顿位置去收紧上界）：
       读到"新值" → 变化在 tb 之前已经画好 → 时延 < (tb − T_out)；（停顿只会让屏端更慢，所以不扰动时只会更早画好）
       读到"旧值" → 停顿开始（不早于 ta）时还没画 → 时延 > (ta − T_out)。
只读探针像素 + 经桥给 ESP32 控制台发命令；不写触摸、不点屏、不碰 TEC。
用法：python lat_once.py <offset秒> "<控制台命令>" <x0偶数> <y0> <x1> "<日志行正则>"
输出末行机器可读：ONCE <NEW|OLD> lo=<下界> hi=<上界>（nan 表示该侧没有约束）
"""
import io
import os
import re
import sys
import threading
import time

SITE = r'D:\Espressif\ws\tcs\project_tcs\tools\site'
sys.path.insert(0, SITE)
import site_common as sc  # noqa: E402

LOG = os.path.join(os.environ.get('TEMP', '.'), 'tcs_site', 'esp_out.log')


def main():
    a = sys.argv[1:]
    if len(a) < 6:
        print(__doc__)
        return 2
    offset, cmd = float(a[0]), a[1]
    x0, y0, x1 = int(a[2]), int(a[3]), int(a[4])
    rx = re.compile(a[5])
    assert x0 % 2 == 0 and x1 > x0 and x1 <= 1024
    mb = sc.load_mb()
    base = mb.pr_read('b32', mb.nm_addr('g_shown_fb'), 1)[0]
    addr = base + (y0 * 1024 + x0) * 2
    n = (x1 - x0) // 2
    before = mb.pr_read('b32', addr, n)
    time.sleep(1.5)
    hits = []
    stop = threading.Event()

    def watch():
        f = io.open(LOG, 'r', encoding='utf-8', errors='replace')
        f.seek(0, io.SEEK_END)
        buf = ''
        while not stop.is_set():
            chunk = f.read()
            if chunk:
                buf += chunk
                while '\n' in buf:
                    line, buf = buf.split('\n', 1)
                    if rx.search(line):
                        hits.append((time.time(), line.strip()))
            else:
                time.sleep(0.003)

    th = threading.Thread(target=watch, daemon=True)
    th.start()
    time.sleep(0.3)
    sc.CMD.parent.mkdir(parents=True, exist_ok=True)
    with open(sc.CMD, 'w', encoding='utf-8') as f:
        f.write(cmd + '\n')
    t_drop = time.time()
    while not hits and time.time() - t_drop < 6.0:
        time.sleep(0.002)
    if not hits:
        print('NO LOG LINE within 6s (cmd="%s")' % cmd)
        print('ONCE NONE lo=nan hi=nan')
        stop.set()
        return 1
    t_out = hits[0][0]
    while time.time() < t_out + offset:
        time.sleep(0.001)
    ta = time.time()
    v = mb.pr_read('b32', addr, n)
    tb = time.time()
    stop.set()
    new = list(v) != list(before)
    d = tb - ta
    lo = (ta - t_out) if not new else float('nan')
    hi = (ta - t_out) + d if new else float('nan')
    print('cmd="%s"  log: %s' % (cmd, hits[0][1][:64]))
    print('   probe read started %.3fs after the log line, process %.3fs -> %s'
          % (ta - t_out, d, 'NEW (already painted)' if new else 'OLD (not painted yet)'))
    print('ONCE %s lo=%.3f hi=%.3f' % ('NEW' if new else 'OLD', lo, hi))
    return 0


if __name__ == '__main__':
    sys.exit(main())
