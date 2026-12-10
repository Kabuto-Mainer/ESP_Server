#include "app_config.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "sdkconfig.h"

static const char *TAG = "config";

#define CFG_MAGIC 0x46424331u /* "FBC1" */
#define CFG_VERSION 1
#define NVS_NS "fcfg"
#define NVS_KEY "cfg"

static app_config_t s_cfg;
static char s_ap_ssid[33];
static char s_device_id[16];
static char s_hostname[33];

static void hex_encode(const uint8_t *in, size_t len, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = hex[in[i] >> 4];
        out[i * 2 + 1] = hex[in[i] & 0x0F];
    }
    out[len * 2] = '\0';
}

static bool make_hash(const char *salt, const char *password, char out[65])
{
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%s:%s", salt, password);
    if (n <= 0 || n >= (int)sizeof(buf)) {
        return false;
    }

    if (psa_crypto_init() != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_crypto_init failed");
        return false;
    }

    uint8_t digest[32];
    size_t digest_len = 0;
    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)buf,
                                       (size_t)n, digest, sizeof(digest),
                                       &digest_len);
    if (st != PSA_SUCCESS || digest_len != sizeof(digest)) {
        ESP_LOGE(TAG, "psa_hash_compute failed: %d", (int)st);
        return false;
    }
    hex_encode(digest, sizeof(digest), out);
    return true;
}

static void make_salt(char out[17])
{
    uint8_t raw[8];
    for (size_t i = 0; i < sizeof(raw); i += 4) {
        uint32_t r = esp_random();
        memcpy(raw + i, &r, 4);
    }
    hex_encode(raw, sizeof(raw), out);
}

static void derive_identity(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-%02X%02X",
             CONFIG_SERVER_AP_PREFIX, mac[4], mac[5]);
    snprintf(s_device_id, sizeof(s_device_id), "fabric-%02x%02x%02x", mac[3],
             mac[4], mac[5]);
    snprintf(s_hostname, sizeof(s_hostname), "%s", CONFIG_SERVER_HOSTNAME);
}

static void set_defaults(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.magic = CFG_MAGIC;
    s_cfg.version = CFG_VERSION;
    s_cfg.size = (uint16_t)sizeof(s_cfg);

    snprintf(s_cfg.device_name, sizeof(s_cfg.device_name), "%s",
             CONFIG_SERVER_DEVICE_NAME);
    snprintf(s_cfg.ap_pass, sizeof(s_cfg.ap_pass), "fabric%02x%02x",
             (unsigned)esp_random() % 256, (unsigned)esp_random() % 256);
    make_salt(s_cfg.admin_salt);
    if (!make_hash(s_cfg.admin_salt, s_cfg.ap_pass, s_cfg.admin_hash)) {
        ESP_LOGE(TAG, "cannot hash the default password");
    }

    snprintf(s_cfg.mqtt_uri, sizeof(s_cfg.mqtt_uri), "%s",
             CONFIG_SERVER_MQTT_URI);
    snprintf(s_cfg.mqtt_user, sizeof(s_cfg.mqtt_user), "%s",
             CONFIG_SERVER_MQTT_USER);
    snprintf(s_cfg.mqtt_pass, sizeof(s_cfg.mqtt_pass), "%s",
             CONFIG_SERVER_MQTT_PASSWORD);
    snprintf(s_cfg.mqtt_prefix, sizeof(s_cfg.mqtt_prefix), "%s",
             CONFIG_SERVER_MQTT_PREFIX);
#if CONFIG_SERVER_CLOUD_ENABLED
    s_cfg.cloud_enabled = 1;
#else
    s_cfg.cloud_enabled = 0;
#endif
    s_cfg.admin_default = 1;
}

bool config_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
        return false;
    }
    s_cfg.size = (uint16_t)sizeof(s_cfg);
    err = nvs_set_blob(h, NVS_KEY, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config save: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void config_init(void)
{
    derive_identity();

    nvs_handle_t h;
    bool loaded = false;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_cfg);
        if (nvs_get_blob(h, NVS_KEY, &s_cfg, &len) == ESP_OK &&
            len == sizeof(s_cfg) && s_cfg.magic == CFG_MAGIC &&
            s_cfg.version == CFG_VERSION) {
            loaded = true;
        }
        nvs_close(h);
    }

    if (!loaded) {
        ESP_LOGI(TAG, "no saved config, creating defaults");
        set_defaults();
        config_save();
    }

    /* Repair fields that could be empty after an interrupted upgrade. */
    if (s_cfg.device_name[0] == '\0') {
        snprintf(s_cfg.device_name, sizeof(s_cfg.device_name), "%s",
                 CONFIG_SERVER_DEVICE_NAME);
    }
    if (s_cfg.mqtt_prefix[0] == '\0') {
        snprintf(s_cfg.mqtt_prefix, sizeof(s_cfg.mqtt_prefix), "fabric");
    }
    if (s_cfg.admin_hash[0] == '\0') {
        make_salt(s_cfg.admin_salt);
        make_hash(s_cfg.admin_salt, s_cfg.ap_pass, s_cfg.admin_hash);
    }

    ESP_LOGI(TAG, "device %s, AP %s", s_device_id, s_ap_ssid);
}

const app_config_t *config_get(void)
{
    return &s_cfg;
}

const char *config_ap_ssid(void)
{
    return s_ap_ssid;
}

const char *config_device_id(void)
{
    return s_device_id;
}

const char *config_hostname(void)
{
    return s_hostname;
}

bool config_set_sta(const char *ssid, const char *password)
{
    bool changed = false;
    if (ssid != NULL) {
        if (strncmp(s_cfg.sta_ssid, ssid, sizeof(s_cfg.sta_ssid)) != 0) {
            snprintf(s_cfg.sta_ssid, sizeof(s_cfg.sta_ssid), "%s", ssid);
            changed = true;
        }
    }
    if (password != NULL) {
        if (strncmp(s_cfg.sta_pass, password, sizeof(s_cfg.sta_pass)) != 0) {
            snprintf(s_cfg.sta_pass, sizeof(s_cfg.sta_pass), "%s", password);
            changed = true;
        }
    }
    if (changed) {
        return config_save();
    }
    return true;
}

bool config_set_ap_password(const char *password)
{
    if (password == NULL) {
        return false;
    }
    size_t len = strlen(password);
    if (len < 8 || len > 32) {
        return false;
    }
    snprintf(s_cfg.ap_pass, sizeof(s_cfg.ap_pass), "%s", password);
    if (s_cfg.admin_default) {
        /* Keep the factory-default site password in sync with Wi-Fi. */
        make_salt(s_cfg.admin_salt);
        make_hash(s_cfg.admin_salt, password, s_cfg.admin_hash);
    }
    return config_save();
}

bool config_set_admin_password(const char *password)
{
    if (password == NULL || strlen(password) < 4 || strlen(password) > 64) {
        return false;
    }
    make_salt(s_cfg.admin_salt);
    if (!make_hash(s_cfg.admin_salt, password, s_cfg.admin_hash)) {
        return false;
    }
    s_cfg.admin_default = 0;
    return config_save();
}

bool config_check_admin_password(const char *password)
{
    if (password == NULL) {
        return false;
    }
    char hash[65];
    if (!make_hash(s_cfg.admin_salt, password, hash)) {
        return false;
    }
    unsigned diff = 0;
    for (int i = 0; i < 64; i++) {
        diff |= (unsigned)(hash[i] ^ s_cfg.admin_hash[i]);
    }
    return diff == 0;
}

bool config_set_mqtt(const char *uri, const char *user, const char *password,
                     const char *prefix, bool enabled)
{
    if (uri != NULL) {
        snprintf(s_cfg.mqtt_uri, sizeof(s_cfg.mqtt_uri), "%s", uri);
    }
    if (user != NULL) {
        snprintf(s_cfg.mqtt_user, sizeof(s_cfg.mqtt_user), "%s", user);
    }
    if (password != NULL) {
        snprintf(s_cfg.mqtt_pass, sizeof(s_cfg.mqtt_pass), "%s", password);
    }
    if (prefix != NULL && prefix[0] != '\0') {
        snprintf(s_cfg.mqtt_prefix, sizeof(s_cfg.mqtt_prefix), "%s", prefix);
    }
    s_cfg.cloud_enabled = enabled ? 1 : 0;
    return config_save();
}

bool config_set_device_name(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    snprintf(s_cfg.device_name, sizeof(s_cfg.device_name), "%s", name);
    return config_save();
}
