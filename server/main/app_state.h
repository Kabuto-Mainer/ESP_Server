#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STATE_HISTORY_LEN 180

typedef struct {
    fabric_target_t target;
    fabric_telemetry_t telemetry;
    bool have_telemetry;
    bool ctrl_online;
    char ctrl_name[FABRIC_NAME_LEN];
    uint8_t ctrl_mac[6];
    int8_t ctrl_rssi;
    uint32_t ctrl_age_ms;

    bool sta_connected;
    char sta_ip[16];
    int8_t sta_rssi;
    char ap_ssid[33];
    uint8_t ap_clients;
    uint8_t wifi_channel;

    char device_id[16];
    char device_name[33];
    uint32_t uptime_ms;

    bool cloud_enabled;
    bool cloud_connected;

    int16_t history_temp[STATE_HISTORY_LEN]; /* 0.01 C, oldest first */
    uint16_t history_rh[STATE_HISTORY_LEN];  /* 0.01 %, oldest first */
    int history_count;
} state_snapshot_t;

void state_init(void);

void state_set_identity(const char *id, const char *name);
void state_set_net(bool sta_connected, const char *ip, int8_t rssi,
                   const char *ap_ssid, uint8_t ap_clients, uint8_t channel);
void state_set_cloud(bool enabled, bool connected);

void state_on_announce(const fabric_announce_t *announce,
                       const uint8_t mac[6], int8_t rssi);
void state_on_telemetry(const fabric_telemetry_t *telemetry,
                        const uint8_t mac[6], int8_t rssi);

void state_tick(void);

bool state_get_target(fabric_target_t *out);
uint32_t state_target_revision(void);
bool state_controller_online(void);

/* Applies a complete target (used by the encoder menu). Bumps the revision
 * and persists the result when something changed. */
bool state_set_target(const fabric_target_t *target);

/* Persist a pending target immediately (e.g. before reboot). */
void state_flush(void);

/* Applies a flat JSON patch (same format as POST /api/target). */
bool state_apply_patch_json(const char *json, char *err, size_t err_cap);

void state_snapshot(state_snapshot_t *out);

/* Builds the JSON shared by the local web UI and the display. */
size_t state_build_json(char *buf, size_t cap, bool include_history);

#ifdef __cplusplus
}
#endif
