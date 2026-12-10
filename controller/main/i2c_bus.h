#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialises the shared I2C bus from Kconfig. Safe to call once. */
bool i2c_bus_init(void);
bool i2c_bus_ready(void);

/* Adds a 7-bit device to the bus. */
esp_err_t i2c_bus_add(uint8_t address, i2c_master_dev_handle_t *out);

#ifdef __cplusplus
}
#endif
