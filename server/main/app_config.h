#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    char sta_ssid[33];
    char sta_pass[65];
    char ap_pass[33];
    char admin_salt[17];
    char admin_hash[65];
    char mqtt_uri[128];
    char mqtt_user[33];
    char mqtt_pass[65];
    char mqtt_prefix[33];
    char device_name[33];
    uint8_t cloud_enabled;
    uint8_t admin_default;
} app_config_t;

void config_init(void);

/* Read-only snapshot. Do not mutate: use config_* setters. */
const app_config_t *config_get(void);

const char *config_ap_ssid(void);
const char *config_device_id(void);
const char *config_hostname(void);

bool config_set_sta(const char *ssid, const char *password);
bool config_set_ap_password(const char *password);
bool config_set_admin_password(const char *password);
bool config_check_admin_password(const char *password);
bool config_set_mqtt(const char *uri, const char *user, const char *password,
                     const char *prefix, bool enabled);
bool config_set_device_name(const char *name);
bool config_save(void);

#ifdef __cplusplus
}
#endif
