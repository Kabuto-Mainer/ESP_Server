#include "sensors.h"

#include <string.h>

#include "bh1750.h"
#include "ccs811.h"
#include "ctrl_store.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hx711.h"
#include "sht4x.h"
#include "soil.h"

#define SHT_TIMEOUT_MS 3000
#define LIGHT_TIMEOUT_MS 3000
#define CO2_TIMEOUT_MS 8000
#define SOIL_TIMEOUT_MS 3000
#define SCALE_TIMEOUT_MS 3000

static climate_sample_t s_latest;
static uint32_t s_ok_ms[5]; /* sht, light, co2, soil, scale */
static SemaphoreHandle_t s_mutex;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool fresh(uint32_t last, uint32_t now, uint32_t timeout)
{
    return last != 0 && (now - last) <= timeout;
}

void sensors_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex != NULL);
    memset(&s_latest, 0, sizeof(s_latest));
    memset(s_ok_ms, 0, sizeof(s_ok_ms));

    sht4x_init();
    bh1750_init();
    ccs811_init();
    soil_init();
    hx711_init();
}

void sensors_poll(void)
{
    const uint32_t now = now_ms();
    float temp, rh, lux;
    uint16_t co2, tvoc, raw;
    uint8_t pct;
    int32_t scale_raw;

    if (sht4x_read(&temp, &rh)) {
        s_latest.temp_c = temp;
        s_latest.rh = rh;
        s_ok_ms[0] = now;
    }

    if (bh1750_read(&lux)) {
        s_latest.lux = lux;
        s_ok_ms[1] = now;
    }

    if (ccs811_read(&co2, &tvoc)) {
        s_latest.co2_ppm = co2;
        s_latest.tvoc_ppb = tvoc;
        s_ok_ms[2] = now;
    }

    if (soil_read(&raw, &pct)) {
        s_latest.soil_raw = raw;
        s_latest.soil_pct = pct;
        s_ok_ms[3] = now;
    }

    if (hx711_read_raw(&scale_raw)) {
        ctrl_settings_t cfg = ctrl_settings_get();
        int32_t grams = hx711_grams(scale_raw, &cfg);
        if (grams < 0) {
            grams = 0;
        }
        s_latest.water_g = (uint32_t)grams;
        s_latest.scale_raw = scale_raw;
        s_ok_ms[4] = now;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_latest.sht_ok = fresh(s_ok_ms[0], now, SHT_TIMEOUT_MS);
    s_latest.light_ok = fresh(s_ok_ms[1], now, LIGHT_TIMEOUT_MS);
    s_latest.co2_ok = fresh(s_ok_ms[2], now, CO2_TIMEOUT_MS);
    s_latest.soil_ok = fresh(s_ok_ms[3], now, SOIL_TIMEOUT_MS);
    s_latest.scale_ok = fresh(s_ok_ms[4], now, SCALE_TIMEOUT_MS);
    s_latest.valid = s_latest.sht_ok;
    xSemaphoreGive(s_mutex);
}

void sensors_snapshot(climate_sample_t *out)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_latest;
    xSemaphoreGive(s_mutex);
}
