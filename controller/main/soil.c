#include "soil.h"

#include <math.h>

#include "ctrl_store.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "soil";

static adc_oneshot_unit_handle_t s_adc;
static adc_channel_t s_channel;
static bool s_ready;
static float s_filtered;
static bool s_have_filter;

void soil_init(void)
{
    adc_unit_t unit = ADC_UNIT_1;
    if (adc_oneshot_io_to_channel(CONFIG_CTRL_SOIL_GPIO, &unit, &s_channel) !=
            ESP_OK ||
        unit != ADC_UNIT_1) {
        ESP_LOGE(TAG, "GPIO %d is not an ADC1 pin", CONFIG_CTRL_SOIL_GPIO);
        return;
    }

    adc_oneshot_unit_init_cfg_t init = {
        .unit_id = ADC_UNIT_1,
        .clk_src = ADC_RTC_CLK_SRC_DEFAULT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init, &s_adc));

    adc_oneshot_chan_cfg_t chan = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, s_channel, &chan));

    s_ready = true;
    ESP_LOGI(TAG, "ready on GPIO %d (ADC1 channel %d)", CONFIG_CTRL_SOIL_GPIO,
             (int)s_channel);
}

bool soil_ready(void)
{
    return s_ready;
}

bool soil_read(uint16_t *raw, uint8_t *percent)
{
    if (!s_ready) {
        return false;
    }

    uint32_t sum = 0;
    int good = 0;
    for (int i = 0; i < CONFIG_CTRL_SOIL_SAMPLES; i++) {
        int sample = 0;
        if (adc_oneshot_read(s_adc, s_channel, &sample) == ESP_OK) {
            sum += (uint32_t)sample;
            good++;
        }
    }
    if (good == 0) {
        return false;
    }

    float value = (float)sum / (float)good;
    if (!s_have_filter) {
        s_filtered = value;
        s_have_filter = true;
    } else {
        s_filtered += 0.25f * (value - s_filtered);
    }

    uint16_t out_raw = (uint16_t)(s_filtered + 0.5f);
    ctrl_settings_t cfg = ctrl_settings_get();
    int32_t pct = 0;
    int32_t span = (int32_t)cfg.soil_dry_raw - (int32_t)cfg.soil_wet_raw;
    if (span != 0) {
        pct = ((int32_t)cfg.soil_dry_raw - (int32_t)out_raw) * 100 / span;
    }
    if (pct < 0) {
        pct = 0;
    }
    if (pct > 100) {
        pct = 100;
    }

    if (raw != NULL) {
        *raw = out_raw;
    }
    if (percent != NULL) {
        *percent = (uint8_t)pct;
    }
    return true;
}
