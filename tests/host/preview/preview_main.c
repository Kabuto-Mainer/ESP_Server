/* Host renderer: draws the real ui.c into the emulated ILI9488 framebuffer. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "app_state.h"
#include "display.h"
#include "esp_timer.h"
#include "fake_display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui.h"

static int64_t s_now_us;

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
}

/* --- config ------------------------------------------------------------- */

static app_config_t s_cfg = {
    .device_name = "Climate Box",
    .ap_pass = "climate3f7a",
    .sta_ssid = "HomeNet",
    .sta_pass = "secret123",
    .admin_default = 0,
};

const app_config_t *config_get(void)
{
    return &s_cfg;
}

const char *config_ap_ssid(void)
{
    return "Climate-A1B2";
}

const char *config_device_id(void)
{
    return "climate-a1b2c3";
}

const char *config_hostname(void)
{
    return "climate";
}

/* --- state -------------------------------------------------------------- */

static state_snapshot_t s_state;
static int s_scenario;

void state_snapshot(state_snapshot_t *out)
{
    *out = s_state;
}

bool state_get_target(fabric_target_t *out)
{
    if (out != NULL) {
        *out = s_state.target;
    }
    return true;
}

bool state_set_target(const fabric_target_t *target)
{
    if (target != NULL) {
        s_state.target = *target;
    }
    return true;
}

static void build_state(void)
{
    memset(&s_state, 0, sizeof(s_state));

    s_state.target.revision = 12;
    s_state.target.power = 1;
    s_state.target.temp_c_x100 = 2400;
    s_state.target.rh_x100 = 6000;
    s_state.target.co2_ppm = 800;
    s_state.target.lux = 300;
    s_state.target.soil_pct = 50;
    s_state.target.loop_mask = FABRIC_LOOP_ALL;

    s_state.telemetry.applied_revision = 12;
    s_state.telemetry.temp_c_x100 = 2437;
    s_state.telemetry.rh_x100 = 5812;
    s_state.telemetry.co2_ppm = 712;
    s_state.telemetry.tvoc_ppb = 88;
    s_state.telemetry.lux = 421;
    s_state.telemetry.soil_raw = 1800;
    s_state.telemetry.soil_pct = 48;
    s_state.telemetry.water_g = 3200;
    s_state.telemetry.status = FABRIC_SENSOR_SHT | FABRIC_SENSOR_LIGHT |
                               FABRIC_SENSOR_CO2 | FABRIC_SENSOR_SOIL |
                               FABRIC_SENSOR_SCALE;
    s_state.telemetry.pwm[0] = 300;
    s_state.telemetry.pwm[1] = 250;
    s_state.telemetry.pwm[2] = 0;
    s_state.telemetry.pwm[3] = 1000;
    s_state.telemetry.pwm[4] = 600;
    s_state.telemetry.pwm[5] = 600;
    s_state.telemetry.pwm[6] = 400;
    s_state.telemetry.relays = 0x03;
    s_state.telemetry.rssi = -52;
    s_state.have_telemetry = true;
    s_state.ctrl_online = true;
    snprintf(s_state.ctrl_name, sizeof(s_state.ctrl_name), "Climate CTRL");
    s_state.ctrl_rssi = -52;
    s_state.ctrl_age_ms = 120;

    s_state.sta_connected = true;
    snprintf(s_state.sta_ip, sizeof(s_state.sta_ip), "192.168.1.42");
    s_state.sta_rssi = -61;
    snprintf(s_state.ap_ssid, sizeof(s_state.ap_ssid), "Climate-A1B2");
    s_state.ap_clients = 1;
    s_state.wifi_channel = 6;
    snprintf(s_state.device_id, sizeof(s_state.device_id), "climate-a1b2c3");
    snprintf(s_state.device_name, sizeof(s_state.device_name), "Climate Box");
    s_state.uptime_ms = 3723000;

    s_state.history_count = 120;
    for (int i = 0; i < 120; i++) {
        int temp = 2400 + (int)(250.0 * sin(i / 13.0) + 80.0 * sin(i / 4.0));
        int rh = 5800 + (int)(700.0 * sin(i / 17.0) + 150.0 * sin(i / 5.0));
        s_state.history_temp[i] = (int16_t)temp;
        s_state.history_rh[i] = (uint16_t)rh;
    }

    if (s_scenario == 1) {
        /* Controller lost: no telemetry. */
        s_state.have_telemetry = false;
        s_state.ctrl_online = false;
        s_state.history_count = 0;
        memset(&s_state.telemetry, 0, sizeof(s_state.telemetry));
    } else if (s_scenario == 2) {
        /* Manual mode, powered off, AP-only network. */
        s_state.target.power = 0;
        s_state.target.flags = FABRIC_TARGET_FLAG_MANUAL;
        s_state.sta_connected = false;
        for (int i = 0; i < FABRIC_PWM_CHANNELS; i++) {
            s_state.telemetry.pwm[i] = 0;
        }
        s_state.telemetry.relays = 0;
        s_state.telemetry.temp_c_x100 = 0;
        s_state.telemetry.rh_x100 = 0;
        s_state.telemetry.co2_ppm = 0;
        s_state.telemetry.lux = 0;
        s_state.telemetry.soil_pct = 0;
        s_state.telemetry.water_g = 0;
        s_state.telemetry.status = 0;
        s_state.telemetry.faults = FABRIC_FAULT_TANK_LOW;
    }
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/tmp/opencode/ui_actual.ppm";
    s_scenario = argc > 2 ? atoi(argv[2]) : 0;

    build_state();

    display_init();
    ui_init(); /* splash */

    if (s_scenario == 3) {
        /* Keep the splash screen. */
        s_now_us = 1 * 1000 * 1000;
    } else {
        /* Skip the 10 s splash and draw the dashboard. */
        s_now_us = 11 * 1000 * 1000;
        ui_update();
    }

    if (fake_display_save_ppm(path) != 0) {
        fprintf(stderr, "cannot write %s\n", path);
        return 1;
    }
    printf("wrote %s\n", path);
    return 0;
}
