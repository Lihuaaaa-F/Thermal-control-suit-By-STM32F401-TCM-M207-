# WP_ZONE 证据目录

加阀分区（老师 2026-12-09 六条新要求；分支 `feat/sline-zone`）。结果文档：`docs/results/WP_ZONE_结果.md`。

## baseline_old_fw/ —— 旧固件（加阀之前）的真机基线帧，19 张

- 固件：`feat/sline-pump` 线的现成产物（提交 8970db1，fw 1.4.0，协议 3）——屏 BENCH 档 + 主控默认档，2026-12-09 22:08 配对烧录。
  这是**改动之前**的界面；新版面的真机帧取证（待上机）拿它做逐像素比对的参照（`project_tcs/tools/fb_diff.py`）。
- 抓取方式：DAP 探针读帧缓冲（`project_tcs/tools/fb_dump.py`），1024×600，PNG 原样。
- 现场条件：屏 + 主控 + M207 模块与探头在线（帧顶栏状态条显示"模块在线"；主页帧里的水温 15.1 / 14.4 °C、体温 18.5 °C 是当时的真实读数）；
  每张图顶栏的状态条 / 横幅 / 数值都是那个时刻的真实状态，比对时要让开。

| 前缀 | 张数 | 时刻 | 状态 |
|---|---|---|---|
| `z0_prod_home.png` | 1 | 22:08 | 交付档（PROD）刚上电的主页 |
| `z0_prod2bench_home.png` | 1 | 22:11 | 换烧台架档（BENCH）后的主页 |
| `z0_bench_*.png` | 9 | 22:12–22:20 | 台架档，**主控处于急停锁存**（红色急停横幅在）：chart / conn / dlg_estop / dlg_mode / mode_auto / mode_manual / mode_manual_back / pump / tune |
| `z0c_bench_*.png` | 8 | 22:34–22:41 | 台架档，**急停已解除的干净态**：home / chart / conn / dlg_estop / dlg_mode / mode_manual / pump / tune |

页面对照（旧 → 新）：`mode_manual` / `mode_auto` / `pump` 三个页面在新固件里由手动页 / 自动页取代（"水泵"标签页取消）；
`tune` 由"每行只有加减"的新版面取代；`home` / `chart` 只有水箱卡标题与图例的名字会变（贴身 / 环境 → 冷水 / 热水）。

## web/ —— 网页端的浏览器门禁输出

`python esp32/tools/web_zone_check.py`（自起 `web_mock` + 无头 Chrome，390×844 手机视口；**连不到真机**）：

- `zone_web_mobile_top.png`：手机视口，三张卡（名字已跟 TEC 方向走；刚上电的健康状态）
- `zone_web_mobile_zones.png`：手机视口，分区体温面板（手动模式、阀全关）
- `zone_web_mobile_zones_active.png`：手机视口，自动模式下"一冷一热"时的面板（冷阀 / 热阀各开一个，阀键禁用）
- `zone_web_desktop.png`：1280×900，分区行单行排布
- `zone_web_check.json`：逐项结果（39 项 + 页面无异常 X0，共 40 项）

四张截图都在交互检查之前或中途拍：检查一路把状态改到急停锁存，跑完后的页面不适合当证据。

**没有的东西**：新固件的屏端真机帧（`frame_matrix.py` / `ui_rects.py`）、真机网页截图、手机实看——设备在 2026-12-10 01:50 被用户断开另作他用，
这些列在结果文档的"待上机清单"里，补做后放 `frames/`、`scripts/`（与 `docs/evidence/WP_PUMP/` 同一种目录）。
