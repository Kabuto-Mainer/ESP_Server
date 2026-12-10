#include "ccs811.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "sdkconfig.h"

static const char *TAG = "ccs811";

#define REG_STATUS 0x00
#define REG_MEAS_MODE 0x01
#define REG_ALG_RESULT 0x02
#define REG_HW_ID 0x20
#define REG_APP_START 0xF4

#define STATUS_ERROR 0x01
#define STATUS_DATA_READY 0x08
#define STATUS_APP_VALID 0x10

static i2c_master_dev_handle_t s_dev;
static bool s_ready;

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
}

static esp_err_t read_reg(uint8_t reg, uint8_t *value, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, value, len, 50);
}

void ccs811_init(void)
{
    if (!i2c_bus_init() ||
        i2c_bus_add(CONFIG_CTRL_CCS811_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot attach to 0x%02X", CONFIG_CTRL_CCS811_ADDR);
        return;
    }

    uint8_t hw_id = 0;
    if (read_reg(REG_HW_ID, &hw_id, 1) != ESP_OK || hw_id != 0x81) {
        ESP_LOGE(TAG, "unexpected HW_ID 0x%02X at 0x%02X", hw_id,
                 CONFIG_CTRL_CCS811_ADDR);
        return;
    }

    static const uint8_t reset[] = {0xFF, 0x11, 0xE5, 0x72};
    if (i2c_master_transmit(s_dev, reset, sizeof(reset), 50) != ESP_OK) {
        ESP_LOGE(TAG, "soft reset failed");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    uint8_t status = 0;
    if (read_reg(REG_STATUS, &status, 1) != ESP_OK) {
        ESP_LOGE(TAG, "status read failed");
        return;
    }
    if (!(status & STATUS_APP_VALID)) {
        uint8_t app_start = REG_APP_START;
        if (i2c_master_transmit(s_dev, &app_start, 1, 50) != ESP_OK) {
            ESP_LOGE(TAG, "APP_START failed");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        if (read_reg(REG_STATUS, &status, 1) != ESP_OK ||
            !(status & STATUS_APP_VALID)) {
            ESP_LOGE(TAG, "application not valid, status 0x%02X", status);
            return;
        }
    }

    /* Mode 1: measurement every second. */
    if (write_reg(REG_MEAS_MODE, 0x10) != ESP_OK) {
        ESP_LOGE(TAG, "cannot start measurements");
        return;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready at 0x%02X (1 s mode)", CONFIG_CTRL_CCS811_ADDR);
}

bool ccs811_ready(void)
{
    return s_ready;
}

bool ccs811_read(uint16_t *eco2_ppm, uint16_t *tvoc_ppb)
{
    if (!s_ready) {
        return false;
    }

    uint8_t status = 0;
    if (read_reg(REG_STATUS, &status, 1) != ESP_OK) {
        return false;
    }
    if (status & STATUS_ERROR) {
        return false;
    }
    if (!(status & STATUS_DATA_READY)) {
        return false;
    }

    uint8_t data[4];
    if (read_reg(REG_ALG_RESULT, data, sizeof(data)) != ESP_OK) {
        return false;
    }
    if (eco2_ppm != NULL) {
        *eco2_ppm = (uint16_t)((data[0] << 8) | data[1]);
    }
    if (tvoc_ppb != NULL) {
        *tvoc_ppb = (uint16_t)((data[2] << 8) | data[3]);
    }
    return true;
}
