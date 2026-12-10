#include <stdio.h>

#include "app_config.h"
#include "app_state.h"
#include "cloud_mqtt.h"
#include "display.h"
#include "encoder.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "espnow_link.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "ui.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "climate-server";

static void mdns_start(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(CONFIG_SERVER_HOSTNAME);
    mdns_instance_name_set(config_get()->device_name);
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "mDNS: http://%s.local", CONFIG_SERVER_HOSTNAME);
}

static void status_task(void *arg)
{
    (void)arg;
    uint32_t last_log = 0;
    int tick = 0;

    for (;;) {
        const enc_event_t event = encoder_poll();
        if (event != ENC_EVENT_NONE) {
            ui_handle_encoder(event);
        }

        if ((tick % 5) == 0) {
            wifi_info_t info;
            wifi_mgr_get(&info);
            if (((tick / 5) & 1) == 0) {
                state_set_net(info.sta_connected, info.ip, info.rssi,
                              info.ap_ssid, info.ap_clients, info.channel);
            }
            state_tick();
            ui_update();

            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
            if (now - last_log >= 10000) {
                last_log = now;
                state_snapshot_t snap;
                state_snapshot(&snap);
                ESP_LOGI(TAG,
                         "net=%s ip=%s ch=%u ctrl=%s T=%d.%02dC RH=%u.%02u%% "
                         "CO2=%u lux=%u soil=%u%% water=%lug faults=0x%04X "
                         "heap=%lu",
                         info.sta_connected ? "sta" : "ap", info.ip,
                         info.channel, snap.ctrl_online ? "online" : "offline",
                         snap.telemetry.temp_c_x100 / 100,
                         snap.telemetry.temp_c_x100 < 0
                             ? -(snap.telemetry.temp_c_x100 % 100)
                             : snap.telemetry.temp_c_x100 % 100,
                         snap.telemetry.rh_x100 / 100,
                         snap.telemetry.rh_x100 % 100, snap.telemetry.co2_ppm,
                         snap.telemetry.lux, snap.telemetry.soil_pct,
                         (unsigned long)snap.telemetry.water_g,
                         snap.telemetry.faults,
                         (unsigned long)esp_get_free_heap_size());
            }
        }

        /* 50 Hz encoder poll; state, Wi-Fi and UI at 10 Hz. */
        vTaskDelay(pdMS_TO_TICKS(20));
        tick++;
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_LOGI(TAG, "Climate server v0.4.0 starting");

    config_init();
    ESP_LOGI(TAG, "AP: %s  password: %s  local UI: http://192.168.4.1",
             config_ap_ssid(), config_get()->ap_pass);
    state_init();

    display_init();
    ui_init();
    encoder_init();

    wifi_mgr_init();
    mdns_start();
    link_init(config_get()->device_name);
    web_server_start();
    cloud_mqtt_init();

    xTaskCreate(status_task, "cbox_ui", 8192, NULL, 4, NULL);
}
