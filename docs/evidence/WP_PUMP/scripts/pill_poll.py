# -*- coding: utf-8 -*-
"""pill_poll.py — 量"主控泵输出 / 设置变化 → 屏上某一行像素变化"的时延，并可把变化后的画面冻住。

只读探针像素 + 经桥给 ESP32 控制台发一条命令；不写触摸注入、不点屏幕上的任何键。
用法（目标页面正在显示；桥在跑；TCS_ELF 指向板上在跑的台架档 ELF）：
    python pill_poll.py "<控制台命令>" <x0> <y0> <x1> [最大等待秒=10] [freeze|revert]
每 ~0.4s 读一次 y0 这一行、x0..x1 的像素。时延区间 =
    [上一次仍是旧值的读结束, 第一次读到新值的读结束] − 命令落盘时刻；分辨率就是一次读取的耗时。
命令落盘到串口发出还有桥的转发延迟（≤0.2s），算在这个上界里。
freeze：读到变化后立刻写 g_lvgl_freeze=1（画面停在变化后的那一帧，之后可以从容 fb_dump）；
       做完取证要写回 0（wvar.py g_lvgl_freeze 0）。
revert：读到变化后继续读，直到这一行回到变化前的样子（命令带 TTL 时 = 到期回自动），报回到旧样的时刻。
x0 必须是偶数（一行按 32 位字读）。
"""
import struct
import sys
import time

SITE = r'D:\Espressif\ws\tcs\project_tcs\tools\site'
sys.path.insert(0, SITE)
import site_common as sc  # noqa: E402


def main():
    a = sys.argv[1:]
    if len(a) < 4:
        print(__doc__)
        return 2
    cmd, x0, y0, x1 = a[0], int(a[1]), int(a[2]), int(a[3])
    wait = float(a[4]) if len(a) > 4 else 10.0
    mode = a[5] if len(a) > 5 else ''
    assert x0 % 2 == 0 and x1 > x0 and x1 <= 1024, 'x0 must be even, 0 < x0 < x1 <= 1024'
    assert mode in ('', 'freeze', 'revert'), 'mode must be freeze or revert'
    mb = sc.load_mb()
    base = mb.pr_read('b32', mb.nm_addr('g_shown_fb'), 1)[0]
    addr = base + (y0 * 1024 + x0) * 2
    n = (x1 - x0) // 2

    def row():
        return mb.pr_read('b32', addr, n)

    before = row()
    print('fb=0x%08X row=%d x=%d..%d words=%d  before[0..3]=%s'
          % (base, y0, x0, x1, n, ['%04X' % v for v in before[:4]]))
    t_a = time.time()
    row()
    t_b = time.time()
    print('probe read takes ~%.2fs per sample' % (t_b - t_a))
    sc.CMD.parent.mkdir(parents=True, exist_ok=True)
    with open(sc.CMD, 'w', encoding='utf-8') as io:
        io.write(cmd + '\n')
    t0 = time.time()
    prev_end = t0
    while True:
        ta = time.time()
        v = row()
        tb = time.time()
        if list(v) != list(before):
            print('CHANGED  cmd="%s"  first-seen-at %.2fs  latency in [%.2f, %.2f] s   now[0..3]=%s'
                  % (cmd, tb - t0, prev_end - t0, tb - t0, ['%04X' % x for x in v[:4]]))
            break
        if tb - t0 > wait:
            print('NO CHANGE within %.1fs (cmd="%s")' % (wait, cmd))
            return 1
        prev_end = tb
        time.sleep(0.03)
    if mode == 'freeze':
        mb.pr_write(mb.nm_addr('g_lvgl_freeze'), struct.pack('<I', 1))
        print('  g_lvgl_freeze=1 written at %.2fs' % (time.time() - t0))
        return 0
    if mode == 'revert':
        prev_end = tb
        while True:
            v = row()
            tb = time.time()
            if list(v) == list(before):
                print('REVERTED cmd="%s"  first-seen-at %.2fs  interval [%.2f, %.2f] s'
                      % (cmd, tb - t0, prev_end - t0, tb - t0))
                return 0
            if tb - t0 > wait + 20.0:
                print('NO REVERT within %.1fs (cmd="%s")' % (wait + 20.0, cmd))
                return 1
            prev_end = tb
            time.sleep(0.03)
    return 0


if __name__ == '__main__':
    sys.exit(main())
