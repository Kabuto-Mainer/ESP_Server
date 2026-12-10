#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ctrl_store.h"

#ifdef __cplusplus
extern "C" {
#endif

void hx711_init(void);
bool hx711_ready(void);

/* Reads one 24-bit sample (gain 128, channel A). */
bool hx711_read_raw(int32_t *out);
bool hx711_read_average(int samples, int32_t *out);

/* Converts a raw sample to grams using the persisted calibration. */
int32_t hx711_grams(int32_t raw, const ctrl_settings_t *settings);

#ifdef __cplusplus
}
#endif
