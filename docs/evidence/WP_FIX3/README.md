# WP_FIX3 证据（2026-12-10 晚；用户三条：M207 数据"经常未知" / 自动模式两路 TEC 同向 / 急停恢复后泵自开）

结果与结论见 `docs/results/WP_FIX3_结果.md`；规格见 `docs/现行规格说明书_v1.5.md` §15。**这一轮没有上机**（设备没碰），下面都是主机侧与旧固件日志的证据。
代码在提交 `820a223`；本目录里标 "（`820a223` 之后）" 的文件是那次提交之后补进来的（构建输出、变异输出、`run_all` 输出——它们记录的正是那个提交的源码）。

## 第 1 条：M207 电学量"未知"

| 文件 | 是什么 |
|---|---|
| `m207_log_stats.txt` | 真机日志的统计：`[M207P]` 应答时延分布、`out of range` 的读数与每 10 分钟条数、补记（三个丢帧计数是累计值） |
| `m207_oor_lines.txt` | 真机日志里电学量被当作坏值丢掉的**全部 434 行**（原文） |
| `m207p_windows.csv` | 每个 `[M207P]` 统计窗（10 s）的 off / unexpected / txdrop / linedrop / qdrop / wdrop / lat_max / lat_avg / lat_n，共 3835 行 |
| `m207p.py` `m207oor.py` | 上面两份统计的生成脚本（只读，吃串口日志） |
| `exp_elec_sched.c` | 主机仿真：假模块的应答到达拍 / 丢包率 / 电流坏值比例可设，跑与 `test_m207_core` 同一套源文件，量 1000 s 里"数据龄超过判据 → 未知"的时间占比 |
| `exp_elec.sh` | 用**当前工作树**的 `m207_core.c` 编并跑（改后） |
| `exp_old.sh` | 用修改前（提交 `b3d0b5e`）的 `m207_core.c` / `m207_service.h` 编并跑（改前）；提交号可以当参数给 |
| `exp_table_before.txt` / `exp_table_after.txt` | 改前 / 改后的原始输出（每个场景两行：帧数与计数、刷新间隔 / 龄峰 / 未知占比与段数） |
| `exptab.py` | 把原始输出整理成一张表 |

日志出处：`docs/evidence/WP_UCON/` 那一轮（2026-12-10，诊断档 `webtest dump`，提交 `b3d0b5e` 的驱动）的设备串口日志，177 分钟；完整日志没有入库（3.2 MB），入库的是上面三份摘录。

复现实验（主机，不进门禁）：

```bash
cp docs/evidence/WP_FIX3/exp_elec_sched.c esp32/tests/        # 它要 include tests/m207_tb.h
bash docs/evidence/WP_FIX3/exp_elec.sh                          # 改后（当前工作树）
bash docs/evidence/WP_FIX3/exp_old.sh                           # 改前（b3d0b5e 的 m207 驱动）
rm esp32/tests/exp_elec_sched.c                                 # 用完删掉，别留在 tests/ 里（审计按磁盘枚举）
```

实验台自己踩过的坑（都在源文件注释里）：被推后的应答每拍又被再推后、槽位标记没清、场景表填错列、未知段数用了累计计数、第一行 printf 多传一个参数——
所以看结论前先看"场景真的生效了"的计数器（电流坏值条数、丢帧数）。前两版的表里"未知段数"恒为 1、三个计数栏错位一格，`exp_table_*.txt` 是改正后的版本。

## 判别性（变异，`820a223` 之后跑；`.log` 被 .gitignore 挡住，所以存成 `.txt`）

`mutation_<名字>.txt` = `esp32/tests/mutation_<名字>.py` 的完整输出（9 个）+ `mutation_ui_model.txt`（屏端）。每个文件最后一行是 `ALL AS EXPECTED`。

## 主机门禁（`820a223` 之后跑）

| 文件 | 是什么 |
|---|---|
| `esp32_run_all.txt` | 主控主机套件 `esp32/tests/run_m207_tests.sh` 的输出（ALL GREEN） |
| `screen_run_all.txt` | 屏端 `project_tcs/tests/run_all.sh` 的输出（ALL GREEN；它里面也会跑一遍主控套件与浏览器门禁） |
| `zone_web_check.json`、`zone_web_mobile_top.png`、`zone_web_mobile_zones_active.png` | 网页真浏览器检查（模拟台 + 无头 Chrome）的结果与两张截图；后一张是自动模式、既要冷又要热时的分区面板 |
| `web_replay_check.txt`、`web_replay/` | 真机转储回放（71 PASS / 0 FAIL）的结果与 8 张截图 |

## 七档从零构建（提交 `820a223` 之后）

| 文件 | 是什么 |
|---|---|
| `final_h743_matrix.txt` | 屏端 PROD / BENCH / SIM / SIMWG：`project_tcs/tools/build_matrix.sh` 的输出 |
| `final_esp32_matrix.txt` | 主控默认 / 诊断 / 现场三档：同一脚本加 `--esp32-only --diag --site` |
| `h743_artifacts.txt`、`esp32_artifacts.txt` | 各档产物的哈希（给以后核对"板子上烧的是不是这一版"用；这一轮没烧） |

这一轮构建时限制过并行度（`CMAKE_BUILD_PARALLEL_LEVEL=3`、`IDF_BUILD_JOBS=3`），因为机器空闲内存只有 1 GB 出头；对结果没有影响。

## 第 2、3 条：自动模式两路同向 / 泵延停起算

没有单独的证据文件：判别力在用例与变异里（`esp32/tests/test_zone_sim.c`、`test_control_esp32.c`、`test_control_manual.c`、`test_pump_pure.c`；
`mutation_zone_sim.py` Z35–Z40、`mutation_control.py` ZC 系列、`mutation_pump_policy.py` P01–P08），输出在上面那 10 个 `mutation_*.txt` 里。

## r2（2026-12-10 深夜：用户裁定、曲线图例按贴身 / 环境分、固件 1.6.0）

上面那些文件是 `fix3-r1`（1.5.0）那一轮的，没有改动。这一轮的新证据都在子目录 `r2/`：

| 文件 | 是什么 |
|---|---|
| `r2/screen_run_all.txt` | 提交 `5e25308` 之后屏端整套 `run_all` 的输出（ALL GREEN；里面也跑了主控套件与浏览器门禁） |
| `r2/mutation_ui_model.txt` | 屏端 `mutation_ui_model.py` 的完整输出（表里加了 T15 / T16：128 个全抓） |
| `r2/web_zone/` | 网页真浏览器检查（55 / 55）的结果与 5 张截图；`zone_web_mobile_legend.png` 是自动模式制冷相位下的曲线图例（两张卡都叫冷水箱、图例是贴身水箱 / 环境水箱） |
| `r2/web_replay/` | 真机转储回放（71 PASS / 0 FAIL）的结果与 8 张截图；页面是 1.6.0 的，转储还是 WP_UCON 那份 |
| `r2/final_h743_matrix.txt`、`r2/final_esp32_matrix.txt` | 七档从零构建（提交 `d9dc5f5`）的输出 |
| `r2/artifacts.txt` | 七档产物的哈希与版本串（没烧） |

主控 9 个变异脚本这一轮没有重跑（它们的源文件自 `820a223` 起没改），上面那 9 份 `mutation_*.txt` 仍然有效。
真机的证据见下一节 `r2/device/`（23:18 两块板接上后已烧；三条修复的真机验证被模块离线挡住）。

### r2/device/（2026-12-10 23:18–23:33 上机）

| 文件 | 是什么 |
|---|---|
| `r2/device/device_transcript.txt` | 上机记录整理稿：两次成对烧录、主控 `status` / `ack` / `mstat`、交付套运行核对、真机帧说明、没验到的 |
| `r2/device/pair_flash_A_diag_bench.txt`、`pair_flash_B_default_prod.txt` | 成对烧录脚本的原始输出（esptool 校验、屏 6 点回读、屏版本串） |
| `r2/device/esp_console_log_A.txt` | 验证套期间主控串口日志原文（`[M207P]`：发帧在涨、`rxline=0` = 模块离线；`status` / `ack` / `mstat` 回显） |
| `r2/device/bench_home.png`、`bench_curve.png`、`bench_mode.png`、`prod_home.png` | 真机帧（1024×600）。曲线页图例 = 贴身水箱 / 环境水箱 / 体温；都带着安全态横幅（模块离线） |
