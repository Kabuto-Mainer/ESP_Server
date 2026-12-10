#include "cloud_mqtt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "app_state.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fabric_json.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"

static const char *TAG = "cloud";

#define STATE_JSON_MAX 8192
#define PUBLISH_PERIOD_MS 2000

static esp_mqtt_client_handle_t s_client;
static SemaphoreHandle_t s_mutex;
static volatile bool s_connected;
static volatile bool s_publish_now;

static char s_uri[128];
static char s_user[33];
static char s_pass[65];
static char s_client_id[24];
static char s_status_topic[96];
static char s_state_topic[96];
static char s_set_topic[96];
static char s_get_topic[96];
static bool s_enabled;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool topic_is(const char *topic, int len, const char *wanted)
{
    size_t n = strlen(wanted);
    return len == (int)n && memcmp(topic, wanted, n) == 0;
}

static void publish_state_locked(void)
{
    if (s_client == NULL || !s_connected) {
        return;
    }
    char *buf = malloc(STATE_JSON_MAX);
    if (buf == NULL) {
        return;
    }
    state_build_json(buf, STATE_JSON_MAX, true);
    int id = esp_mqtt_client_publish(s_client, s_state_topic, buf, 0, 1, 1);
    if (id < 0) {
        ESP_LOGW(TAG, "state publish failed");
    }
    free(buf);
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t event_id,
                       void *event_data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED: {
        s_connected = true;
        state_set_cloud(true, true);
        ESP_LOGI(TAG, "connected to broker");
        esp_mqtt_client_publish(s_client, s_status_topic, "online", 0, 1, 1);
        esp_mqtt_client_subscribe(s_client, s_set_topic, 1);
        esp_mqtt_client_subscribe(s_client, s_get_topic, 1);
        s_publish_now = true;
        break;
    }
    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        state_set_cloud(s_enabled, false);
        ESP_LOGW(TAG, "disconnected from broker");
        break;
    case MQTT_EVENT_DATA: {
        char *payload = malloc((size_t)ev->data_len + 1);
        if (payload == NULL) {
            break;
        }
        memcpy(payload, ev->data, (size_t)ev->data_len);
        payload[ev->data_len] = '\0';

        if (topic_is(ev->topic, ev->topic_len, s_set_topic)) {
            char err[64];
            if (state_apply_patch_json(payload, err, sizeof(err))) {
                ESP_LOGI(TAG, "cloud command applied");
                s_publish_now = true;
            } else {
                ESP_LOGW(TAG, "bad cloud command: %s", err);
            }
        } else if (topic_is(ev->topic, ev->topic_len, s_get_topic)) {
            s_publish_now = true;
        }
        free(payload);
        break;
    }
    case MQTT_EVENT_ERROR:
        ESP_LOGW(TAG, "transport error");
        break;
    default:
        break;
    }
}

static void cloud_task(void *arg)
{
    (void)arg;
    int64_t last = 0;

    for (;;) {
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            int64_t now = now_ms();
            if (s_client != NULL && s_connected &&
                (s_publish_now || now - last >= PUBLISH_PERIOD_MS)) {
                publish_state_locked();
                s_publish_now = false;
                last = now;
            }
            xSemaphoreGive(s_mutex);
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

static void destroy_client(void)
{
    if (s_client != NULL) {
        if (s_connected && s_status_topic[0] != '\0') {
            /* A clean disconnect does not trigger the LWT, so retire the
             * retained status explicitly. */
            esp_mqtt_client_publish(s_client, s_status_topic, "offline", 0, 1, 1);
            vTaskDelay(pdMS_TO_TICKS(150));
        }
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    s_connected = false;
}

void cloud_mqtt_reload(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    destroy_client();

    const app_config_t *cfg = config_get();
    s_enabled = cfg->cloud_enabled != 0 && cfg->mqtt_uri[0] != '\0';
    if (!s_enabled) {
        xSemaphoreGive(s_mutex);
        state_set_cloud(false, false);
        ESP_LOGI(TAG, "cloud link disabled");
        return;
    }

    snprintf(s_uri, sizeof(s_uri), "%s", cfg->mqtt_uri);
    snprintf(s_user, sizeof(s_user), "%s", cfg->mqtt_user);
    snprintf(s_pass, sizeof(s_pass), "%s", cfg->mqtt_pass);
    snprintf(s_client_id, sizeof(s_client_id), "%s", config_device_id());
    snprintf(s_status_topic, sizeof(s_status_topic), "%s/%s/status",
             cfg->mqtt_prefix, s_client_id);
    snprintf(s_state_topic, sizeof(s_state_topic), "%s/%s/state",
             cfg->mqtt_prefix, s_client_id);
    snprintf(s_set_topic, sizeof(s_set_topic), "%s/%s/set", cfg->mqtt_prefix,
             s_client_id);
    snprintf(s_get_topic, sizeof(s_get_topic), "%s/%s/get", cfg->mqtt_prefix,
             s_client_id);

    esp_mqtt_client_config_t mc = {0};
    mc.broker.address.uri = s_uri;
    mc.credentials.client_id = s_client_id;
    if (s_user[0]) {
        mc.credentials.username = s_user;
    }
    if (s_pass[0]) {
        mc.credentials.authentication.password = s_pass;
    }
    mc.session.keepalive = 30;
    mc.session.last_will.topic = s_status_topic;
    mc.session.last_will.msg = "offline";
    mc.session.last_will.msg_len = 7;
    mc.session.last_will.qos = 1;
    mc.session.last_will.retain = 1;
    mc.network.reconnect_timeout_ms = 5000;
    mc.buffer.size = STATE_JSON_MAX;
    mc.buffer.out_size = STATE_JSON_MAX;

    if (strncmp(s_uri, "mqtts://", 8) == 0 ||
        strncmp(s_uri, "wss://", 6) == 0) {
        mc.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }

    s_client = esp_mqtt_client_init(&mc);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "cannot create MQTT client");
        xSemaphoreGive(s_mutex);
        state_set_cloud(s_enabled, false);
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event, NULL);
    esp_mqtt_client_start(s_client);
    xSemaphoreGive(s_mutex);

    state_set_cloud(s_enabled, false);
    ESP_LOGI(TAG, "cloud link -> %s (%s)", s_uri, s_state_topic);
}

void cloud_mqtt_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex != NULL);
    xTaskCreate(cloud_task, "cloud", 4096, NULL, 4, NULL);
    cloud_mqtt_reload();
}
