#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;
    float temp_c;
    float rh;
    uint16_t co2_ppm;
    uint16_t tvoc_ppb;
    float lux;
    uint16_t soil_raw;
    uint8_t soil_pct;
    uint32_t water_g;
    int32_t scale_raw;
    bool sht_ok;
    bool light_ok;
    bool co2_ok;
    bool soil_ok;
    bool scale_ok;
} climate_sample_t;

typedef struct {
    uint16_t pwm[FABRIC_PWM_CHANNELS];
    uint8_t relays; /* bit 1 = relay on */
    uint8_t status;
    uint16_t faults;
} climate_out_t;

void climate_init(void);
void climate_reset(void);

/* Pure control step; the caller applies the outputs to the expanders. */
void climate_step(const fabric_target_t *target, const climate_sample_t *sample,
                  uint32_t dt_ms, climate_out_t *out);

/* Applies a service command (tare, calibration, clear faults). */
void climate_handle_command(const fabric_command_t *cmd);

#ifdef __cplusplus
}
#endif
