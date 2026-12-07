# 调温服 Thermal Control Suit（TCS）

现行架构（v2）：**ESP32-S3 = 主控**（M207 温控模块 / TMP117 体温 / 风扇 / 双水泵直连；控制闭环 / 注册表真值 / NVS / WiFi 热点 + 网页），
**STM32H743 = 纯屏幕终端**（LVGL 9、1024×600、触摸、急停入口）。两端经 UART 230400 成对通信。
规格正典 `docs/现行规格说明书_v1.3.md`、界面规范 `docs/现行UI规范_v1.3.md`、工具与硬性纪律见 `README.md`。

## 开工先核对分支（2026-12-07 教训）

- 动代码 / 烧录之前先核对：`git branch --show-current && git log --oneline -3 && git merge-base --is-ancestor <现行主线> HEAD && echo on-mainline`，
  确认当前工作树在现行主线上。现行主线 = `feat/sline-pump`（2026-12-08；tag `pump-ui-r1`；在 S 线之上移植双水泵，fw 1.4.0；待用户审查，未推送）。
- 2026-12-07 事故：泵分支（`feat/pump-actuator`）与 UX 分支（`feat/ui-ux-clarity`）都是从旧线 `4e2d9ad` 拉出来的，烧到真机后屏端界面整体退回旧线，
  用户已经做好的手动 / 自动部分被"改坏"。**从别的分支搬功能：先核对祖先关系，再按文件手工移植，不做跨线 git merge。**
- 主工作树是 `D:\Espressif\ws\tcs`；`tcs-int2`、`tcs-uiux`、`tcs-gate-*` 等是别的工作树，不要在里面改东西。
- 基于旧线 `4e2d9ad`、**不能直接合并**的只有两个分支：`feat/pump-actuator`（旧线上的泵工作，现场封存在 2b3b3d8，仅作移植参照；
  泵部分已移植）与 `feat/ui-ux-clarity`（帮助页 / 调参两页，界面改动尚未移植）。
  `feat/esp32-console-web` 是 U 线网页分支，属于现行主线的祖先，不是旧线。

## 目录

- `esp32/` — ESP-IDF v5.5.x 主控工程（`components/`：tcs_core 控制 / tcs_link 链路 / tcs_web 网页 / tcs_m207 / tcs_tmp117 / tcs_fan / tcs_pump / tcs_wifi 热点）；
  改配置只改 `sdkconfig.defaults`，不手改 sdkconfig。早期"STM32F401 主控 + 墨水屏"方案已经不用：墨水屏组件不在现行主线里（相关文档 `docs/epaper-workflow.md` 还在仓库里）。
- `project_tcs/` — H743 屏端固件（CMake + arm-none-eabi + Ninja；`-DTCS_PROFILE=PROD|BENCH|SIM`，默认 PROD）。
- `protocol/` — 两端共用的唯一协议源 `tcs_proto.h`、版本唯一源 `tcs_version.h`。
- `docs/results/` 各 WP 结果文档；`docs/evidence/` 真机证据；`docs/台账.md` 台账。

## 开发纪律

- 遵循 embedded-dev-loop skill（根内核 + 平台附录）。ESP32：先 `source ~/.claude/skills/embedded-dev-loop/platforms/esp32/scripts/activate_idf.sh`，
  之后 `idf.py` 可用；日常闭环 `bash ~/.claude/skills/embedded-dev-loop/platforms/esp32/scripts/esp_loop.sh all`（build → flash → log）。
  引脚红线：GPIO33-37 被 Octal PSRAM 占用、GPIO26-32 是 Flash；模拟采样走 ADC1（GPIO1-10）。
- STM32F401 早期方案已由"H743 屏终端 + ESP32 主控"取代；CubeMX / Keil 相关清单仍见 skill 的 `platforms/stm32/`。
- 失败 2 次停并报告；改过源码必须重 build；halt 类调试别用在温控回路（加热安全）；用户明确要求不做任何驱动 TEC 的实测操作。
- push 策略（沿用旧版本文件的写法）：feature 分支一个单元完成并经审查后再 push。
- 烧 ESP32 之前先停串口桥（`project_tcs/tools/site/esp_bridge.py` 占着串口）。重烧屏要与"烧 ESP32"配对进行，
  否则在没接 M207 的台架上会触发"屏链路断开 = 急停"，而且解不掉（做法见 `docs/evidence/WP_PUMP/README.md`）。
- `probe-rs read` 每读一次内存，H743 内核都会停约 0.16 s：不要用它连续轮询去量时延（结果只会偏大）；
  `fb_dump.py` 读帧期间屏端的触摸 / 急停响应会变慢。改 UI 后的帧比对用 `project_tcs/tools/fb_diff.py`（矩形外有差异时退出码 1）。
