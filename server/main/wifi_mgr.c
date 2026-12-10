#include "wifi_mgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "fabric_json.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "wifi";

static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static SemaphoreHandle_t s_mutex;
static wifi_info_t s_info;
static volatile bool s_want_connect;
static bool s_sntp_started;

static void lock(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mutex);
}

static void set_ap_config(void)
{
    const app_config_t *cfg = config_get();
    wifi_config_t ap = {0};
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", config_ap_ssid());
    ap.ap.ssid_len = (uint8_t)strlen((char *)ap.ap.ssid);
    size_t ap_pass_len = strlen(cfg->ap_pass);
    if (ap_pass_len > sizeof(ap.ap.password)) {
        ap_pass_len = sizeof(ap.ap.password);
    }
    memcpy(ap.ap.password, cfg->ap_pass, ap_pass_len);
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.beacon_interval = 100;
    ap.ap.authmode = strlen(cfg->ap_pass) >= 8 ? WIFI_AUTH_WPA2_PSK
                                               : WIFI_AUTH_OPEN;
    ap.ap.pmf_cfg.required = false;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AP config: %s", esp_err_to_name(err));
    }
}

static void set_sta_config(void)
{
    const app_config_t *cfg = config_get();
    if (cfg->sta_ssid[0] == '\0') {
        return;
    }
    wifi_config_t sta = {0};
    size_t ssid_len = strlen(cfg->sta_ssid);
    if (ssid_len > sizeof(sta.sta.ssid)) {
        ssid_len = sizeof(sta.sta.ssid);
    }
    memcpy(sta.sta.ssid, cfg->sta_ssid, ssid_len);
    size_t pass_len = strlen(cfg->sta_pass);
    if (pass_len > sizeof(sta.sta.password)) {
        pass_len = sizeof(sta.sta.password);
    }
    memcpy(sta.sta.password, cfg->sta_pass, pass_len);
    sta.sta.threshold.authmode =
        strlen(cfg->sta_pass) > 0 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "STA config: %s", esp_err_to_name(err));
    }
}

static void time_sync_cb(struct timeval *tv)
{
    (void)tv;
    ESP_LOGI(TAG, "system time synchronised (TLS certificates are valid now)");
}

static void start_sntp(void)
{
    if (s_sntp_started) {
        return;
    }
    esp_sntp_config_t cfg =
        ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_SERVER_SNTP_SERVER);
    cfg.wait_for_sync = false;
    cfg.sync_cb = time_sync_cb;
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        s_sntp_started = true;
        ESP_LOGI(TAG, "SNTP started");
    } else {
        ESP_LOGW(TAG, "SNTP init failed");
    }
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id,
                          void *data)
{
    (void)arg;
    (void)data;

    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_AP_STACONNECTED) {
            wifi_event_ap_staconnected_t *ev =
                (wifi_event_ap_staconnected_t *)data;
            ESP_LOGI(TAG, "AP client " MACSTR " joined", MAC2STR(ev->mac));
        } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
            wifi_event_ap_stadisconnected_t *ev =
                (wifi_event_ap_stadisconnected_t *)data;
            ESP_LOGI(TAG, "AP client " MACSTR " left", MAC2STR(ev->mac));
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            lock();
            s_info.sta_connected = true;
            unlock();
            ESP_LOGI(TAG, "station connected");
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            lock();
            s_info.sta_connected = false;
            s_info.ip[0] = '\0';
            s_info.rssi = -127;
            unlock();
            s_want_connect = true;
            ESP_LOGW(TAG, "station disconnected, retrying");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ev->ip_info.ip));
        lock();
        snprintf(s_info.ip, sizeof(s_info.ip), "%s", ip);
        s_info.sta_connected = true;
        unlock();
        ESP_LOGI(TAG, "got ip %s", ip);

        /* Route internet traffic through the station, not the SoftAP. */
        if (s_sta_netif != NULL) {
            esp_netif_set_default_netif(s_sta_netif);
        }
        start_sntp();

        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            lock();
            s_info.rssi = ap.rssi;
            unlock();
        }
    }
}

static void retry_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        const app_config_t *cfg = config_get();
        if (cfg->sta_ssid[0] == '\0') {
            continue;
        }
        if (!s_info.sta_connected) {
            s_want_connect = false;
            ESP_LOGI(TAG, "reconnecting to %s", cfg->sta_ssid);
            esp_wifi_connect();
        }
    }
}

void wifi_mgr_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex != NULL);
    memset(&s_info, 0, sizeof(s_info));
    s_info.rssi = -127;
    snprintf(s_info.ap_ssid, sizeof(s_info.ap_ssid), "%s", config_ap_ssid());

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_sta_netif, config_hostname());

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               event_handler, NULL));

    const app_config_t *cfg = config_get();
    wifi_mode_t mode = cfg->sta_ssid[0] ? WIFI_MODE_APSTA : WIFI_MODE_AP;
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));

    set_ap_config();
    set_sta_config();

    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    if (cfg->sta_ssid[0]) {
        ESP_LOGI(TAG, "connecting to %s", cfg->sta_ssid);
        esp_wifi_connect();
    }

    xTaskCreate(retry_task, "wifi_retry", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "AP %s (open=%d)", config_ap_ssid(),
             strlen(cfg->ap_pass) < 8);

    if (s_ap_netif != NULL) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(s_ap_netif, &ip) == ESP_OK) {
            ESP_LOGI(TAG, "AP address: http://" IPSTR, IP2STR(&ip.ip));
        }
    }
}

void wifi_mgr_get(wifi_info_t *out)
{
    if (out == NULL) {
        return;
    }
    lock();
    *out = s_info;
    unlock();

    uint8_t primary = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
        out->channel = primary;
    }

    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
        out->ap_clients = (uint8_t)list.num;
    } else {
        out->ap_clients = 0;
    }

    if (out->sta_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi = ap.rssi;
        }
        if (s_sta_netif != NULL) {
            esp_netif_ip_info_t ip;
            if (esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK &&
                ip.ip.addr != 0) {
                snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
            }
        }
    }
    snprintf(out->ap_ssid, sizeof(out->ap_ssid), "%s", config_ap_ssid());
}

void wifi_mgr_reload(void)
{
    const app_config_t *cfg = config_get();

    esp_wifi_disconnect();
    wifi_mode_t mode = cfg->sta_ssid[0] ? WIFI_MODE_APSTA : WIFI_MODE_AP;
    esp_err_t err = esp_wifi_set_mode(mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set mode: %s", esp_err_to_name(err));
    }

    set_ap_config();
    set_sta_config();

    lock();
    s_info.sta_connected = false;
    s_info.ip[0] = '\0';
    unlock();

    if (cfg->sta_ssid[0]) {
        ESP_LOGI(TAG, "reconnecting to %s", cfg->sta_ssid);
        esp_wifi_connect();
    }
}

bool wifi_mgr_scan_json(char *buf, size_t cap)
{
    wifi_scan_config_t sc = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };

    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
        return false;
    }

    uint16_t num = 24;
    wifi_ap_record_t *recs = calloc(num, sizeof(*recs));
    if (recs == NULL) {
        return false;
    }
    if (esp_wifi_scan_get_ap_records(&num, recs) != ESP_OK) {
        free(recs);
        return false;
    }

    fabric_jw_t w;
    fabric_jw_init(&w, buf, cap);
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "networks");
    fabric_jw_char(&w, '[');
    bool first = true;
    for (uint16_t i = 0; i < num; i++) {
        if (recs[i].ssid[0] == '\0') {
            continue;
        }
        if (!first) {
            fabric_jw_char(&w, ',');
        }
        first = false;
        fabric_jw_char(&w, '{');
        fabric_jw_key(&w, "ssid");
        fabric_jw_str(&w, (const char *)recs[i].ssid);
        fabric_jw_char(&w, ',');
        fabric_jw_key(&w, "rssi");
        fabric_jw_i32(&w, recs[i].rssi);
        fabric_jw_char(&w, ',');
        fabric_jw_key(&w, "auth");
        fabric_jw_u32(&w, recs[i].authmode);
        fabric_jw_char(&w, '}');
    }
    fabric_jw_char(&w, ']');
    fabric_jw_char(&w, '}');
    fabric_jw_finish(&w);

    free(recs);
    return w.ok;
}
