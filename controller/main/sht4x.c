#include "sht4x.h"

#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "sdkconfig.h"

static const char *TAG = "sht4x";

static i2c_master_dev_handle_t s_dev;
static bool s_ready;
static bool s_sht3x;

static uint8_t crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31)
                               : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static bool measure(uint16_t command, uint8_t command_len, uint16_t delay_ms,
                    uint8_t raw[6])
{
    uint8_t buf[2] = {(uint8_t)(command >> 8), (uint8_t)command};
    const uint8_t *tx = command_len == 2 ? buf : &buf[1];
    if (i2c_master_transmit(s_dev, tx, command_len, 50) != ESP_OK) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    if (i2c_master_receive(s_dev, raw, 6, 50) != ESP_OK) {
        return false;
    }
    return crc8(&raw[0], 2) == raw[2] && crc8(&raw[3], 2) == raw[5];
}

void sht4x_init(void)
{
    if (!i2c_bus_init() ||
        i2c_bus_add(CONFIG_CTRL_SHT4X_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot attach to 0x%02X", CONFIG_CTRL_SHT4X_ADDR);
        return;
    }

    uint8_t raw[6];
    if (measure(0x00FD, 1, 10, raw)) { /* SHT4x, high precision */
        s_sht3x = false;
        s_ready = true;
    } else if (measure(0x2C06, 2, 16, raw)) { /* SHT3x, high repeatability */
        s_sht3x = true;
        s_ready = true;
    }

    if (s_ready) {
        ESP_LOGI(TAG, "%s at 0x%02X", s_sht3x ? "SHT3x" : "SHT4x",
                 CONFIG_CTRL_SHT4X_ADDR);
    } else {
        ESP_LOGE(TAG, "no SHT4x/SHT3x answer at 0x%02X",
                 CONFIG_CTRL_SHT4X_ADDR);
    }
}

bool sht4x_ready(void)
{
    return s_ready;
}

bool sht4x_read(float *temp_c, float *rh)
{
    if (!s_ready) {
        return false;
    }

    uint8_t raw[6];
    if (!measure(s_sht3x ? 0x2C06 : 0x00FD, s_sht3x ? 2 : 1,
                 s_sht3x ? 16 : 10, raw)) {
        return false;
    }

    uint16_t traw = (uint16_t)((raw[0] << 8) | raw[1]);
    uint16_t hraw = (uint16_t)((raw[3] << 8) | raw[4]);

    float t = -45.0f + 175.0f * (float)traw / 65535.0f;
    float h;
    if (s_sht3x) {
        h = 100.0f * (float)hraw / 65535.0f;
    } else {
        h = -6.0f + 125.0f * (float)hraw / 65535.0f;
    }
    if (h < 0.0f) {
        h = 0.0f;
    }
    if (h > 100.0f) {
        h = 100.0f;
    }

    if (temp_c != NULL) {
        *temp_c = t;
    }
    if (rh != NULL) {
        *rh = h;
    }
    return true;
}
