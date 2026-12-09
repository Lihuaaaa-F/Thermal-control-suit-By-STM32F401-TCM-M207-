# WP-ZONE 加阀分区：冷 / 热水箱改名 + 手动 / 自动页新布局 + 调参页只留加减 + 主控分区规则 + 协议 v4 —— 结果文档

> 日期：2026-12-09 ~ 2026-12-10。分支 `feat/sline-zone`（基于 `feat/sline-pump` @ 2499370；**未推送**）。固件 1.5.0，协议 4。代码与文档在 `1ea41ca` 一次提交（tag `zone-r1`）。
> 起因（老师 2026-12-09，六条要求）：① 水箱改叫冷 / 热水箱 ② 自动页改成分区模拟页（四张分区卡带加减、八个阀只显示、主控每 0.5 秒判定）
> ③ 自动页不要 TEC / 泵 / 阀 / 风扇键 ④ 在自动页布局上改 ⑤ 参数页只留加减 ⑥ 手动页四行（水箱行 + 三个 TEC 键、泵与四个阀一行；阀模拟、泵真实）。
> 方案：《加阀版本的方案》（桌面 `大创\工程\`）；用户指令："严格根据计划文件全部完成，不要过度派发子 agent"；方案七个确认点未回复 → 全按默认做（§4）。
> **证据等级：主机侧门禁与两端从零构建全绿；真机验证一项没做。** 2026-12-10 01:50 之后设备被用户断开另作他用，
> 用户指令改为"设备都没连上，我正在使用，请你先改代码"——真机部分单列成 §10 的待上机清单。
> 规格：`docs/现行规格说明书_v1.4.md` §13、`docs/现行UI规范_v1.4.md` 增补章 P–W、`docs/用户手册_v1.4.md` 第八节。
> 证据：`docs/evidence/WP_ZONE/`（旧固件基线帧 19 张 + 网页端浏览器门禁截图 4 张）。

## 0. 结论

1. **做完了什么**：老师的六条要求在代码里全部落地——两端协议升到 v4（快照 70 字节、命令 20..36）、主控分区体温 / 分区阀纯逻辑与自动模式新判据、
   四个分区目标温度参数（0x0B..0x0E，掉电保存）、三端（屏 / 网页 / 日志）冷热水箱改名、屏端手动页四行 + 自动页分区卡 + 调参页只留加减、
   网页分区体温面板。文档按复制法出了 v1.4 三份 + 本结果文档 + 台账 §9.9。
2. **怎么证明的**：`run_all` ALL GREEN（13021 条断言）；七个变异脚本 405 个条目里没有非预期存活（另有 6 个锚点在基线上就过期、这一轮没跑到）；两端从零构建的结果见 §6。
   **这些证明的是"代码按规格写了、门禁能抓到改坏"，不是"设备上好用"。**
3. **没闭环的**：全部真机项——新页面的帧取证、屏 ↔ 主控数据通路、调参页就地刷新、时延 / 内存余量、网页真机检查、手机实看。
   设备现在是什么状态我核实不了（§7.1）：我最后读到的是"屏 v4 + 主控旧 v3"不配对，之后有别的会话把旧版构建过——上机前先核对两端版本。
4. **下一步**：等用户说可以上机，按 §10 的顺序做；第一件事是核对版本、两端成对烧 v4 并解急停锁存。回滚点：基线 `2499370`（`feat/sline-pump`，tag `pump-ui-r1`），
   旧固件的现成产物在独立工作树 `D:\Espressif\ws\tcs-pump-2499370`。

## 1. 对照老师的六条要求

| # | 要求 | 做在哪 | 主机侧证据 | 真机证据 |
|---|---|---|---|---|
| ① | 水箱改叫冷 / 热水箱（全局） | 屏：`ui_tank_remember / ui_tank_name / ui_pump_name`、主页卡标题 / 模式页 / 曲线图例 / 横幅；主控：`web_tank_prefix()`、事件日志；参数显示名 | `test_ui_zone`（名字规则 20 条）、`test_web_status` J1、`mutation_ui_model` Z01–Z08 / Z36–Z39、`mutation_web` Z17–Z21、`test_web_gates`（三端源码里不留旧名字）、网页门禁 N0–N3 | 待上机（主页 / 曲线页 / 模式页帧；改 TEC 方向看名字跟随） |
| ② | 自动页改分区模拟页 | 屏：`tui_p4_mode.c` 自动页（两块水箱信息 + 四张分区卡）；主控：`zone_sim.h` + `control.c` 自动规则 | `test_zone_sim` 82 条、`test_control` 480 条（WP-ZONE 段）、`mutation_zone_sim`、`text_budget`（版面文字放得下） | 待上机（帧 + 屏 ↔ 主控数据通路） |
| ③ | 自动页无 TEC / 泵 / 阀 / 风扇键 | 自动页只建信息块 / 分区卡 / 加减键 / 切换模式；主控自动模式拒绝切风扇与切阀 | `test_control`（自动模式切阀 / 切风扇 → -2）、`test_ui_zone`（自动模式下阀键拦截）、网页门禁 Z3 | 待上机（帧） |
| ④ | 在自动页布局上改 | 手动 / 自动共用顶栏、水箱信息块、底栏切换模式键的画法；两版面只差内容区 | 代码结构（`tui_p4_mode.c` 文件头版面说明） | 待上机 |
| ⑤ | 参数页只留加减 | `tui_p1.c`：两页各 4 行，行内 − ＋，底栏大 − ＋ 作用于选中行；步长 0.1，长按 0.4 s 后每 0.15 s | `text_budget`、`test_tap_guard`（键的矩形登记）、`tune_refresh_check.py` 已按新版面改写 | 待上机（`tune_refresh_check.py` + 帧） |
| ⑥ | 手动页四行；阀模拟、泵真实；取消"温控 / 水泵"标签；自动页底栏无风扇键 | `tui_p4_mode.c` 手动页；阀键走 `control_valve_toggle`、泵三键同 WP-PUMP | `test_ui_zone`（阀键拦截 / 等回读）、`test_ui_pump` 90 条、`mutation_ui_model` P / Z 系列 | 待上机（帧 + 手指点阀 / 泵） |

## 2. 对照方案的实施步骤

| 步骤 | 状态 | 说明 |
|---|---|---|
| 0 基线帧 | 完成 | 旧固件（8970db1）真机帧 19 张：急停态 11 张 + 干净态 8 张 → `docs/evidence/WP_ZONE/baseline_old_fw/` |
| 1 屏端静态版 | 完成 | 协议头 v4、字库（`regen_ext_fonts.py`）、注册表、三页新布局、`text_budget.py` 门禁 |
| 2 协议 v4 / 新参数 / 主控分区逻辑 | 完成 | `zone_sim.h`、`control.c` 接线、`main.c` 命令应答、快照 / 增量、console `zone`、`tcs_snap.c` |
| 3 屏端接真数据 | 代码完成 | `main.c`（屏）从 0x20 / 0x21 落镜像 → `tui.c` 喂 `ui_in_t`；`test_proto_m1` 78 条覆盖落镜像逻辑。**真机未验** |
| 4 网页 | 完成 | 快照（`zone / valve / zflags`）、命令白名单、分区面板、动态改名、事件日志；`WS_PROTOCOL.md`（已备份 v2）；模拟台 `web_mock.py` 同步 |
| 5 全量验证 | 主机侧完成 | §6；真机项 → §10 |
| 6 文档 v1.4 | 完成 | 规格 / UI 规范 / 用户手册三份（复制法，v1.3 原样保留并备份到 `docs/_archive/`）、台账 §9.9、本文件 |

## 3. 做了什么（按层）

### 3.1 协议（`protocol/`，两端同编译）

- `tcs_proto.h`：`TCS_PROTO_VER` 3 → 4；0x20 快照在 `tec_known` 后追加 18 字节（`zone[4]` float、`valve`、`zflags`），长 52 → 70；
  0x21 增量 bit11 `TCS_D_ZONE`（16 字节）、bit12 `TCS_D_VALVE`（2 字节）；命令 20..27（分区体温减 / 加）、28..35（阀切换）、36（恢复默认）；
  应答 CLAMP（1）用于"分区体温已在范围端点"；`tcs_valve_get / tcs_valve_set / tcs_valve_any` 纯函数。
- `proto_layout.h` / `proto_ref.py`（参考模型与自测）/ 两端的 `test_tcs_proto.c`（100 条）、`test_proto_m1.c`（78 条）同步。

### 3.2 主控（`esp32/`）

- `components/tcs_core/zone_sim.h`（新）：分区模拟体温与阀的纯逻辑（static inline）。上电四区 36.5 °C、阀全关，只在内存。
- `control.c`：自动模式每 500 ms 判一次（> 目标 + 1.5 开冷阀关热阀；< 目标 − 1.0 开热阀关冷阀；中间保持）；冷源 TEC1 / 热源 TEC2 各自独立，
  可同时开（新状态 `COOL_AND_HEAT`）；风扇全自动；进自动先全关交给规则，退自动关掉规则开着的 TEC 与风扇；急停 / 超温阀全关；
  泵自动 = 该路 TEC 在转或该路有阀开着；自动模式拒绝切风扇 / 切阀；体温读数卡死判据停用。
- `param_registry.c`：新增 0x0B..0x0E；单点体温阈值参数保留不再驱动输出。
- `main.c`（`esp_on_cmd`）/ `tcs_snap.c` / `tcs_console.c`（`zone`，三档只读、DIAG 可写）/ `pump_policy`（告警口径含阀）。
- 网页：`web_status.c`（`zone / valve / zflags`、`web_tank_prefix`、阀沿事件）、`websocket.c`（取分区副本、白名单三段）、`http_server.c`（缓冲注释）。

### 3.3 屏端（`project_tcs/`）

- `ui_model.c/.h`：`ui_tank_* / ui_pump_name / ui_zone_* / ui_valve_*`；`ui_in_t` 新增 `zone[4] / zone_tgt[4] / valve / tank_hot`；
  阀键拦截三件事（主控不在 / 急停超温 / 自动模式）；等回读新增 `UI_MC_NOT_MANUAL` 原因；横幅文案改写。
- `tui_p0.c`（主页卡标题随名字、模式键占位"模式"）、`tui_p1.c`（调参页）、`tui_p2.c`（图例）、`tui_p4_mode.c`（手动页 / 自动页）、
  `ui_common.c/.h`（`ui_button_repeat` 长按连调键、`ui_chip` 状态块、`UI_BTN_ON_HOT`）、`tui.c`（喂 `ui_in_t`、名字记忆）。
- `Core/Src/main.c` / `comm/link_snap.h`：从 0x20 / 0x21 落分区镜像；`tcs/control.c`：`control_zone_step / control_valve_toggle`。
- 字库：`tcs_font_lv_ext.c` / 码表 / `tui_charset_data.h`（新增字）；`tools/text_budget.py`（新，文字宽度预算门禁，146 项）。

### 3.4 网页（`esp32/components/tcs_web/web_files/`）

- `index.html` / `app.js`（2.1.0）/ `style.css`：三张卡与图例动态改名；**分区体温面板**（四行：体温与 − ＋、两个阀、目标与 − ＋；"体温恢复默认"）；
  状态新增"制冷 + 制热"；急停 / 切自动的确认页写明"分区阀全关"；泵告警文字含阀。
- 锁定规则：分区体温 − ＋ 不进锁；阀 / 目标 / 恢复默认进锁；自动模式下阀键禁用。

### 3.5 测试与门禁（新增 / 改写）

| 层 | 用例 | 变异 / 门禁 |
|---|---|---|
| 主控 | `test_zone_sim.c`（82）、`test_control_esp32.c`（480）、`test_control_manual.c`（234）、`test_tcs_proto.c`（100）、`test_web_status.c`（300） | `mutation_zone_sim.py`（新）、`mutation_control.py`（+D03，重锚 M11 / M32 / M66）、`mutation_web.py`（+Z01–Z28）、`test_m1_gates.py`（第 15 项重写 + 顺序检查；第 14 项改读规格 v1.4） |
| 屏端 | `test_ui_zone.c`（新，108）、`test_ui_pump.c`（90）、`test_param_registry.c`、`test_proto_m1.c`（78） | `mutation_ui_model.py`（+P27、Z01–Z44）、`test_web_gates.py`（白名单三段 + WP-ZONE 段 + `handle_cmd` 花括号配平）、`text_budget.py` + 自检、`font_audit_lvgl.py` |
| 网页 | `tools/web_zone_check.py`（新）：自起模拟台 + 无头 Chrome，390×844 逐项点一遍，40 项；已接入 `run_all.sh`（输出到 `build/web_zone/`，缺 Chrome / websocket-client 时显式 SKIP 并判红） | `web_mock.py`（模拟台同步到 v4 规则）、`web_replay.py` / `web_replay_test.js`（白名单 + Z 段，待新固件转储）、`chart_test.js`（10/10） |

## 4. 定下来的事

方案的七个确认点（用户未回复，全按默认）：

| # | 确认点 | 默认做法 | 要改的话动哪里 |
|---|---|---|---|
| 1 | TEC 暂停 / 未知时水箱叫什么 | 沿用上一次；开机左冷右热 | 屏 `ui_tank_remember`、主控 `web_tank_prefix`、网页 `rememberTanks` |
| 2 | 每个泵几个阀 | 每泵 4 个共 8 个 | 协议阀字节、`zone_sim.h`、两处页面 |
| 3 | 目标温度放哪 | 参数 0x0B..0x0E（31.0..40.0，默认 36.5，掉电保存） | 两份 `param_registry.c` |
| 4 | 自动模式原单点阈值怎么办 | 换成分区判据；参数保留不驱动输出 | `control.c` 的 `auto_evaluate` |
| 5 | 自动模式下两路方向 | 固定左冷右热 | `control.c`（冷源 15.0 / 热源 45.0） |
| 6 | 泵在自动模式下的规则 | 该路 TEC 在转或该路有阀开着 | `control.c` 的 `pump_tick` |
| 7 | 网页要不要跟着改 | 改名 + 分区面板 | `web_files/` |

实现过程中做的裁决（可翻案）：

- 退出自动模式时关掉规则开着的 TEC 与风扇，阀保持——不让规则输出变成没人管的输出。
- 自动模式下拒绝切风扇（原先只拒"关风扇"）：风扇全自动，切了下一拍就被改回去，明确拒绝比"点了又跳回"好。
- 体温读数的卡死判据停用：自动模式不再读体温，模拟体温是常数不能判（判了 TEC 一开 30 秒就进安全态）。两路水温的卡死判据不动。
- 泵强关告警口径扩大到"TEC 在转**或有阀开着**"，横幅副句改"TEC 运行或有阀开 · 请打开水泵"。
- 网页分区体温 − ＋ 不进锁（与屏幕同口径：主控在安全态也接受）；热阀开着的高亮用网页自己的警示色（琥珀；屏端是红）。
- 屏端阀键在"主控已被切到自动而页面还没重建"的那一拍也拦（提示"只能在手动模式下调节"）。
- 首页模式键在主控从没连上过时写"模式"（原先键上是空的）。

## 5. 判别性（改坏一处 → 哪条用例变红）

| 改坏什么 | 谁抓 |
|---|---|
| 自动判据的阈值方向 / 保持带 / 左冷右热 | `test_zone_sim`、`test_control` WP-ZONE 段；`mutation_zone_sim` 逐条 |
| 进 / 出自动时的输出收尾（规则开着的 TEC 与风扇） | `test_control` K9c / K25 / ZA-3b；`mutation_control` M11+ZC08 合并成 D03（两道一起删才红） |
| 泵自动含阀、告警含阀 | `test_control`、`test_pump`、`test_web_status`、`test_ui_pump`（P27） |
| 屏端名字规则、阀键拦截、等回读 | `test_ui_zone` 108 条；`mutation_ui_model` Z01–Z44 |
| 网页快照多出的字段、白名单、文案 | `test_web_status` 300 条；`mutation_web` Z01–Z28；`test_web_gates` |
| 上屏文字放不下 / 字库缺字 | `text_budget.py`（自检四种坏法）、`font_audit_lvgl.py` |
| 主控命令应答把 CLAMP 支写成不可达 | `test_m1_gates` 第 15 项（顺序检查）——这次就是它抓到的，见 §8 |

## 6. 主机与构建（原样输出的摘录）

| 项 | 结果 |
|---|---|
| `project_tcs/tests/run_all.sh`（2026-12-10 05:51–05:57 首跑；06:23–06:28 末次复跑，两次都绿） | **ALL GREEN**：28 个测试可执行 13021 条断言（基线 12992）+ 46951 例语料样本；`esp32-tests: ALL GREEN` |
| 屏端用例 | `test_ui_zone` 108 / `test_ui_pump` 90 / `test_ui_model` 191 / `test_proto_m1` 78 / `test_link_dir(H743)` 154 / `test_param_registry` 98 / `test_control` 99 |
| 主控用例 | `test_control` 480 / `test_control_manual` 234 / `test_zone_sim` 82 / `test_tcs_proto` 100 / `test_web_status` 300 / `test_web_hardening` 35 / `test_pump` 22 / `test_m207_*` 六组 |
| 屏端源码门禁 | `text_budget` PASS（146 项、178 个调用点、93 行预算；余量 < 8px 的 18 项）+ 自检 PASS；`font_audit` PASS；`tap_guard` 173 + 18 个现场工具 0 违规；`card_surface` 7 张、`card_lines` 3 张 162 行；`audit` PASS（330 个文件、0 个未入清单） |
| 主控源码门禁 | `m1gates` PASS、`test_web_gates` PASS |
| 网页 | `web_zone_check.py` **40 项 ALL PASS**（无头 Chrome + 模拟台）；`chart_test.js` 10/10；`web_gz_check` PASS |
| 变异（七个脚本，2026-12-10 05:58–06:12；屏端 108 个的那次更早） | **405 个条目：抓到 388、等价条目 11、非预期存活 0、锚点过期 6（全是基线上就过期的，见 §9）**。逐脚本的数见下表 |
| `mutation_ui_model` | **108 个 ALL AS EXPECTED**（63 → 108：P27、Z01–Z44） |
| `mutation_web` | 58 个 ALL AS EXPECTED（30 → 58：Z01–Z28） |
| `mutation_control` | 102 个 ALL AS EXPECTED（96 抓到 + 6 个脚本自带的等价条目 M11 / M20 / M21 / M22 / M61 / M66；新增 D03；M32 由 K9c / K25 的 30.0 秒断言抓住） |
| `mutation_zone_sim` | 34 个 ALL AS EXPECTED（33 抓到 + 1 个等价条目 Z32） |
| `mutation_control_manual` | 43 个：37 抓到 + 3 个等价条目（B05 / B06 / C03）+ **3 个锚点过期（D03 / D06 / E01）**。本次改动弄过期的 C07 / E02 已重锚，重锚后被抓（M06、2 条用例） |
| `mutation_core` | 50 个：48 抓到 + **2 个锚点过期（C45 / C57）** |
| `mutation_m207_force` | 10 个：8 抓到 + 1 个等价条目（F05）+ **1 个锚点过期（F09）** |
| ESP32 三档从零构建（05:08–05:13 首跑；06:18–06:23 末次复跑，两次都过） | 默认 / 诊断 / 现场各 `exit=0 error=0 warning=0`；默认档两次从零构建 sha256 相同（末次 `0db11fe14017076a`）；交付档干净核对 PASS。末次复跑是因为之后改过 `param_registry.c` 的一处注释 |
| H743 四档从零构建（05:41–05:46，`--twice`） | PROD / BENCH / SIM / SIMWG 各 `exit=0 error=0 warning=4`（= 基线）；可复现 md5 相同；交付档干净核对 PASS；`build_bench.sh` OK。PROD：FLASH 737036 / DTCMRAM 96904 / AXIRAM 205952 |

构建都在本机低并行（2 线程）下跑：当时可用内存只有 2.0 GB / 15.7 GB。H743 的四档与台架档在 ESP32 构建之后、屏端最后一次改动之后跑，之后屏端源码没再动。
末次复跑（ESP32 三档、`run_all`）之后只改了文档（结果文档、台账），没有再动源码、测试和工具。待上机要烧的两份产物：`esp32/build-matrix-default/tcs_wireless.bin`（sha256 `0db11fe14017076a`）
与 `project_tcs/build-bench/tcs_main.elf`（台架档，05:47 构建）。

## 7. 真机：现场事实（未闭环）

### 7.1 设备状态（我最后一次读到的；之后有别的会话动过，以现场为准）

我这个会话最后一次读到设备是 2026-12-10 01:50:30 之前，随后探针与 ESP32 的 USB 串口同时消失（用户断开设备）。那一刻的状态：

| 部件 | 状态（01:50 断开前） |
|---|---|
| 屏固件 | **BENCH 档 v4**（本次改动的中间版本，协议 4；01:26 配对烧录） |
| 主控固件 | **旧 v3**（加阀之前的版本）——两端不配对 |
| 主控 | SAFE；锁存 `latch=0x09`、报警位 `alarm=0x000E`；TEC 命令为关、风扇 100%、两泵强制开；M207 离线 |

- **之后的情况（另一个会话做的，我这个会话没有亲眼核对）**：02:06 另建了独立工作树 `D:\Espressif\ws\tcs-pump-2499370`（检出旧版 2499370）并在里面构建旧固件，
  项目备忘里记着"**两端 2499370 泵版烧成**：屏 `v1.4.0 proto=v3`、主控 1.4.0，烧后 `alarm=0x0000 m207=1 esp=1`"（用户当时要求把设备烧回旧版配合对比 / 演示）。
  **按这条记录，设备现在是成对的旧版、能正常用**；05:10 那个工作树里又构建过一次屏端台架档。上机前先在连接页核对两端固件版本，不要凭这里的记录下结论。
- 两端版本必须一致：协议版本一变，屏拒收全部快照（表现为"主控连接中断"或"主控固件与屏不匹配"），屏链路断开 3 秒还会触发急停。
  设备若处在"屏 v4 + 主控 v3"的状态下**不能正常使用**：要么两端成对烧 v4（§10 第 2 步），要么把屏烧回旧 v3 台架档
  （`D:\Espressif\ws\tcs-pump-2499370\project_tcs\build-bench\`）。
- 主控进 SAFE 的那一刻不在我的操作期间（22:42 之后到下一轮开始之间），**原因未知**，需要现场查 M207 供电 / 接线。
- M207 在 01:34:05 开始给出不可信读数（之后一直离线）。
- **烧 v4 会打断正在使用设备的人**：§10 的每一步都要等用户明确说可以上机再做。

### 7.2 配对烧录：脚本的"3 秒提前量"实际不稳（上机时可能再锁存一次急停）

- 仓库里的 `docs/evidence/WP_PUMP/scripts/dev_pair_flash.sh` 的本意：先开始烧主控（芯片进下载模式、应用不跑），3 秒后再停屏、写屏。
  临时目录 `/tmp/tcsui/` 里那份与它逐字节相同（2026-12-10 06:20 用 `cmp` 核对；更早我写成"临时副本顺序错了"，不对，已更正）。
- **实测时序**（12-09 晚两次配对烧录的日志 `/tmp/tcsui/z_estop.log`）：

  | 次 | 脚本启动 | 停屏 | esptool 开始 | 屏已停、主控应用还在跑 |
  |---|---|---|---|---|
  | estopback | 22:28:16 | 22:28:19 | 22:28:18 | 没有空档（主控先停） |
  | estopclear | 22:25:39 | 22:25:42 | 22:25:49 | **约 7 秒** |

  原因：烧录助手 `dev_esptool_flash.sh` 在跑 esptool 之前要先关桥、激活 IDF 环境，这段前置动作两次分别是 2 秒和 10 秒，而主脚本固定等 3 秒就停屏。
  主控应用如果这次上电后已经见过屏，空档超过 3 秒就判"屏链路断开" → 急停锁存（落盘，重烧也不掉）→ 新固件一启动就在安全态。
- 这与 WP-PUMP 挂账②（不接 M207 时重烧屏触发断链急停且解不掉）是同一件事。12-09 晚我用一份临时固件把锁存清掉过（`control_init` 加两行清零并落盘，源码随即还原、没进仓库）。
- **上机时的做法**：仍用这份脚本成对烧（没有更好的现成脚本）；烧之前确认 M207 在线；烧完按 §10 第 3 步在屏上解一次急停锁存（解不了就说明 M207 不在线）。
  脚本没改——要改成"等 esptool 真正进了下载模式再停屏"，现在没有设备验证，列在 §9。

### 7.3 基线帧

旧固件真机帧 19 张（`docs/evidence/WP_ZONE/baseline_old_fw/`，说明见同目录上一级的 `README.md`）：急停态 11 张（22:08–22:20）+ 干净态 8 张（22:34–22:41）。
新固件的帧一张都没有——这是 §10 的主要工作。

## 8. 过程中抓到并修掉的问题

| # | 问题 | 谁抓到的 | 处理 |
|---|---|---|---|
| 1 | **主控 `esp_on_cmd` 把"CLAMP"那一支写在"BAD_ID"之后 → 不可达**：分区体温到端点那一下回成 BAD_ID | `test_m1_gates` 第 15 项改写后锚点不匹配 | 调整分支顺序；门禁加"各段恰好一次 + 顺序"检查 |
| 2 | **`websocket.c` 两处补丁残留**（多一组 `return; }`、多一个 `}` 让 `handle_cmd` 提前结束） | 花括号配平门禁；ESP32 从零构建 `websocket.c.obj` 失败 | 删残留；`test_web_gates` 加"handle_cmd 必须走到自己的日志 / 应答行" |
| 3 | 主机门禁全绿、ESP32 构建却失败——主机单测不编译 `websocket.c` | 同上 | 结论写进复核纪律：**主机门禁全绿 ≠ 能编译**，目标板的从零构建才是编译检查 |
| 4 | 新加的等回读用例插在两条旧用例中间，把旧用例的时间基准弄坏（时间倒退 → 无符号回绕）→ `Z32` 变异存活 | `mutation_ui_model` 复跑 | 新用例挪到末尾并另起时间基准，加一条"手动模式普通拒绝"的对照 |
| 5 | 网页 `renderZones` 把 `setLocked` 刚禁用的阀 / 目标键又放开（安全态下可点） | 真浏览器门禁首跑 | 加 `locked` 条件 |
| 6 | 窄屏分区名垂直居中到三行中间、触控目标 36×40 不足 44、体温卡副标题被截 | 真浏览器门禁 + 截图 | 改样式与文案（`tools/text_budget.py` 口径同步） |
| 7 | `web_zone_check.py` 首跑表达式没被调用却报 ALL PASS；证据截图拍在急停态、被提示条盖住 | 复看输出 / 截图 | 空结果判 FAIL；截图改在健康状态与"一冷一热"时拍 |
| 8 | 模拟台 `web_mock.py` 三个旧缺陷：`_goto(1/2)` 的 KeyError 把节拍线程带崩、`on_frame` 只放行 1..10（泵命令进不来）、过热硬切断只看 1 号水箱 | 写新用例时 | 已修 |
| 9 | `chart_test.js` 在基线上就是红的（画布桩缺 `save / restore`） | 跑它 | 补两个方法 → 10/10 |

## 9. 偏差、没做的、挂账

- **真机一项没做**（§10）。规格 v1.4 §13 与 UI 规范 v1.4 都在开头写明了证据等级。
- **遗留工具没清理**：`esp32/tools/web_audit.py` / `_web_audit_page.html`（旧一代界面的审计页，引用已不存在的元素，不在 `run_all` 里）；
  `project_tcs/tools/k4b_slider_test.py`（调参页滑条的探头工具，滑条已取消）。本次没动。
- `esp32/sdkconfig.diag`：2026-11-29 留下的构建产物，没被 `.gitignore` 覆盖；不是本次产生的，没提交，也没删。
- `docs/审计文件清单` 的五桶清点里 `project_tcs/tests/baseline/assert_counts.tsv` 一直"未归类"（基线同样；门禁只要求报告与代码一致）。
- 主机用例 `test_ui_zone.c` 有一条 MSVC C4127（常量条件表达式）告警，只在主机编译时出现。
- **变异脚本有 6 个锚点过期，这 6 个变异体这一轮没被跑到**：D03 / D06 / E01（`mutation_control_manual`）、C45 / C57（`mutation_core`）、F09（`mutation_m207_force`）。
  对照基线 `2499370` 逐条数过原文出现次数（C45、F09 在现行文件里出现 2 次，其余 0 次；基线上同样不是恰好 1 次）→ 是旧条目自己过期，不是本次改坏的。
  这 6 处对应的防线现在还能不能抓到改坏，**本轮没有证据**。没顺手重锚：要逐条读懂旧条目的原意，不在这次改动的范围里。
  本次改动确实弄过期的是 C07 / E02 两处，已重锚。`mutation_control` 没有过期锚点（备忘里记的"M81 过期"这次没出现，结果是 ALL AS EXPECTED）。
- **配对烧录脚本没改**：`dev_pair_flash.sh` 固定等 3 秒再停屏，而烧录助手的前置动作 2–10 秒不等 → 有时空档 7 秒、锁存急停（§7.2）。改成"等 esptool 进了下载模式再停屏"没有设备验证，这次没做。
- WP-PUMP 留下、仍待用户定的：①"风扇开关升为最高权限"与 UX 分支（帮助页 / 调参两页）要不要移植；② 台架不接 M207 时重烧屏会触发断链急停且解不掉。

## 10. 待上机清单（按顺序；每步做完把证据放进 `docs/evidence/WP_ZONE/`）

> 安全：**自动模式下改分区体温、手动页点开阀、DIAG 档的 `zone set / zone valve` 都会让泵、TEC 真的动作**。TEC 相关实测由用户做；
> 会点执行器的工具一律不许点到执行器页面的键上（D7 事故）。

| 步 | 做什么 | 怎么做 | 判据 |
|---|---|---|---|
| 1 | 现场先查 | 连接页核对两端**当前**固件版本（§7.1：之后有别的会话动过）；M207 供电 / 接线；上一轮主控自行进 SAFE 的原因（锁存 `0x09`、报警 `0x000E`） | 记下两端版本；读数可信、模块在线 |
| 2 | **两端成对烧 v4** | 直接用仓库里的 `docs/evidence/WP_PUMP/scripts/dev_pair_flash.sh <主控构建目录> <屏 ELF> <标签>`（本意是先烧主控、3 秒后再停屏；这 3 秒提前量不稳，见 §7.2）：先让主控进下载模式开始烧（`esp32/build-matrix-default/tcs_wireless.bin`），约 3 秒后再停屏、写屏台架档（`project_tcs/build-bench/tcs_main.elf`）。这个脚本从 `/tmp/tcsui/` 调烧录助手，那里要有一份 `dev_esptool_flash.sh`（2026-12-10 核对过：与证据目录里那份逐字节相同；没有就从证据目录拷一份）。烧前核对两端产物是本次构建的、确认 M207 在线 | 两端版本都是 1.5.0、协议 4；屏上不再出"主控固件与屏不匹配"。烧完主控可能带着急停锁存启动（§7.2）→ 接第 3 步 |
| 3 | 解急停锁存 | 屏上点红色横幅确认 | `state` 回手动、阀全关、四区 36.5 |
| 4 | 版本与布防核对 | 连接页：屏固件 / 主控固件 | 两端 1.5.0 |
| 5 | 控件矩形 | `tools/site/ui_rects.py`（新页面的可点矩形登记同步 `site_common.py` 的禁区） | 禁区登记完整；`tap_guard` 门禁仍过 |
| 6 | **真机帧** | `tools/site/frame_matrix.py`：主页 / 曲线 / 手动页 / 自动页 / 调参页两页 / 连接页 + 横幅与弹窗各态 | `tools/fb_diff.py` 对基线：主页与曲线页只有名字那几块不同、其余 0 差异；新页面逐张人眼复查（对 `text_budget` 的 18 项"余量 < 8px"重点看） |
| 7 | 屏 ↔ 主控数据通路（DIAG 档） | console `zone` 看值；自动页 − ＋（死区内每步 0.1、到 30.0 / 42.0 端点停住、长按连调节拍）；手动页阀键切换与回读高亮、泵三键；自动模式下点阀的拦截提示；改 TEC 方向看水箱改名；强关告警横幅 | 每一步屏上数值与 `zone` 打印一致；时延与 WP-PUMP 同量级 |
| 8 | 调参页就地刷新 | `tools/site/tune_refresh_check.py`（已按加减键版面改写）；长按 0.4 s / 0.15 s 实测 | 只动对应的文字、不整页重建 |
| 9 | 时延与内存余量 | 屏端节拍 / LVGL 堆、ESP32 堆（`docs/evidence/WP_PUMP/scripts/lat_once.py` 的"每试验只读一次"法） | 节拍达标；堆余量记入结果文档 |
| 10 | 网页真机 | `tools/site/site_web_check.py`；`webtest dump` + `tools/web_replay.py`（`web_replay_test.js` 的新 Z 段要新固件的转储才跑得到）；手机真实浏览器看分区面板 | 回放全过；手机上四行不溢出、键好点 |
| 11 | 自动 / 手动手指走查（用户） | 老师六条逐条用手指点一遍 | 用户验收 |
| 12 | 自动模式真的开冷 / 开热（用户） | 把某区体温调到目标 +1.5 以上 / −1.0 以下 | 冷阀开 → 左路制冷 + 冷水泵；热阀开 → 右路制热 + 热水泵；中间保持；急停阀全关 |

## 11. 文件

- 协议：`protocol/tcs_proto.h`、`proto_layout.h`、`tcs_version.h`（1.5.0）。
- 主控：`esp32/components/tcs_core/`（`zone_sim.h` 新、`control.c/.h`、`param_registry.c/.h`）、`tcs_link/link_registry.c`、`tcs_pump/include/pump_service.h`、
  `tcs_web/`（`web_status.c/.h`、`websocket.c`、`http_server.c`、`web_files/*`、`WS_PROTOCOL.md`）、`esp32/main/`（`main.c`、`tcs_snap.c`、`tcs_console.c`、`r1e_probe.c`）。
- 屏端：`project_tcs/App/lvgl_ui/`（`ui_model.c/.h`、`tui.c/.h`、`tui_p0.c`、`tui_p1.c`、`tui_p2.c`、`tui_p4_mode.c`、`ui_common.c/.h`、字库四件）、
  `App/tcs/control.c/.h`、`param_registry.c/.h`、`post.c`、`App/comm/link_snap.h`、`App/lvgl_port/lv_port_indev.c`、`Core/Src/main.c`。
- 测试 / 工具：`esp32/tests/`（`test_zone_sim.c`、`mutation_zone_sim.py` 新；其余改写）、`esp32/tools/`（`web_zone_check.py` 新；`web_mock.py`、`web_replay*.py/js`、`chart_test.js` 改）、
  `project_tcs/tests/`（`test_ui_zone.c` 新；`run_all.sh`、`mutation_ui_model.py`、`assert_counts.tsv` 等改）、`project_tcs/tools/`（`text_budget.py`、`site/frame_matrix.py`、`site/ui_rects.py`、`site/ui_inject.py` 新；
  `site/site_common.py`、`site/tune_refresh_check.py`、`site/verify_prod_clean.py`、`proto_ref.py` 改）。
- 文档：`docs/现行规格说明书_v1.4.md`、`docs/现行UI规范_v1.4.md`、`docs/用户手册_v1.4.md`（复制法；v1.3 原样 + 备份在 `docs/_archive/`）、`docs/台账.md` §9.9、本文件；
  `docs/审计文件清单.txt`（+9）、`docs/evidence/官方库审计_机器报告.md`（重生成）、`docs/ref/研学卡_*`（重锚，旧版备份在 `docs/_archive/`）、`docs/evidence/WP_ZONE/`。

提交：代码与文档在 `1ea41ca` 一次提交（tag `zone-r1` 指向其后的文档更正提交）；之前的提交都在基线 `2499370` 及之前。提交后的自查（文档里的路径逐个在 git 树里找、四份归档备份对原文哈希）见 `git log --oneline 1ea41ca..HEAD -- docs/`。
