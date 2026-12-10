#include "espnow_slave.h"

#include <string.h>

#include "esp_event.h"
#include "ctrl_store.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "link";

#define LINK_TIMEOUT_MS 8000
#define SCAN_STEP_MS 80
#define SCAN_CHANNELS 13

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static fabric_target_t s_target;
static bool s_have_target;
static volatile bool s_target_dirty;
static uint16_t s_seq;
static uint8_t s_fw[3] = {0, 1, 0};

static fabric_command_t s_cmds[4];
static volatile uint8_t s_cmd_head;
static volatile uint8_t s_cmd_tail;

static uint8_t s_server_mac[6];
static volatile bool s_server_known;
static SemaphoreHandle_t s_tx_lock;

static volatile bool s_online;
static volatile uint32_t s_last_rx_ms;
static volatile int8_t s_rssi;
static volatile bool s_announce_now;
static volatile bool s_sta_connected;
static volatile bool s_want_connect;
static uint8_t s_channel;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void update_online(void)
{
    if (s_online && (uint32_t)(now_ms() - s_last_rx_ms) > LINK_TIMEOUT_MS) {
        s_online = false;
        ESP_LOGW(TAG, "link lost, rescanning channels");
    }
}

static esp_err_t add_server_peer(const uint8_t mac[6])
{
    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0; /* follow the current channel */
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    esp_err_t err = esp_now_add_peer(&peer);
    if (err == ESP_ERR_ESPNOW_EXIST) {
        err = ESP_OK;
    }
    return err;
}

static const char *msg_name(const fabric_msg_t *msg)
{
    (void)msg;
    return fabric_msg_type_name(msg->hdr.type);
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (info == NULL || data == NULL || !fabric_msg_valid(data, len)) {
        return;
    }
    const fabric_msg_t *msg = (const fabric_msg_t *)data;

    /* Only the server talks to us; learn its MAC from HELLO/TARGET. */
    bool from_server = s_server_known &&
                       memcmp(info->src_addr, s_server_mac, 6) == 0;
    if (!from_server && (msg->hdr.type == FABRIC_MSG_HELLO ||
                         msg->hdr.type == FABRIC_MSG_TARGET)) {
        if (s_server_known && s_online) {
            /* A second server while the known one is alive: ignore. */
            return;
        }
        memcpy(s_server_mac, info->src_addr, 6);
        s_server_known = true;
        if (add_server_peer(s_server_mac) != ESP_OK) {
            ESP_LOGW(TAG, "cannot add server peer");
        } else {
            ESP_LOGI(TAG, "server found: %02x:%02x:%02x:%02x:%02x:%02x",
                     s_server_mac[0], s_server_mac[1], s_server_mac[2],
                     s_server_mac[3], s_server_mac[4], s_server_mac[5]);
        }
        s_announce_now = true;
        from_server = true;
    }

    if (!from_server) {
        return;
    }

    if (info->rx_ctrl != NULL) {
        s_rssi = info->rx_ctrl->rssi;
    }
    if (s_channel == 0) {
        uint8_t primary = 0;
        wifi_second_chan_t second;
        if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
            s_channel = primary;
        }
    }

    s_online = true;
    s_last_rx_ms = now_ms();

    switch (msg->hdr.type) {
    case FABRIC_MSG_HELLO:
        s_announce_now = true;
        break;
    case FABRIC_MSG_TARGET: {
        fabric_target_t t = msg->body.target;
        fabric_target_sanitize(&t);
        taskENTER_CRITICAL(&s_lock);
        const bool changed =
            !s_have_target || memcmp(&s_target, &t, sizeof(t)) != 0;
        s_target = t;
        s_have_target = true;
        if (changed) {
            s_target_dirty = true;
        }
        taskEXIT_CRITICAL(&s_lock);
        break;
    }
    case FABRIC_MSG_COMMAND: {
        uint8_t next = (uint8_t)((s_cmd_head + 1) % 4);
        taskENTER_CRITICAL(&s_lock);
        if (next != s_cmd_tail) {
            s_cmds[s_cmd_head] = msg->body.command;
            s_cmd_head = next;
        }
        taskEXIT_CRITICAL(&s_lock);
        break;
    }
    default:
        break;
    }

    ESP_LOGD(TAG, "rx %s seq=%u", msg_name(msg), msg->hdr.seq);
}

static void on_send(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    (void)info;
    if (status != ESP_NOW_SEND_SUCCESS) {
        ESP_LOGD(TAG, "tx failed");
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id,
                               void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        s_sta_connected = true;
        uint8_t primary = 0;
        wifi_second_chan_t second;
        if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
            s_channel = primary;
        }
        ESP_LOGI(TAG, "joined AP, channel %u", s_channel);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_sta_connected = false;
        s_online = false;
        s_want_connect = true;
    }
}

static void send_announce(void)
{
    if (!s_server_known) {
        return;
    }

    fabric_msg_t msg;
    fabric_msg_init(&msg, FABRIC_MSG_ANNOUNCE, s_seq++, now_ms());
    fabric_announce_t *a = &msg.body.announce;
    a->role = FABRIC_ROLE_CONTROLLER;
    a->fw_major = s_fw[0];
    a->fw_minor = s_fw[1];
    a->fw_patch = s_fw[2];
    esp_wifi_get_mac(WIFI_IF_STA, a->mac);
    taskENTER_CRITICAL(&s_lock);
    a->target_revision = s_have_target ? s_target.revision : 0;
    a->mode = s_have_target ? s_target.loop_mask : FABRIC_LOOP_ALL;
    taskEXIT_CRITICAL(&s_lock);
    a->wifi_channel = s_channel;
    snprintf(a->name, sizeof(a->name), "%s", CONFIG_CTRL_DEVICE_NAME);
    fabric_msg_finalize(&msg);

    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        esp_now_send(s_server_mac, (const uint8_t *)&msg, sizeof(msg));
        xSemaphoreGive(s_tx_lock);
    }
}

void link_send_telemetry(const fabric_telemetry_t *telemetry)
{
    if (!s_server_known) {
        return;
    }
    fabric_msg_t msg;
    fabric_msg_init(&msg, FABRIC_MSG_TELEMETRY, s_seq++, now_ms());
    msg.body.telemetry = *telemetry;
    fabric_msg_finalize(&msg);
    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        esp_now_send(s_server_mac, (const uint8_t *)&msg, sizeof(msg));
        xSemaphoreGive(s_tx_lock);
    }
}

static void link_task(void *arg)
{
    (void)arg;
    uint32_t last_announce = 0;
    uint32_t last_target_save = 0;
    uint8_t ch = 1;

    for (;;) {
        update_online();

        const uint32_t now = now_ms();
        if (s_target_dirty && now - last_target_save >= 2000) {
            fabric_target_t t;
            taskENTER_CRITICAL(&s_lock);
            t = s_target;
            s_target_dirty = false;
            taskEXIT_CRITICAL(&s_lock);
            ctrl_target_save(&t);
            last_target_save = now;
        }

        if (s_want_connect && !s_sta_connected) {
            s_want_connect = false;
            vTaskDelay(pdMS_TO_TICKS(2000));
            esp_wifi_connect();
        }

        if (s_announce_now) {
            s_announce_now = false;
            send_announce();
            last_announce = now_ms();
        } else if (s_online && now_ms() - last_announce > 5000) {
            send_announce();
            last_announce = now_ms();
        }

        /* Without a configured AP we hunt for the server's channel. */
        if (!s_sta_connected && !s_online) {
            if (esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE) == ESP_OK) {
                s_channel = ch;
            }
            for (int i = 0; i < SCAN_STEP_MS / 10; i++) {
                vTaskDelay(pdMS_TO_TICKS(10));
                if (s_online) {
                    break;
                }
            }
            if (!s_online) {
                ch = (uint8_t)(ch % SCAN_CHANNELS + 1);
                ESP_LOGD(TAG, "scan channel %u", ch);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

void link_set_version(uint8_t major, uint8_t minor, uint8_t patch)
{
    s_fw[0] = major;
    s_fw[1] = minor;
    s_fw[2] = patch;
}

void link_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    if (strlen(CONFIG_CTRL_WIFI_SSID) > 0) {
        wifi_config_t cfg = {0};
        strlcpy((char *)cfg.sta.ssid, CONFIG_CTRL_WIFI_SSID,
                sizeof(cfg.sta.ssid));
        strlcpy((char *)cfg.sta.password, CONFIG_CTRL_WIFI_PASSWORD,
                sizeof(cfg.sta.password));
        cfg.sta.threshold.authmode = strlen(CONFIG_CTRL_WIFI_PASSWORD) > 0
                                         ? WIFI_AUTH_WPA2_PSK
                                         : WIFI_AUTH_OPEN;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
        ESP_LOGI(TAG, "connecting to %s", CONFIG_CTRL_WIFI_SSID);
        s_want_connect = true;
    } else {
        ESP_LOGI(TAG, "no AP configured, scanning for the server");
    }

    s_tx_lock = xSemaphoreCreateMutex();
    configASSERT(s_tx_lock != NULL);

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send));

    uint8_t primary = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
        s_channel = primary;
    }

    xTaskCreate(link_task, "fabric_link", 4096, NULL, 5, NULL);
}

bool link_get_target(fabric_target_t *out)
{
    bool have;
    taskENTER_CRITICAL(&s_lock);
    have = s_have_target;
    if (have && out != NULL) {
        *out = s_target;
    }
    taskEXIT_CRITICAL(&s_lock);
    return have;
}

bool link_have_target(void)
{
    bool have;
    taskENTER_CRITICAL(&s_lock);
    have = s_have_target;
    taskEXIT_CRITICAL(&s_lock);
    return have;
}

bool link_take_command(fabric_command_t *out)
{
    bool have = false;
    taskENTER_CRITICAL(&s_lock);
    if (s_cmd_tail != s_cmd_head) {
        if (out != NULL) {
            *out = s_cmds[s_cmd_tail];
        }
        s_cmd_tail = (uint8_t)((s_cmd_tail + 1) % 4);
        have = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    return have;
}

bool link_online(void)
{
    return s_online;
}

uint8_t link_channel(void)
{
    return s_channel;
}

int8_t link_rssi(void)
{
    return s_rssi;
}
