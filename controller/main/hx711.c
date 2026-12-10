#include "hx711.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char *TAG = "hx711";

#define PULSE_US 5
#define READY_TIMEOUT_MS 300

static bool s_ready;

#if CONFIG_CTRL_HX711_ENABLED
static bool wait_ready(uint32_t timeout_ms)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (gpio_get_level(CONFIG_CTRL_HX711_DT_GPIO) != 0) {
        if (esp_timer_get_time() > deadline) {
            return false;
        }
        esp_rom_delay_us(10);
    }
    return true;
}
#endif

void hx711_init(void)
{
#if CONFIG_CTRL_HX711_ENABLED
    gpio_config_t dt = {
        .pin_bit_mask = 1ULL << CONFIG_CTRL_HX711_DT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&dt));

    gpio_config_t sck = {
        .pin_bit_mask = 1ULL << CONFIG_CTRL_HX711_SCK_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&sck));
    gpio_set_level(CONFIG_CTRL_HX711_SCK_GPIO, 0);

    s_ready = true;
    ESP_LOGI(TAG, "ready: DOUT %d, SCK %d", CONFIG_CTRL_HX711_DT_GPIO,
             CONFIG_CTRL_HX711_SCK_GPIO);
#endif
}

bool hx711_ready(void)
{
    return s_ready;
}

bool hx711_read_raw(int32_t *out)
{
#if CONFIG_CTRL_HX711_ENABLED
    if (!s_ready || out == NULL) {
        return false;
    }
    if (!wait_ready(READY_TIMEOUT_MS)) {
        return false;
    }

    uint32_t value = 0;
    for (int i = 0; i < 24; i++) {
        gpio_set_level(CONFIG_CTRL_HX711_SCK_GPIO, 1);
        esp_rom_delay_us(PULSE_US);
        value = (value << 1) |
                (uint32_t)gpio_get_level(CONFIG_CTRL_HX711_DT_GPIO);
        gpio_set_level(CONFIG_CTRL_HX711_SCK_GPIO, 0);
        esp_rom_delay_us(PULSE_US);
    }

    /* 25th pulse: next conversion uses gain 128, channel A. */
    gpio_set_level(CONFIG_CTRL_HX711_SCK_GPIO, 1);
    esp_rom_delay_us(PULSE_US);
    gpio_set_level(CONFIG_CTRL_HX711_SCK_GPIO, 0);
    esp_rom_delay_us(PULSE_US);

    if (value & 0x800000u) {
        value |= 0xFF000000u;
    }
    *out = (int32_t)value;
    return true;
#else
    (void)out;
    return false;
#endif
}

bool hx711_read_average(int samples, int32_t *out)
{
    if (out == NULL || samples < 1) {
        return false;
    }
    int64_t sum = 0;
    int good = 0;
    for (int i = 0; i < samples; i++) {
        int32_t raw;
        if (hx711_read_raw(&raw)) {
            sum += raw;
            good++;
        }
    }
    if (good == 0) {
        return false;
    }
    *out = (int32_t)(sum / good);
    return true;
}

int32_t hx711_grams(int32_t raw, const ctrl_settings_t *settings)
{
    if (settings == NULL || settings->scale_counts_per_g_milli <= 0) {
        return 0;
    }
    int64_t counts = (int64_t)raw - settings->scale_offset;
    int64_t grams = counts * 1000 / settings->scale_counts_per_g_milli;
    if (grams > INT32_MAX) {
        grams = INT32_MAX;
    }
    if (grams < INT32_MIN) {
        grams = INT32_MIN;
    }
    return (int32_t)grams;
}
