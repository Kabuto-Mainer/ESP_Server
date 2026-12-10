#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP-NOW master: broadcasts HELLO beacons, tracks the controller and
 * unicasts TARGET frames. Must be called after wifi_mgr_init(). */
void link_init(const char *server_name);

bool link_controller_online(void);

/* Sends a one-shot service command (tare, calibration, clear faults). */
bool link_send_command(fabric_cmd_t cmd, int32_t value);

#ifdef __cplusplus
}
#endif
