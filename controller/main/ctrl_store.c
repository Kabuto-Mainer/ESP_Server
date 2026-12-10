#include "ctrl_store.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "store";

#define NVS_NS "cbox"
#define KEY_SETTINGS "settings"
#define KEY_TARGET "target"
#define SETTINGS_MAGIC 0x43424C31u /* "CBL1" */
#define TARGET_MAGIC 0x43425431u   /* "CBT1" */

typedef struct {
    uint32_t magic;
    fabric_target_t target;
} stored_target_t;

static ctrl_settings_t s_cfg;
static SemaphoreHandle_t s_mutex;
static bool s_ready;

static void default_settings(ctrl_settings_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic = SETTINGS_MAGIC;
    c->scale_offset = CONFIG_CTRL_SCALE_OFFSET;
    c->scale_counts_per_g_milli = CONFIG_CTRL_SCALE_COUNTS_PER_G_MILLI;
    c->soil_dry_raw = CONFIG_CTRL_SOIL_DRY_RAW;
    c->soil_wet_raw = CONFIG_CTRL_SOIL_WET_RAW;
    c->tank_capacity_ml = CONFIG_CTRL_TANK_CAPACITY_ML;
    c->tank_low_ml = CONFIG_CTRL_TANK_LOW_ML;
}

void ctrl_store_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex != NULL);
    default_settings(&s_cfg);

    nvs_handle_t h;
    ctrl_settings_t loaded;
    size_t len = sizeof(loaded);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, KEY_SETTINGS, &loaded, &len) == ESP_OK &&
            len == sizeof(loaded) && loaded.magic == SETTINGS_MAGIC) {
            s_cfg = loaded;
            ESP_LOGI(TAG,
                     "settings: offset=%ld scale=%ld/1000 dry=%u wet=%u tank=%lu "
                     "low=%lu",
                     (long)s_cfg.scale_offset, (long)s_cfg.scale_counts_per_g_milli,
                     s_cfg.soil_dry_raw, s_cfg.soil_wet_raw,
                     (unsigned long)s_cfg.tank_capacity_ml,
                     (unsigned long)s_cfg.tank_low_ml);
        }
        nvs_close(h);
    }
    s_ready = true;
}

ctrl_settings_t ctrl_settings_get(void)
{
    ctrl_settings_t out = s_cfg;
    if (s_mutex != NULL) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        out = s_cfg;
        xSemaphoreGive(s_mutex);
    }
    return out;
}

void ctrl_settings_save(void)
{
    if (!s_ready) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    ctrl_settings_t cfg = ctrl_settings_get();
    if (nvs_set_blob(h, KEY_SETTINGS, &cfg, sizeof(cfg)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

void ctrl_settings_set_scale(int32_t offset, int32_t counts_per_g_milli)
{
    if (counts_per_g_milli < 1) {
        counts_per_g_milli = 1;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_cfg.scale_offset = offset;
    s_cfg.scale_counts_per_g_milli = counts_per_g_milli;
    xSemaphoreGive(s_mutex);
    ctrl_settings_save();
}

void ctrl_settings_set_soil(uint16_t dry_raw, uint16_t wet_raw)
{
    if (dry_raw > 4095) {
        dry_raw = 4095;
    }
    if (wet_raw > 4095) {
        wet_raw = 4095;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_cfg.soil_dry_raw = dry_raw;
    s_cfg.soil_wet_raw = wet_raw;
    xSemaphoreGive(s_mutex);
    ctrl_settings_save();
}

void ctrl_settings_set_tank(uint32_t capacity_ml, uint32_t low_ml)
{
    if (capacity_ml < 100) {
        capacity_ml = 100;
    }
    if (low_ml > capacity_ml) {
        low_ml = capacity_ml;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_cfg.tank_capacity_ml = capacity_ml;
    s_cfg.tank_low_ml = low_ml;
    xSemaphoreGive(s_mutex);
    ctrl_settings_save();
}

bool ctrl_target_load(fabric_target_t *out)
{
    if (out == NULL) {
        return false;
    }
    nvs_handle_t h;
    stored_target_t st;
    size_t len = sizeof(st);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = false;
    if (nvs_get_blob(h, KEY_TARGET, &st, &len) == ESP_OK &&
        len == sizeof(st) && st.magic == TARGET_MAGIC) {
        fabric_target_sanitize(&st.target);
        if (st.target.revision == 0) {
            st.target.revision = 1;
        }
        *out = st.target;
        ok = true;
    }
    nvs_close(h);
    return ok;
}

void ctrl_target_save(const fabric_target_t *target)
{
    if (target == NULL) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    stored_target_t st = {
        .magic = TARGET_MAGIC,
        .target = *target,
    };
    if (nvs_set_blob(h, KEY_TARGET, &st, sizeof(st)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}
