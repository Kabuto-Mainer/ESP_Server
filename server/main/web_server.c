#include "web_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "app_state.h"
#include "cloud_mqtt.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "espnow_link.h"
#include "fabric_json.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "wifi_mgr.h"

static const char *TAG = "web";

#define SESSION_COOKIE "fabric_sid"
#define SESSION_MAX 4
#define SESSION_TTL_MS (7 * 24 * 3600 * 1000LL)
#define MAX_BODY 1200

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char app_js_start[] asm("_binary_app_js_start");
extern const char app_js_end[] asm("_binary_app_js_end");
extern const char style_css_start[] asm("_binary_style_css_start");
extern const char style_css_end[] asm("_binary_style_css_end");

typedef struct {
    char token[33];
    int64_t expires_ms;
    bool used;
} session_t;

static session_t s_sessions[SESSION_MAX];
static int s_login_fails;
static int64_t s_lock_until_ms;

static void wifi_apply_task(void *arg);
static void reboot_task(void *arg);

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void hex16(char out[33])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t raw[16];
    for (int i = 0; i < 16; i += 4) {
        uint32_t r = esp_random();
        memcpy(raw + i, &r, 4);
    }
    for (int i = 0; i < 16; i++) {
        out[i * 2] = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0x0F];
    }
    out[32] = '\0';
}

static void session_gc(void)
{
    int64_t now = now_ms();
    for (int i = 0; i < SESSION_MAX; i++) {
        if (s_sessions[i].used && s_sessions[i].expires_ms <= now) {
            memset(&s_sessions[i], 0, sizeof(s_sessions[i]));
        }
    }
}

static session_t *session_create(void)
{
    session_gc();
    for (int i = 0; i < SESSION_MAX; i++) {
        if (!s_sessions[i].used) {
            hex16(s_sessions[i].token);
            s_sessions[i].expires_ms = now_ms() + SESSION_TTL_MS;
            s_sessions[i].used = true;
            return &s_sessions[i];
        }
    }
    /* Reuse the oldest slot. */
    int oldest = 0;
    for (int i = 1; i < SESSION_MAX; i++) {
        if (s_sessions[i].expires_ms < s_sessions[oldest].expires_ms) {
            oldest = i;
        }
    }
    hex16(s_sessions[oldest].token);
    s_sessions[oldest].expires_ms = now_ms() + SESSION_TTL_MS;
    s_sessions[oldest].used = true;
    return &s_sessions[oldest];
}

static session_t *session_find(const char *token)
{
    if (token == NULL || token[0] == '\0') {
        return NULL;
    }
    int64_t now = now_ms();
    for (int i = 0; i < SESSION_MAX; i++) {
        if (s_sessions[i].used && s_sessions[i].expires_ms > now &&
            strcmp(s_sessions[i].token, token) == 0) {
            return &s_sessions[i];
        }
    }
    return NULL;
}

static bool get_cookie(httpd_req_t *req, const char *name, char *out, size_t cap)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Cookie");
    if (len == 0 || len > 512) {
        return false;
    }
    char *buf = malloc(len + 1);
    if (buf == NULL) {
        return false;
    }
    if (httpd_req_get_hdr_value_str(req, "Cookie", buf, len + 1) != ESP_OK) {
        free(buf);
        return false;
    }

    bool found = false;
    char *save = NULL;
    for (char *tok = strtok_r(buf, ";", &save); tok != NULL;
         tok = strtok_r(NULL, ";", &save)) {
        while (*tok == ' ') {
            tok++;
        }
        size_t n = strlen(name);
        if (strncmp(tok, name, n) == 0 && tok[n] == '=') {
            snprintf(out, cap, "%s", tok + n + 1);
            found = true;
            break;
        }
    }
    free(buf);
    return found;
}

static bool authorized(httpd_req_t *req)
{
    char token[40];
    if (!get_cookie(req, SESSION_COOKIE, token, sizeof(token))) {
        return false;
    }
    return session_find(token) != NULL;
}

static void set_security_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_json(httpd_req_t *req, const char *status,
                           const char *json)
{
    set_security_headers(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_unauthorized(httpd_req_t *req)
{
    return send_json(req, "401 Unauthorized", "{\"error\":\"unauthorized\"}");
}

static int read_body(httpd_req_t *req, char *buf, size_t cap)
{
    if (req->content_len == 0 || req->content_len >= cap) {
        return -1;
    }
    size_t total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, buf + total, req->content_len - total);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            return -1;
        }
        total += (size_t)r;
    }
    buf[total] = '\0';
    return (int)total;
}

static bool json_boolish(const char *json, const char *key, bool *out)
{
    bool b;
    if (fabric_json_get_bool(json, key, &b)) {
        *out = b;
        return true;
    }
    uint32_t u;
    if (fabric_json_get_u32(json, key, &u)) {
        *out = u != 0;
        return true;
    }
    return false;
}

static bool valid_topic_prefix(const char *p)
{
    if (p == NULL || p[0] == '\0') {
        return false;
    }
    size_t n = strlen(p);
    if (n > 32) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const char c = p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '/')) {
            return false;
        }
    }
    return true;
}

/* --- static files ------------------------------------------------------- */

static esp_err_t handle_index(httpd_req_t *req)
{
    ESP_LOGI(TAG, "serving index.html");
    set_security_headers(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    /* EMBED_TXTFILES appends a NUL; send up to it, not past it. */
    return httpd_resp_send(req, index_html_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_css(httpd_req_t *req)
{
    set_security_headers(req);
    httpd_resp_set_type(req, "text/css; charset=utf-8");
    return httpd_resp_send(req, style_css_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_js(httpd_req_t *req)
{
    set_security_headers(req);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    return httpd_resp_send(req, app_js_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* --- session ------------------------------------------------------------ */

static esp_err_t handle_session(httpd_req_t *req)
{
    char json[192];
    fabric_jw_t w;
    fabric_jw_init(&w, json, sizeof(json));
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "auth");
    fabric_jw_bool(&w, authorized(req));
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "id");
    fabric_jw_str(&w, config_device_id());
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "name");
    fabric_jw_str(&w, config_get()->device_name);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ap_ssid");
    fabric_jw_str(&w, config_ap_ssid());
    fabric_jw_char(&w, '}');
    fabric_jw_finish(&w);
    return send_json(req, "200 OK", json);
}

static esp_err_t handle_login(httpd_req_t *req)
{
    int64_t now = now_ms();
    if (now < s_lock_until_ms) {
        char msg[64];
        snprintf(msg, sizeof(msg), "{\"error\":\"locked\",\"retry_ms\":%lld}",
                 (long long)(s_lock_until_ms - now));
        return send_json(req, "429 Too Many Requests", msg);
    }

    char body[MAX_BODY];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json(req, "400 Bad Request", "{\"error\":\"body\"}");
    }
    char password[80];
    if (!fabric_json_get_str(body, "password", password, sizeof(password))) {
        return send_json(req, "400 Bad Request", "{\"error\":\"password\"}");
    }

    if (!config_check_admin_password(password)) {
        s_login_fails++;
        if (s_login_fails >= 5) {
            s_login_fails = 0;
            s_lock_until_ms = now + 30000;
            ESP_LOGW(TAG, "too many failed logins, locked for 30 s");
        }
        vTaskDelay(pdMS_TO_TICKS(400)); /* slow down brute force */
        return send_json(req, "401 Unauthorized", "{\"error\":\"bad_password\"}");
    }

    s_login_fails = 0;
    session_t *s = session_create();
    char cookie[128];
    snprintf(cookie, sizeof(cookie),
             SESSION_COOKIE "=%s; Path=/; HttpOnly; SameSite=Strict; "
                            "Max-Age=604800",
             s->token);
    set_security_headers(req);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    httpd_resp_set_type(req, "application/json");
    ESP_LOGI(TAG, "login ok");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_logout(httpd_req_t *req)
{
    char token[40];
    if (get_cookie(req, SESSION_COOKIE, token, sizeof(token))) {
        session_t *s = session_find(token);
        if (s != NULL) {
            memset(s, 0, sizeof(*s));
        }
    }
    set_security_headers(req);
    httpd_resp_set_hdr(req, "Set-Cookie",
                       SESSION_COOKIE
                       "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

/* --- API ---------------------------------------------------------------- */

static esp_err_t handle_state(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char *buf = malloc(8192);
    if (buf == NULL) {
        return send_json(req, "500 Internal Server Error", "{\"error\":\"mem\"}");
    }
    state_build_json(buf, 8192, true);
    esp_err_t err = send_json(req, "200 OK", buf);
    free(buf);
    return err;
}

static esp_err_t handle_target(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char body[MAX_BODY];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json(req, "400 Bad Request", "{\"error\":\"body\"}");
    }
    char err[64] = {0};
    if (!state_apply_patch_json(body, err, sizeof(err))) {
        char msg[96];
        snprintf(msg, sizeof(msg), "{\"error\":\"%s\"}",
                 err[0] ? err : "invalid");
        return send_json(req, "400 Bad Request", msg);
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_command(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char body[MAX_BODY];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json(req, "400 Bad Request", "{\"error\":\"body\"}");
    }

    char name[24];
    if (!fabric_json_get_str(body, "cmd", name, sizeof(name))) {
        return send_json(req, "400 Bad Request", "{\"error\":\"cmd\"}");
    }

    fabric_cmd_t cmd = FABRIC_CMD_NONE;
    int32_t value = 0;
    uint32_t u = 0;

    if (strcmp(name, "tare") == 0) {
        cmd = FABRIC_CMD_TARE;
    } else if (strcmp(name, "clear_faults") == 0) {
        cmd = FABRIC_CMD_CLEAR_FAULTS;
    } else if (strcmp(name, "soil_dry") == 0) {
        cmd = FABRIC_CMD_SOIL_DRY;
    } else if (strcmp(name, "soil_wet") == 0) {
        cmd = FABRIC_CMD_SOIL_WET;
    } else if (strcmp(name, "scale_ref") == 0) {
        cmd = FABRIC_CMD_SCALE_REF;
        if (!fabric_json_get_u32(body, "grams", &u)) {
            return send_json(req, "400 Bad Request", "{\"error\":\"grams\"}");
        }
        value = (int32_t)u;
    } else if (strcmp(name, "set_tank") == 0) {
        cmd = FABRIC_CMD_SET_TANK;
        if (!fabric_json_get_u32(body, "ml", &u)) {
            return send_json(req, "400 Bad Request", "{\"error\":\"ml\"}");
        }
        value = (int32_t)u;
    } else {
        return send_json(req, "400 Bad Request", "{\"error\":\"unknown cmd\"}");
    }

    if (!state_controller_online()) {
        return send_json(req, "503 Service Unavailable",
                         "{\"error\":\"controller offline\"}");
    }
    if (!link_send_command(cmd, value)) {
        return send_json(req, "503 Service Unavailable",
                         "{\"error\":\"send failed\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_settings_get(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    const app_config_t *cfg = config_get();
    char buf[1024];
    fabric_jw_t w;
    fabric_jw_init(&w, buf, sizeof(buf));
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "device_name");
    fabric_jw_str(&w, cfg->device_name);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ap_ssid");
    fabric_jw_str(&w, config_ap_ssid());
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ap_password");
    fabric_jw_str(&w, cfg->ap_pass);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "wifi_ssid");
    fabric_jw_str(&w, cfg->sta_ssid);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "mqtt_uri");
    fabric_jw_str(&w, cfg->mqtt_uri);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "mqtt_user");
    fabric_jw_str(&w, cfg->mqtt_user);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "mqtt_prefix");
    fabric_jw_str(&w, cfg->mqtt_prefix);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "mqtt_password_set");
    fabric_jw_bool(&w, cfg->mqtt_pass[0] != '\0');
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "cloud_enabled");
    fabric_jw_bool(&w, cfg->cloud_enabled != 0);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "id");
    fabric_jw_str(&w, config_device_id());
    fabric_jw_char(&w, '}');
    fabric_jw_finish(&w);
    return send_json(req, "200 OK", buf);
}

static esp_err_t handle_settings_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char body[MAX_BODY];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json(req, "400 Bad Request", "{\"error\":\"body\"}");
    }

    const app_config_t *before = config_get();

    char name[33];
    if (fabric_json_get_str(body, "device_name", name, sizeof(name))) {
        if (name[0] != '\0') {
            config_set_device_name(name);
        }
    }

    char ap_pass[33];
    bool ap_changed = false;
    if (fabric_json_get_str(body, "ap_password", ap_pass, sizeof(ap_pass)) &&
        ap_pass[0] != '\0') {
        const bool ap_same = strcmp(before->ap_pass, ap_pass) == 0;
        if (!config_set_ap_password(ap_pass)) {
            return send_json(req, "400 Bad Request",
                             "{\"error\":\"ap_password too short\"}");
        }
        ap_changed = !ap_same;
    }

    bool forget = false;
    bool have_forget = json_boolish(body, "wifi_forget", &forget);
    char ssid[33];
    bool have_ssid = fabric_json_get_str(body, "wifi_ssid", ssid, sizeof(ssid));
    char wifi_pass[65];
    bool have_pass = fabric_json_get_str(body, "wifi_password", wifi_pass,
                                         sizeof(wifi_pass));

    const bool forget_diff =
        have_forget && forget && before->sta_ssid[0] != '\0';
    const bool ssid_differs =
        have_ssid && strcmp(before->sta_ssid, ssid) != 0;
    const bool pass_differs =
        have_pass && wifi_pass[0] && strcmp(before->sta_pass, wifi_pass) != 0;

    if (have_forget && forget) {
        config_set_sta("", "");
    } else if (have_ssid) {
        const char *new_pass = NULL;
        if (have_pass && wifi_pass[0]) {
            new_pass = wifi_pass;
        } else if (ssid_differs) {
            /* New network, empty password field: treat it as an open AP
             * instead of silently reusing the old network's password. */
            new_pass = "";
        }
        config_set_sta(ssid, new_pass);
    } else if (have_pass && wifi_pass[0]) {
        config_set_sta(NULL, wifi_pass);
    }

    char uri[128], user[33], pass[65], prefix[33];
    bool have_prefix = fabric_json_get_str(body, "mqtt_prefix", prefix,
                                           sizeof(prefix));
    if (have_prefix && !valid_topic_prefix(prefix)) {
        return send_json(req, "400 Bad Request",
                         "{\"error\":\"bad mqtt_prefix\"}");
    }
    bool have_uri = fabric_json_get_str(body, "mqtt_uri", uri, sizeof(uri));
    bool have_user = fabric_json_get_str(body, "mqtt_user", user,
                                         sizeof(user));
    bool have_mqtt_pass = fabric_json_get_str(body, "mqtt_password", pass,
                                              sizeof(pass));
    bool cloud = before->cloud_enabled != 0;
    json_boolish(body, "cloud_enabled", &cloud);

    const bool mqtt_differs =
        (have_uri && strcmp(before->mqtt_uri, uri) != 0) ||
        (have_user && strcmp(before->mqtt_user, user) != 0) ||
        (have_mqtt_pass && pass[0] && strcmp(before->mqtt_pass, pass) != 0) ||
        (have_prefix && strcmp(before->mqtt_prefix, prefix) != 0) ||
        (cloud != (before->cloud_enabled != 0));

    if (mqtt_differs) {
        config_set_mqtt(have_uri ? uri : NULL, have_user ? user : NULL,
                        (have_mqtt_pass && pass[0]) ? pass : NULL,
                        have_prefix ? prefix : NULL, cloud);
    }

    const app_config_t *cfg = config_get();
    state_set_identity(config_device_id(), cfg->device_name);

    const bool wifi_changed =
        ssid_differs || pass_differs || forget_diff || ap_changed;

    if (mqtt_differs) {
        cloud_mqtt_reload();
    }

    /* Answer before touching Wi-Fi: changing the channel or the AP password
     * would otherwise cut the very connection this response travels over. */
    esp_err_t err = send_json(req, "200 OK", "{\"ok\":true}");
    if (wifi_changed) {
        xTaskCreate(wifi_apply_task, "wifi_apply", 3072, NULL, 4, NULL);
    }
    return err;
}

static esp_err_t handle_password(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char body[MAX_BODY];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json(req, "400 Bad Request", "{\"error\":\"body\"}");
    }
    char old_pass[80], new_pass[80];
    if (!fabric_json_get_str(body, "old", old_pass, sizeof(old_pass)) ||
        !fabric_json_get_str(body, "new", new_pass, sizeof(new_pass))) {
        return send_json(req, "400 Bad Request", "{\"error\":\"fields\"}");
    }
    if (!config_check_admin_password(old_pass)) {
        return send_json(req, "403 Forbidden", "{\"error\":\"bad_old\"}");
    }
    if (strlen(new_pass) < 4) {
        return send_json(req, "400 Bad Request", "{\"error\":\"too_short\"}");
    }
    if (!config_set_admin_password(new_pass)) {
        return send_json(req, "500 Internal Server Error",
                         "{\"error\":\"save\"}");
    }

    /* Invalidate stolen sessions, then keep this browser logged in. */
    memset(s_sessions, 0, sizeof(s_sessions));
    session_t *s = session_create();
    char cookie[128];
    snprintf(cookie, sizeof(cookie),
             SESSION_COOKIE "=%s; Path=/; HttpOnly; SameSite=Strict; "
                            "Max-Age=604800",
             s->token);
    set_security_headers(req);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_scan(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    char *buf = malloc(4096);
    if (buf == NULL) {
        return send_json(req, "500 Internal Server Error", "{\"error\":\"mem\"}");
    }
    bool ok = wifi_mgr_scan_json(buf, 4096);
    esp_err_t err;
    if (ok) {
        err = send_json(req, "200 OK", buf);
    } else {
        err = send_json(req, "500 Internal Server Error",
                        "{\"error\":\"scan failed\"}");
    }
    free(buf);
    return err;
}

static void wifi_apply_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(900));
    wifi_mgr_reload();
}

static void reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t handle_reboot(httpd_req_t *req)
{
    if (!authorized(req)) {
        return send_unauthorized(req);
    }
    state_flush();
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* --- registration ------------------------------------------------------- */

esp_err_t web_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 20;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = handle_index},
        {.uri = "/index.html", .method = HTTP_GET, .handler = handle_index},
        {.uri = "/style.css", .method = HTTP_GET, .handler = handle_css},
        {.uri = "/app.js", .method = HTTP_GET, .handler = handle_js},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = handle_favicon},
        {.uri = "/api/session", .method = HTTP_GET, .handler = handle_session},
        {.uri = "/api/login", .method = HTTP_POST, .handler = handle_login},
        {.uri = "/api/logout", .method = HTTP_POST, .handler = handle_logout},
        {.uri = "/api/state", .method = HTTP_GET, .handler = handle_state},
        {.uri = "/api/target", .method = HTTP_POST, .handler = handle_target},
        {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command},
        {.uri = "/api/settings",
         .method = HTTP_GET,
         .handler = handle_settings_get},
        {.uri = "/api/settings",
         .method = HTTP_POST,
         .handler = handle_settings_post},
        {.uri = "/api/password",
         .method = HTTP_POST,
         .handler = handle_password},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = handle_scan},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = handle_reboot},
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s: %s", uris[i].uri,
                     esp_err_to_name(err));
        }
    }

    ESP_LOGI(TAG, "web server on port 80");
    return ESP_OK;
}
