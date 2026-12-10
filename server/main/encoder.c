#include "encoder.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char *TAG = "encoder";

#define EDGES_PER_DETENT 4
#define PCNT_HIGH_LIMIT 10000
#define PCNT_LOW_LIMIT (-10000)
#define BTN_DEBOUNCE_US 20000
#define BTN_LONG_US 1000000

static pcnt_unit_handle_t s_unit;
static bool s_ready;

static bool s_btn_raw;
static bool s_btn_stable;
static int64_t s_btn_change_us;
static int64_t s_btn_press_us;
static bool s_long_fired;
static int s_last_detent;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static void gpio_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << CONFIG_ENC_A_GPIO) | (1ULL << CONFIG_ENC_B_GPIO) |
                        (1ULL << CONFIG_ENC_KEY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

static void pcnt_init(void)
{
    pcnt_unit_config_t unit = {
        .high_limit = PCNT_HIGH_LIMIT,
        .low_limit = PCNT_LOW_LIMIT,
        .flags.accum_count = true,
    };
    ESP_ERROR_CHECK(pcnt_new_unit(&unit, &s_unit));

    pcnt_glitch_filter_config_t filter = {
        .max_glitch_ns = 1000,
    };
    ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(s_unit, &filter));

    pcnt_channel_handle_t chan_a = NULL;
    pcnt_channel_handle_t chan_b = NULL;

    pcnt_chan_config_t a_cfg = {
        .edge_gpio_num = CONFIG_ENC_A_GPIO,
        .level_gpio_num = CONFIG_ENC_B_GPIO,
    };
    pcnt_chan_config_t b_cfg = {
        .edge_gpio_num = CONFIG_ENC_B_GPIO,
        .level_gpio_num = CONFIG_ENC_A_GPIO,
    };
    ESP_ERROR_CHECK(pcnt_new_channel(s_unit, &a_cfg, &chan_a));
    ESP_ERROR_CHECK(pcnt_new_channel(s_unit, &b_cfg, &chan_b));

    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(
        chan_a, PCNT_CHANNEL_EDGE_ACTION_DECREASE,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(
        chan_a, PCNT_CHANNEL_LEVEL_ACTION_KEEP,
        PCNT_CHANNEL_LEVEL_ACTION_INVERSE));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(
        chan_b, PCNT_CHANNEL_EDGE_ACTION_INCREASE,
        PCNT_CHANNEL_EDGE_ACTION_DECREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(
        chan_b, PCNT_CHANNEL_LEVEL_ACTION_KEEP,
        PCNT_CHANNEL_LEVEL_ACTION_INVERSE));

    ESP_ERROR_CHECK(pcnt_unit_add_watch_point(s_unit, PCNT_HIGH_LIMIT));
    ESP_ERROR_CHECK(pcnt_unit_add_watch_point(s_unit, PCNT_LOW_LIMIT));

    ESP_ERROR_CHECK(pcnt_unit_enable(s_unit));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(s_unit));
    ESP_ERROR_CHECK(pcnt_unit_start(s_unit));
}

void encoder_init(void)
{
    gpio_init();
    pcnt_init();

    const int64_t now = now_us();
    s_btn_raw = gpio_get_level(CONFIG_ENC_KEY_GPIO) != 0;
    s_btn_stable = s_btn_raw;
    s_btn_change_us = now;
    s_btn_press_us = now;
    s_long_fired = false;
    s_last_detent = 0;
    s_ready = true;

    ESP_LOGI(TAG, "ready: A=%d B=%d KEY=%d", CONFIG_ENC_A_GPIO,
             CONFIG_ENC_B_GPIO, CONFIG_ENC_KEY_GPIO);
}

enc_event_t encoder_poll(void)
{
    if (!s_ready) {
        return ENC_EVENT_NONE;
    }

    const int64_t now = now_us();

    int raw = 0;
    pcnt_unit_get_count(s_unit, &raw);
    const int detent = raw / EDGES_PER_DETENT;
    if (detent != s_last_detent) {
        const int step = detent - s_last_detent;
        s_last_detent = detent;
        return step > 0 ? ENC_EVENT_CW : ENC_EVENT_CCW;
    }

    const bool level = gpio_get_level(CONFIG_ENC_KEY_GPIO) != 0;
    if (level != s_btn_raw) {
        s_btn_raw = level;
        s_btn_change_us = now;
    }

    if (s_btn_raw != s_btn_stable && now - s_btn_change_us >= BTN_DEBOUNCE_US) {
        s_btn_stable = s_btn_raw;
        if (!s_btn_stable) {
            s_btn_press_us = now;
            s_long_fired = false;
        } else if (!s_long_fired) {
            return ENC_EVENT_CLICK;
        }
    }

    if (!s_btn_stable && !s_long_fired && now - s_btn_press_us >= BTN_LONG_US) {
        s_long_fired = true;
        return ENC_EVENT_LONG;
    }

    return ENC_EVENT_NONE;
}
