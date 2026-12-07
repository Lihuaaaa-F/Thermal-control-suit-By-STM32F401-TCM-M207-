# -*- coding: utf-8 -*-
"""lat_measure.py — 量"主控泵输出（或设置）变化 → 屏上某一行像素变化"的时延，以主控日志到达时刻为基准。

pill_poll.py 的时延是从"命令落盘"算起的，里面混着串口桥的转发延迟（≤0.2s）。这里另外起一个线程盯着
ESP32 串口日志文件，记下目标日志行（如 "PUMP: ch1 ON"）出现的时刻 T_out；主线程用探针逐次读一行像素。
像素行是按字顺序读的：上一次"全是旧值"的读取说明变化发生在那次读取开始之后，第一次"全是新值"的读取
说明变化发生在它结束之前 → 变化时刻 ∈ (上次读取开始, 本次读取结束]，减去 T_out 即为时延区间。
区间宽度 = 一次探针读取的耗时（probe-rs 每次起进程，约 0.35~0.4s），这是本法子的分辨率。

只读探针像素 + 经桥给 ESP32 控制台发命令；不写触摸、不点屏、不碰 TEC。
用法：python lat_measure.py "<控制台命令>" <x0偶数> <y0> <x1> "<日志行正则>" [最大等待秒=15]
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
    if len(a) < 5:
        print(__doc__)
        return 2
    cmd, x0, y0, x1, pat = a[0], int(a[1]), int(a[2]), int(a[3]), re.compile(a[4])
    wait = float(a[5]) if len(a) > 5 else 15.0
    assert x0 % 2 == 0 and x1 > x0 and x1 <= 1024
    rx = re.compile(pat)

    # 日志监视线程：从文件当前末尾开始，记下每一行命中 regex 的时刻
    hits = []
    stop = threading.Event()

    def watch():
        try:
            f = io.open(LOG, 'r', encoding='utf-8', errors='replace')
        except OSError:
            return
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
                time.sleep(0.01)

    th = threading.Thread(target=watch, daemon=True)
    th.start()

    mb = sc.load_mb()
    base = mb.pr_read('b32', mb.nm_addr('g_shown_fb'), 1)[0]
    addr = base + (y0 * 1024 + x0) * 2
    n = (x1 - x0) // 2

    def row():
        return mb.pr_read('b32', addr, n)

    before = row()
    time.sleep(0.5)                                   # 让日志线程先把 watcher 建起来
    size0 = len(hits)
    sc.CMD.parent.mkdir(parents=True, exist_ok=True)
    with open(sc.CMD, 'w', encoding='utf-8') as f:
        f.write(cmd + '\n')
    t0 = time.time()
    prev_ta = t0
    while True:
        ta = time.time()
        v = row()
        tb = time.time()
        if list(v) != list(before):
            new_hits = hits[size0:]
            if not new_hits:
                print('CHANGED but the log pattern never showed up (cmd="%s")' % cmd)
                return 1
            t_out = new_hits[0][0]
            print('cmd="%s"  log: %s' % (cmd, new_hits[0][1][:80]))
            print('   log line seen at %.2fs after the command was dropped' % (t_out - t0))
            print('   SCREEN CHANGE after the output change: [%.2f, %.2f] s   (probe read ~%.2fs)'
                  % (prev_ta - t_out, tb - t_out, tb - ta))
            stop.set()
            return 0
        if tb - t0 > wait:
            print('NO CHANGE within %.1fs (cmd="%s")' % (wait, cmd))
            stop.set()
            return 1
        prev_ta = ta
        time.sleep(0.02)


if __name__ == '__main__':
    sys.exit(main())
