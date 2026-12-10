#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void bh1750_init(void);
bool bh1750_ready(void);
bool bh1750_read(float *lux);

#ifdef __cplusplus
}
#endif
