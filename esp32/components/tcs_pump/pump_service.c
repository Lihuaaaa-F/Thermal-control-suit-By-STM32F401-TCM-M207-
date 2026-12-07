/**
 * pump_service.c — 双路水泵驱动实现（ESP32-S3；LEDC，低=开）
 *
 * 与 fan_service 同一驱动口径：LEDC 25kHz/10bit，占空比 0=引脚恒高（关）、
 * 100=恒低（开）。P1/P2 用独立定时器，避免与风扇的 WS2812 借脚逻辑互相影响。
 * 官方查证：同 fan_service（检索 components.espressif.com 2026-10-26，PWM 驱动直接用官方 driver/ledc 与 driver/gpio，无额外官方件需求）；实现参考 IDF examples/peripherals/ledc/ledc_basic。
 */
#include "pump_service.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define TAG "PUMP"

#define PUMP_LEDC_SPEED_MODE LEDC_LOW_SPEED_MODE

typedef struct {
    int             gpio;
    ledc_timer_t    timer;
    ledc_channel_t  channel;
} pump_hw_t;

/* 定时器/通道与风扇（TIMER_0/CHANNEL_0）分开：泵与风扇同频，但独立配置，
 * 后续任一路改频不会牵动另一路。*/
static const pump_hw_t s_hw[2] = {
    { PUMP1_GPIO, LEDC_TIMER_1, LEDC_CHANNEL_1 },
    { PUMP2_GPIO, LEDC_TIMER_2, LEDC_CHANNEL_2 },
};

static uint8_t  s_ready[2];
static uint8_t  s_on[2];
static uint32_t s_err_cnt[2];

/* 低=开：低电平占空比 = pct% → LEDC duty（高电平计数）= (100-pct)/100 × 满 */
static uint32_t pct_to_duty(uint8_t pct)
{
    return (uint32_t)(PUMP_DUTY_MAX - pct) * ((1 << LEDC_TIMER_10_BIT) - 1)
           / PUMP_DUTY_MAX;
}

static int pump_idx(uint8_t ch)   /* ch=1/2 → 0/1 */
{
    return (ch == 1 || ch == 2) ? (int)(ch - 1) : -1;
}


int pump_service_start(void)
{
    if (s_ready[0] && s_ready[1]) return 0;

    for (int i = 0; i < 2; i++) {
        if (s_ready[i]) continue;
        ledc_timer_config_t tcfg = {
            .speed_mode      = PUMP_LEDC_SPEED_MODE,
            .timer_num       = s_hw[i].timer,
            .duty_resolution = LEDC_TIMER_10_BIT,
            .freq_hz         = PUMP_FREQ_HZ,
            .clk_cfg         = LEDC_AUTO_CLK,
        };
        esp_err_t err = ledc_timer_config(&tcfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ledc timer ch%u fail %s", (unsigned)(i + 1),
                     esp_err_to_name(err));
            return -1;
        }
        ledc_channel_config_t ccfg = {
            .speed_mode = PUMP_LEDC_SPEED_MODE,
            .channel    = s_hw[i].channel,
            .timer_sel  = s_hw[i].timer,
            .intr_type  = LEDC_INTR_DISABLE,
            .gpio_num   = s_hw[i].gpio,
            .duty       = pct_to_duty(0),   /* 上电=关（引脚恒高）*/
            .hpoint     = 0,
        };
        err = ledc_channel_config(&ccfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ledc channel ch%u fail %s", (unsigned)(i + 1),
                     esp_err_to_name(err));
            return -1;
        }
        /* 关键：channel_config 的初值需 update 才锁存到输出（风扇 boottest 也是
         * 通过 fan_set_duty 触发 update）。这里显式锁存 OFF 电平。*/
        (void)ledc_update_duty(PUMP_LEDC_SPEED_MODE, s_hw[i].channel);
        s_ready[i] = 1;
        s_on[i] = 0;
    }

    ESP_LOGI(TAG, "service started p1=gpio%d p2=gpio%d %ukHz/10bit low=on duty=0(off)",
             PUMP1_GPIO, PUMP2_GPIO, (unsigned)(PUMP_FREQ_HZ / 1000));
    return 0;
}

int pump_set_on(uint8_t ch, uint8_t on)
{
    int i = pump_idx(ch);
    if (i < 0) return -1;
    if (!s_ready[i]) return -1;

    uint8_t want = on ? 1u : 0u;
    esp_err_t e1 = ledc_set_duty(PUMP_LEDC_SPEED_MODE, s_hw[i].channel,
                                 pct_to_duty(want ? PUMP_DUTY_MAX : 0));
    esp_err_t e2 = ledc_update_duty(PUMP_LEDC_SPEED_MODE, s_hw[i].channel);
    if (e1 != ESP_OK || e2 != ESP_OK) {
        s_err_cnt[i]++;
        ESP_LOGE(TAG, "ch%u ledc set/update fail %s/%s (want=%u)",
                 (unsigned)ch, esp_err_to_name(e1), esp_err_to_name(e2),
                 (unsigned)want);
        return -1;
    }

    if (s_on[i] != want) {
        s_on[i] = want;
        ESP_LOGI(TAG, "ch%u %s (gpio%d)", (unsigned)ch,
                 want ? "ON" : "OFF", s_hw[i].gpio);
    }
    return 0;
}

uint8_t pump_get_on(uint8_t ch)
{
    int i = pump_idx(ch);
    return (i >= 0) ? s_on[i] : 0;
}

int pump_lb_boottest(void)
{
    static int s_result = -2;   /* -2=未跑；重复调用不得再 gpio_config（会把 LEDC 摘下）*/
    if (s_result != -2) return s_result;

    int fail = 0;

    /* 先验引脚：普通输出拉高回读，区分"外部拉低"与"LEDC 未输出"，并确保输入
     * 通路已使能（只用 LEDC 配置时 gpio_get_level 可能恒读 0——首版 boottest 即因此误判）。
     * 高电平=停泵，2ms 不会开泵。随后 LEDC 重新接管为 OFF。*/
    {
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << PUMP1_GPIO) | (1ULL << PUMP2_GPIO),
            .mode = GPIO_MODE_INPUT_OUTPUT,
            .pull_up_en = 0, .pull_down_en = 0,
            .intr_type = GPIO_INTR_DISABLE,
        };
        (void)gpio_config(&io);
        (void)gpio_set_level(PUMP1_GPIO, 1);
        (void)gpio_set_level(PUMP2_GPIO, 1);
        vTaskDelay(pdMS_TO_TICKS(2));
        ESP_LOGI(TAG, "[PUMPLB] precheck gpio%d=%d gpio%d=%d (want 1/1)",
                 PUMP1_GPIO, gpio_get_level(PUMP1_GPIO),
                 PUMP2_GPIO, gpio_get_level(PUMP2_GPIO));
    }

    if (pump_service_start() != 0) {
        ESP_LOGE(TAG, "[PUMPLB] FAIL service_start");
        fail++;
    }
    /* 显式写一次 OFF：确保 duty 已 update（与风扇自测同口径）*/
    (void)pump_set_on(1, 0);
    (void)pump_set_on(2, 0);
    vTaskDelay(pdMS_TO_TICKS(20));   /* 让 LEDC 输出稳定后再回读 */

    for (int i = 0; i < 2; i++) {
        if (!s_ready[i]) {
            ESP_LOGE(TAG, "[PUMPLB] FAIL ch%u not ready", (unsigned)(i + 1));
            fail++;
            continue;
        }
        /* 低=开：duty 0 时引脚必须是高。只回读 OFF 态，绝不开泵（干转保护）。*/
        int lvl = gpio_get_level(s_hw[i].gpio);
        if (lvl != 1) {
            ESP_LOGE(TAG, "[PUMPLB] FAIL ch%u gpio%d level=%d (want 1/OFF)",
                     (unsigned)(i + 1), s_hw[i].gpio, lvl);
            fail++;
        } else {
            ESP_LOGI(TAG, "[PUMPLB] ch%u gpio%d level=1 OFF PASS",
                     (unsigned)(i + 1), s_hw[i].gpio);
        }
    }

    ESP_LOGI(TAG, "[PUMPLB] RESULT fail=%d %s", fail, fail ? "FAIL" : "PASS");
    s_result = fail ? -1 : 0;
    return s_result;
}
