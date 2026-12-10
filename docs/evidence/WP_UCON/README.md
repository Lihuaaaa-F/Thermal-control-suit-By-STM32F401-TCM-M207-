# WP_UCON 证据（2026-12-10）

结果文档：`docs/results/WP_UCON_结果.md`。设备：H743 屏 + ESP32-S3 主控 + 两只 M207 模块。
真机部分除"交付档"一节外，都在主控**诊断档的 TEC 禁开闸**下做（`tecgate=1`，一次都没放开）；交付档冒烟不点任何执行器。
二进制身份（sha256 / md5）与提交号见结果文档 §9。

## 真机验收（`project_tcs/tools/site/manual_ctrl_check.py`）

| 文件 | 时间 | 屏 / 主控 | 结果 |
|---|---|---|---|
| `manual_ctrl_check_run1.log` | 09:51 | 台架档 / 诊断档（修显示缺陷之前） | 83 项 PASS=70 FAIL=13——失败都是工具口径的问题，逐条见结果文档 §4 |
| `manual_ctrl_check_run2.log` | 11:09 | 同上 | 53 项 PASS=47 FAIL=6，中途被点击护栏安全拒绝而中止 |
| `manual_ctrl_check_run3.log` | 11:28 | 同上 | 93 项 PASS=91 FAIL=2 |
| `manual_ctrl_check.log` | 11:39 | 同上 | 95 项 PASS=95 FAIL=0 SKIP=3 |
| `manual_ctrl_check_final.log` | 13:40 | 台架档 ucon-fix2（修显示缺陷之后） | 95 项 PASS=94 FAIL=1——S6 那一次是注入的点击没被屏当成点击（结果文档 §4 第 10 条） |
| `manual_ctrl_check_final2.log` | 14:51 | 同上 | 95 项 PASS=95 FAIL=0 SKIP=3 |
| `manual_ctrl_check_final3a_precommit.log` | 15:53 | 台架档 / 诊断档，都是最终源码（提交之前编的，版本串带 `-dirty`） | 95 项 PASS=95 FAIL=0 SKIP=3 |
| `manual_ctrl_check_final3.log` | 16:13 | 同上，屏是提交 b3d0b5e 之后重编的 | 95 项 PASS=95 FAIL=0 SKIP=3（没有工具事件） |

SKIP 的 3 条都是"屏上的风扇键 → 主控 → 风扇真的开 / 关"：台架档的风扇键走本地闭环、不发 cmd 5，交付档才发，而交付档没有注入点击的钩子。
日志末尾的"工具事件"是注入的点击第一次没生效、重点一次通过的次数，不计入 PASS / FAIL。

- `final_status_precommit.txt`、`final_status.txt`：每轮验收收尾时的主控状态与参数表（手动模式、两路暂停、闸丢弃计数）。
- `pair_flash_ucon-*.log`：每一轮两端配对烧录的记录（主控 app 的 sha256、esptool 的哈希校验、屏的 6 点回读与运行态核对）；
  脚本 `scripts/dev_pair_flash2.sh`（等主控真进了下载模式才停屏，避免带出急停锁存）。

## 第 2 项：两只 M207 模块的实物参数

- `m207_param_compare.txt` / `.json`：只发查询帧逐项回读，16 / 16 项一致；顺带查出网页高级参数显示的是注册表默认值、不是模块里的值。

## 真机帧（`frames/`，`tools/fb_dump.py` 读前缓冲）

17 张台架档的帧（12:15–12:29 是修显示缺陷之前的 7 张，12:50 起是修后的 10 张）+ 1 张交付档首页帧 `delivery_home.png`。
每张是什么状态、看什么，见结果文档 §3.2；`frame_matrix.log` 是 6 次抓帧的原始记录（每帧前后都核对了主控状态）。
`tune_refresh/` 7 张 + `tune_refresh_check.log`：调参页就地刷新 8 / 8（第 1 页四个数值右缘对齐、改值时数值框以外 0 个像素变）；
`tune_refresh_check_run1.log` / `_run2.log` 是工具自己没修好之前的两次（量错子页、符号写反），留作记录。
`ui_rects.log` / `ui_rects.json` / `ui_rects_discrimination.log`：7 页可点键矩形核对，以及把修前的登记表喂回去、把制冷键挪出禁区等 4 个"改坏一处就会报"的记录。

## 网页

- `web_replay/`：设备自检 `webtest dump` 转储的真机帧（15 个 WS 帧 + 4 个 HTTP 响应体，CRC 全对）→ 回放服务冒充主控 →
  真实 Chrome 加载逐项检查：`web_replay_check.txt` 71 PASS / 0 FAIL（桌面 1280×800 与手机 375×667 各一遍），截图 8 张。
- 设备自检 `webtest` 的原样输出：
  - 诊断档：`webtest_diag_nodump_run1.txt` / `_run2.txt`（不带转储）、`webtest_dump_run2.txt` / `_run3.txt`（带转储）——都是 WS 16/17，
    不过的那一条是"3 个客户端握手都被接受"；
  - 现场档：`webtest_site_before.txt` / `webtest_site_run1.txt` / `_run2.txt` / `webtest_site_after.txt`——WS 17/17（两次）。
  这一段只发了 `ver` / `status` / `webtest`，现场档前后主控都是手动模式、两路暂停。

## 交付档

- `pair_flash_ucon-delivery.log`：主控默认档 + 屏 PROD 档（都来自提交 b3d0b5e 的构建）的配对烧录。
- `frames/delivery_home.png`：安静时段抓的交付档首页帧（这之前不开关串口）。
- `delivery_status.txt`：交付档的主控状态与参数表（手动模式、两路 TEC 暂停、无报警无锁存）。

## 主机与构建

- `final_run_all.txt`：全量门禁（15:39–15:44，最终源码）——`esp32-tests: ALL GREEN`、`run_all: ALL GREEN`，
  `[assert_count] PASS（29 个测试可执行行：13157 条断言 + 46951 例语料样本）`，含 `web_gz`（压缩网页与源文件一致）与 `web_zone_check`（浏览器门禁）。
- `final_esp32_matrix.txt`：主控三档从零构建（默认 / 诊断 / 现场），exit=0 error=0 warning=0。
- `final_h743_matrix.txt`：屏端四档从零构建（提交之前编的），告警 4 = 基线 4，交付档干净核对 PASS。
- `final_h743_matrix_from_commit.txt`：提交 b3d0b5e 之后重编的屏端四档（版本串指向提交号），同上通过。
- `final_audit.txt`：官方库审计清单与代码一致（334 个文件，0 个未覆盖）。
- `mutation_*.log`：5 个变异脚本的原始输出（336 个变异，被抓 326、按预期存活 10、非预期存活 0）。
