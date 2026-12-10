#include "bh1750.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "sdkconfig.h"

static const char *TAG = "bh1750";

static i2c_master_dev_handle_t s_dev;
static bool s_ready;

static esp_err_t command(uint8_t cmd)
{
    return i2c_master_transmit(s_dev, &cmd, 1, 50);
}

void bh1750_init(void)
{
    if (!i2c_bus_init() ||
        i2c_bus_add(CONFIG_CTRL_BH1750_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot attach to 0x%02X", CONFIG_CTRL_BH1750_ADDR);
        return;
    }

    /* Power on, then continuous high-resolution mode (120 ms conversion). */
    if (command(0x01) != ESP_OK || command(0x10) != ESP_OK) {
        ESP_LOGE(TAG, "no answer at 0x%02X", CONFIG_CTRL_BH1750_ADDR);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(180));
    s_ready = true;
    ESP_LOGI(TAG, "ready at 0x%02X", CONFIG_CTRL_BH1750_ADDR);
}

bool bh1750_ready(void)
{
    return s_ready;
}

bool bh1750_read(float *lux)
{
    if (!s_ready) {
        return false;
    }

    uint8_t raw[2];
    if (i2c_master_receive(s_dev, raw, sizeof(raw), 50) != ESP_OK) {
        return false;
    }
    uint16_t counts = (uint16_t)((raw[0] << 8) | raw[1]);
    if (lux != NULL) {
        *lux = (float)counts / 1.2f;
    }
    return true;
}
