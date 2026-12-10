# WP_FIX3 证据（2026-12-10 晚；用户三条：M207 数据"经常未知" / 自动模式两路 TEC 同向 / 急停恢复后泵自开）

结果与结论见 `docs/results/WP_FIX3_结果.md`；规格见 `docs/现行规格说明书_v1.5.md` §15。**这一轮没有上机**（设备没碰），下面都是主机侧与旧固件日志的证据。

## 第 1 条：M207 电学量"未知"

| 文件 | 是什么 |
|---|---|
| `m207_log_stats.txt` | 真机日志的统计：`[M207P]` 应答时延分布、`out of range` 的读数与每 10 分钟条数、补记（三个丢帧计数是累计值） |
| `m207_oor_lines.txt` | 真机日志里电学量被当作坏值丢掉的**全部 434 行**（原文） |
| `m207p_windows.csv` | 每个 `[M207P]` 统计窗（10 s）的 off / unexpected / txdrop / linedrop / qdrop / wdrop / lat_max / lat_avg / lat_n，共 3835 行 |
| `m207p.py` `m207oor.py` | 上面两份统计的生成脚本（只读，吃串口日志） |
| `exp_elec_sched.c` | 主机仿真：假模块的应答到达拍 / 丢包率 / 电流坏值比例可设，跑与 `test_m207_core` 同一套源文件，量 1000 s 里"数据龄超过判据 → 未知"的时间占比 |
| `exp_elec.sh` | 用**当前工作树**的 `m207_core.c` 编并跑（改后） |
| `exp_old.sh` | 用 `git show HEAD:` 取出的 `m207_core.c` / `m207_service.h` 编并跑（改前）。**提交之后要复现"改前"，把脚本里的 `HEAD` 换成提交号 `b3d0b5e`** |
| `exp_table_before.txt` / `exp_table_after.txt` | 改前 / 改后的原始输出（每个场景两行：帧数与计数、刷新间隔 / 龄峰 / 未知占比与段数） |
| `exptab.py` | 把原始输出整理成一张表 |

日志出处：`docs/evidence/WP_UCON/` 那一轮（2026-12-10，诊断档 `webtest dump`，提交 `b3d0b5e` 的驱动）的设备串口日志，177 分钟；完整日志没有入库（3.2 MB），入库的是上面三份摘录。

复现实验（主机，不入门禁）：

```bash
cp docs/evidence/WP_FIX3/exp_elec_sched.c esp32/tests/        # 它要 include tests/m207_tb.h
bash docs/evidence/WP_FIX3/exp_elec.sh                          # 改后（当前工作树）
bash docs/evidence/WP_FIX3/exp_old.sh                           # 改前（HEAD 的 m207 驱动）
rm esp32/tests/exp_elec_sched.c                                 # 用完删掉，别留在 tests/ 里（审计按磁盘枚举）
```

实验台自己踩过的坑（都在源文件头部注释里）：被推后的应答每拍又被再推后、槽位标记没清、场景表填错列、未知段数用了累计计数、第一行 printf 多传一个参数——所以看结论前先看"场景真的生效了"的计数器（电流坏值条数、丢帧数）。

## 第 2、3 条：自动模式两路同向 / 泵延停起算

没有单独的证据文件：判别力在用例与变异里（`esp32/tests/test_zone_sim.c`、`test_control_esp32.c`、`test_control_manual.c`、`test_pump_pure.c`；
`mutation_zone_sim.py` Z35–Z40、`mutation_control.py` ZC 系列、`mutation_pump_policy.py` P01–P08），输出见结果文档。
网页的真浏览器检查输出与截图在 `project_tcs/build/web_zone/`（`web_zone_check.py` 每次重跑会覆盖）。
