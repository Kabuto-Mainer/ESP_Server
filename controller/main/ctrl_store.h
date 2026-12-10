#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fabric_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t magic;
    int32_t scale_offset;            /* raw counts at zero                     */
    int32_t scale_counts_per_g_milli;/* counts per gram * 1000                 */
    uint16_t soil_dry_raw;
    uint16_t soil_wet_raw;
    uint32_t tank_capacity_ml;
    uint32_t tank_low_ml;
    uint32_t reserved;
} ctrl_settings_t;

void ctrl_store_init(void);

ctrl_settings_t ctrl_settings_get(void);
void ctrl_settings_set_scale(int32_t offset, int32_t counts_per_g_milli);
void ctrl_settings_set_soil(uint16_t dry_raw, uint16_t wet_raw);
void ctrl_settings_set_tank(uint32_t capacity_ml, uint32_t low_ml);
void ctrl_settings_save(void);

/* Last target received from the server, persisted across reboots. */
bool ctrl_target_load(fabric_target_t *out);
void ctrl_target_save(const fabric_target_t *target);

#ifdef __cplusplus
}
#endif
