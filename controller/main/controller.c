#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "actuators.h"
#include "climate.h"
#include "ctrl_store.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "espnow_slave.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "sensors.h"

static const char *TAG = "climate-ctrl";

#define FW_MAJOR 0
#define FW_MINOR 4
#define FW_PATCH 0

#define CONTROL_PERIOD_MS 100
#define SENSOR_PERIOD_MS 200
#define TELEMETRY_PERIOD_MS 200

static fabric_target_t s_target;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void make_default_target(fabric_target_t *t)
{
    memset(t, 0, sizeof(*t));
    t->revision = 1;
    t->temp_c_x100 = 2400;
    t->rh_x100 = 6000;
    t->co2_ppm = 800;
    t->lux = 300;
    t->soil_pct = 50;
    t->loop_mask = FABRIC_LOOP_ALL;
    t->power = 1;
}

static int16_t temp_x100(const climate_sample_t *sample)
{
    if (!sample->sht_ok) {
        return 0;
    }
    return (int16_t)(sample->temp_c * 100.0f +
                     (sample->temp_c >= 0.0f ? 0.5f : -0.5f));
}

static uint16_t rh_x100(const climate_sample_t *sample)
{
    if (!sample->sht_ok) {
        return 0;
    }
    return (uint16_t)(sample->rh * 100.0f + 0.5f);
}

static void sensor_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        sensors_poll();
        vTaskDelayUntil(&last, pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

static void control_task(void *arg)
{
    (void)arg;

    TickType_t last_wake = xTaskGetTickCount();
    uint32_t last_telemetry = 0;
    uint32_t last_log = 0;
    uint32_t last_rev = 0;

    for (;;) {
        const uint32_t now = now_ms();

        fabric_target_t incoming;
        if (link_get_target(&incoming)) {
            if (incoming.revision != last_rev) {
                last_rev = incoming.revision;
                ESP_LOGI(TAG,
                         "target rev %lu: power=%u loops=0x%02X temp=%d.%02d "
                         "rh=%u.%02u co2=%u lux=%u soil=%u",
                         (unsigned long)incoming.revision, incoming.power,
                         incoming.loop_mask, incoming.temp_c_x100 / 100,
                         abs(incoming.temp_c_x100 % 100), incoming.rh_x100 / 100,
                         incoming.rh_x100 % 100, incoming.co2_ppm, incoming.lux,
                         incoming.soil_pct);
            }
            s_target = incoming;
        }

        fabric_command_t cmd;
        while (link_take_command(&cmd)) {
            ESP_LOGI(TAG, "command %s (%ld)", fabric_cmd_name(cmd.cmd),
                     (long)cmd.value);
            climate_handle_command(&cmd);
        }

        climate_sample_t sample;
        sensors_snapshot(&sample);

        climate_out_t out;
        climate_step(&s_target, &sample, CONTROL_PERIOD_MS, &out);

        if (!link_online()) {
            out.status |= FABRIC_STATUS_LINK_STALE;
            out.faults |= FABRIC_FAULT_LINK;
        }

        actuators_apply(&out);

        if (now - last_telemetry >= TELEMETRY_PERIOD_MS) {
            last_telemetry = now;

            fabric_telemetry_t t = {0};
            t.applied_revision = s_target.revision;
            t.uptime_ms = now;
            t.temp_c_x100 = temp_x100(&sample);
            t.rh_x100 = rh_x100(&sample);
            t.co2_ppm = sample.co2_ok ? sample.co2_ppm : 0;
            t.tvoc_ppb = sample.co2_ok ? sample.tvoc_ppb : 0;
            t.lux = sample.light_ok ? (uint16_t)(sample.lux + 0.5f) : 0;
            t.soil_raw = sample.soil_ok ? sample.soil_raw : 0;
            t.soil_pct = sample.soil_ok ? sample.soil_pct : 0;
            t.status = out.status;
            t.faults = out.faults;
            t.water_g = sample.scale_ok ? sample.water_g : 0;
            memcpy(t.pwm, out.pwm, sizeof(t.pwm));
            t.relays = out.relays;
            t.rssi = link_rssi();
            link_send_telemetry(&t);
        }

        if (now - last_log >= 5000) {
            last_log = now;
            ESP_LOGI(TAG,
                     "T=%d.%02dC RH=%u.%02u%% CO2=%uppm L=%ulx soil=%u%% "
                     "water=%lug heat=%u cool=%u light=%u fans=%u/%u/%u/%u "
                     "relays=0x%X faults=0x%04X link=%d",
                     temp_x100(&sample) / 100, abs(temp_x100(&sample) % 100),
                     rh_x100(&sample) / 100, rh_x100(&sample) % 100,
                     sample.co2_ppm, sample.light_ok ? (unsigned)sample.lux : 0,
                     sample.soil_pct, (unsigned long)sample.water_g,
                     out.pwm[FABRIC_ACT_HEATER], out.pwm[FABRIC_ACT_PELTIER],
                     out.pwm[FABRIC_ACT_LIGHT], out.pwm[FABRIC_ACT_FLOW_FAN],
                     out.pwm[FABRIC_ACT_AIO_FAN], out.pwm[FABRIC_ACT_WORK_FAN],
                     out.pwm[FABRIC_ACT_MIX_FAN], out.relays, out.faults,
                     link_online());
        }

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_LOGI(TAG, "Climate controller v%d.%d.%d starting", FW_MAJOR, FW_MINOR,
             FW_PATCH);

    ctrl_store_init();
    if (!ctrl_target_load(&s_target)) {
        make_default_target(&s_target);
        ESP_LOGI(TAG, "no stored target, using defaults");
    }

    sensors_init();
    climate_init();
    actuators_init();

    link_set_version(FW_MAJOR, FW_MINOR, FW_PATCH);
    link_init();

    xTaskCreate(sensor_task, "cbox_sensors", 4096, NULL, 5, NULL);
    xTaskCreate(control_task, "cbox_control", 6144, NULL, 6, NULL);
}
