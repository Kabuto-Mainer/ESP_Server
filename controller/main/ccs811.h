#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ccs811_init(void);
bool ccs811_ready(void);
bool ccs811_read(uint16_t *eco2_ppm, uint16_t *tvoc_ppb);

#ifdef __cplusplus
}
#endif
