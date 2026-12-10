#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Starts Wi-Fi (station, optionally joined to an AP) and ESP-NOW, then
 * spawns the channel-discovery task. */
void link_init(void);

/* Copy of the latest TARGET received from the server. */
bool link_get_target(fabric_target_t *out);
bool link_have_target(void);

/* Pops one pending service command, if any. */
bool link_take_command(fabric_command_t *out);

/* True while the server has been heard from recently. */
bool link_online(void);

uint8_t link_channel(void);
int8_t link_rssi(void);

/* Send telemetry to the server (no-op until the server was discovered). */
void link_send_telemetry(const fabric_telemetry_t *telemetry);

/* Version reported in ANNOUNCE. */
void link_set_version(uint8_t major, uint8_t minor, uint8_t patch);

#ifdef __cplusplus
}
#endif
