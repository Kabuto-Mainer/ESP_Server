#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool sta_connected;
    char ip[16];
    int8_t rssi;
    char ap_ssid[33];
    uint8_t ap_clients;
    uint8_t channel;
} wifi_info_t;

void wifi_mgr_init(void);
void wifi_mgr_get(wifi_info_t *out);

/* Re-applies SSID/password from app_config (used by the settings page). */
void wifi_mgr_reload(void);

/* Blocking scan, writes {"networks":[...]} into buf. */
bool wifi_mgr_scan_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
