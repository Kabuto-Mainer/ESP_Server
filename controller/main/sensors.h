#pragma once

#include <stdbool.h>

#include "climate.h"

#ifdef __cplusplus
extern "C" {
#endif

void sensors_init(void);

/* Blocking poll of every sensor; call from one dedicated task. */
void sensors_poll(void);

/* Thread-safe copy of the latest measurements and health flags. */
void sensors_snapshot(climate_sample_t *out);

#ifdef __cplusplus
}
#endif
