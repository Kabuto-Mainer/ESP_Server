idf_component_register(
    SRCS "server.c" "app_config.c" "app_state.c" "display.c" "font_data.c"
         "ui.c" "qr_ap.c" "wifi_mgr.c" "espnow_link.c"
         "web_server.c" "encoder.c" "cloud_mqtt.c"
    INCLUDE_DIRS "."
    REQUIRES fabric_common esp_wifi esp_netif esp_event nvs_flash esp_timer
             esp_http_server esp_driver_gpio esp_driver_spi esp_driver_ledc
             esp_driver_pcnt mbedtls esp_system mdns mqtt
    EMBED_TXTFILES "web/index.html" "web/app.js" "web/style.css"
)
