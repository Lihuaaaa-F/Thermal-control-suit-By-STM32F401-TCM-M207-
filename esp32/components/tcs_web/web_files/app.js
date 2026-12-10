/* app.js — thermal suit web console (protocol: WS_PROTOCOL.md v2).
 * store is the single state source. handleMessage(msg) is the single entry for WS frames and HTTP
 * snapshots and dispatches on msg.t. render*() read the store and patch text nodes only.
 * WS: reconnect after 1/2/4/8/10 s with a countdown; no st for 2 s => data marked stale; no frame
 * of any kind for 10 s => the socket is treated as dead and a new one is opened. set/cmd carry a
 * client ref and count as done only on their pv/ack.
 */
(function () {
  'use strict';

  const VERSION = '2.1.0', TABS = ['overview', 'params', 'device', 'log'], BACKOFF = [1, 2, 4, 8, 10];
  // every timing/limit in one place, with where it comes from
  const T = {
    ackMs: 1500,        // set/cmd: no pv/ack with our ref by then => "未确认" (ARQ on the device side is 0.5 s x 3)
    staleMs: 2000,      // no st for this long while "open" => mark the data stale (the device pushes every 0.5 s)
    silentMs: 10000,    // no frame at all for this long => the socket is dead (the device answers a ping within 1 s)
    tickMs: 500,        // housekeeping interval
    pingMs: 5000,       // ping interval, measures the round-trip time
    toastMs: 2500,      // one toast stays this long
    keepMs: 1860000,    // chart history: 31 min (the 30 min window needs a point just before its left edge)
    sampleMs: 1000,     // one chart sample per second (about 1800 per 30 min)
    hardCutC: 48,       // over-temperature hard cut-off (control.h ALM_OVERTEMP_HARD_C)
    rttWarnMs: 100, rttBadMs: 400
  };
  const CMD = { 1: 'TEC1 开', 2: 'TEC1 关', 3: 'TEC2 开', 4: 'TEC2 关', 5: '风扇切换', 6: '切到自动', 7: '切到手动', 8: '急停', 9: '解除报警', 10: '保存到模块',
    /* WP-PUMP：双水泵三态（12..17，与 protocol/tcs_proto.h 的 TCS_CMD_P* 对应）。1 号泵 = TEC1 那一路的水泵；
     * WP-ZONE（20..36：分区体温加减 / 分区阀切换 / 模拟体温恢复默认）的名字随水箱走，见 zoneCmdName。*/
    12: '1 号泵 回自动', 13: '1 号泵 强制开', 14: '1 号泵 强制关', 15: '2 号泵 回自动', 16: '2 号泵 强制开', 17: '2 号泵 强制关' };
  const SW_CMD = { fan: [5, 5], mode: [7, 6] };
  // WS err 帧是"设备拒绝执行"而不是"解析失败"（例如屏链路断开期间点"解除"）。按 code 给人话；
  // 未知 code 用设备自带的 msg，再不行才落到通用文案（前端冻结解除，2026-11-28）。
  const ERR_TEXT = {
    link_down: '屏链路断开，急停只能在屏上确认',
    bad_set: '参数指令格式不对（需要整数 id 与数值 v）',
    bad_cmd: '命令编号不合法（只接受 1..10、12..17 或 20..36）',
    wifi_auth: '当前热点口令不对，未修改',
    wifi: '热点设置无效：名称 1–32 字、口令 8–63 位'
  };
  // parameters shown as labelled segments instead of a number: id => label per value
  const ENUM = { 6: ['手动', '自动'], 8: ['自动', '强制布防', '强制不布防'], 9: ['暂停', '制冷', '制热'], 10: ['暂停', '制冷', '制热'] };
  // WP-ZONE：高级参数按 TEC 分组（原先叫"贴身 / 环境"；水箱的名字现在跟 TEC 的方向走，分组名只认 TEC 号）
  const GROUPS = [[0x100, 0x102, 'PID（TEC1）'], [0x110, 0x112, 'PID（TEC2）'], [0x103, 0x10A, '保护（TEC1）'], [0x113, 0x11A, '保护（TEC2）'],
    [0x10B, 0x10F, '输出/温度选项（TEC1）'], [0x11B, 0x11F, '输出/温度选项（TEC2）'], [0x120, 0x126, '系统/PCB']];
  // alarm bit => [bit, key, title, what to do, latched, foot-tag?]. latched: needs 解除; otherwise it clears by itself about 2 s after its source recovers
  // （64/128 是提示位：不自动 2 s 恢复——64 要断电重启、128 要两端版本一致；没有可点的确认动作）。
  // "what to do" is a function of safe (= the device is in its safe state). 通信类故障在未布防时不进安全态
  // （设备照常按手动设定运行），所以"已停止温控"只在 safe 时说，否则是吓唬人。
  const stopped = (safe) => (safe ? '已停止温控并进入安全态。' : '自动温控不会启动。');
  // 顶栏报警条只放短名（W-01），卡片里仍用完整标题。
  const ALARM_SHORT = { estop: '急停', overtemp: '超温', body: '体温失联', m207: '模块失联', probe: '探头断线', eeprom: '参数校验', service: '功能启动失败', proto: '版本不匹配' };
  // 顺序 = 严重度顺序（2026-11-28 视觉盘点 W-03）：急停 / 超温永远排最前，多报警时最先看到。
  const ALARMS = [
    [4, 'estop', '急停已触发', () => 'TEC 已全部停止、风扇全速、分区阀全关，设备已切到手动模式。确认安全后点「解除」。', 1],
    [8, 'overtemp', '水温过高', () => '水温超过 48 °C，已停止温控、分区阀全关。等水温回落到 48 °C 以下再点「解除」。', 1],
    [1, 'body', '体温传感器失联', (z) => stopped(z) + '请插紧体温传感器接头；接好后自动恢复。', 0],
    [2, 'm207', '温控模块通信中断', (z) => stopped(z) + '请检查温控模块的通信线与供电；接好后自动恢复。', 0],
    [32, 'probe', '水温探头断线', (z) => stopped(z) + '请检查水温探头接线；接好后自动恢复。', 0],
    [16, 'eeprom', '参数存储校验失败', () => '已恢复默认参数。请重新核对各参数后点「确认恢复」。', 1],
    // 提示位（不参与安全判定、没有可确认的动作）：ALM_SERVICE=64 要断电重启；ALM_PROTO=128 要两端同版本。
    [64, 'service', '功能启动失败', () => '部分功能不可用（后台服务没能启动）。请断电重启设备。', 0, '需断电重启'],
    [128, 'proto', '屏幕与主控版本不匹配', () => '屏幕与主控的协议版本不一致，屏幕收不到数据。请把两端升级到同一版本。', 0, '升级后恢复']];
  const LEVELS = { info: '● ', warn: '■ ', alarm: '▲ ' };
  // 日志右侧的事件码给中文短名（W-14）；未知事件保留原始码，便于排查。
  const EV = {
    boot: '上电', ws_open: '网页连接', estop_on: '急停', estop_off: '急停解除', safe_in: '进安全态', safe_out: '出安全态',
    tec1_on: 'TEC1 开', tec1_off: 'TEC1 关', tec2_on: 'TEC2 开', tec2_off: 'TEC2 关',
    fan_on: '风扇开', fan_off: '风扇关', mode: '模式', body_lost: '体温失联', body_ok: '体温恢复',
    /* WP-PUMP：泵的实际输出沿与强关告警沿（固件 web_status.c 的 web_status_diff_log 同款事件码）；
     * WP-ZONE：阀的输出沿（事件码 valve；文案里带着是哪个阀、开还是关）。日志里的水箱 / 水泵叫冷水箱 / 热水泵，
     * 跟各自 TEC 的方向走——短名只认 TEC / 泵的编号，免得名字翻转时对不上。*/
    pump1_on: '泵1 开', pump1_off: '泵1 关', pump2_on: '泵2 开', pump2_off: '泵2 关',
    pump1_warn_on: '泵1 强关告警', pump1_warn_off: '泵1 告警解除',
    pump2_warn_on: '泵2 强关告警', pump2_warn_off: '泵2 告警解除',
    valve: '分区阀',
    m207_offline: '模块离线', m207_online: '模块回线', sens_open: '水温探头断线', sens_closed: '水温探头恢复',
    screen_down: '屏链路断', screen_up: '屏链路恢复', overtemp_on: '超温', overtemp_off: '超温解除',
    web_cmd: '网页命令', m207_save: '模块保存'
  };
  const store = {
    conn: 'wait', retry: 0, nextAt: 0, ever: false, reconn: 0, timer: 0,
    st: null, stAt: 0, rxAt: 0, stale: false, boot: NaN, rtt: null, pingAt: 0,
    sig: '', tab: '', win: 300000, hidden: [], last: 0, logLevel: 'all', ota: false,
    reg: new Map(),
    pending: new Map(),
    logs: [], logFrom: 0, logTo: 0, logPause: false,
    // 曲线的两条水箱线按物理水箱分、名字固定（2026-12-10 晚，用户定：曲线按贴身那一只 / 环境那一只分，就不会有命名问题）：
    // tc1 = 贴身那一只（TEC1 那一路），tc2 = 环境那一只（TEC2 那一路）。不跟 TEC 方向改名——自动模式两路同向时
    // 两张水箱卡都叫冷水箱，图例再跟着改就有两条同名。CSV 表头仍固定用 tc1 / tc2
    series: ['贴身水箱', '环境水箱', '体温'].map((name, i) => ({ id: ['tc1', 'tc2', 'body'][i], name: name, points: [] }))
  };
  const rows = new Map();

  /* ====== WP-ZONE（2026-12-10，老师新要求）：水箱的名字跟各自 TEC 的方向走 ======
   * 制冷 = 冷水箱、制热 = 热水箱；方向是暂停 / 未知时沿用页面上一次见到的方向；页面打开后还没出现过方向时
   * 按"左冷右热"（TEC1 冷水箱、TEC2 热水箱）。与主控日志（web_status.c 的 web_tank_prefix）和屏幕
   * （ui_tank_remember）是同一条规则。泵、阀随它那一路的水箱叫：冷水泵 / 冷水阀。
   * 只有卡片、TEC 行、泵阀用这份名字；曲线图例（lg-tc1 / lg-tc2 与 series[].name）不在这里，按物理水箱固定（见 series）。*/
  const tankDir = [1, 2];                                   // [TEC1, TEC2]：1 制冷 / 2 制热（手动方向的记忆）
  let autoNames = false;                                    // 自动模式：水箱按相位叫（下面那份记忆），泵阀按角色叫
  let autoDir = 0;                                          // 自动模式的相位记忆：0 还没出现过 / 1 两块都在制冷 / 2 都在制热
  /* 2026-12-10 晚（用户："自动模式两个 TEC 只能一起加热或制冷，不能一正一反"）：自动模式两路 TEC 同向，
   * 两块水箱是同一个相位——哪一路在制冷，两块都叫冷水箱；哪一路在制热，都叫热水箱；都没开（待机）停在最后一个
   * 相位，还没出现过相位时按两路的角色（左冷右热）。相位记忆只在自动模式里记（手动时反着用过再切自动，名字不被
   * 带偏）；设定跟着名字走（tankTarget），永远对得上。屏幕 ui_tank_auto_remember / ui_tank_hot_show 同一条规则。*/
  const tankName = (ch) => (autoNames ? (autoDir === 1 ? '冷水' : autoDir === 2 ? '热水' : (ch === 2 ? '热水' : '冷水'))
                                     : (tankDir[ch - 1] === 2 ? '热水' : '冷水'));
  /* 泵与它的阀：手动模式随它那一路的水箱叫；自动模式按两路的角色（泵1 = 冷源那一路，泵2 = 热源那一路）。
   * 两块水箱同名之后泵阀不能再随水箱叫——否则同一分区的两个阀都叫冷水阀。*/
  const pumpName = (ch) => (autoNames ? (ch === 2 ? '热水' : '冷水') : (tankDir[ch - 1] === 2 ? '热水' : '冷水'));
  function rememberTanks(tecDir) {
    const d1 = tecDir & 0x0F, d2 = (tecDir >> 4) & 0x0F;
    if (d1 === 1 || d1 === 2) tankDir[0] = d1;
    if (d2 === 1 || d2 === 2) tankDir[1] = d2;
  }
  /* 2026-12-10（用户要求）：
   * ① 自动模式下名字与设定对得上：设定跟着显示的名字走（制冷相位两块 15 °C、制热相位两块 45 °C）。手动时反着用过
   *    再切自动，名字不会被手动那次带偏（相位记忆只记自动模式里见过的方向）。
   * ② 水箱卡的"设定"= 这一路水箱当前的目标温度（主控写进 M207 的那个值），不再显示参数 0x01 / 0x02
   *    （tc1_set / tc2_set：没有控制路径读它们，默认 25.0）。手动模式按水箱身份取参数 0x0F 制冷目标 / 0x10 制热目标；
   *    自动模式是主控的安全常量（冷源 15 °C、热源 45 °C）。转储 / 老固件的注册表里没有这两个参数时退回 st 的 tc*_set
   *    （与屏幕 ui_tank_target 同一条规则）。*/
  const TGT_COOL_ID = 0x0F, TGT_HEAT_ID = 0x10, TGT_AUTO = { 1: 15, 2: 45 };
  function namesForMode(s) {
    const td = num(s.tec_dir, 0), d1 = td & 0x0F, d2 = (td >> 4) & 0x0F;
    rememberTanks(td);
    autoNames = num(s.mode) === 1;
    // 自动模式（两路 TEC 同向）：哪一路在制冷 → 两块都叫冷水箱；哪一路在制热 → 都叫热水箱；都没开不动
    if (autoNames) {
      if (d1 === 1 || d2 === 1) autoDir = 1;
      else if (d1 === 2 || d2 === 2) autoDir = 2;
    }
  }
  function tankTarget(ch, s) {
    if (num(s.mode) === 1) return TGT_AUTO[tankName(ch) === '热水' ? 2 : 1];   // 跟着显示的名字：制冷相位 15、制热相位 45
    const v = val(tankName(ch) === '热水' ? TGT_HEAT_ID : TGT_COOL_ID, NaN);
    return isFinite(v) ? v : num(s['tc' + ch + '_set'], NaN);
  }
  let tankKey = '';
  function renderNames() {
    const n1 = tankName(1), n2 = tankName(2), p1 = pumpName(1), p2 = pumpName(2), key = n1 + n2 + p1 + p2;
    if (key === tankKey) return;                           // 同文不重设（与其它文字节点同一口径）
    tankKey = key;
    txt($('name-tc1'), n1 + '箱'); txt($('name-tc2'), n2 + '箱');
    txt($('name-tec1'), n1 + '箱 TEC'); txt($('name-tec2'), n2 + '箱 TEC');
    txt($('name-pump1'), p1 + '泵'); txt($('name-pump2'), p2 + '泵');
    // 曲线图例（lg-tc1 / lg-tc2、series[].name）不在这里改：按物理水箱固定（见 store.series）
    $('card-tc1').setAttribute('aria-label', n1 + '箱，查看温度曲线');
    $('card-tc2').setAttribute('aria-label', n2 + '箱，查看温度曲线');
  }
  // WP-ZONE 命令 20..36 的名字（阀随它那一路的泵叫冷水阀 / 热水阀）：用在"设备未确认 …"一类的提示里
  const zoneCmdName = (c) => (c >= 20 && c <= 27) ? '分区' + ((c - 20) % 4 + 1) + ' 体温' + (c < 24 ? ' −0.1' : ' +0.1')
    : (c >= 28 && c <= 35) ? pumpName(c <= 31 ? 1 : 2) + '阀' + ((c - 28) % 4 + 1) + ' 切换'
    : (c === 36) ? '分区体温恢复默认' : '';
  /* 分区面板：四个分区（腋下 / 前胸 / 后背 / 手臂）。分区体温是主控内存里的模拟值（30.0–42.0，步进 0.1，
   * 命令 20..27 = 减 / 加）；目标是参数 0x0B..0x0E（走 set，与参数页同一条路）；阀是模拟的开关（命令 28..35 =
   * 切换；st.valve 的 bit0-3 是 1 号泵的分区 1..4、bit4-7 是 2 号泵的分区 1..4）。*/
  const ZONE_NAME = ['腋下', '前胸', '后背', '手臂'], ZONE_TGT_ID = [0x0B, 0x0C, 0x0D, 0x0E], ZONE_T_MIN = 30, ZONE_T_MAX = 42;
  const zrows = [];
  function buildZones() {
    $('zones').innerHTML = ZONE_NAME.map((name, z) => {
      const t = (sfx) => ' data-testid="zone-' + (z + 1) + '-' + sfx + '"';
      return '<div class="zone-row" data-z="' + z + '" data-testid="zone-' + (z + 1) + '">' +
        '<div class="zone-name">' + name + '</div>' +
        '<div class="zone-temp"><b class="zbig"' + t('t') + '>—</b><span class="u">°C</span>' +
          '<button type="button" class="step ztemp" data-c="' + (20 + z) + '" aria-label="' + name + '体温减 0.1 °C"' + t('minus') + '>－</button>' +
          '<button type="button" class="step ztemp" data-c="' + (24 + z) + '" aria-label="' + name + '体温加 0.1 °C"' + t('plus') + '>＋</button></div>' +
        '<div class="zone-valves">' + [1, 2].map((p) =>
          '<button type="button" class="valve" data-pump="' + p + '" data-c="' + (28 + (p - 1) * 4 + z) + '" aria-pressed="false"' + t('valve' + p) + '>阀</button>').join('') + '</div>' +
        '<div class="ztarget"><span class="u">目标</span>' +
          '<button type="button" class="step" data-d="-1" aria-label="' + name + '目标温度减 0.1 °C"' + t('tgt-minus') + '>－</button>' +
          '<b class="ztgt"' + t('tgt') + '>—</b>' +
          '<button type="button" class="step" data-d="1" aria-label="' + name + '目标温度加 0.1 °C"' + t('tgt-plus') + '>＋</button></div>' +
        '</div>';
    }).join('');
    zrows.length = 0;
    $('zones').querySelectorAll('.zone-row').forEach((row, z) => {
      const q = (s) => row.querySelector(s);
      zrows.push({ t: q('.zbig'), minus: q('[data-c="' + (20 + z) + '"]'), plus: q('[data-c="' + (24 + z) + '"]'),
        v: row.querySelectorAll('.valve'), tgt: q('.ztgt'), tminus: q('[data-d="-1"]'), tplus: q('[data-d="1"]') });
    });
  }
  /* 分区面板的刷新。数值与高亮只按 st 的回读刷新（阀的命令是"切换"，不抢先）；数据过期或没连上时数值给"—"、
   * 全部不可点。分区体温的 − / ＋ 改的是主控内存里的模拟值，主控在安全态下也接受（与屏幕同一口径），所以它们
   * 只看"数据是不是实时的"；目标温度是参数，跟参数页同一把锁；自动模式下阀由主控规则接管（主控会拒绝），按钮变灰。*/
  function renderZones(s) {
    const zone = Array.isArray(s.zone) ? s.zone : null, valve = num(s.valve, 0), auto = num(s.mode) === 1;
    const fresh = !!store.st && !store.stale && store.conn === 'open';
    const locked = document.body.classList.contains('locked');   // setLocked 先于本函数跑（renderStatus 里的顺序）
    zrows.forEach((r, z) => {
      const v = zone ? num(zone[z], NaN) : NaN, live = fresh && isFinite(v), id = ZONE_TGT_ID[z], p = store.reg.get(id);
      const pd = pendOf(id), show = pd ? pd.v : val(id, NaN), ok = isFinite(show);
      set(r.t, live ? v.toFixed(1) : ['na', '—']);
      r.minus.disabled = !live || v <= ZONE_T_MIN;              // 分区体温的 − / ＋ 不进锁：安全态下也能点
      r.plus.disabled = !live || v >= ZONE_T_MAX;
      for (let p2 = 1; p2 <= 2; p2++) {
        const on = fresh && ((valve >> ((p2 - 1) * 4 + z)) & 1) === 1, b = r.v[p2 - 1];
        b.setAttribute('aria-pressed', on);
        txt(b, (on ? '● ' : '○ ') + pumpName(p2) + '阀');
        b.title = pumpName(p2) + '箱那一泵在' + ZONE_NAME[z] + '的阀（模拟）；' + (auto ? '自动模式下由规则接管' : '点一下切换开 / 关');
        b.disabled = locked || !fresh || auto;                  // 阀进锁：这里写全，免得把 setLocked 刚禁用的又放开
      }
      txt(r.tgt, ok ? show.toFixed(1) : '—');
      r.tminus.disabled = locked || !ok || show <= (p ? p.min : 31);
      r.tplus.disabled = locked || !ok || show >= (p ? p.max : 40);
    });
    vis($('zone-sim'), fresh && (num(s.zflags, 0) & 1) === 1);
    txt($('zone-hint'), auto
      ? '自动模式：每 0.5 秒比较分区体温与目标——高出 1.5 °C 开冷水阀，低于 1.0 °C 开热水阀；两个 TEC 只同向工作，既要冷又要热时先制冷；阀由规则接管，切到手动后才能点。'
      : '手动模式：分区体温用 − / ＋ 调（模拟值，30.0–42.0 °C），阀点一下切换；切到自动后由规则接管。');
  }

  const $ = (id) => document.getElementById(id), on = (id, ev, fn) => $(id).addEventListener(ev, fn);
  const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  const num = (v, d) => { const n = v == null ? NaN : Number(v); return isFinite(n) ? n : d; };
  const fix = (v, d) => { v = num(v, NaN); return isFinite(v) ? v.toFixed(d) : '—'; };
  const txt = (n, s) => { if (n.textContent !== s) n.textContent = s; };
  const vis = (n, show) => n.classList.toggle('hidden', !show);
  const set = (n, v) => { v = Array.isArray(v) ? v : ['', v]; n.dataset.s = v[0]; txt(n, v[1]); };
  const hms = (ms) => new Date(ms).toTimeString().slice(0, 8);
  const nameOf = (p) => (p && (p.name || p.key)) || '参数';
  // shortest decimal that is still the same float32: 0.10000000149011612 -> 0.1, 1234567 -> 1234567.
  // The device's parameter table is float; a number sent with float32 noise would give the inputs 17 decimals.
  const fshort = (v) => {
    const f = Math.fround(num(v, NaN));
    if (!isFinite(f)) return f;
    for (let p = 1; p <= 9; p++) { const s = f.toPrecision(p); if (Math.fround(+s) === f) return +s; }
    return f;
  };
  // strict number entry: optional sign, digits with at most one dot. Full-width digits and dot are accepted;
  // everything else ("0x1F", "25,3", "abc") is NaN instead of parseFloat's "take the prefix" ("0x1F" -> 0).
  const parseNum = (text) => {
    const s = String(text).replace(/[０-９]/g, (c) => String.fromCharCode(c.charCodeAt(0) - 0xFEE0)).replace(/．/g, '.');
    return /^\s*[+-]?(\d+\.?\d*|\.\d+)\s*$/.test(s) ? +s : NaN;
  };

  // toast: one at a time, up to 3 queued, 2.5 s each
  const tq = [];
  let toastShown = null;
  function toast(msg, kind) {
    if (msg === (tq.length ? tq[tq.length - 1].msg : toastShown)) return;
    if (tq.length >= 3) tq.shift();
    tq.push({ msg: msg, kind: kind || 'info' });
    if (!toastShown) nextToast();
  }
  function nextToast() {
    const t = tq.shift(), n = $('toast');
    toastShown = t ? t.msg : null;
    vis(n, !!t);
    if (!t) return;
    txt(n, t.msg);
    n.dataset.kind = t.kind;
    setTimeout(() => { vis(n, false); setTimeout(nextToast, 200); }, T.toastMs);
  }

  // confirmation sheet: non-blocking (data behind it keeps updating), resolves to the choice
  let modalDone = null;
  function confirmDialog(title, body, ok, danger) {
    if (modalDone) modalDone(false);
    return new Promise((done) => {
      modalDone = done;
      txt($('modal-title'), title);
      txt($('modal-body'), body);
      txt($('modal-ok'), ok || '确定');
      $('modal-ok').classList.toggle('danger', !!danger);
      vis($('modal'), true);
    });
  }
  function closeModal(ok) {
    const done = modalDone;
    if (!done) return;
    modalDone = null;
    vis($('modal'), false);
    done(ok);
  }

  // sending: set/cmd get an increasing ref and wait for the pv/ack that carries it
  let ws = null, ref = 0, chart = null;
  const frames = [];
  const logf = (dir, msg) => { frames.push({ dir: dir, at: Date.now(), msg: msg }); if (frames.length > 120) frames.shift(); };
  function send(obj, label, node, hint) {
    const tracked = obj.t === 'set' || obj.t === 'cmd', p = { ref: 0, id: obj.id, c: obj.c, v: obj.v, label: label, hint: hint, node: node, timer: 0 };
    if (tracked) p.ref = obj.ref = ++ref;
    logf('tx', obj);
    if (!(ws && ws.readyState === 1)) { if (tracked) unconfirmed(p, '未连接设备：'); return 0; }
    ws.send(JSON.stringify(obj));
    if (!tracked) return 1;
    store.pending.set(p.ref, p);
    p.timer = setTimeout(() => unconfirmed(p, ''), T.ackMs);
    if (node) node.classList.add('pending');
    return p.ref;
  }
  function drop(p) {
    store.pending.delete(p.ref);
    clearTimeout(p.timer);
    if (p.node) p.node.classList.remove('pending');
  }
  function unconfirmed(p, msg) {
    drop(p);
    toast((msg || '设备未确认 ') + p.label + (p.hint ? '，' + p.hint : ''), p.hint || msg ? 'error' : 'warn');
    renderParam(p.id);
  }

  // handleMessage: the single entry for every incoming frame
  function handleMessage(msg, http) {
    try {
      if (typeof msg === 'string') msg = JSON.parse(msg);
      logf('rx', msg);
      if (!msg || typeof msg !== 'object') return;
      store.rxAt = Date.now();
      if (msg.t === 'st') onStatus(msg, http);
      else if (msg.t === 'pv') onPv(msg);
      else if (msg.t === 'ack') onAck(msg);
      else if (msg.t === 'reg') onReg(msg);
      else if (msg.t === 'log') onLog(msg.list);
      else if (msg.t === 'pong') { if (store.pingAt) store.rtt = Date.now() - store.pingAt; store.pingAt = 0; renderStatus(); }
      else if (msg.t === 'wifi_ok') { toast('热点已更新：请用新名称和新口令重新连接', 'info'); }
      else if (msg.t === 'err') {
        // 解除被拒（link_down）：把在途的 c=9 立刻结束——否则 ackMs 到点还会再弹一句"设备未确认 解除"，
        // 而真实原因（屏链路断开）已经由下面的 toast 说清楚。
        if (msg.code === 'link_down') store.pending.forEach((p) => { if (p.c === 9) drop(p); });
        toast(ERR_TEXT[msg.code] || msg.msg || '设备返回了错误', 'warn');
      }
    } catch (e) {
      console.error('bad frame', msg, e);
    }
  }

  function onStatus(s, http) {
    const c = store.st;
    // an HTTP snapshot is never ahead of a frame we already hold: keep the WS frame unless its seq is older.
    // (The old condition also compared ts, which let a snapshot with a SMALLER seq through when its ts was
    // older too — exactly the stale one; a switch then flickered back to its old state for a moment.)
    if (http && c && num(s.seq) <= num(c.seq)) return;
    store.st = s;
    store.stAt = Date.now();
    store.boot = store.stAt - num(s.ts);
    if (store.stAt - store.last >= T.sampleMs) {
      store.last = store.stAt;
      [s.m207 ? s.tc1 : NaN, s.m207 ? s.tc2 : NaN, s.body_ok ? s.body : NaN].forEach((v, i) => {
        const pts = store.series[i].points;
        pts.push([store.last, num(v, NaN)]);
        while (pts.length && pts[0][0] < store.last - T.keepMs) pts.shift();
      });
      renderChart();
    }
    renderStatus();
  }

  function onPv(m) {
    const id = num(m.id), p = store.reg.get(id), v = num(m.v, NaN), ref = num(m.ref, 0), got = store.pending.get(ref);
    const pend = got && got.id === id ? got : null;    // a pv for another parameter is never my receipt
    if (pend) {
      drop(pend);
      const nm = '「' + nameOf(p) + '」';
      const constraint = id === 6 ? '急停或超温未解除，不能切到自动' : '过冷阈值必须小于过热阈值';
      if (m.ok === 0) toast(nm + (m.err === -1 ? '只读，未修改' : m.err === -2 ? '未修改：' + constraint : '修改被拒绝'), 'error');
      else if (m.clamped) toast(nm + '超出范围，已按 ' + fmt(p, v) + ' 生效', 'warn');
    }
    if (p && isFinite(v)) p.def = v;
    renderParam(id);
    renderStatus();
  }

  function onAck(m) {
    const p = store.pending.get(num(m.ref, 0));
    if (!p) return;
    drop(p);
    const rv = num(m.rv), valveCmd = p.c >= 28 && p.c <= 35;
    // -2 = 主控拒绝：按是哪条命令说原因（WP-ZONE：自动模式下的阀切换是"阀归规则"，不是安全态）
    if (rv === -2) toast(p.c === 10 ? '温控模块离线，未保存' : p.c === 6 ? '急停或超温未解除，不能切到自动'
      : p.c === 5 ? '自动模式下不能手动开关风扇'
      : valveCmd && store.st && store.st.mode ? '自动模式下阀由规则接管，切到手动后才能点' : '安全态下不可操作，请先解除报警', 'error');
    else if (rv < 0) toast('设备不支持「' + p.label + '」', 'error');
    else if (p.c === 8) toast('急停已执行：TEC 全停、风扇全速、分区阀全关', 'error');
    else if (p.c === 9) setTimeout(released, 700);
    // rv is the number of parameters handed to the module for saving — not a confirmation that it stored them
    else if (p.c === 10) toast('已把 ' + rv + ' 条参数下发给温控模块保存');
    // WP-ZONE：分区体温的 − / ＋ 回 1（CLAMP）= 已经在范围端点（30.0 / 42.0），值没再变
    else if (rv === 1) toast('「' + p.label + '」没有变化：分区体温已是 ' + (p.c < 24 ? ZONE_T_MIN : ZONE_T_MAX) + ' °C（范围端点）', 'warn');
  }
  function released() {
    const s = store.st, a = s ? num(s.alarm) : 0;
    if (!a) return;                                   // everything cleared: nothing to warn about
    // 急停要等其余故障都恢复才能解除，所以说清是哪一项挡着（与设备屏幕同一口径）。
    // 先看各源此刻健不健康：急停锁存期间设备不会为通信类故障再置报警位，只看报警位会误报"请再点一次"。
    const why = s.body_ok === 0 ? '体温传感器仍失联'
      : s.m207 === 0 ? '温控模块仍失联'
      : s.sens_open ? '水温探头仍断线'
      : num(s.tc1) > T.hardCutC ? '水温仍高于 48 °C'
      : a & 1 ? '体温传感器仍失联' : a & 32 ? '水温探头仍断线' : a & 2 ? '温控模块仍失联'
      : a & 8 ? '水温仍高于 48 °C' : '';
    toast(why ? '未解除：' + why + (a & 4 ? '（急停要等其余故障都恢复后才能解除）' : '') : '急停仍未解除，请再点一次', 'warn');
  }

  // overview: value cards, switches, alarms. FIELDS = [element, formatter] for every status-driven text.
  const tank = (on, ok) => (ok ? [on ? 'on' : 'off', on ? '▶ TEC 运行' : '○ TEC 停止'] : ['bad', '● 模块离线']);
  // 源不在线时固件给的是最后一次有效值：不当作实时值显示，给"—"（卡片第三行写着原因）
  const FIELDS = [
    ['v-tc1', (s) => (s.m207 ? fix(s.tc1, 1) : ['na', '—'])], ['v-tc2', (s) => (s.m207 ? fix(s.tc2, 1) : ['na', '—'])],
    ['v-body', (s) => (s.body_ok ? fix(s.body, 1) : ['na', '—'])],
    ['sub-tc1', (s) => '设定 ' + fix(tankTarget(1, s), 1) + ' °C'], ['sub-tc2', (s) => '设定 ' + fix(tankTarget(2, s), 1) + ' °C'],
    // WP-ZONE：这张卡是体温探头的实测值。自动模式不再看单点阈值（过热 / 过冷两个参数留着但不驱动输出），
    // 改按四个分区的体温对各自目标开关阀——所以不再写"阈值带内 / 高于阈值"，指向下面的分区面板。
    ['sub-body', () => '自动按分区控温'],       // 7 个字：390px 手机上三张卡并排也放得下（长了会被截成"…"）
    ['state-tc1', (s) => tank(s.tec1, s.m207)], ['state-tc2', (s) => tank(s.tec2, s.m207)],
    ['state-body', (s) => (!s.body_ok ? ['bad', '● 传感器失联'] : ['on', '▶ 实测体温'])]
  ].map((f) => [$(f[0]), f[1]]);

  let almKey = '';
  function renderStatus() {
    const s = store.st || {}, safe = num(s.state) === 3;
    namesForMode(s);                                     // WP-ZONE：水箱的名字跟 TEC 的方向走（自动模式 = 两路同向的相位）
    renderNames();
    FIELDS.forEach((f) => set(f[0], f[1](s)));
    /* 风扇键的文字只说 开 / 关（2026-12-10 起手动模式下安全态里也能手动开关风扇，原先安全态写死的"全速"不再成立）*/
    [['fan', s.fan], ['mode', s.mode]].forEach((w) => {
      const b = $('sw-' + w[0]);
      b.setAttribute('aria-pressed', !!w[1]);
      txt(b.lastElementChild, (w[1] ? '● ' : '○ ') + (w[0] === 'mode' ? (w[1] ? '自动' : '手动') : (w[1] ? '开' : '关')));
    });
    /* F3/F4：两路方向高亮 + 功率（0.01 V/A 原始值 → W）*/
    const d1 = num(s.tec_dir) & 0x0F, d2 = (num(s.tec_dir) >> 4) & 0x0F;
    [['dir-tec1', d1], ['dir-tec2', d2]].forEach(([id, dir]) => {
      const box = $(id);
      if (box) box.querySelectorAll('button').forEach((b) => b.setAttribute('aria-pressed', +b.dataset.v === dir));
    });
    /* WP-PUMP：两泵三态高亮以状态回显的 mode 为准（不抢先高亮，与 tec-dir 同款）；
     * 运行文字：强关告警给红字人话，其余按实际输出说 运行中/已停止。*/
    const pwarn = num(s.pump_warn) | 0;
    [[1, s.pump1, s.pump1_mode], [2, s.pump2, s.pump2_mode]].forEach(([n2, on, mode]) => {
      const box = $('pump-mode-' + n2);
      if (box) box.querySelectorAll('button').forEach((b) => b.setAttribute('aria-pressed', +b.dataset.v === num(mode, 0)));
      const warn = !!(pwarn & (1 << (n2 - 1)));
      set($('pump-st-' + n2), warn ? ['bad', '⚠ 强制关，但 TEC 在运行或阀开着'] : on ? ['on', '▶ 运行中'] : ['off', '○ 已停止']);
    });
    const pw = (id, ok, v, i) => {
      let t = '—';
      if (ok && isFinite(num(v, NaN)) && isFinite(num(i, NaN))) t = (Math.abs(num(v)) / 100 * num(i) / 100).toFixed(1) + ' W';
      txt($(id), t);
    };
    pw('pwr-tec1', num(s.tec1_ok) === 1, s.tec1_v, s.tec1_i);
    pw('pwr-tec2', num(s.tec2_ok) === 1, s.tec2_v, s.tec2_i);
    /* F10：屏链路断开时顶栏有提示（不用去设备页找）*/
    vis($('screenchip'), !!store.st && num(s.screen, 1) === 0);
    renderEstopBtn();
    setLocked(safe || store.stale || store.conn !== 'open');
    renderZones(s);                                       // WP-ZONE：分区体温 / 阀 / 目标（排在 setLocked 之后：阀的禁用态以它为准）
    const key = [s.alarm, s.latch, s.body_ok, s.m207, s.sens_open, num(s.tc1) > T.hardCutC, num(s.state) === 3, store.stale].join();
    if (key !== almKey) { almKey = key; renderAlarms(); }
  }

  /* F2/F7：安全态 / 数据过期 / 连接断开时锁住执行器与参数（急停键另行处理）
   * 2026-12-10（用户要求：手动模式下所有情况都能手动控制风扇与泵）：安全态里风扇开关与两泵的三个键不进这把锁——
   * 进安全态那一拍风扇和两泵已按安全侧先开，之后以用户点的为准（主控放行）。只在"连着、数据新鲜、手动模式"下放开；
   * 断连 / 数据过期 / 自动模式照旧锁；TEC 方向键、阀、参数照旧锁。*/
  const manualLive = () => !!store.st && store.conn === 'open' && !store.stale && num(store.st.mode) === 0;
  function setLocked(on) {
    document.body.classList.toggle('locked', on);
    vis($('lockhint'), on);
    /* WP-ZONE：分区体温的 − / ＋（命令）不进这把锁——主控在安全态下也接受，与屏幕同一口径；
     * 阀、目标温度的 − / ＋（参数）与"体温恢复默认"跟执行器同一把锁。*/
    const sel = '.sw, .tec-dir button, .pump-mode button, .zone-row .valve, .zone-row .ztarget .step, #btn-zone-reset, #params .step, #params .num, #params input[type=range], #params .seg button,'
      + ' #adv .step, #adv .num, #adv input[type=range], #adv .seg button, #btn-save, #btn-defaults';
    document.querySelectorAll(sel).forEach((n) => { n.disabled = on; });
    /* 解锁后按各参数自己的上下限重摆 − / ＋ 的禁用态。原先解锁把所有步进键一律放开：刚被 pv 调成上限的那个参数，
     * 它的加键又亮了（renderParam 先跑、setLocked 后跑）——2026-12-10 加制冷 / 制热目标温度时发现。*/
    if (!on) store.reg.forEach((p) => renderParam(p.id));
    if (manualLive()) {
      $('sw-fan').disabled = false;
      document.querySelectorAll('.pump-mode button').forEach((b) => { b.disabled = false; });
    }
  }

  // the big red button reflects the latch: grey "已急停" (the way out is 解除 in the alarm card), grey while offline.
  function renderEstopBtn() {
    const b = $('btn-estop'), latched = !!(num(store.st && store.st.alarm) & 4), down = store.conn !== 'open';
    b.dataset.state = latched ? 'latched' : down ? 'down' : '';
    b.disabled = latched || down;
    txt(b, latched ? '已急停' : '急停');
    b.title = latched ? '设备已急停：在总览页点「解除」' : down ? '连接断开：请用设备屏幕上的急停' : '';
  }

  function buildAlarms() {
    $('alarms').innerHTML = ALARMS.map((a) => {
      const head = '<div class="alarm' + (a[4] ? '' : ' auto') + '" data-testid="alarm-' + a[1] + '"><div class="alarm-head">' + a[2] + '</div>';
      const act = '<div class="alarm-act">' + a[3](false) + '</div>';
      const foot = '<div class="alarm-foot">' + (a[4] ? '<button type="button" class="btn primary" data-ack="1">' + (a[1] === 'eeprom' ? '确认恢复' : '解除') + '</button>'
        : '<span class="tag">' + (a[5] || '将自动恢复') + '</span>') + '</div>';
      return head + act + foot + '</div>';
    }).join('');
  }
  function renderAlarms() {
    const alm = num(store.st && store.st.alarm), safe = num(store.st && store.st.state) === 3, cards = $('alarms').children;
    let shown = 0;
    ALARMS.forEach((a, i) => {
      vis(cards[i], alm & a[0]);
      if (alm & a[0]) { shown++; txt(cards[i].querySelector('.alarm-act'), a[3](safe)); }
    });
    $('alarms').querySelectorAll('button').forEach((b) => b.removeAttribute('data-testid'));
    ALARMS.some((a, i) => {
      if (!(alm & a[0] && a[4])) return false;
      cards[i].querySelector('button').setAttribute('data-testid', 'btn-ack');
      return true;
    });
    vis($('no-alarm'), !shown);
    // 没有报警位 ≠ 一切正常：未布防时体温传感器 / 温控模块失联不进报警位（固件语义，见 ALARMS 上方说明），
    // 这时再写"运行正常"就和上面卡片里的红字"传感器失联"自相矛盾了。数据不新鲜时报警位同样不可信。
    const cur = store.st, lost = !cur ? '' : num(cur.body_ok, 1) === 0 ? '体温传感器' : num(cur.m207, 1) === 0 ? '温控模块' : '';
    const unknown = !cur || store.stale;
    txt($('no-alarm'), unknown ? '○ 报警状态未知：数据没有更新'
      : lost ? '○ 没有需要确认的报警 · ' + lost + '失联中，自动温控不会启动' : '● 无报警，运行正常');
    $('no-alarm').classList.toggle('watch', !!(unknown || lost));
    vis($('btn-ack-all'), shown > 1 && !!(alm & (4 | 8 | 16)));
    renderAlarmChip(alm);
  }

  // W-01: the same alarm must be visible on every tab — a compact header chip + a red dot on 总览.
  function renderAlarmChip(alm) {
    const active = ALARMS.filter((a) => alm & a[0]);
    const chip = $('alarmchip'), tab = $('tab-overview');
    vis(chip, !!active.length);
    tab.classList.toggle('has-alarm', !!(active.length && (active[0][0] & (4 | 8))));
    tab.classList.toggle('has-warn', !!(active.length && !(active[0][0] & (4 | 8))));
    if (!active.length) { store.canAck = false; vis($('alarmack'), false); return; }
    const top = active[0];
    txt(chip, '▲ ' + (ALARM_SHORT[top[1]] || top[2]) + (active.length > 1 ? ' +' + (active.length - 1) : ''));
    chip.dataset.lvl = (top[0] & (4 | 8)) ? 'alarm' : 'warn';
    chip.title = active.map((a) => a[2]).join('、') + '（点这里去总览）';
    const canAck = !!(alm & (4 | 8 | 16));
    store.canAck = canAck;
    // 总览页的报警卡自带「解除」按钮：顶栏不再重复一个，避免三个解除入口，
    // 也避免"解除"在视觉权重上压过"急停"（其余页签保留顶栏快捷入口）。
    vis($('alarmack'), canAck && store.tab !== 'overview');
    $('alarmack').disabled = store.conn !== 'open';
  }

  // chart and CSV export
  function renderChart() {
    if (store.tab === 'overview') chart.render();
  }
  function exportCsv() {
    // what the chart shows right now: the selected time window. Hidden series stay in the file (the header names them).
    const since = Date.now() - store.win, pts = store.series.map((sr) => sr.points.filter((p) => p[0] >= since)), out = ['time,tc1_c,tc2_c,body_c'];
    const d = new Date(), p2 = (n) => ('0' + n).slice(-2);
    pts[0].forEach((p, i) => {
      d.setTime(p[0]);
      out.push(d.getFullYear() + '-' + p2(d.getMonth() + 1) + '-' + p2(d.getDate()) + ' ' + hms(p[0]) + ',' +
        pts.map((s) => (s[i] && isFinite(s[i][1])) ? s[i][1].toFixed(2) : '').join(','));
    });
    const a = document.createElement('a'), url = URL.createObjectURL(new Blob([out.join('\n')], { type: 'text/csv' }));
    d.setTime(Date.now());
    a.href = url;
    a.download = 'tcs_' + d.getFullYear() + p2(d.getMonth() + 1) + p2(d.getDate()) + '_' + hms(d.getTime()).replace(/\D/g, '') + '.csv';
    document.body.appendChild(a).click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    toast(out.length > 1 ? '已导出 ' + (out.length - 1) + ' 行' : '还没有可导出的数据');
  }

  // parameters: registry => controls
  const dec = (p) => (String(p.step).split('.')[1] || '').length;
  const fmt = (p, v) => (isFinite(v) ? v.toFixed(dec(p)) : '—') + (p.unit ? ' ' + p.unit : '');
  const val = (id, d) => { const p = store.reg.get(id); return p ? num(p.def, d) : d; };
  const pendOf = (id) => { let v; store.pending.forEach((p) => { if (p.id === id) v = p; }); return v; };
  const shownVal = (id) => { const p = pendOf(id); return p ? p.v : val(id, NaN); };
  const fn = (v, d) => { const n = num(v, NaN); return isFinite(n) ? fshort(n) : d; };

  function onReg(msg) {
    const list = (Array.isArray(msg.list) ? msg.list : []).filter((p) => p && isFinite(num(p.id))), next = new Map();
    if (!list.length) return;                       // an empty registry would wipe the parameter page until the next push
    const sig = list.map((p) => [p.id, p.type, p.flags, p.min, p.max, p.step, p.key, p.name, p.unit].join('|')).join;
    list.forEach((p) => {
      // numbers go through fshort: the device's table is float, and a step arriving as 0.10000000149011612
      // (older firmware) would otherwise give every input 17 decimals
      p.id = num(p.id); p.min = fn(p.min, 0); p.max = fn(p.max, 0); p.step = fn(p.step, 1) || 1; p.def = fn(p.def, NaN);
      p.key = String(p.key || ''); p.name = String(p.name || ''); p.unit = String(p.unit || '');
      next.set(p.id, p);
    });
    store.reg = next;
    if (sig !== store.sig) { store.sig = sig; buildParams(); }   // same parameter set: keep the DOM (open groups, focused input)
    else next.forEach((p) => renderParam(p.id));
    renderStatus();
  }

  function rowHtml(p) {
    const id = p.id, t = (s) => ' data-testid="param-' + id + (s ? '-' + s : '') + '"';
    const head = '<div class="prow" data-id="' + id + '"' + t() + '><label>' + esc(nameOf(p)) + (p.flags & 32 ? '<span class="tag danger">保护类</span>' : '') + '<span class="prow-range"></span></label>';
    if (ENUM[id]) {
      return head + '<div class="seg">' +
        ENUM[id].map((x, v) => '<button type="button" data-v="' + v + '"' + t('opt-' + v) + '>' + x + '</button>').join('') + '</div></div>';
    }
    return head +
      '<span class="val"><input class="num" type="text" inputmode="decimal"' + t('input') + '>' +
      '<span class="u">' + esc(p.unit) + '</span></span>' +
      '<div class="prow-body">' +
        '<button type="button" class="step" data-d="-1"' + t('minus') + '>－</button>' +
        '<input type="range" min="' + p.min + '" max="' + p.max + '" step="' + p.step + '"' + t('slider') + '>' +
        '<button type="button" class="step" data-d="1"' + t('plus') + '>＋</button>' +
      '</div></div>';
  }

  function buildParams() {
    const open = Array.from($('adv').children, (d) => d.open), adv = GROUPS.map(() => []), other = [], basic = [], tele = [];
    store.reg.forEach((p) => {
      if (!(p.flags & 4)) return;
      if (!(p.flags & 1)) { if (p.type !== 3) tele.push(p); return; }
      // 0x01 / 0x02（TEC1 / TEC2 水箱设定温度）自 v1.5 起不是任何控制路径的目标（规格 §14.1）：不排在常用参数最前面，
      // 归到高级参数的「其它」里（仍可写，写一次直接改写模块的设定温度——手动 TEC 运行中别在这里改）。
      if (p.id < 256 && p.id !== 1 && p.id !== 2) basic.push(p);
      else { const g = GROUPS.findIndex((gr) => p.id >= gr[0] && p.id <= gr[1]); (g < 0 ? other : adv[g]).push(p); }
    });
    $('params').innerHTML = basic.map(rowHtml).join('');
    $('tele').innerHTML = tele.map((p) =>
      '<span class="tele" data-id="' + p.id + '" data-testid="tele-' + p.id + '"><span>' + esc(nameOf(p)) + '</span><b></b></span>').join('');
    const groups = GROUPS.map((g, i) => [g[2], adv[i], i + 1]).concat([['其它', other, 'other']]).filter((g) => g[1].length);
    $('adv').innerHTML = groups.map((g) => {
      const prot = g[1].some((p) => p.flags & 32);
      return '<details class="group" data-testid="group-' + g[2] + '"><summary><span>' + g[0] + '</span>' +
        '<span class="muted">' + g[1].length + ' 项' + (prot ? ' · 含保护类' : '') + '</span></summary>' + g[1].map(rowHtml).join('') + '</details>';
    }).join('');
    Array.from($('adv').children).forEach((d, i) => { d.open = !!open[i]; });
    rows.clear();
    ['params', 'adv'].forEach((k) => $(k).querySelectorAll('.prow').forEach((row) => {
      const q = (s) => row.querySelector(s);
      rows.set(+row.dataset.id, {
        row: row, range: q('.prow-range'), slider: q('[type=range]'), input: q('[type=text]'),
        steps: row.querySelectorAll('.step'), segs: row.querySelectorAll('.seg button')
      });
    }));
    $('tele').querySelectorAll('.tele').forEach((c) => rows.set(+c.dataset.id, { tele: c.lastElementChild }));
    store.reg.forEach((p) => renderParam(p.id));
  }

  // the hint under a parameter row: a short integer range lists its values; otherwise range + step
  function rangeText(p) {
    const unit = p.unit ? ' ' + p.unit : '';
    if (p.step === 1 && p.max - p.min <= 8) return '取值 ' + Array.from({ length: p.max - p.min + 1 }, (v, i) => p.min + i).join(' / ') + unit;
    return p.min + ' ~ ' + p.max + unit + ' · 步进 ' + p.step;
  }

  function renderParam(id) {
    const r = rows.get(id), p = store.reg.get(id);
    if (!r || !p) return;
    if (r.tele) { txt(r.tele, fmt(p, p.def)); return; }
    const pd = pendOf(id), v = pd ? pd.v : p.def, ok = isFinite(v);
    if (r.segs.length) r.segs.forEach((b) => b.setAttribute('aria-pressed', ok && +b.dataset.v === v));
    else {
      if (!r.drag) r.slider.value = ok ? v : p.min;
      if (document.activeElement !== r.input) r.input.value = ok ? v.toFixed(dec(p)) : '';
      r.steps[0].disabled = !ok || v <= p.min;
      r.steps[1].disabled = !ok || v >= p.max;
    }
    if (r.pending !== !!pd) {
      r.pending = !!pd;
      // built from text only (the device's strings are escaped like everywhere else) plus one spinner element
      r.range.textContent = pd ? '写入中…' : rangeText(p);
      if (pd) r.range.prepend(Object.assign(document.createElement('span'), { className: 'spin' }));
    }
  }

  async function requestSet(id, raw) {
    if (document.body.classList.contains('locked')) { toast('当前不可操作：安全态 / 数据过期 / 连接断开', 'warn'); return; }
    const p = store.reg.get(id);
    if (!p || !isFinite(raw)) return;
    const clamped = Math.min(p.max, Math.max(p.min, raw));
    const v = +((p.min + Math.round((clamped - p.min) / p.step) * p.step).toFixed(dec(p) + 1)), text = ENUM[id] ? ENUM[id][v] : fmt(p, v), name = '「' + nameOf(p) + '」', thr = val(7, 40);
    // thr = high-temperature confirmation threshold (parameter 7). Cancelled or interrupted => the control snaps back.
    const hot = (id === 1 || id === 2) && v > thr &&
      !(await confirmDialog('高温设定确认', '把' + name + '设为 ' + text + '？它超过了高温确认阈值 ' + thr + ' °C，可能烫伤皮肤。', '确认设为 ' + text, true));
    if (hot) return renderParam(id);
    const guarded = (p.flags & 32) &&
      !(await confirmDialog('修改保护类参数', name + '是保护/输出限制类参数，改错会影响安全。确认改为 ' + text + '？', '确认修改', true));
    if (guarded) return renderParam(id);
    // out of range and "rounded to the step" are different things: say which one happened
    if (clamped !== raw) toast(name + '超出范围，已按 ' + text + ' 设置', 'warn');
    else if (v !== raw) toast(name + '按步进 ' + p.step + ' 取整为 ' + text);
    send({ t: 'set', id: id, v: v }, name, rows.get(id).row);
    renderParam(id);
  }

  // log: event timeline, newest first
  function onLog(list) {
    if (!Array.isArray(list)) return;
    list.forEach((e) => {
      if (e && e.msg) store.logs.push({ ts: num(e.ts, NaN), lvl: LEVELS[e.lvl] ? e.lvl : 'info', ev: String(e.ev || ''), msg: String(e.msg) });
    });
    const cut = store.logs.length - 200;
    if (cut > 0) { store.logs.splice(0, cut); store.logFrom = Math.max(0, store.logFrom - cut); store.logTo = Math.max(0, store.logTo - cut); }
    if (store.tab === 'log') renderLog();
  }
  function logFiltered(list) {
    const lv = store.logLevel;
    if (lv === 'warn') return list.filter((e) => e.lvl === 'warn' || e.lvl === 'alarm');
    if (lv === 'alarm') return list.filter((e) => e.lvl === 'alarm');
    return list;
  }
  function renderLog() {
    const to = store.logPause ? store.logTo : store.logs.length, list = logFiltered(store.logs.slice(store.logFrom, to));
    $('log-list').innerHTML = list.slice().reverse().map((e) => {
      const t = store.boot + e.ts;
      return '<li data-lvl="' + e.lvl + '" title="' + esc(e.ev) + '"><span class="lt">' + (isFinite(t) ? hms(t) : '--:--:--') + '</span><span class="lm">' +
        LEVELS[e.lvl] + esc(e.msg) + '</span></li>';
    }).join('');
    txt($('log-count'), list.length + ' 条');
    vis($('log-paused'), store.logPause);
    txt($('log-paused'), '已暂停，期间新增 ' + (store.logs.length - to) + ' 条');
    vis($('log-empty'), !list.length);
    txt($('btn-log-pause'), store.logPause ? '继续' : '暂停');
    $('btn-log-pause').setAttribute('aria-pressed', store.logPause);
  }

  // device page: the rows come from one table; a missing value is always shown as "—"
  // 下标 = esp_reset_reason_t（IDF v5.5.5 esp_system.h）。11 在 ESP32-S3 上就是 USB 串口：
  // 下载程序、或电脑打开串口（DTR/RTS 翻转）都会让芯片复位——看到它不用慌，不是死机。
  const RESET = ['未知', '上电', '外部复位', '软件复位', '程序异常', '中断看门狗', '任务看门狗', '其它看门狗', '深度睡眠唤醒', '欠压',
    'SDIO 复位', 'USB 串口复位（下载程序或电脑打开串口）', 'JTAG 复位', 'eFuse 错误', '电源毛刺', 'CPU 锁死（连续两次异常）'];
  const STATE = ['待机', '制冷', '制热', '安全态', '制冷 + 制热'], ARMED = ['未布防', '已布防', '布防但源丢失报警中'];
  const LATCH = [[1, '超温锁存'], [2, '体温传感器丢失锁存'], [4, '温控模块/探头丢失锁存'], [8, '急停锁存']];
  /* [label, formatter]; a formatter gives text, or [state colour, text] (colour first: that is what set() expects) */
  const DEV = [
    ['ESP32 固件', (s) => s.fw || '—'],
    ['屏间协议', (s) => (isFinite(num(s.ver)) ? 'v' + s.ver : '—')],
    ['屏幕固件', (s) => { const f = num(s.screen_fw, 0); return f > 0 ? 'v' + ((f >> 4) & 0xF) + '.' + (f & 0xF) : '未上报'; }],
    ['温控模块固件', () => { const v = val(0x135, NaN); return isFinite(v) && v > 0 ? '版本码 ' + v : '未读取'; }],
    ['运行时长', (s) => { const t = num(s.up_s); return isFinite(t) ? (t >= 86400 ? Math.floor(t / 86400) + ' 天 ' + Math.floor(t / 3600) % 24 + ' 小时' : new Date(t * 1000).toISOString().slice(11, 19)) : '—'; }],
    ['复位原因', (s) => { const c = num(s.reset); return isFinite(c) ? RESET[c] || '复位代码 ' + c : '—'; }],
    ['空闲内存', (s) => { const b = num(s.heap); return isFinite(b) ? (b >= 1048576 ? (b / 1048576).toFixed(1) + ' MB' : Math.round(b / 1024) + ' KB') : '—'; }],
    ['控制状态', (s) => STATE[num(s.state)] || '—'],
    ['安全锁存', (s) => LATCH.filter((l) => num(s.latch) & l[0]).map((l) => l[1]).join('、') || '无'],
    ['布防', (s) => ARMED[num(s.armed)] || '—'],
    ['温控模块', (s) => [s.m207 ? 'ok' : 'bad', '● ' + (s.m207 ? '在线' : '离线')]],
    ['体温传感器', (s) => [s.body_ok ? 'ok' : 'bad', '● ' + (s.body_ok ? '正常' : '失联')]],
    ['水温探头', (s) => [s.sens_open ? 'bad' : 'ok', '● ' + (s.sens_open ? '断线' : '正常')]],
    ['屏幕', (s) => [s.screen ? 'ok' : 'warn', s.screen ? '● 已连接' : '○ 未连接（设备照常独立控温）']],
    ['往返延迟', () => { const r = store.rtt; return Number.isFinite(r) ? [r <= T.rttWarnMs ? 'ok' : r <= T.rttBadMs ? 'warn' : 'bad', r + ' ms'] : '—'; }],
    ['水温采样龄', (s) => (num(s.age) >= 65535 || !s.m207 ? '离线 / 未知' : isFinite(num(s.age)) ? s.age + ' ms' : '—')],
    ['重连次数', () => store.reconn + ' 次']];
  function buildDevice() {
    document.querySelectorAll('dl[data-dev]').forEach((dl) => {
      const r = dl.dataset.dev.split(':').map(Number);
      dl.innerHTML = DEV.slice(r[0], r[1]).map((d) => '<dt>' + d[0] + '</dt><dd>—</dd>').join('');
      dl.querySelectorAll('dd').forEach((dd, i) => FIELDS.push([dd, (s) => (store.st ? DEV[r[0] + i][1](s) : '—')]));
    });
  }

  // 热点信息与"屏幕↔主控"链路计数不在 st 里（它们不常变）：设备页打开时拉一次 /api/linkstats，之后每 5 s 刷新
  const LINK = [
    ['dev-ssid', (k) => k.ssid || '—（固件未上报）'], ['dev-pass', (k) => k.pass || '—（固件未上报）'], ['dev-url', (k) => k.url || '—（固件未上报）'],
    ['link-rx', (k) => (isFinite(num(k.rx_frames)) ? k.rx_frames + ' 帧' : '—')],
    ['link-crc', (k) => (isFinite(num(k.crc_err)) ? k.crc_err + ' 次' : '—')],
    ['link-echo', (k) => (isFinite(num(k.echo_drop)) ? k.echo_drop + ' 次' : '—')],
    ['link-retry', (k) => (isFinite(num(k.retry)) ? k.retry + ' 次' : '—')],
    ['link-drop', (k) => (isFinite(num(k.txq_drop)) ? (k.txq_drop + num(k.uart_txdrop, 0)) + ' 次' : '—')]];
  function loadLink() {
    fetch('/api/linkstats', { cache: 'no-store' }).then((r) => r.json())
      .then((k) => LINK.forEach((d) => txt($(d[0]), d[1](k && k.t === 'link' ? k : {})))).catch(() => {});
  }

  // tabs
  function setTab(name) {
    store.tab = TABS.indexOf(name) < 0 ? 'overview' : name;
    closeModal(false);
    TABS.forEach((t) => { $('tab-' + t).setAttribute('aria-selected', t === store.tab); vis($('view-' + t), t === store.tab); });
    // 顶栏「解除」只在非总览页出现：总览页由报警卡内的按钮承担，避免重复入口
    vis($('alarmack'), !!store.canAck && store.tab !== 'overview');
    if (store.tab === 'log') renderLog();
    else renderChart();
    if (store.tab === 'device') loadLink();
    window.scrollTo(0, 0);                 // a new tab starts at its top, not wherever the last one was scrolled to
  }

  // connection: WS, backoff, staleness
  function renderConn() {
    const down = store.conn === 'down', open = store.conn === 'open', stale = open && store.stale;
    $('conn').dataset.conn = stale ? 'stale' : store.conn;
    txt($('conn'), open ? (stale ? '◐ 数据过期' : '● 已连接') : down ? '● 连接断开' : '○ 连接中…');
    $('conn').title = stale ? '与主控的连接在，但数据没有更新' : '';
    renderEstopBtn();
    setLocked(store.stale || !open || num(store.st && store.st.state) === 3);
    vis($('offline'), down);
    vis($('offline-sub'), down);
    txt($('offline-title'), store.ever ? '连接断开' : '无法连接设备');
    $('btn-retry').disabled = store.conn === 'wait';   // one "retry" at a time: a second socket would only leak
  }
  function setStale(on) {
    store.stale = on;
    vis($('stale'), on && store.conn !== 'open');   // open+stale is already spelled out in the conn chip
    $('page').classList.toggle('stale', on);
    renderConn();
  }
  const ago = (ms) => (ms < 1000 ? '刚刚更新' : ms < 60000 ? Math.round(ms / 1000) + ' 秒前' : Math.round(ms / 60000) + ' 分钟前');
  function tick() {
    const now = Date.now(), age = now - store.stAt, stale = store.conn === 'open' && !!store.st && age > T.staleMs;
    if (store.conn === 'down') txt($('offline-count'), String(Math.max(1, Math.ceil((store.nextAt - now) / 1000))));
    if (store.st) txt($('age'), ago(age));
    if (stale !== store.stale) setStale(stale);
    if (stale) renderChart();
    // A socket that went silent (Wi-Fi dropped without a FIN) never fires onclose. Closing it and waiting for
    // onclose left the page on "已连接 + 数据过期" without reconnecting; so the connection is declared
    // dead right here and a new one is scheduled.
    if (store.conn === 'open' && now - store.rxAt > T.silentMs) {
      const dead = ws;
      lost();
      if (dead) dead.close();
      reconnect();
    }
  }
  // the connection is gone: nothing stays pending (least of all 急停) and nothing is shown as live any more.
  // One function, used by onclose and by the silence detector in tick().
  function lost() {
    ws = null;
    store.conn = 'down'; store.reconn++; store.rtt = null; store.pingAt = 0;
    setStale(false);
    Array.from(store.pending.values()).forEach((p) => unconfirmed(p, '连接断开：'));
  }
  function reconnect() {
    const wait = BACKOFF[Math.min(store.retry++, 4)];
    store.nextAt = Date.now() + wait * 1000;
    store.timer = setTimeout(connect, wait * 1000);
    renderConn();
  }
  function connect() {
    clearTimeout(store.timer);
    // One socket at a time. Tapping "立即重试" three times used to open three connections and leave two
    // of them open for good; the device keeps at most 4 WS clients, so two slots stayed taken.
    if (ws) { const old = ws; lost(); old.close(); }
    store.conn = 'wait';
    renderConn();
    let sock;
    try { sock = new WebSocket((location.protocol === 'https:' ? 'wss:' : 'ws:') + '//' + location.host + '/ws'); } catch (e) { return reconnect(); }
    ws = sock;
    sock.onopen = () => {
      if (ws !== sock) { sock.close(); return; }     // replaced while it was still connecting
      store.conn = 'open'; store.retry = 0; store.ever = true; store.rxAt = Date.now();
      store.logs.length = 0; store.logFrom = store.logTo = 0;   // the history comes again: start the list over
      if (store.tab === 'log') renderLog();
      renderConn();
    };
    sock.onmessage = (ev) => { if (ws === sock) handleMessage(ev.data); };
    sock.onclose = () => {
      if (ws !== sock) return;                       // a socket this page already gave up on: not news
      lost();
      reconnect();
    };
  }

  // wiring and start-up
  const cmd = (c, node, hint) => { closeModal(false); send({ t: 'cmd', c: c }, CMD[c] || zoneCmdName(c), node, hint); };
  const cmdPending = (c) => { let busy = false; store.pending.forEach((p) => { if (p.c === c) busy = true; }); return busy; };
  function init() {
    buildAlarms();
    buildDevice();
    buildZones();
    chart = TCSChart.create($('chart'));
    chart.setData(store.series);
    TABS.forEach((t) => on('tab-' + t, 'click', () => setTab(t)));
    const jump = (sel) => { setTab('overview'); const n = document.querySelector(sel); if (n) n.scrollIntoView({ behavior: 'smooth', block: 'start' }); };
    on('alarmchip', 'click', () => jump('#alarms'));
    on('alarmchip', 'keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); jump('#alarms'); } });
    document.querySelectorAll('.vcard').forEach((c) => {
      c.addEventListener('click', () => jump('.chart-card'));
      c.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); jump('.chart-card'); } });
    });
    Object.keys(SW_CMD).forEach((k) => on('sw-' + k, 'click', async () => {
      /* 风扇（2026-12-10，用户要求：手动模式下所有情况都能手动控制）：安全态里也能切（manualLive 时按钮没进锁）；
       * 自动模式下风扇是自动输出的一部分，主控会拒绝——直接说清楚，不发这条命令。*/
      const fanOk = k === 'fan' && manualLive();
      if (document.body.classList.contains('locked') && !fanOk) { toast('当前不可操作：安全态 / 数据过期 / 连接断开', 'warn'); return; }
      if (k === 'fan' && !fanOk && store.st && store.conn === 'open' && !store.stale) { toast('自动模式下不能手动开关风扇', 'warn'); return; }
      const on = !!(store.st && store.st[k]);
      const c = SW_CMD[k][k !== 'fan' && on ? 0 : 1];
      /* F1：切到自动与屏端同口径，先确认（自动模式会自己开关阀、泵和 TEC）。*/
      if (k === 'mode' && c === 6 && !(await confirmDialog('切到自动模式？', '自动模式会每 0.5 秒比较各分区的体温与目标，自动开关分区阀、水泵和 TEC。', '切到自动'))) return;
      if (cmdPending(c)) return;                     // still on its way: a second tap would toggle the device twice
      send({ t: 'cmd', c: c }, CMD[c], $('sw-' + k));
    }));
    /* F3/F4：两路方向键（写 0x09/0x0A；高亮与功率由 renderStatus 刷新）*/
    document.querySelectorAll('.tec-dir').forEach((box) => box.addEventListener('click', (e) => {
      const b = e.target.closest('button');
      if (!b) return;
      requestSet(+box.dataset.id, +b.dataset.v);
    }));
    /* WP-PUMP：两泵三态键（cmd 12..17，带 ref 走 ack；高亮只由 renderStatus 按状态回显刷新，
     * 不抢先高亮——命令被安全态拒绝时页面不会先亮起来）。锁定态按钮已禁用，与 tec-dir 同口径。*/
    document.querySelectorAll('.pump-mode').forEach((box) => box.addEventListener('click', (e) => {
      const b = e.target.closest('button');
      if (!b) return;
      cmd(+b.dataset.c, box);
    }));
    /* WP-ZONE：分区面板（事件委托，每一行知道自己第几个分区：data-z）。
     * - 分区体温 − / ＋（命令 20..27）：改的是主控内存里的模拟值，主控在安全态下也接受——只看数据是否实时；
     * - 阀（命令 28..35）：命令是"切换"，高亮等 st 回读（不抢先）；自动模式下阀归规则，主控会拒绝，这里直接说清；
     * - 目标 − / ＋：参数 0x0B..0x0E，走 set（与参数页同一条路、同一把锁，回执带 ref）。*/
    on('zones', 'click', (e) => {
      const b = e.target.closest('button');
      if (!b) return;
      if (b.classList.contains('ztemp')) {
        if (b.disabled || cmdPending(+b.dataset.c)) return;
        cmd(+b.dataset.c, b);
        return;
      }
      if (document.body.classList.contains('locked')) { toast('当前不可操作：安全态 / 数据过期 / 连接断开', 'warn'); return; }
      if (b.dataset.c) {
        if (store.st && store.st.mode) { toast('自动模式下阀由规则接管，切到手动后才能点', 'warn'); return; }
        if (cmdPending(+b.dataset.c)) return;
        cmd(+b.dataset.c, b);
      } else {
        const id = ZONE_TGT_ID[+b.closest('.zone-row').dataset.z], p = store.reg.get(id);
        requestSet(id, shownVal(id) + +b.dataset.d * (p ? p.step : 0.1));
      }
    });
    /* WP-ZONE：四个分区的模拟体温恢复默认（36.5 °C，命令 36）；阀不动。跟执行器同一把锁。*/
    on('btn-zone-reset', 'click', () => {
      if (document.body.classList.contains('locked')) { toast('当前不可操作：安全态 / 数据过期 / 连接断开', 'warn'); return; }
      if (cmdPending(36)) return;
      cmd(36, $('btn-zone-reset'));
    });
    /* 急停与设备屏幕同一口径：先确认再执行（手机在口袋里误触、小孩乱点都不该直接把设备停掉）。
       确认页不挡底栏；真要急停时多一次点击换来的是不误停。*/
    on('btn-estop', 'click', async () => {
      if (await confirmDialog('确认急停？', 'TEC 将全部停止、风扇全开、分区阀全关，设备切到手动模式。确认安全后点「解除」才能恢复控制。', '确认急停', true))
        cmd(8, null, '请改用设备屏幕上的急停');
    });
    on('alarms', 'click', (e) => { if (e.target.hasAttribute('data-ack')) cmd(9); });   // every 解除 is cmd 9; the device decides what clears
    /* F6/F15：顶栏与总览的"全部解除"（设备一次清掉所有已恢复的锁存）*/
    const ackAll = async () => {
      if (!(await confirmDialog('解除报警？', '清除所有"源已恢复"的锁存；源仍不健康的不会被清掉。', '解除'))) return;
      cmd(9, null);
    };
    on('alarmack', 'click', ackAll);
    on('btn-ack-all', 'click', ackAll);
    /* F11：点"设定 xx °C"直接去参数页对应行。2026-12-10 起设定 = 制冷 / 制热目标温度（0x0F / 0x10，按这一路
     * 水箱的身份跳）；0x01 / 0x02 不再是控制目标，跳过去也改不了设定。老固件 / 转储的注册表里没有这两个参数时仍跳旧行。*/
    [['sub-tc1', 1], ['sub-tc2', 2]].forEach(([id, ch]) => {
      const n = $(id);
      if (!n) return;
      const rowId = () => {
        const tgt = tankName(ch) === '热水' ? TGT_HEAT_ID : TGT_COOL_ID;
        return store.reg.has(tgt) ? tgt : ch;
      };
      /* 点设定要去参数页；事件不能再冒泡到 .vcard（那会把页面切回总览+滚去曲线）*/
      n.addEventListener('click', (e) => { e.stopPropagation(); jumpParam(rowId()); });
      n.addEventListener('keydown', (e) => {
        if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); e.stopPropagation(); jumpParam(rowId()); }
      });
    });
    /* F8：参数搜索 */
    const search = $('param-search');
    const applySearch = () => {
      const q = (search.value || '').trim().toLowerCase();
      document.querySelectorAll('#view-params .prow').forEach((row) => {
        const p = store.reg.get(+row.dataset.id);
        const hit = !q || (p && (((p.name || '') + ' ' + (p.key || '')).toLowerCase().indexOf(q) >= 0));
        row.classList.toggle('hidden', !hit);
      });
      document.querySelectorAll('#adv .group').forEach((g) => {
        const hits = Array.from(g.querySelectorAll('.prow')).filter((r) => !r.classList.contains('hidden')).length;
        g.classList.toggle('hidden', !hits);
        if (q && hits) g.open = true;
      });
    };
    if (search) search.addEventListener('input', applySearch);
    /* F13：恢复默认（前端按注册表默认值逐条下发；保护类参数只确认一次）*/
    on('btn-defaults', 'click', async () => {
      if (document.body.classList.contains('locked')) { toast('当前不可操作', 'warn'); return; }
      const list = [];
      store.reg.forEach((p) => { if ((p.flags & 1) && (p.flags & 4) && p.type !== 3 && isFinite(num(p.def, NaN))) list.push(p); });
      if (!list.length) return;
      if (!(await confirmDialog('恢复默认参数？', '网页可改的 ' + list.length + ' 个参数将恢复为出厂默认值（保护类也在内）。', '恢复默认', true))) return;
      toast('正在恢复 ' + list.length + ' 个参数…');
      for (const p of list) {
        send({ t: 'set', id: p.id, v: p.def }, nameOf(p));
        await new Promise((r) => setTimeout(r, 60));
      }
      toast('已下发恢复默认，以设备回读为准');
    });
    /* F9：日志等级过滤 + CSV 导出 */
    on('log-level', 'change', () => { store.logLevel = $('log-level').value; renderLog(); });
    on('btn-log-csv', 'click', () => {
      const rows = ['time,level,event,message'];
      logFiltered(store.logs).forEach((e) => {
        const t = store.boot + e.ts, d = new Date(t);
        const p2 = (n) => ('0' + n).slice(-2);
        const ts = isFinite(t) ? d.getFullYear() + '-' + p2(d.getMonth() + 1) + '-' + p2(d.getDate()) + ' ' + hms(t) : '';
        rows.push([ts, e.lvl, e.ev, '"' + String(e.msg).replace(/"/g, '""') + '"'].join(','));
      });
      const a = document.createElement('a'), url = URL.createObjectURL(new Blob([rows.join('\n')], { type: 'text/csv' }));
      a.href = url; a.download = 'tcs_log.csv'; document.body.appendChild(a).click(); a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
      toast('已导出 ' + (rows.length - 1) + ' 条日志');
    });
    /* F12：修改热点（需当前口令；保存后所有客户端断开重连）*/
    on('btn-wifi', 'click', async () => {
      const cur = $('wifi-cur').value, ssid = $('wifi-ssid').value.trim(), pass = $('wifi-pass').value;
      if (!cur || !ssid || pass.length < 8) { toast('请填写当前口令、新名称和至少 8 位新口令', 'warn'); return; }
      if (!(await confirmDialog('修改热点？', '保存后热点立即改名/改口令，所有手机都会断开，请用新名称和新口令重连。', '保存并应用', true))) return;
      send({ t: 'wifi', cur: cur, ssid: ssid, pass: pass }, '热点设置');
      toast('已下发，热点重启后请用新名称/口令重连');
      $('wifi-pass').value = '';
    });
    /* F5：诊断档维护（/api/ota 只在诊断档注册；GET 405/400 说明路由存在）*/
    (async () => {
      try {
        /* 诊断档的 /api/ota 只注册了 POST：GET 会得到 405 Method Not Allowed；
         * 交付档没有该路由 → 404。两者都不触发任何动作。*/
        const r = await fetch('/api/ota', { method: 'GET' });
        if (r.status === 405 || r.status === 400) { store.ota = true; vis($('maint-card'), true); }
      } catch (e) { /* 没有该功能 */ }
    })();
    const ota = async (m) => {
      if (!(await confirmDialog('固件维护', m ? '回滚到上一版并重启？' : '把当前固件自拷贝到另一分区并重启？', '继续', true))) return;
      try {
        const r = await fetch('/api/ota?m=' + m, { method: 'POST' });
        txt($('ota-msg'), r.status + ' ' + (await r.text()).slice(0, 120));
      } catch (e) { txt($('ota-msg'), '请求失败：' + e); }
    };
    on('btn-ota-apply', 'click', () => ota(0));
    on('btn-ota-rollback', 'click', () => ota(1));
    on('btn-save', 'click', () => cmd(10, $('btn-save')));
    on('btn-csv', 'click', exportCsv);
    on('btn-retry', 'click', connect);
    on('btn-log-pause', 'click', () => { store.logPause = !store.logPause; store.logTo = store.logs.length; renderLog(); });
    on('btn-log-clear', 'click', () => { store.logFrom = store.logs.length; renderLog(); toast('已清空视图；设备上的记录不受影响'); });
    on('modal-ok', 'click', () => closeModal(true));
    on('modal-cancel', 'click', () => closeModal(false));
    on('modal', 'click', (e) => { if (e.target === e.currentTarget) closeModal(false); });
    document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeModal(false); });
    /* every parameter control is delegated; a row knows its parameter through data-id */
    const onParam = (e) => {
      const t = e.target, row = t.closest('.prow'), p = row && store.reg.get(+row.dataset.id), r = rows.get(p && p.id);
      if (!r || !p) return;
      if (document.body.classList.contains('locked')) { toast('当前不可操作：安全态 / 数据过期 / 连接断开', 'warn'); return; }
      if (e.type === 'click') {
        if (t.classList.contains('step')) requestSet(p.id, shownVal(p.id) + +t.dataset.d * p.step);
        else if (t.parentNode.classList.contains('seg')) requestSet(p.id, +t.dataset.v);
      } else if (t.type === 'range') {              // dragging only previews the value; releasing sends it
        r.drag = e.type === 'input';
        r.input.value = (+t.value).toFixed(dec(p));
        if (e.type === 'change') requestSet(p.id, +t.value);
      } else if (t.type === 'text' && e.type !== 'change') {
        if (e.key === 'Enter') t.blur();
        else if (e.key === 'Escape') { r.skip = true; t.blur(); }
        else if (e.type === 'focusout') {
          const raw = t.value.trim(), v = parseNum(raw);
          if (r.skip) { r.skip = false; renderParam(p.id); }
          // something was typed but is not a number ("0x1F", "25,3", "abc"): say so instead of silently undoing it
          else if (raw && !isFinite(v)) { toast('无法识别的数字「' + raw + '」，已保持原值', 'error'); renderParam(p.id); }
          else if (isFinite(v) && v !== shownVal(p.id)) requestSet(p.id, v);
          else renderParam(p.id);
        }
      }
    };
    ['click', 'input', 'change', 'focusout', 'keydown'].forEach((ev) => $('view-params').addEventListener(ev, onParam));
    document.querySelectorAll('[data-win]').forEach((b) => b.addEventListener('click', () => {
      store.win = +b.dataset.win;
      chart.setWindow(store.win);
      document.querySelectorAll('[data-win]').forEach((x) => x.setAttribute('aria-pressed', x === b));
      renderChart();
    }));
    document.querySelectorAll('[data-series]').forEach((b) => b.addEventListener('click', () => {
      const id = b.dataset.series;
      store.hidden = store.hidden.indexOf(id) < 0 ? store.hidden.concat(id) : store.hidden.filter((h) => h !== id);
      b.setAttribute('aria-pressed', store.hidden.indexOf(id) < 0);
      chart.setHidden(store.hidden);
      renderChart();
    }));
    setTab('overview');
    renderConn();
    /* HTTP bootstrap: fill the page before the WS is up; snapshots go through the same handleMessage.
       The log is NOT fetched here: the WS sends the whole history when it opens, and fetching it as well
       made every entry show up twice (or once, depending on which arrived first). */
    ['status', 'registry'].forEach((k) => fetch('/api/' + k, { cache: 'no-store' }).then((r) => r.json()).then((m) => handleMessage(m, true)).catch(() => {}));
    connect();
    setInterval(tick, T.tickMs);
    setInterval(() => { if (send({ t: 'ping' })) store.pingAt = Date.now(); }, T.pingMs);
    setInterval(() => { if (store.tab === 'device') loadLink(); }, T.pingMs);
  }

  window.TCS = {
    version: VERSION,
    getState: () => ({ conn: store.conn, retry: store.retry, stale: store.stale, tab: store.tab, rtt: store.rtt, reconn: store.reconn, windowMs: store.win,
      hidden: store.hidden, pending: Array.from(store.pending.values(), (p) => p.label), logCount: store.logs.length, st: store.st,
      series: store.series.map((sr) => ({ id: sr.id, n: sr.points.length, last: sr.points.slice(-2) })),
      chart: chart && chart.debug ? chart.debug() : null }),
    handleMessage, send, setTab,
    lastFrames: (n) => frames.slice(-(n || 20))
  };
  init();
})();
