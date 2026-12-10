#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void sht4x_init(void);
bool sht4x_ready(void);
bool sht4x_read(float *temp_c, float *rh);

#ifdef __cplusplus
}
#endif
