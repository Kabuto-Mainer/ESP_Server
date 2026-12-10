/* Host-side tests for app_state: defaults, patches, revisions, JSON. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "app_state.h"
#include "esp_timer.h"
#include "fabric_proto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"

/* --- stubs -------------------------------------------------------------- */

static int64_t s_now_us = 1000000; /* 1 s */

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return (SemaphoreHandle_t)1;
}

int xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)sem;
    (void)ticks;
    return pdTRUE;
}

int xSemaphoreGive(SemaphoreHandle_t sem)
{
    (void)sem;
    return pdTRUE;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    (void)name;
    (void)mode;
    (void)out;
    return 1; /* not ESP_OK: behave like an empty NVS */
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *len)
{
    (void)h;
    (void)k;
    (void)v;
    (void)len;
    return 1;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len)
{
    (void)h;
    (void)k;
    (void)v;
    (void)len;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}

static app_config_t s_cfg = {
    .device_name = "Test Server",
};

const app_config_t *config_get(void)
{
    return &s_cfg;
}

const char *config_device_id(void)
{
    return "climate-test";
}

const char *config_ap_ssid(void)
{
    return "Climate-TEST";
}

/* --- tests -------------------------------------------------------------- */

int main(void)
{
    state_init();

    fabric_target_t t;
    state_get_target(&t);
    assert(t.revision == 1);
    assert(t.power == 1);
    assert(t.temp_c_x100 == CONFIG_SERVER_DEFAULT_TEMP_C_X100);
    assert(t.rh_x100 == CONFIG_SERVER_DEFAULT_RH_X100);
    assert(t.co2_ppm == CONFIG_SERVER_DEFAULT_CO2_PPM);
    assert(t.lux == CONFIG_SERVER_DEFAULT_LUX);
    assert(t.soil_pct == CONFIG_SERVER_DEFAULT_SOIL_PCT);
    assert(t.loop_mask == FABRIC_LOOP_ALL);
    assert(!state_controller_online());

    char err[64];
    const char *patch =
        "{\"power\":0,\"temp_c_x100\":2550,\"rh_x100\":7000,\"co2\":900,"
        "\"lux\":500,\"soil_pct\":60,\"manual\":1,"
        "\"pwm\":[100,200,300,400,500,600,700],\"relays\":5}";
    assert(state_apply_patch_json(patch, err, sizeof(err)));
    state_get_target(&t);
    assert(t.power == 0);
    assert(t.temp_c_x100 == 2550);
    assert(t.rh_x100 == 7000);
    assert(t.co2_ppm == 900);
    assert(t.lux == 500);
    assert(t.soil_pct == 60);
    assert(t.flags & FABRIC_TARGET_FLAG_MANUAL);
    assert(t.pwm[6] == 700);
    assert(t.relays == 5);
    assert(t.revision == 2);

    /* Idempotent patch must not bump the revision. */
    assert(state_apply_patch_json("{\"power\":0}", err, sizeof(err)));
    assert(state_target_revision() == 2);

    /* Clamping and a new revision. */
    assert(state_apply_patch_json("{\"temp_c_x100\":9000}", err, sizeof(err)));
    state_get_target(&t);
    assert(t.temp_c_x100 == FABRIC_TEMP_MAX_X100);
    assert(t.revision == 3);

    assert(state_apply_patch_json("{\"pwm\":[5000]}", err, sizeof(err)));
    state_get_target(&t);
    assert(t.pwm[0] == FABRIC_LEVEL_MAX);
    assert(t.revision == 4);

    /* A complete target from the encoder menu bumps the revision too. */
    t.temp_c_x100 = 2300;
    assert(state_set_target(&t));
    state_get_target(&t);
    assert(t.temp_c_x100 == 2300);
    assert(t.revision == 5);

    /* Bad payload. */
    assert(!state_apply_patch_json("{}", err, sizeof(err)));
    assert(!state_apply_patch_json("{\"power\":", err, sizeof(err)));

    /* Telemetry + network snapshot. */
    fabric_telemetry_t tel = {
        .applied_revision = 5,
        .uptime_ms = 1234,
        .temp_c_x100 = 2437,
        .rh_x100 = 5812,
        .co2_ppm = 712,
        .tvoc_ppb = 88,
        .lux = 421,
        .soil_raw = 1800,
        .soil_pct = 48,
        .water_g = 3200,
        .status = FABRIC_SENSOR_SHT | FABRIC_SENSOR_LIGHT |
                  FABRIC_SENSOR_CO2 | FABRIC_SENSOR_SOIL |
                  FABRIC_SENSOR_SCALE,
        .faults = FABRIC_FAULT_TANK_LOW,
        .rssi = -55,
    };
    tel.pwm[0] = 300;
    tel.pwm[1] = 250;
    tel.pwm[2] = 0;
    tel.pwm[3] = 1000;
    tel.relays = 3;

    uint8_t mac[6] = {0x24, 0x6f, 0x28, 0xaa, 0xbb, 0xcc};
    fabric_announce_t ann = {0};
    snprintf(ann.name, sizeof(ann.name), "Test CTRL");
    state_on_announce(&ann, mac, -52);
    state_on_telemetry(&tel, mac, -55);

    s_now_us = 3500000; /* 3.5 s */
    state_tick();

    state_set_net(true, "192.168.1.42", -61, "Climate-TEST", 1, 6);

    state_snapshot_t snap;
    state_snapshot(&snap);
    assert(snap.have_telemetry);
    assert(snap.telemetry.temp_c_x100 == 2437);
    assert(snap.ctrl_online);
    assert(snap.history_count == 1);
    assert(snap.history_temp[0] == 2437);
    assert(snap.history_rh[0] == 5812);

    char json[8192];
    size_t n = state_build_json(json, sizeof(json), true);
    assert(n > 100 && n < sizeof(json));
    assert(strstr(json, "\"temp_c_x100\":2437") != NULL);
    assert(strstr(json, "\"water_g\":3200") != NULL);
    assert(strstr(json, "\"faults\":2") != NULL);
    assert(strstr(json, "\"history\":{\"temp\":[2437],\"rh\":[5812]}") !=
           NULL);

    printf("STATE_JSON:%s\n", json);
    return 0;
}
