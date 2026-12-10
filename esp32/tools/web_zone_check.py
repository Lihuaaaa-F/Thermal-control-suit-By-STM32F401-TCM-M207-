#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""web_zone_check.py — WP-ZONE 网页端的真浏览器检查（本机回环，不需要设备）

用 web_mock.py 起一个模拟台 + headless Chrome（CDP），在 390px 手机视口里逐项点一遍：
  名字跟 TEC 方向走、分区体温加减、手动 / 自动模式下的阀、目标温度、范围端点提示、恢复默认、
  既要冷又要热（两路 TEC 同向：制冷优先，2026-12-10）、中间带保持、急停后阀全关、安全态下各键的可点性、日志里的阀沿、
  窄屏不出横条、触控目标 ≥ 44px、桌面宽度下分区行单行排布、页面无异常。
它证明的是"前端对契约（WS_PROTOCOL.md）的理解与交互没有错"——模拟台与 headless 浏览器都不是真机，
传输层与手机浏览器另由现场检查覆盖。

用法：python esp32/tools/web_zone_check.py [--out <目录>] [--mock-port <端口>]
      默认自己起 web_mock（端口 18128，被占就顺延）并在结束时关掉；截图与结果写到 docs/evidence/WP_ZONE/web/。
      project_tcs/tests/run_all.sh 也跑它，输出改到 project_tcs/build/web_zone/（不弄脏已提交的证据）。
依赖：websocket-client、Chrome（路径可用环境变量 TCS_CHROME 覆盖）。
退出码：0 = 全部 PASS 且页面无异常；1 = 有 FAIL；3 = SKIP（缺 Chrome / websocket-client，原因打印在最前一行——
      门禁里照实报 SKIP 并判红，不静默放行；没有浏览器的机器要跳过就显式设 TCS_WEB_ZONE_CHECK=0）。
"""
import base64
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
ESP = os.path.dirname(HERE)
REPO = os.path.dirname(ESP)
CHROME = os.environ.get("TCS_CHROME") or r"C:\Program Files\Google\Chrome\Application\chrome.exe"

# 页面内执行的检查（整段序列化后送进浏览器）。返回 ["PASS/FAIL 名字  [细节]", …]。
TEST_JS = r"""
async () => {
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const q = (s) => document.querySelector(s), qa = (s) => Array.from(document.querySelectorAll(s));
  const txt = (s) => { const e = q(s); return e ? e.textContent.replace(/\s+/g, ' ').trim() : null; };
  const R = [], seen = [];
  const T = (name, ok, detail) => { R.push((ok ? 'PASS ' : 'FAIL ') + name + (detail !== undefined ? '  [' + detail + ']' : '')); };
  const st = () => (window.TCS.getState().st || {});
  const frames = (n) => window.TCS.lastFrames(n);
  window.addEventListener('error', (e) => seen.push(String(e.message)));
  await sleep(1500);

  // ---- L 版式（390px 手机视口）----
  const over = qa('.zone-row *').filter((e) => e.scrollWidth > e.clientWidth + 1).map((e) => e.className);
  T('L1 窄屏不出横条', document.documentElement.scrollWidth <= window.innerWidth, document.documentElement.scrollWidth + '/' + window.innerWidth);
  T('L2 分区行内文字不溢出', over.length === 0, over.join(','));
  const small = qa('#zones button').filter((b) => b.offsetParent && b.getBoundingClientRect().height < 43.5).map((b) => b.textContent + ':' + Math.round(b.getBoundingClientRect().height));
  T('L3 分区面板触控目标 ≥ 44px', small.length === 0, small.join(','));
  T('L4 窄屏下分区行是两列（阀另起一行）', qa('.zone-row').every((r) => getComputedStyle(r).gridTemplateColumns.split(' ').length === 2));

  // ---- N 名字（开机默认；Z 段之后还会按最后一次真实方向再看一次）----
  T('N0 开机默认左冷右热：冷水箱 / 热水箱、冷水泵 / 热水泵；曲线图例按物理水箱固定叫贴身水箱 / 环境水箱', txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="name-tc2"]') === '热水箱'
    && txt('[data-testid="name-tec1"]') === '冷水箱 TEC' && txt('[data-testid="name-pump1"]') === '冷水泵' && txt('[data-testid="name-pump2"]') === '热水泵'
    && txt('[data-testid="legend-tc1"]') === '贴身水箱' && txt('[data-testid="legend-tc2"]') === '环境水箱');

  // ---- Z 分区面板 ----
  T('Z0 四个分区：腋下 / 前胸 / 后背 / 手臂，体温 36.5、目标 36.5', qa('.zone-row').map((r) => r.querySelector('.zone-name').textContent).join() === '腋下,前胸,后背,手臂'
    && qa('.zbig').every((e) => e.textContent === '36.5') && qa('.ztgt').every((e) => e.textContent === '36.5'));
  T('Z0 "模拟值"标签可见，提示是手动模式的口径', !q('[data-testid="zone-sim"]').classList.contains('hidden') && /^手动模式/.test(txt('[data-testid="zone-hint"]')), txt('[data-testid="zone-hint"]'));
  // ---- G 水箱卡的"设定"（2026-12-10，用户要求：调参直接改变 M207 对应的参数；手动制冷 / 制热目标 1 °C / 45 °C）----
  T('G0 手动模式：冷水箱的设定 = 制冷目标温度（默认 1.0）、热水箱 = 制热目标温度（默认 45.0）',
    /设定 1\.0/.test(txt('[data-testid="sub-tc1"]')) && /设定 45\.0/.test(txt('[data-testid="sub-tc2"]')),
    txt('[data-testid="sub-tc1"]') + ' / ' + txt('[data-testid="sub-tc2"]'));
  T('G0 参数页自动出现这两个参数（0x0F / 0x10，带 − / ＋）', !!q('[data-testid="param-15-plus"]') && !!q('[data-testid="param-16-plus"]'));
  for (let i = 0; i < 16; i++) { q('[data-testid="zone-1-plus"]').click(); await sleep(90); }
  await sleep(700);
  T('Z1 分区 1 加 16 步：36.5 → 38.1（页面与 st 一致）', Math.abs(st().zone[0] - 38.1) < 1e-6 && txt('[data-testid="zone-1-t"]') === '38.1', JSON.stringify(st().zone));
  T('Z1 发出的是命令 24（分区 1 加）', frames(20).filter((f) => f.dir === 'tx' && f.msg.t === 'cmd').every((f) => f.msg.c === 24));
  q('[data-testid="zone-1-valve1"]').click(); await sleep(700);
  T('Z2 手动模式切阀：st.valve bit0 = 1、按钮高亮为"● 冷水阀"', st().valve === 1 && q('[data-testid="zone-1-valve1"]').getAttribute('aria-pressed') === 'true'
    && txt('[data-testid="zone-1-valve1"]') === '● 冷水阀', st().valve + ' ' + txt('[data-testid="zone-1-valve1"]'));
  T('Z2 阀开 → 这一泵转（自动判据含阀）', st().pump1 === 1, st().pump1);
  q('[data-testid="sw-mode"]').click(); await sleep(200);
  q('[data-testid="modal-ok"]').click(); await sleep(1800);
  T('Z3 切到自动：制冷相位（状态 1），冷阀开，TEC1 / TEC2 / 风扇 / 两个泵都开（两路 TEC 同向，不会一冷一热）',
    st().mode === 1 && st().state === 1 && st().valve === 1 && st().tec1 === 1 && st().tec2 === 1 && st().fan === 1 && st().pump1 === 1 && st().pump2 === 1,
    JSON.stringify([st().mode, st().state, st().valve, st().tec1, st().tec2, st().fan, st().pump1, st().pump2]));
  T('Z3 自动模式下阀按钮禁用', qa('.valve').every((b) => b.disabled));
  // 2026-12-10：自动模式设定是主控的安全常量（15 / 45），不看参数；点风扇只提示、不发命令
  // 2026-12-10 晚（两路 TEC 同向）：制冷相位两块都叫冷水箱、都是 15.0；制热相位两块都叫热水箱、都是 45.0
  // 曲线图例不跟方向改（2026-12-10 晚，用户定）：两条线按物理水箱固定叫贴身水箱 / 环境水箱
  T('Z3 自动模式：两路都在制冷 → 两块都叫冷水箱（曲线图例不跟方向改：贴身水箱 / 环境水箱），设定都是主控的安全常量 15.0',
    txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="name-tc2"]') === '冷水箱' && txt('[data-testid="name-tec2"]') === '冷水箱 TEC'
    && txt('[data-testid="legend-tc1"]') === '贴身水箱' && txt('[data-testid="legend-tc2"]') === '环境水箱'
    && /设定 15\.0/.test(txt('[data-testid="sub-tc1"]')) && /设定 15\.0/.test(txt('[data-testid="sub-tc2"]')),
    [txt('[data-testid="name-tc1"]'), txt('[data-testid="name-tc2"]'), txt('[data-testid="sub-tc1"]'), txt('[data-testid="sub-tc2"]')].join(' / '));
  T('Z3 自动模式下泵与阀按两路的角色叫（两块水箱同名之后不能都随水箱叫）：1 号冷水泵、2 号热水泵',
    txt('[data-testid="name-pump1"]') === '冷水泵' && txt('[data-testid="name-pump2"]') === '热水泵'
    && txt('[data-testid="zone-1-valve1"]') === '● 冷水阀' && txt('[data-testid="zone-1-valve2"]') === '○ 热水阀',
    [txt('[data-testid="name-pump1"]'), txt('[data-testid="name-pump2"]'), txt('[data-testid="zone-1-valve1"]'), txt('[data-testid="zone-1-valve2"]')].join(' / '));
  {
    const n0f = frames(40).length;
    q('[data-testid="sw-fan"]').click(); await sleep(400);
    T('Z3 自动模式下点风扇：提示"自动模式下不能手动开关风扇"，不发命令',
      /自动模式下不能手动开关风扇/.test(txt('[data-testid="toast"]')) && !frames(40).slice(n0f).some((f) => f.dir === 'tx' && f.msg.t === 'cmd' && f.msg.c === 5),
      txt('[data-testid="toast"]'));
  }
  const n0 = frames(40).length;
  q('[data-testid="zone-2-valve1"]').click(); await sleep(300);
  T('Z3 自动模式下点阀不发命令', !frames(40).slice(n0).some((f) => f.dir === 'tx' && f.msg.t === 'cmd' && f.msg.c >= 28 && f.msg.c <= 35));
  T('Z3 提示改成自动模式的口径', /^自动模式/.test(txt('[data-testid="zone-hint"]')), txt('[data-testid="zone-hint"]').slice(0, 24));
  for (let i = 0; i < 11; i++) { q('[data-testid="zone-2-minus"]').click(); await sleep(90); }
  await sleep(1500);
  T('Z4 既要冷又要热：两路 TEC 同向、制冷优先——状态仍是 1，要热那个区的热阀（bit4）不开，TEC2 也是制冷（不会一正一反）',
    st().state === 1 && st().valve === 0x01 && st().tec1 === 1 && st().tec2 === 1, JSON.stringify([st().state, st().valve, st().tec1, st().tec2]));
  window.TCS.setTab('device'); await sleep(400);
  T('Z4 设备页"控制状态"显示"制冷"（不再是"制冷 + 制热"）', /制冷/.test(q('#view-device').innerText) && !/制冷 \+ 制热/.test(q('#view-device').innerText));
  window.TCS.setTab('overview'); await sleep(300);
  for (let i = 0; i < 6; i++) { q('[data-testid="zone-1-minus"]').click(); await sleep(90); }
  await sleep(1500);
  T('Z5 中间带保持：分区 1 = 37.5 时冷阀仍开', st().zone[0] === 37.5 && (st().valve & 1) === 1, st().zone[0] + ' valve=' + st().valve);
  q('[data-testid="sw-mode"]').click(); await sleep(900);
  T('Z6 退回手动：TEC / 风扇关，阀保持原状', st().mode === 0 && st().tec1 === 0 && st().tec2 === 0 && st().fan === 0 && st().valve === 0x01,
    JSON.stringify([st().mode, st().tec1, st().tec2, st().fan, st().valve]));
  T('Z6 回到手动后阀又能点', qa('.valve').every((b) => !b.disabled));
  q('[data-testid="zone-3-tgt-plus"]').click(); await sleep(700);
  T('Z7 目标 + 走 set（参数 0x0D）：36.5 → 36.6', txt('[data-testid="zone-3-tgt"]') === '36.6'
    && frames(30).some((f) => f.dir === 'tx' && f.msg.t === 'set' && f.msg.id === 13 && Math.abs(f.msg.v - 36.6) < 1e-9), txt('[data-testid="zone-3-tgt"]'));
  for (let i = 0; i < 65; i++) { q('[data-testid="zone-4-minus"]').click(); await sleep(45); }
  await sleep(900);
  T('Z8 分区 4 减到下限 30.0，减键禁用', st().zone[3] === 30 && q('[data-testid="zone-4-minus"]').disabled, st().zone[3]);
  window.TCS.send({ t: 'cmd', c: 23 }, 'x'); await sleep(700);
  T('Z8 已在下限那一下：主控回 1，页面提示"没有变化"', /没有变化/.test(txt('[data-testid="toast"]')) && /30/.test(txt('[data-testid="toast"]')), txt('[data-testid="toast"]'));
  q('[data-testid="zone-reset"]').click(); await sleep(900);
  T('Z9 体温恢复默认：四个分区回 36.5，阀不动', st().zone.every((z) => z === 36.5) && st().valve === 0x01, JSON.stringify([st().zone, st().valve]));

  // ---- N 名字：手动模式跟各自 TEC 的方向走；自动模式跟相位走（两路同向，2026-12-10 晚）----
  T('N0 自动制冷相位之后回到手动：两路都真的制冷过 → 都叫冷水箱 / 冷水泵（各自方向的记忆）', txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="name-tc2"]') === '冷水箱'
    && txt('[data-testid="name-tec1"]') === '冷水箱 TEC' && txt('[data-testid="name-pump1"]') === '冷水泵' && txt('[data-testid="name-pump2"]') === '冷水泵'
    && txt('[data-testid="legend-tc1"]') === '贴身水箱' && txt('[data-testid="legend-tc2"]') === '环境水箱');
  window.TCS.send({ t: 'set', id: 9, v: 2 }, 'TEC1 手动输出'); await sleep(800);
  T('N1 TEC1 设成制热：这一路改叫热水箱 / 热水泵 / 热水阀（TEC2 没动，仍是冷水箱）', txt('[data-testid="name-tc1"]') === '热水箱' && txt('[data-testid="name-tec1"]') === '热水箱 TEC'
    && txt('[data-testid="name-pump1"]') === '热水泵' && txt('[data-testid="legend-tc1"]') === '贴身水箱' && txt('[data-testid="zone-1-valve1"]') === '● 热水阀'
    && txt('[data-testid="name-tc2"]') === '冷水箱' && txt('[data-testid="name-pump2"]') === '冷水泵',
    [txt('[data-testid="name-tc1"]'), txt('[data-testid="name-pump1"]'), txt('[data-testid="zone-1-valve1"]'), txt('[data-testid="name-tc2"]')].join(' | '));
  window.TCS.send({ t: 'set', id: 9, v: 0 }, 'TEC1 手动输出'); await sleep(800);
  T('N2 TEC1 回到暂停：沿用上一次的名字（热水箱）；它的设定跟着改成制热目标（45.0）',
    txt('[data-testid="name-tc1"]') === '热水箱' && /设定 45\.0/.test(txt('[data-testid="sub-tc1"]')), txt('[data-testid="name-tc1"]') + ' ' + txt('[data-testid="sub-tc1"]'));
  q('[data-testid="sw-mode"]').click(); await sleep(200); q('[data-testid="modal-ok"]').click(); await sleep(1800);
  T('N2b 进自动模式：名字按相位走，不沿用"TEC1 = 热水箱"的记忆——分区 1 的冷阀还开着 → 制冷相位，两块都叫冷水箱、设定都是 15.0',
    st().mode === 1 && st().tec1 === 1 && st().tec2 === 1 && txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="name-tc2"]') === '冷水箱'
    && /设定 15\.0/.test(txt('[data-testid="sub-tc1"]')) && /设定 15\.0/.test(txt('[data-testid="sub-tc2"]')),
    [txt('[data-testid="name-tc1"]'), txt('[data-testid="name-tc2"]'), txt('[data-testid="sub-tc1"]'), txt('[data-testid="sub-tc2"]')].join(' | '));
  q('[data-testid="sw-mode"]').click(); await sleep(900);
  T('N2c 退回手动：名字回到记忆——记忆跟最后一次真实方向走（自动模式里两路都在制冷）→ 都是冷水箱，设定都是制冷目标',
    st().mode === 0 && txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="name-tc2"]') === '冷水箱'
    && /设定 1\.0/.test(txt('[data-testid="sub-tc1"]')) && /设定 1\.0/.test(txt('[data-testid="sub-tc2"]')),
    [txt('[data-testid="name-tc1"]'), txt('[data-testid="name-tc2"]'), txt('[data-testid="sub-tc1"]'), txt('[data-testid="sub-tc2"]')].join(' | '));
  window.TCS.send({ t: 'set', id: 9, v: 1 }, 'TEC1 手动输出'); await sleep(800);
  T('N3 TEC1 回到制冷：冷水箱，设定回到制冷目标', txt('[data-testid="name-tc1"]') === '冷水箱' && txt('[data-testid="zone-1-valve1"]') === '● 冷水阀'
    && /设定 1\.0/.test(txt('[data-testid="sub-tc1"]')), txt('[data-testid="sub-tc1"]'));
  window.TCS.send({ t: 'set', id: 10, v: 2 }, 'TEC2 手动输出'); await sleep(800);
  T('N3b TEC2 设成制热：这一路改叫热水箱 / 热水泵，设定是制热目标（45.0）',
    txt('[data-testid="name-tc2"]') === '热水箱' && txt('[data-testid="name-pump2"]') === '热水泵' && /设定 45\.0/.test(txt('[data-testid="sub-tc2"]')),
    [txt('[data-testid="name-tc2"]'), txt('[data-testid="name-pump2"]'), txt('[data-testid="sub-tc2"]')].join(' | '));
  // 调参页改目标温度：水箱卡的设定跟着变（主控把这两个参数写进 M207 的设定温度）
  window.TCS.send({ t: 'set', id: 15, v: 6.5 }, '制冷目标温度'); await sleep(800);
  window.TCS.send({ t: 'set', id: 16, v: 40 }, '制热目标温度'); await sleep(800);
  T('G1 改了制冷 / 制热目标温度（0x0F → 6.5、0x10 → 40.0）：冷水箱 / 热水箱的设定跟着变',
    /设定 6\.5/.test(txt('[data-testid="sub-tc1"]')) && /设定 40\.0/.test(txt('[data-testid="sub-tc2"]')),
    txt('[data-testid="sub-tc1"]') + ' / ' + txt('[data-testid="sub-tc2"]'));
  window.TCS.send({ t: 'set', id: 15, v: 25 }, '制冷目标温度'); await sleep(700);
  T('G2 制冷目标越界（25）被主控钳到上限 20.0，加键禁用', /设定 20\.0/.test(txt('[data-testid="sub-tc1"]')) && q('[data-testid="param-15-plus"]').disabled,
    txt('[data-testid="sub-tc1"]'));
  window.TCS.send({ t: 'set', id: 15, v: 1 }, '制冷目标温度'); await sleep(700);   // 收尾：回默认
  window.TCS.setTab('log'); await sleep(500);
  const logTxt = q('[data-testid="log-list"]').innerText;
  T('N4 日志里有阀的输出沿，且没有旧名字', /阀\d (开|关)/.test(logTxt) && !/贴身|环境水箱|环境 TEC|环境水泵/.test(logTxt),
    logTxt.split('\n').filter((l) => /阀/.test(l)).slice(0, 2).join(' | '));
  window.TCS.setTab('overview'); await sleep(300);

  // ---- S 急停 / 安全态 ----
  q('[data-testid="btn-estop"]').click(); await sleep(200);
  T('S1 急停确认页写明分区阀全关', /分区阀全关/.test(txt('[data-testid="modal-body"]')), txt('[data-testid="modal-body"]'));
  q('[data-testid="modal-ok"]').click(); await sleep(1200);
  T('S2 急停后：安全态、阀全关、风扇全速', st().state === 3 && st().valve === 0 && st().fan === 1, JSON.stringify([st().state, st().valve, st().fan]));
  T('S3 安全态下阀 / 目标 / 恢复默认不可点', qa('.valve').every((b) => b.disabled) && q('[data-testid="zone-3-tgt-plus"]').disabled && q('[data-testid="zone-reset"]').disabled);
  T('S4 安全态下分区体温 − / ＋ 仍可点（主控照常接受，与屏幕同口径）', qa('.ztemp').every((b) => !b.disabled));
  q('[data-testid="zone-2-plus"]').click(); await sleep(700);
  T('S4 安全态下加分主体温：主控接受', st().zone[1] === 36.6, st().zone[1]);
  // ---- 2026-12-10（用户要求）：手动模式下所有情况都能手动控制——急停后风扇先开着，可以从网页关掉；泵同理 ----
  T('S5 安全态（手动模式）：风扇开关与两泵的键可点；TEC 方向键、切模式仍不可点',
    !q('[data-testid="sw-fan"]').disabled && qa('#pump-mode-1 button, #pump-mode-2 button').every((b) => !b.disabled)
    && qa('.tec-dir button').every((b) => b.disabled) && q('[data-testid="sw-mode"]').disabled);
  q('[data-testid="sw-fan"]').click(); await sleep(1200);
  T('S5 安全态下点风扇：关了，过了重申仍是关，键上写"关"（主控以用户为准）',
    st().fan === 0 && /关/.test(txt('[data-testid="sw-fan"]')) && !/全速/.test(txt('[data-testid="sw-fan"]')), st().fan + ' ' + txt('[data-testid="sw-fan"]'));
  q('#pump-mode-1 button[data-c="14"]').click(); await sleep(1200);
  T('S6 安全态下把 1 号泵设成"关"：它停了；没动的 2 号泵仍被强制运行', st().pump1 === 0 && st().pump2 === 1 && st().pump1_mode === 2,
    JSON.stringify([st().pump1, st().pump2, st().pump1_mode, st().pump2_mode]));
  q('#pump-mode-1 button[data-c="12"]').click(); await sleep(1200);
  T('S6 泵"回自动"= 交还给规则（安全态的规则是强制运行）：1 号泵重新被强制开', st().pump1 === 1 && st().pump1_mode === 0, st().pump1 + ' ' + st().pump1_mode);

  // ---- C 曲线图例（2026-12-10 深夜，用户定：两条水温线按贴身水箱 / 环境水箱固定命名，不跟 TEC 方向改）----
  document.querySelector('.legend').scrollIntoView({ block: 'center' }); await sleep(300);
  {
    const lg = qa('.legend .lg'), box = q('.legend').getBoundingClientRect();
    const inside = (b) => { const r = b.getBoundingClientRect(); return r.left >= 0 && r.right <= window.innerWidth && r.top >= 0 && r.bottom <= window.innerHeight; };
    T('C1 曲线图例三个按钮固定是 贴身水箱 / 环境水箱 / 体温；窄屏（390px）下放得下、不出横条',
      lg.map((b) => b.textContent).join('/') === '贴身水箱/环境水箱/体温' && lg.every(inside)
      && document.documentElement.scrollWidth <= window.innerWidth,
      lg.map((b) => b.textContent + ' ' + Math.round(b.getBoundingClientRect().width) + 'px').join(', ') + '；图例行高 ' + Math.round(box.height));
  }

  T('X1 页面没有 NaN / undefined', !/NaN|undefined/.test(document.body.innerText));
  T('X2 检查期间页面没有脚本异常', seen.length === 0, seen.join('; '));
  return R;
}
"""

# 桌面宽度下的版式检查
DESKTOP_JS = r"""
() => {
  const qa = (s) => Array.from(document.querySelectorAll(s));
  const rows = qa('.zone-row');
  const over = qa('.zone-row *').filter((e) => e.scrollWidth > e.clientWidth + 1).map((e) => e.className);
  return [
    (document.documentElement.scrollWidth <= window.innerWidth ? 'PASS ' : 'FAIL ') + 'D1 桌面宽度不出横条  [' + document.documentElement.scrollWidth + '/' + window.innerWidth + ']',
    (rows.every((r) => getComputedStyle(r).gridTemplateColumns.split(' ').length === 4) ? 'PASS ' : 'FAIL ') + 'D2 桌面宽度下分区行单行排布（四列）',
    (over.length === 0 ? 'PASS ' : 'FAIL ') + 'D3 分区行内文字不溢出  [' + over.join(',') + ']',
    (rows.every((r) => r.getBoundingClientRect().height < 80) ? 'PASS ' : 'FAIL ') + 'D4 单行高度 < 80px  [' + rows.map((r) => Math.round(r.getBoundingClientRect().height)).join() + ']'
  ];
}
"""


def http_json(url, timeout=5):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def port_free(port):
    import socket
    s = socket.socket()
    try:
        s.bind(("127.0.0.1", port))
        return True
    except OSError:
        return False
    finally:
        s.close()


def main():
    args = sys.argv[1:]
    out = os.path.join(REPO, "docs", "evidence", "WP_ZONE", "web")
    mock_port = 18128
    i = 0
    while i < len(args):
        if args[i] == "--out" and i + 1 < len(args):
            out = os.path.abspath(args[i + 1]); i += 2
        elif args[i] == "--mock-port" and i + 1 < len(args):
            mock_port = int(args[i + 1]); i += 2
        else:
            sys.exit("usage: web_zone_check.py [--out <dir>] [--mock-port <port>]")
    while not port_free(mock_port):
        mock_port += 1
    cdp_port = 9335
    while not port_free(cdp_port):
        cdp_port += 1
    # 依赖先查、子进程后起：缺了就明说 SKIP（退出码 3），不让半截的 mock / 浏览器留在后面
    if not os.path.isfile(CHROME):
        print("[zone_web] SKIP: 找不到 Chrome：%s（可用环境变量 TCS_CHROME 覆盖路径）" % CHROME)
        return 3
    try:
        import websocket
    except ImportError:
        print("[zone_web] SKIP: 缺 websocket-client（python -m pip install websocket-client）")
        return 3
    os.makedirs(out, exist_ok=True)
    mock = subprocess.Popen([sys.executable, os.path.join(HERE, "web_mock.py"), str(mock_port)], cwd=ESP,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    prof = tempfile.mkdtemp(prefix="tcs_zone_prof_")
    dbg = subprocess.Popen([CHROME, "--headless=new", "--disable-gpu", "--no-sandbox",
                            "--remote-debugging-port=%d" % cdp_port, "--remote-allow-origins=*",
                            "--window-size=390,844", "--user-data-dir=" + prof],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    results, errors = [], []
    rc = 1
    try:
        base = "http://127.0.0.1:%d" % mock_port
        for _ in range(60):
            time.sleep(0.25)
            try:
                http_json(base + "/__audit")
                break
            except Exception:
                continue
        ws_url = None
        for _ in range(60):
            time.sleep(0.25)
            try:
                pages = [t for t in http_json("http://127.0.0.1:%d/json" % cdp_port) if t.get("type") == "page"]
                if pages:
                    ws_url = pages[0]["webSocketDebuggerUrl"]
                    break
            except Exception:
                continue
        if not ws_url:
            print("[zone_web] FAIL: CDP 连接失败")
            return 1
        ws = websocket.create_connection(ws_url, timeout=180)
        ws.settimeout(180)
        _id = [0]

        def call(method, **params):
            _id[0] += 1
            ws.send(json.dumps({"id": _id[0], "method": method, "params": params}))
            while True:
                msg = json.loads(ws.recv())
                if msg.get("id") == _id[0]:
                    if "error" in msg:
                        raise RuntimeError("%s: %s" % (method, msg["error"]))
                    return msg["result"]
                m = msg.get("method")
                if m == "Runtime.exceptionThrown":
                    d = msg["params"]["exceptionDetails"]
                    errors.append("exception: " + str(d.get("exception", {}).get("description") or d.get("text")))
                elif m == "Runtime.consoleAPICalled" and msg["params"].get("type") == "error":
                    errors.append("console.error: " + " ".join(str(a.get("value", a.get("description"))) for a in msg["params"].get("args", [])))
                elif m == "Log.entryAdded" and msg["params"]["entry"].get("level") == "error":
                    errors.append("log: " + msg["params"]["entry"].get("text", ""))

        def evaluate(expr, await_promise=False):
            r = call("Runtime.evaluate", expression=expr, awaitPromise=await_promise, returnByValue=True)
            if "exceptionDetails" in r:
                raise RuntimeError("页面内脚本异常: %s" % json.dumps(r["exceptionDetails"])[:400])
            return r["result"].get("value")

        def metrics(width, height, mobile):
            call("Emulation.setDeviceMetricsOverride", width=width, height=height, deviceScaleFactor=2 if mobile else 1, mobile=mobile)

        def shot(name):
            r = call("Page.captureScreenshot", format="png")
            with open(os.path.join(out, name), "wb") as f:
                f.write(base64.b64decode(r["data"]))

        call("Runtime.enable")
        call("Log.enable")
        call("Page.enable")
        metrics(390, 844, True)
        call("Page.navigate", url=base + "/")
        for _ in range(80):                           # 等注册表与首帧状态到达
            time.sleep(0.25)
            try:
                if evaluate("(document.querySelectorAll('#params .prow').length > 0 && window.TCS && window.TCS.getState().conn === 'open')"):
                    break
            except Exception:
                continue
        # 证据截图先拍：此刻还是刚上电的健康状态（手动模式、阀全关），页面上没有提示条盖着。
        # 交互检查放在后面——它一路把状态改到急停锁存，拍完的页面不适合当证据。
        evaluate("document.querySelector('[data-testid=\"card-tc1\"]').scrollIntoView({block: 'start'}); window.scrollBy(0, -70); 1")
        shot("zone_web_mobile_top.png")
        evaluate("document.querySelector('.zone-list').scrollIntoView({block: 'start'}); window.scrollBy(0, -120); 1")
        time.sleep(0.4)
        shot("zone_web_mobile_zones.png")
        metrics(1280, 900, False)
        time.sleep(0.6)
        results += evaluate("(" + DESKTOP_JS + ")()")
        evaluate("window.scrollTo(0, 0); 1")
        time.sleep(0.4)
        shot("zone_web_desktop.png")
        metrics(390, 844, True)
        time.sleep(0.5)
        # 交互检查分两段：前一段走到"自动模式、既要冷又要热（两路同向：制冷优先）、只有冷阀开着"，拍一张工作状态下的面板，再接着跑完
        _k = TEST_JS.index("  for (let i = 0; i < 6; i++)")
        _part_a = "(" + TEST_JS[:_k] + "  return R;\n})()"            # 前半段自己补上 return 与函数结尾
        results += evaluate(_part_a, True)   # 表达式是个函数：要调用它，awaitPromise 才等得到结果
        if not results:
            results = ["FAIL X9 页面内检查没有产出结果（脚本没跑起来）"]
        evaluate("document.querySelector('.zone-list').scrollIntoView({block: 'start'}); window.scrollBy(0, -120); 1")
        time.sleep(0.4)
        shot("zone_web_mobile_zones_active.png")
        # 曲线图例（2026-12-10 深夜）：此刻是自动模式制冷相位——两张卡都叫冷水箱，图例仍是 贴身水箱 / 环境水箱。拍一张留证
        evaluate("document.querySelector('.legend').scrollIntoView({block: 'center'}); 1")
        time.sleep(0.4)
        shot("zone_web_mobile_legend.png")
        evaluate("window.scrollTo(0, 0); 1")
        time.sleep(0.3)
        _part_b = "(" + TEST_JS[:TEST_JS.index("  // ---- L 版式")] + TEST_JS[_k:] + ")()"   # 后半段：同一段开头（辅助函数）+ 剩下的检查
        results += evaluate(_part_b, True)
        ws.close()
        ok = all(x.startswith("PASS ") for x in results) and not errors
        for x in results:
            print("  " + x)
        print("  %s X0 页面无异常（异常 / console.error / error 级日志）%s" % ("PASS" if not errors else "FAIL", ("  [" + " | ".join(errors[:3]) + "]") if errors else ""))
        with open(os.path.join(out, "zone_web_check.json"), "w", encoding="utf-8") as f:
            json.dump({"results": results, "errors": errors, "mock_port": mock_port}, f, ensure_ascii=False, indent=1)
        print("[zone_web] %s → %s（zone_web_mobile_top.png / zone_web_mobile_zones.png / zone_web_mobile_zones_active.png / "
              "zone_web_mobile_legend.png / zone_web_desktop.png / zone_web_check.json）" % ("ALL PASS" if ok else "HAS FAIL", out))
        rc = 0 if ok else 1
    finally:
        dbg.terminate()
        mock.terminate()
        try:
            dbg.wait(timeout=5)
        except Exception:
            dbg.kill()
        try:
            mock.wait(timeout=5)
        except Exception:
            mock.kill()
        shutil.rmtree(prof, ignore_errors=True)
    return rc


if __name__ == "__main__":
    sys.exit(main())
