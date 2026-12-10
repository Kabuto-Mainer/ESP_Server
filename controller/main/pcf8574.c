#include "pcf8574.h"

#include "esp_log.h"
#include "i2c_bus.h"
#include "sdkconfig.h"

static const char *TAG = "pcf8574";

static i2c_master_dev_handle_t s_dev;
static bool s_ready;
static uint8_t s_shadow = 0xFF;

static uint8_t to_pins(uint8_t on_mask)
{
    uint8_t mask = on_mask & 0x0F;
#if CONFIG_CTRL_RELAY_ACTIVE_LOW
    /* Pins high = relay off; keep the unused P4..P7 high. */
    return (uint8_t)(0xF0 | (uint8_t)(~mask & 0x0F));
#else
    return mask;
#endif
}

static esp_err_t write_pins(uint8_t value)
{
    return i2c_master_transmit(s_dev, &value, 1, 50);
}

void pcf8574_init(void)
{
    if (!i2c_bus_init() ||
        i2c_bus_add(CONFIG_CTRL_PCF8574_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot attach to 0x%02X", CONFIG_CTRL_PCF8574_ADDR);
        return;
    }

    /* All relays off before the rest of the system starts. */
    s_shadow = to_pins(0);
    if (write_pins(s_shadow) != ESP_OK) {
        ESP_LOGE(TAG, "no answer at 0x%02X", CONFIG_CTRL_PCF8574_ADDR);
        return;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready at 0x%02X, relays %s", CONFIG_CTRL_PCF8574_ADDR,
             CONFIG_CTRL_RELAY_ACTIVE_LOW ? "active-low" : "active-high");
}

bool pcf8574_ready(void)
{
    return s_ready;
}

void pcf8574_set(uint8_t on_mask)
{
    if (!s_ready) {
        return;
    }
    uint8_t value = to_pins(on_mask);
    if (value == s_shadow) {
        return;
    }
    s_shadow = value;
    if (write_pins(value) != ESP_OK) {
        ESP_LOGW(TAG, "relay write failed");
    }
}

uint8_t pcf8574_get(void)
{
    /* The shadow stores pin levels; report logical relay states. */
#if CONFIG_CTRL_RELAY_ACTIVE_LOW
    return (uint8_t)(~s_shadow & 0x0F);
#else
    return (uint8_t)(s_shadow & 0x0F);
#endif
}
