# WP_PUMP 真机取证证据（2026-12-07 ~ 12-08）

结果文档：`docs/results/WP_PUMP_结果.md`。设备：台架（ESP32-S3 `CC:68:C7:91:E1:88` + H743 屏），**M207 温控模块不在线、未布防**——
所有帧都是这一种形态（水温 `--.-`、TEC"未知"、有"温控模块通信中断"横幅）。

## frames/（整屏帧，`tools/fb_dump.py` 读 `g_shown_fb`，1024×600）

| 文件 | 屏端固件 | 画面 |
|---|---|---|
| `base_home.png`、`base_mode_manual.png`、`base_mode_auto.png` | S 线基线 BENCH（`git=e65bf17e-dirty`，sha256 前 16 位 c037730c5d4cffc8） | 主页 / 模式页手动 / 模式页自动 |
| `fw140_home.png`、`fw140_mode_manual.png`、`fw140_mode_auto.png`、`fw140_pump.png` | fw 1.4.0 BENCH @ 99492fe（字库已修、口径修正前） | 主页 / 温控页手动 / 温控页自动 / 水泵页 |
| `fw140_final_home.png`、`fw140_final_mode_manual.png`、`fw140_final_pump.png` | fw 1.4.0 BENCH @ **8970db1**（最终代码） | 同上三页；与上一行只差体温数字（17.5 → 17.4） |
| `fw140_pump_p1_on.png` | @ 8970db1 | 水泵页，泵 1 设"开"：键高亮在"开"，状态"运行" |
| `prefix_pump_p1_on.png` | @ 99492fe（修正前） | 同一动作，状态写成了"强制运行"——结果文档 §6.6 的来由 |
| `fw140_pump_p1_off.png` | @ 99492fe | 水泵页，泵 1 设"关"："关"高亮，状态"停止" |
| `fw140_home_pump1_on.png` | @ 99492fe | 主页，泵 1 开：卡 1 的胶囊变绿"泵开" |
| `fontregression_home.png`、`fontregression_mode_manual.png` | @ 1060a69（字库修正前） | 扩展字笔画变粗的那一版——结果文档 §6.3 |
| `prod_home.png` | fw 1.4.0 **PROD** @ 8970db1 | 交付档主页（无帧率叠层）；设备收尾时屏上就是它 |

抓帧时屏的右下角有台架档的帧率叠层（每帧数字不同），比对时一律屏蔽。

## diff/（差异图：品红 = 矩形外不同，黄 = 矩形内不同）

| 文件 | 比的是 |
|---|---|
| `home_vs_base.png` | `fw140_home.png` 对 `base_home.png`（屏蔽两个泵胶囊） |
| `mode_manual_vs_base.png`、`mode_auto_vs_base.png` | 温控页两帧对基线（屏蔽标签键） |
| `fontregression_home_vs_base.png`、`fontregression_mode_manual_vs_base.png` | 字库修正前的帧对基线（同样的矩形） |
| `home_pump1_on_vs_home.png` | 主页泵 1 开 对 主页静止 |
| `pump_p1_off_vs_pump.png` | 水泵页泵 1 关 对 水泵页静止 |

数字看 `fb_compare.txt`（脚本原样输出；文件头有临时文件名与本目录文件名的对应）。

## 文本

- `fb_compare.txt` — `fb_diff.py` 每一次的原样输出（§1–§4 基线比对；§5 字库回归的判别性；§6–§8 刺激帧；§9–§12 口径修正后的复核）。
- `esp32_log_excerpt.txt` — 主控串口日志里与泵 / 版本 / 控制台命令有关的行（带原日志行号）。含：上电自检 `[PUMPLB]`、
  每次 `pump` 命令的回显与日志、30 秒延停（`TTL expired -> AUTO` 到 `ch1 OFF` 正好 30.000 s）。
- `console_transcript.txt` — 取证脚本的原样输出：刺激顺序、时延试验（`lat_once*.txt`）、收尾状态、配对烧录记录、探针停顿实测。

## scripts/（取证用的脚本，原样；路径是当时临时目录的，不能直接重跑）

- `lat_once.py` / `lat_once_seq.sh` — "每试验只读一次探针"量时延（结果文档 §6.4）。头注写了量法和上界 / 下界的算法。
- `lat_measure.py`、`pill_poll.py` — 起初用的连续轮询法（结果偏大，原因见下）与"变化后冻结画面再整屏取证"。
- `clkprobe.py`、`clkprobe2.py`、`cal_delta.py` — 核实 `probe-rs read` 每次让 H743 内核停 0.14~0.18 s 的实验。
- `cap_seq.sh`、`stim_seq.sh`、`verify_seq.sh`、`dev_ui.sh` — 抓帧 / 刺激 / 复验的顺序脚本。
- `dev_pair_flash.sh`、`dev_esptool_flash.sh` — 配对烧录（先开始烧 ESP32，3 秒后烧屏：屏被停住时主控应用还没起来，不触发断链急停）。

入库的通用工具：`project_tcs/tools/fb_diff.py`（两帧逐像素比对；矩形外有差异时退出码 1）。

## 取证时注意

- `probe-rs read` 每读一次内存，H743 内核都要停 0.14~0.18 s。整屏 `fb_dump` 约 49 s 连续读，期间屏端约四成时间是停的；
  用探针连续轮询去量时延，结果只会偏大。
- 现场工具对水泵页两行键区一律拒绝注入点击（`site_common.tap_guarded` 禁区），所以"真手指点泵键"没有真机证据。
- 泵只在刺激验证时经诊断档 console 短暂开过（每段几秒，另有一次 6 秒 + 30 秒延停）；全程没有驱动过 TEC。
