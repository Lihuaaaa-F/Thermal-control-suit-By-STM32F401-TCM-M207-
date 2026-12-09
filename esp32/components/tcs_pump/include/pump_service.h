/**
 * pump_service.h — 双路水泵驱动（ESP32-S3；与风扇同驱动方式）
 *
 * P1=GPIO6（TC1 冷水箱）、P2=GPIO7（TC2 热水箱；2026-12-10 前写作贴身水箱 / 环境水箱）；
 * GPIO 推挽 → 光耦输入，**低电平=开**；LEDC 25kHz/10bit，控制只用 0/100。
 * 上电默认 OFF（引脚恒高）；boottest 不发开通脉冲，避免干转。
 */
#ifndef TCS_PUMP_SERVICE_H
#define TCS_PUMP_SERVICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUMP1_GPIO      6
#define PUMP2_GPIO      7
#define PUMP_FREQ_HZ    25000
#define PUMP_DUTY_MAX   100

int     pump_service_start(void);          /* LEDC 初始化（duty=0 关）。0=ok */
int     pump_set_on(uint8_t ch, uint8_t on); /* ch=1/2；0=成功，-1=失败/未就绪 */
uint8_t pump_get_on(uint8_t ch);           /* 已成功写入硬件的状态 */

/* 上电自测：只验 OFF 电平（高）+ g_tcs 位为 0，不发开通脉冲。
 * 返回 0=通过，-1=失败（main 走 fail-safe）。证据=[PUMPLB] */
int     pump_lb_boottest(void);

#ifdef __cplusplus
}
#endif
#endif /* TCS_PUMP_SERVICE_H */
