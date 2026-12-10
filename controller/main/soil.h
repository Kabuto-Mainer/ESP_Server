#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void soil_init(void);
bool soil_ready(void);
bool soil_read(uint16_t *raw, uint8_t *percent);

#ifdef __cplusplus
}
#endif
