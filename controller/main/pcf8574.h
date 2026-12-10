#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void pcf8574_init(void);
bool pcf8574_ready(void);

/* on_mask bit 1 = relay on, bit 0 = P0 ... bit 3 = P3. */
void pcf8574_set(uint8_t on_mask);
uint8_t pcf8574_get(void);

#ifdef __cplusplus
}
#endif
