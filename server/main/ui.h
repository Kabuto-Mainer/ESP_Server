#pragma once

#include "encoder.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_init(void);
void ui_update(void);

/* Handles one encoder event (menu navigation and setpoint editing). */
void ui_handle_encoder(enc_event_t event);

#ifdef __cplusplus
}
#endif
