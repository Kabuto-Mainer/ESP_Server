#include "i2c_bus.h"

#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "i2c";

static i2c_master_bus_handle_t s_bus;
static bool s_ready;

bool i2c_bus_init(void)
{
    if (s_ready) {
        return true;
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = CONFIG_CTRL_I2C_SDA_GPIO,
        .scl_io_num = CONFIG_CTRL_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bus init failed: %s", esp_err_to_name(err));
        return false;
    }

    s_ready = true;
    ESP_LOGI(TAG, "I2C ready on SDA %d / SCL %d at %d Hz",
             CONFIG_CTRL_I2C_SDA_GPIO, CONFIG_CTRL_I2C_SCL_GPIO,
             CONFIG_CTRL_I2C_FREQ_HZ);
    return true;
}

bool i2c_bus_ready(void)
{
    return s_ready;
}

esp_err_t i2c_bus_add(uint8_t address, i2c_master_dev_handle_t *out)
{
    if (!s_ready || out == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = CONFIG_CTRL_I2C_FREQ_HZ,
    };
    return i2c_master_bus_add_device(s_bus, &dev, out);
}
