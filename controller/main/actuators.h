#pragma once

#include "climate.h"

#ifdef __cplusplus
extern "C" {
#endif

void actuators_init(void);
void actuators_apply(const climate_out_t *out);
void actuators_off(void);

#ifdef __cplusplus
}
#endif
