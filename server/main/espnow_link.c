#include "espnow_link.h"

#include <stdio.h>
#include <string.h>

#include "app_state.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "link";

#define FW_MAJOR 0
#define FW_MINOR 4
#define FW_PATCH 0

#define HELLO_PERIOD_MS 250
#define TARGET_RESEND_MS 2000

static uint8_t s_broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static uint8_t s_ctrl_mac[6];
static volatile bool s_ctrl_known;
static volatile bool s_force_target;
static uint16_t s_seq;
static wifi_interface_t s_ifidx = WIFI_IF_STA;
static char s_name[FABRIC_NAME_LEN];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static esp_err_t add_peer(const uint8_t mac[6])
{
    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;
    peer.ifidx = s_ifidx;
    peer.encrypt = false;
    esp_err_t err = esp_now_add_peer(&peer);
    return err == ESP_ERR_ESPNOW_EXIST ? ESP_OK : err;
}

static bool controller_alive(void)
{
    return state_controller_online();
}

static void compose_hello(fabric_msg_t *msg)
{
    fabric_target_t target;
    state_get_target(&target);

    fabric_msg_init(msg, FABRIC_MSG_HELLO, s_seq++, now_ms());
    fabric_announce_t *a = &msg->body.announce;
    a->role = FABRIC_ROLE_SERVER;
    a->fw_major = FW_MAJOR;
    a->fw_minor = FW_MINOR;
    a->fw_patch = FW_PATCH;
    esp_wifi_get_mac(WIFI_IF_STA, a->mac);
    a->target_revision = target.revision;
    a->mode = target.loop_mask;
    uint8_t primary = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
        a->wifi_channel = primary;
    }
    snprintf(a->name, sizeof(a->name), "%s", s_name);
    fabric_msg_finalize(msg);
}

static void send_hello(void)
{
    fabric_msg_t msg;
    compose_hello(&msg);
    esp_now_send(s_broadcast, (const uint8_t *)&msg, sizeof(msg));
}

static void send_target(void)
{
    if (!s_ctrl_known) {
        return;
    }
    fabric_target_t target;
    state_get_target(&target);

    fabric_msg_t msg;
    fabric_msg_init(&msg, FABRIC_MSG_TARGET, s_seq++, now_ms());
    msg.body.target = target;
    fabric_msg_finalize(&msg);
    esp_err_t err = esp_now_send(s_ctrl_mac, (const uint8_t *)&msg, sizeof(msg));
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "target send: %s", esp_err_to_name(err));
    }
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (info == NULL || data == NULL || !fabric_msg_valid(data, len)) {
        return;
    }
    const fabric_msg_t *msg = (const fabric_msg_t *)data;
    int8_t rssi = info->rx_ctrl != NULL ? info->rx_ctrl->rssi : 0;

    if (msg->hdr.type != FABRIC_MSG_ANNOUNCE &&
        msg->hdr.type != FABRIC_MSG_TELEMETRY) {
        return;
    }

    bool known = s_ctrl_known && memcmp(info->src_addr, s_ctrl_mac, 6) == 0;
    if (!known) {
        if (s_ctrl_known && controller_alive()) {
            /* Another controller while the known one is alive: ignore. */
            return;
        }
        memcpy(s_ctrl_mac, info->src_addr, 6);
        s_ctrl_known = true;
        if (add_peer(s_ctrl_mac) != ESP_OK) {
            ESP_LOGW(TAG, "cannot add controller peer");
        } else {
            ESP_LOGI(TAG, "controller found: %02x:%02x:%02x:%02x:%02x:%02x",
                     s_ctrl_mac[0], s_ctrl_mac[1], s_ctrl_mac[2], s_ctrl_mac[3],
                     s_ctrl_mac[4], s_ctrl_mac[5]);
        }
        s_force_target = true;
    }

    if (msg->hdr.type == FABRIC_MSG_ANNOUNCE) {
        state_on_announce(&msg->body.announce, info->src_addr, rssi);
        ESP_LOGD(TAG, "announce: %s fw %u.%u.%u", msg->body.announce.name,
                 msg->body.announce.fw_major, msg->body.announce.fw_minor,
                 msg->body.announce.fw_patch);
        s_force_target = true;
    } else {
        state_on_telemetry(&msg->body.telemetry, info->src_addr, rssi);
    }
}

static void on_send(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    (void)info;
    if (status != ESP_NOW_SEND_SUCCESS) {
        ESP_LOGD(TAG, "tx failed");
    }
}

bool link_controller_online(void)
{
    return controller_alive();
}

bool link_send_command(fabric_cmd_t cmd, int32_t value)
{
    if (!s_ctrl_known) {
        return false;
    }
    fabric_msg_t msg;
    fabric_msg_init(&msg, FABRIC_MSG_COMMAND, s_seq++, now_ms());
    msg.body.command.cmd = (uint8_t)cmd;
    msg.body.command.value = value;
    fabric_msg_finalize(&msg);
    return esp_now_send(s_ctrl_mac, (const uint8_t *)&msg, sizeof(msg)) ==
           ESP_OK;
}

static void link_task(void *arg)
{
    (void)arg;
    uint32_t last_hello = 0;
    uint32_t last_target = 0;
    uint32_t last_rev = 0;

    for (;;) {
        const uint32_t now = now_ms();

        if (now - last_hello >= HELLO_PERIOD_MS) {
            last_hello = now;
            send_hello();
        }

        const uint32_t rev = state_target_revision();
        bool due = s_force_target || rev != last_rev ||
                   (s_ctrl_known && controller_alive() &&
                    now - last_target >= TARGET_RESEND_MS);
        if (due) {
            send_target();
            s_force_target = false;
            last_target = now;
            last_rev = rev;
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void link_init(const char *server_name)
{
    snprintf(s_name, sizeof(s_name), "%s", server_name != NULL ? server_name
                                                               : "Fabric Server");

    /* The SoftAP interface always exists in this firmware, so it is the
     * stable choice for ESP-NOW regardless of the station configuration. */
    s_ifidx = WIFI_IF_AP;

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send));
    ESP_ERROR_CHECK(add_peer(s_broadcast));

    xTaskCreate(link_task, "fabric_link", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "ESP-NOW master ready (ifidx %d)", (int)s_ifidx);
}
