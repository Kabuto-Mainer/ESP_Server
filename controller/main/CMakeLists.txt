idf_component_register(
    SRCS "controller.c" "ctrl_store.c" "i2c_bus.c" "pca9685.c" "pcf8574.c"
         "sht4x.c" "bh1750.c" "ccs811.c" "hx711.c" "soil.c" "sensors.c"
         "climate.c" "actuators.c" "espnow_slave.c"
    INCLUDE_DIRS "."
    REQUIRES fabric_common esp_wifi esp_netif esp_event nvs_flash esp_timer
             esp_driver_gpio esp_driver_i2c esp_adc
)
