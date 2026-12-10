#include "app_state.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fabric_json.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "state";

#ifndef CONFIG_SERVER_DEVICE_NO
#define CONFIG_SERVER_DEVICE_NO "1"
#endif

#define NVS_NS "fstate"
#define NVS_KEY "target"
#define TARGET_MAGIC 0x46544D32u /* "FTM2" */

#define CTRL_OFFLINE_MS 5000

typedef struct {
    uint32_t magic;
    fabric_target_t target;
} stored_target_t;

static state_snapshot_t s;
static SemaphoreHandle_t s_mutex;
static int64_t s_next_sample_ms;
static uint32_t s_uptime_base_ms;
static uint32_t s_last_telemetry_ms;
static bool s_have_telemetry_time;
static bool s_target_dirty;
static uint32_t s_last_save_ms;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void default_target(fabric_target_t *t)
{
    memset(t, 0, sizeof(*t));
    t->revision = 1;
    t->temp_c_x100 = CONFIG_SERVER_DEFAULT_TEMP_C_X100;
    t->rh_x100 = CONFIG_SERVER_DEFAULT_RH_X100;
    t->co2_ppm = CONFIG_SERVER_DEFAULT_CO2_PPM;
    t->lux = CONFIG_SERVER_DEFAULT_LUX;
    t->soil_pct = CONFIG_SERVER_DEFAULT_SOIL_PCT;
    t->loop_mask = FABRIC_LOOP_ALL;
    t->power = 1;
    t->flags = 0;
}

static void save_target_locked(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    stored_target_t st = {
        .magic = TARGET_MAGIC,
        .target = s.target,
    };
    if (nvs_set_blob(h, NVS_KEY, &st, sizeof(st)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

static void load_target(void)
{
    default_target(&s.target);

    nvs_handle_t h;
    stored_target_t st;
    size_t len = sizeof(st);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, NVS_KEY, &st, &len) == ESP_OK &&
            len == sizeof(st) && st.magic == TARGET_MAGIC) {
            fabric_target_sanitize(&st.target);
            if (st.target.revision == 0) {
                st.target.revision = 1;
            }
            s.target = st.target;
            ESP_LOGI(TAG, "restored target rev %lu",
                     (unsigned long)s.target.revision);
        }
        nvs_close(h);
    }
}

void state_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex != NULL);
    memset(&s, 0, sizeof(s));

    load_target();

    const app_config_t *cfg = config_get();
    snprintf(s.device_name, sizeof(s.device_name), "%s", cfg->device_name);
    snprintf(s.device_id, sizeof(s.device_id), "%s", config_device_id());
    snprintf(s.ap_ssid, sizeof(s.ap_ssid), "%s", config_ap_ssid());
    s.cloud_enabled = cfg->cloud_enabled != 0 && cfg->mqtt_uri[0] != '\0';
    s_uptime_base_ms = now_ms();
    s_next_sample_ms = now_ms() + 1000;
    s_last_save_ms = now_ms();
}

void state_set_identity(const char *id, const char *name)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (id != NULL) {
        snprintf(s.device_id, sizeof(s.device_id), "%s", id);
    }
    if (name != NULL) {
        snprintf(s.device_name, sizeof(s.device_name), "%s", name);
    }
    xSemaphoreGive(s_mutex);
}

void state_set_net(bool sta_connected, const char *ip, int8_t rssi,
                   const char *ap_ssid, uint8_t ap_clients, uint8_t channel)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s.sta_connected = sta_connected;
    snprintf(s.sta_ip, sizeof(s.sta_ip), "%s", ip != NULL ? ip : "");
    s.sta_rssi = rssi;
    if (ap_ssid != NULL) {
        snprintf(s.ap_ssid, sizeof(s.ap_ssid), "%s", ap_ssid);
    }
    s.ap_clients = ap_clients;
    s.wifi_channel = channel;
    xSemaphoreGive(s_mutex);
}

void state_set_cloud(bool enabled, bool connected)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s.cloud_enabled = enabled;
    s.cloud_connected = connected;
    xSemaphoreGive(s_mutex);
}

void state_on_announce(const fabric_announce_t *announce,
                       const uint8_t mac[6], int8_t rssi)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (announce != NULL) {
        snprintf(s.ctrl_name, sizeof(s.ctrl_name), "%s", announce->name);
    }
    if (mac != NULL) {
        memcpy(s.ctrl_mac, mac, 6);
    }
    s.ctrl_rssi = rssi;
    xSemaphoreGive(s_mutex);
}

void state_on_telemetry(const fabric_telemetry_t *telemetry,
                        const uint8_t mac[6], int8_t rssi)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s.telemetry = *telemetry;
    s.have_telemetry = true;
    s_last_telemetry_ms = now_ms();
    s_have_telemetry_time = true;
    s.ctrl_rssi = rssi;
    s.ctrl_age_ms = 0;
    if (mac != NULL && memcmp(s.ctrl_mac, mac, 6) != 0) {
        memcpy(s.ctrl_mac, mac, 6);
    }
    xSemaphoreGive(s_mutex);
}

void state_tick(void)
{
    const uint32_t now = now_ms();

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s.uptime_ms = now - s_uptime_base_ms;

    if (s_have_telemetry_time) {
        s.ctrl_age_ms = now - s_last_telemetry_ms;
    } else {
        s.ctrl_age_ms = UINT32_MAX;
    }
    s.ctrl_online = s.have_telemetry && s.ctrl_age_ms < CTRL_OFFLINE_MS;

    if (s.have_telemetry && (int64_t)now >= s_next_sample_ms) {
        s_next_sample_ms = (int64_t)now + 1000;
        int idx;
        if (s.history_count < STATE_HISTORY_LEN) {
            idx = s.history_count++;
        } else {
            memmove(s.history_temp, s.history_temp + 1,
                    sizeof(s.history_temp[0]) * (STATE_HISTORY_LEN - 1));
            memmove(s.history_rh, s.history_rh + 1,
                    sizeof(s.history_rh[0]) * (STATE_HISTORY_LEN - 1));
            idx = STATE_HISTORY_LEN - 1;
        }
        s.history_temp[idx] = s.telemetry.temp_c_x100;
        s.history_rh[idx] = s.telemetry.rh_x100;
    }

    /* Sliders generate a burst of revisions; write NVS at most every 2 s. */
    if (s_target_dirty && now - s_last_save_ms >= 2000) {
        save_target_locked();
        s_target_dirty = false;
        s_last_save_ms = now;
    }
    xSemaphoreGive(s_mutex);
}

void state_flush(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_target_dirty) {
        save_target_locked();
        s_target_dirty = false;
    }
    xSemaphoreGive(s_mutex);
}

bool state_get_target(fabric_target_t *out)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (out != NULL) {
        *out = s.target;
    }
    xSemaphoreGive(s_mutex);
    return out != NULL;
}

uint32_t state_target_revision(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t rev = s.target.revision;
    xSemaphoreGive(s_mutex);
    return rev;
}

bool state_controller_online(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool online = s.ctrl_online;
    xSemaphoreGive(s_mutex);
    return online;
}

bool state_set_target(const fabric_target_t *target)
{
    if (target == NULL) {
        return false;
    }

    fabric_target_t t = *target;
    fabric_target_sanitize(&t);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (memcmp(&t, &s.target, sizeof(t)) != 0) {
        t.revision = s.target.revision + 1;
        if (t.revision == 0) {
            t.revision = 1;
        }
        s.target = t;
        save_target_locked();
        s_target_dirty = false;
        s_last_save_ms = now_ms();
        ESP_LOGI(TAG, "target rev %lu saved", (unsigned long)t.revision);
    }
    xSemaphoreGive(s_mutex);
    return true;
}

bool state_apply_patch_json(const char *json, char *err, size_t err_cap)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    fabric_target_t t = s.target;
    const fabric_target_t old = s.target;
    bool immediate = false;

    if (!fabric_target_apply_patch(&t, json, &immediate, err, err_cap)) {
        xSemaphoreGive(s_mutex);
        return false;
    }

    if (memcmp(&t, &old, sizeof(t)) != 0) {
        t.revision = old.revision + 1;
        if (t.revision == 0) {
            t.revision = 1;
        }
        s.target = t;
        if (immediate) {
            save_target_locked();
            s_target_dirty = false;
            s_last_save_ms = now_ms();
        } else {
            s_target_dirty = true;
        }
        ESP_LOGD(TAG,
                 "target rev %lu: power=%u loops=0x%02X temp=%d.%02d rh=%u.%02u "
                 "co2=%u lux=%u soil=%u",
                 (unsigned long)t.revision, t.power, t.loop_mask,
                 t.temp_c_x100 / 100, t.temp_c_x100 < 0 ? -(t.temp_c_x100 % 100)
                                                        : t.temp_c_x100 % 100,
                 t.rh_x100 / 100, t.rh_x100 % 100, t.co2_ppm, t.lux,
                 t.soil_pct);
    }

    xSemaphoreGive(s_mutex);
    if (err && err_cap) {
        err[0] = '\0';
    }
    return true;
}

void state_snapshot(state_snapshot_t *out)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s;
    xSemaphoreGive(s_mutex);
}

static void json_pwm(fabric_jw_t *w, const uint16_t pwm[FABRIC_PWM_CHANNELS])
{
    fabric_jw_char(w, '[');
    for (int i = 0; i < FABRIC_PWM_CHANNELS; i++) {
        if (i) {
            fabric_jw_char(w, ',');
        }
        fabric_jw_u32(w, pwm[i]);
    }
    fabric_jw_char(w, ']');
}

size_t state_build_json(char *buf, size_t cap, bool include_history)
{
    fabric_jw_t w;
    fabric_jw_init(&w, buf, cap);

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "id");
    fabric_jw_str(&w, s.device_id);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "no");
    fabric_jw_str(&w, CONFIG_SERVER_DEVICE_NO);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "name");
    fabric_jw_str(&w, s.device_name);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "fw");
    fabric_jw_str(&w, "0.4.0");
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "uptime_ms");
    fabric_jw_u32(&w, s.uptime_ms);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "rev");
    fabric_jw_u32(&w, s.target.revision);

    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "target");
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "power");
    fabric_jw_u32(&w, s.target.power);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "loop_mask");
    fabric_jw_u32(&w, s.target.loop_mask);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "manual");
    fabric_jw_bool(&w, (s.target.flags & FABRIC_TARGET_FLAG_MANUAL) != 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "temp_c_x100");
    fabric_jw_i32(&w, s.target.temp_c_x100);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "rh_x100");
    fabric_jw_u32(&w, s.target.rh_x100);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "co2");
    fabric_jw_u32(&w, s.target.co2_ppm);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "lux");
    fabric_jw_u32(&w, s.target.lux);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "soil_pct");
    fabric_jw_u32(&w, s.target.soil_pct);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "pwm");
    uint16_t pwm_copy[FABRIC_PWM_CHANNELS];
    memcpy(pwm_copy, s.target.pwm, sizeof(pwm_copy));
    json_pwm(&w, pwm_copy);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "relays");
    fabric_jw_u32(&w, s.target.relays);
    fabric_jw_char(&w, '}');

    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "telem");
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "valid");
    fabric_jw_bool(&w, s.have_telemetry);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "temp_c_x100");
    fabric_jw_i32(&w, s.have_telemetry ? s.telemetry.temp_c_x100 : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "rh_x100");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.rh_x100 : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "co2");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.co2_ppm : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "tvoc");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.tvoc_ppb : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "lux");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.lux : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "soil_raw");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.soil_raw : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "soil_pct");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.soil_pct : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "water_g");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.water_g : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "pwm");
    uint16_t telem_pwm[FABRIC_PWM_CHANNELS] = {0};
    if (s.have_telemetry) {
        memcpy(telem_pwm, s.telemetry.pwm, sizeof(telem_pwm));
    }
    json_pwm(&w, telem_pwm);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "relays");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.relays : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "status");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.status : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "faults");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.faults : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "applied_rev");
    fabric_jw_u32(&w, s.have_telemetry ? s.telemetry.applied_revision : 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "age_ms");
    fabric_jw_u32(&w, s.have_telemetry ? s.ctrl_age_ms : 0);
    fabric_jw_char(&w, '}');

    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ctrl");
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "online");
    fabric_jw_bool(&w, s.ctrl_online);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "name");
    fabric_jw_str(&w, s.ctrl_name);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "rssi");
    fabric_jw_i32(&w, s.ctrl_rssi);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "mac");
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", s.ctrl_mac[0],
             s.ctrl_mac[1], s.ctrl_mac[2], s.ctrl_mac[3], s.ctrl_mac[4],
             s.ctrl_mac[5]);
    fabric_jw_str(&w, mac);
    fabric_jw_char(&w, '}');

    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "net");
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "sta");
    fabric_jw_bool(&w, s.sta_connected);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ip");
    fabric_jw_str(&w, s.sta_ip);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "rssi");
    fabric_jw_i32(&w, s.sta_rssi);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ap_ssid");
    fabric_jw_str(&w, s.ap_ssid);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ap_clients");
    fabric_jw_u32(&w, s.ap_clients);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "channel");
    fabric_jw_u32(&w, s.wifi_channel);
    fabric_jw_char(&w, '}');

    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "cloud");
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "enabled");
    fabric_jw_bool(&w, s.cloud_enabled);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "connected");
    fabric_jw_bool(&w, s.cloud_connected);
    fabric_jw_char(&w, '}');

    if (include_history) {
        fabric_jw_char(&w, ',');
        fabric_jw_key(&w, "history");
        fabric_jw_char(&w, '{');
        fabric_jw_key(&w, "temp");
        fabric_jw_char(&w, '[');
        for (int i = 0; i < s.history_count; i++) {
            if (i) {
                fabric_jw_char(&w, ',');
            }
            fabric_jw_i32(&w, s.history_temp[i]);
        }
        fabric_jw_char(&w, ']');
        fabric_jw_char(&w, ',');
        fabric_jw_key(&w, "rh");
        fabric_jw_char(&w, '[');
        for (int i = 0; i < s.history_count; i++) {
            if (i) {
                fabric_jw_char(&w, ',');
            }
            fabric_jw_u32(&w, s.history_rh[i]);
        }
        fabric_jw_char(&w, ']');
        fabric_jw_char(&w, '}');
    }

    fabric_jw_char(&w, '}');
    fabric_jw_finish(&w);

    xSemaphoreGive(s_mutex);
    return w.len;
}
