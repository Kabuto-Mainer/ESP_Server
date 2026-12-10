#include "pca9685.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "sdkconfig.h"

static const char *TAG = "pca9685";

#define REG_MODE1 0x00
#define REG_MODE2 0x01
#define REG_LED0_ON_L 0x06
#define REG_PRESCALE 0xFE

#define MODE1_RESTART 0x80
#define MODE1_AI 0x20
#define MODE1_SLEEP 0x10

static i2c_master_dev_handle_t s_dev;
static bool s_ready;
static uint16_t s_level[FABRIC_PWM_CHANNELS];

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
}

static esp_err_t read_reg(uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, value, 1, 50);
}

void pca9685_init(void)
{
#if CONFIG_CTRL_PCA9685_OE_GPIO >= 0
    gpio_config_t oe = {
        .pin_bit_mask = 1ULL << CONFIG_CTRL_PCA9685_OE_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&oe));
    /* OE is active low: keep all outputs off while the chip starts up. */
    gpio_set_level(CONFIG_CTRL_PCA9685_OE_GPIO, 1);
#endif

    memset(s_level, 0, sizeof(s_level));

    if (!i2c_bus_init() ||
        i2c_bus_add(CONFIG_CTRL_PCA9685_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot attach to 0x%02X", CONFIG_CTRL_PCA9685_ADDR);
        return;
    }

    uint8_t mode1 = 0;
    if (read_reg(REG_MODE1, &mode1) != ESP_OK) {
        ESP_LOGE(TAG, "no answer at 0x%02X", CONFIG_CTRL_PCA9685_ADDR);
        return;
    }

    if (write_reg(REG_MODE1, (uint8_t)((mode1 | MODE1_SLEEP) & ~MODE1_AI)) !=
            ESP_OK ||
        write_reg(REG_MODE2, 0x04) != ESP_OK) { /* totem pole outputs */
        ESP_LOGE(TAG, "configuration failed");
        return;
    }

    /* 25 MHz internal oscillator, 4096 steps. */
    uint32_t prescale = (25000000u + 2048u * CONFIG_CTRL_PWM_FREQ_HZ) /
                        (4096u * CONFIG_CTRL_PWM_FREQ_HZ) - 1u;
    if (prescale < 3) {
        prescale = 3;
    }
    if (prescale > 255) {
        prescale = 255;
    }
    if (write_reg(REG_PRESCALE, (uint8_t)prescale) != ESP_OK) {
        ESP_LOGE(TAG, "prescale write failed");
        return;
    }
    if (write_reg(REG_MODE1, (uint8_t)((mode1 & ~MODE1_SLEEP) | MODE1_AI |
                                      MODE1_RESTART)) != ESP_OK) {
        ESP_LOGE(TAG, "wake-up failed");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(2));

    s_ready = true;
    pca9685_off();

#if CONFIG_CTRL_PCA9685_OE_GPIO >= 0
    gpio_set_level(CONFIG_CTRL_PCA9685_OE_GPIO, 0);
#endif

    ESP_LOGI(TAG, "ready at 0x%02X, %d Hz, prescale %u",
             CONFIG_CTRL_PCA9685_ADDR, CONFIG_CTRL_PWM_FREQ_HZ, prescale);
}

bool pca9685_ready(void)
{
    return s_ready;
}

void pca9685_set(uint8_t channel, uint16_t level)
{
    if (!s_ready || channel >= FABRIC_PWM_CHANNELS) {
        return;
    }
    if (level > FABRIC_LEVEL_MAX) {
        level = FABRIC_LEVEL_MAX;
    }
    if (s_level[channel] == level) {
        return;
    }
    s_level[channel] = level;

    uint16_t off;
    if (level == 0) {
        off = 0;
    } else if (level >= FABRIC_LEVEL_MAX) {
        off = 4095;
    } else {
        off = (uint16_t)(((uint32_t)level * 4095u + 500u) / 1000u);
        if (off == 0) {
            off = 1;
        }
    }

    uint8_t buf[5] = {
        (uint8_t)(REG_LED0_ON_L + 4 * channel),
        0,
        0,
        (uint8_t)(off & 0xFF),
        (uint8_t)(off >> 8),
    };
    if (i2c_master_transmit(s_dev, buf, sizeof(buf), 50) != ESP_OK) {
        ESP_LOGW(TAG, "write channel %u failed", channel);
    }
}

void pca9685_set_all(const uint16_t levels[FABRIC_PWM_CHANNELS])
{
    for (uint8_t i = 0; i < FABRIC_PWM_CHANNELS; i++) {
        pca9685_set(i, levels[i]);
    }
}

void pca9685_off(void)
{
    static const uint16_t zero[FABRIC_PWM_CHANNELS];
    if (!s_ready) {
        return;
    }
    pca9685_set_all(zero);
}
