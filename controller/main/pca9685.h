#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

void pca9685_init(void);
bool pca9685_ready(void);

/* level is permille 0..1000. */
void pca9685_set(uint8_t channel, uint16_t level);
void pca9685_set_all(const uint16_t levels[FABRIC_PWM_CHANNELS]);
void pca9685_off(void);

#ifdef __cplusplus
}
#endif
