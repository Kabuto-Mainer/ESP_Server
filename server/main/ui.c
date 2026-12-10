#include "ui.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "app_state.h"
#include "display.h"
#include "esp_timer.h"
#include "fabric_proto.h"
#include "qr_ap.h"

#define SPLASH_MS 10000
#define EDIT_TIMEOUT_MS 30000

#define HEADER_H 30
#define CARD_W 228
#define CARD_H 66
#define COL0 8
#define COL1 244
#define ROW0 38
#define ROW1 112
#define ROW2 186
#define STRIP_Y 260
#define STRIP_H 52

#define C_BG display_rgb(11, 17, 32)
#define C_HEADER display_rgb(17, 24, 39)
#define C_CARD display_rgb(19, 29, 49)
#define C_CARD_EDIT display_rgb(30, 41, 64)
#define C_BORDER display_rgb(34, 48, 74)
#define C_TRACK display_rgb(11, 17, 32)
#define C_TEXT display_rgb(248, 250, 252)
#define C_MUTED display_rgb(148, 163, 184)
#define C_DIM display_rgb(100, 116, 139)
#define C_AMBER display_rgb(251, 191, 36)
#define C_AMBER_D display_rgb(245, 158, 11)
#define C_SKY display_rgb(56, 189, 248)
#define C_EMERALD display_rgb(52, 211, 153)
#define C_INDIGO display_rgb(129, 140, 248)
#define C_SLATE display_rgb(51, 65, 85)
#define C_RED display_rgb(248, 113, 113)
#define C_WHITE display_rgb(255, 255, 255)
#define C_QR display_rgb(15, 23, 42)
#define C_BADGE_BG display_rgb(13, 43, 34)
#define C_BADGE_BORDER display_rgb(29, 106, 76)
#define C_OFF_BG display_rgb(42, 18, 21)
#define C_OFF_BORDER display_rgb(127, 42, 42)
#define C_ALARM_BG display_rgb(69, 26, 26)
#define C_ALARM_BORDER display_rgb(153, 27, 27)

typedef struct {
    bool valid;
    bool power;
    bool ctrl_online;
    uint16_t faults;
    int8_t ctrl_rssi;
    char ssid[33];

    int16_t temp;
    uint16_t rh;
    uint16_t co2;
    uint16_t lux;
    uint8_t soil;
    uint32_t water;
    int16_t temp_target;
    uint16_t rh_target;
    uint16_t co2_target;
    uint16_t lux_target;
    uint8_t soil_target;

    uint16_t pwm[FABRIC_PWM_CHANNELS];
    uint8_t relays;
    int selected;
    bool editing;
} ui_cache_t;

static state_snapshot_t s_snap;
static fabric_target_t s_edit;
static bool s_editing;
static int s_selected;
static int64_t s_last_enc_ms;

static bool s_main_drawn;
static bool s_splash_done;
static int64_t s_splash_until;
static ui_cache_t s_cache;

static const char *const s_labels[6] = {
    "ТЕМПЕРАТУРА", "ВЛАЖНОСТЬ", "CO2", "ОСВЕЩЁННОСТЬ", "ПОЧВА", "ВОДА",
};

static const char *const s_units[6] = {"C", "%", "ppm", "лк", "%", "кг"};

static uint16_t card_color(int idx)
{
    switch (idx) {
    case 0:
        return C_AMBER_D;
    case 1:
        return C_SKY;
    case 2:
        return C_EMERALD;
    case 3:
        return C_AMBER;
    case 4:
        return C_EMERALD;
    default:
        return C_INDIGO;
    }
}

static const char *const s_act_labels[FABRIC_PWM_CHANNELS] = {
    "НАГР", "СВЕТ", "ПЕЛЬТ", "ПРОД", "AIO", "ВЕНТ", "СМЕС",
};

static const char *const s_relay_labels[FABRIC_RELAY_CHANNELS] = {
    "УВЛ", "КЛАП", "ПОЛИВ", "ПОМПА",
};

static uint16_t value_color(int i);

/* --- helpers ------------------------------------------------------------ */

static void text_c(int cx, int y, const char *s, const fabric_font_t *font,
                   uint16_t color, uint16_t bg)
{
    int w = display_text_width(s, font);
    display_text(cx - w / 2, y, s, font, color, bg);
}

static int abs_i(int v)
{
    return v < 0 ? -v : v;
}

static void fmt_x100(int v, char *out, size_t cap)
{
    const int a = abs_i(v);
    snprintf(out, cap, "%s%d.%d", v < 0 ? "-" : "", a / 100, (a % 100) / 10);
}

static void fmt_kg(uint32_t grams, char *out, size_t cap)
{
    snprintf(out, cap, "%lu.%lu", (unsigned long)(grams / 1000),
             (unsigned long)((grams % 1000) / 100));
}

static int card_x(int idx)
{
    return (idx & 1) ? COL1 : COL0;
}

static int card_y(int idx)
{
    return idx < 2 ? ROW0 : (idx < 4 ? ROW1 : ROW2);
}

static bool sensor_ok(uint8_t bit)
{
    return s_snap.have_telemetry && (s_snap.telemetry.status & bit);
}

static uint16_t level_of(int idx)
{
    if (!s_snap.have_telemetry) {
        return 0;
    }
    switch (idx) {
    case 0: {
        int v = (int)s_snap.telemetry.temp_c_x100 + 1000;
        if (v < 0) {
            v = 0;
        }
        return (uint16_t)(v * 1000 / 6000);
    }
    case 1:
        return s_snap.telemetry.rh_x100 > 10000 ? 1000
                                                : s_snap.telemetry.rh_x100 / 10;
    case 2: {
        int v = (int)s_snap.telemetry.co2_ppm - 400;
        if (v < 0) {
            v = 0;
        }
        if (v > 1600) {
            v = 1600;
        }
        return (uint16_t)(v * 1000 / 1600);
    }
    case 3: {
        int v = s_snap.telemetry.lux;
        if (v > 1000) {
            v = 1000;
        }
        return (uint16_t)(v * 1000 / 1000);
    }
    case 4:
        return (uint16_t)(s_snap.telemetry.soil_pct * 10);
    default: {
        uint32_t v = s_snap.telemetry.water_g;
        if (v > 5000) {
            v = 5000;
        }
        return (uint16_t)(v * 1000 / 5000);
    }
    }
}

/* --- splash ------------------------------------------------------------- */

void ui_init(void)
{
    s_splash_until = esp_timer_get_time() / 1000 + SPLASH_MS;
    s_main_drawn = false;
    s_splash_done = false;
    s_editing = false;
    s_selected = 0;
    s_last_enc_ms = esp_timer_get_time() / 1000;

    const app_config_t *cfg = config_get();

    display_clear(C_BG);
    text_c(DISPLAY_W / 2, 18, "CLIMATE BOX", &fabric_font_title, C_EMERALD,
           C_BG);
    text_c(DISPLAY_W / 2, 58, "КЛИМАТ-БОКС", &fabric_font_caption, C_MUTED,
           C_BG);

    display_round_rect(24, 90, 300, 190, 12, C_CARD, C_BORDER);

    display_text(42, 102, "ТОЧКА ДОСТУПА", &fabric_font_caption, C_MUTED,
                 C_CARD);
    display_text(42, 118, config_ap_ssid(), &fabric_font_value, C_TEXT, C_CARD);

    display_text(42, 144, "ПАРОЛЬ WI-FI", &fabric_font_caption, C_MUTED,
                 C_CARD);
    display_text(42, 160, cfg->ap_pass, &fabric_font_value, C_TEXT, C_CARD);

    display_text(42, 186, "ПАРОЛЬ САЙТА", &fabric_font_caption, C_MUTED,
                 C_CARD);
    display_text(42, 202,
                 cfg->admin_default ? cfg->ap_pass : "изменён в настройках",
                 &fabric_font_value, C_TEXT, C_CARD);

    display_text(42, 228, "АДРЕС САЙТА", &fabric_font_caption, C_MUTED,
                 C_CARD);
    display_text(42, 244, "http://192.168.4.1", &fabric_font_value, C_SKY,
                 C_CARD);

    /* QR tile: 25 modules x 4 px = 100 px. */
    display_round_rect(342, 104, 116, 116, 6, C_WHITE, C_WHITE);
    display_bitmap_1bpp(350, 112, qr_ap_size * 4, qr_ap_size * 4, qr_ap_bits,
                        qr_ap_stride, C_QR, C_WHITE);
    text_c(400, 226, "climate.local", &fabric_font_body_b, C_SKY, C_BG);

    text_c(DISPLAY_W / 2, 292, "Подключитесь к Wi-Fi и откройте сайт",
           &fabric_font_body, C_MUTED, C_BG);
}

/* --- static frame ------------------------------------------------------- */

static void draw_header(void)
{
    display_fill_rect(0, 0, DISPLAY_W, HEADER_H, C_HEADER);
    display_fill_rect(0, HEADER_H, DISPLAY_W, 1, C_BORDER);

    display_arc(19, 20, 2, 4, 32, 148, C_SKY);
    display_arc(19, 20, 6, 8, 32, 148, C_SKY);
    display_arc(19, 20, 10, 12, 32, 148, C_SKY);
    display_disc(19, 26, 1, C_SKY);

    const app_config_t *cfg = config_get();
    const char *ssid = (s_snap.sta_connected && cfg->sta_ssid[0])
                           ? cfg->sta_ssid
                           : config_ap_ssid();
    display_text(34, 8, ssid, &fabric_font_body_b, C_TEXT, C_HEADER);

    display_disc(226, 15, 3, s_snap.ctrl_online ? C_EMERALD : C_RED);
    display_text(234, 8, "CTRL", &fabric_font_caption, C_MUTED, C_HEADER);
    if (s_snap.ctrl_online) {
        char rssi[8];
        snprintf(rssi, sizeof(rssi), "%d", (int)s_snap.ctrl_rssi);
        display_text(234, 18, rssi, &fabric_font_num_small, C_DIM, C_HEADER);
    }

    if (s_snap.have_telemetry && s_snap.telemetry.faults != 0) {
        display_round_rect(300, 7, 74, 16, 3, C_ALARM_BG, C_ALARM_BORDER);
        text_c(337, 9, "АВАРИЯ", &fabric_font_caption, C_RED, C_ALARM_BG);
    }

    const bool on = s_snap.target.power != 0;
    const char *plabel = on ? "ВКЛ" : "ВЫКЛ";
    int pw = display_text_width(plabel, &fabric_font_caption) + 14;
    if (pw < 48) {
        pw = 48;
    }
    int px = 470 - pw;
    display_round_rect(px, 7, pw, 16, 3, on ? C_BADGE_BG : C_OFF_BG,
                       on ? C_BADGE_BORDER : C_OFF_BORDER);
    text_c(px + pw / 2, 9, plabel, &fabric_font_caption,
           on ? C_EMERALD : C_RED, on ? C_BADGE_BG : C_OFF_BG);
}

static void draw_card(int idx, bool selected, bool editing)
{
    const int x = card_x(idx);
    const int y = card_y(idx);
    const uint16_t border = selected ? C_AMBER : C_BORDER;
    const uint16_t bg = editing ? C_CARD_EDIT : C_CARD;
    display_round_rect(x, y, CARD_W, CARD_H, 8, bg, border);

    display_text(x + 9, y + 4, s_labels[idx], &fabric_font_caption, C_MUTED, bg);

    char value[16] = "—";
    char sub[40] = "";
    uint16_t vcolor = card_color(idx);

    const bool edit_this = editing && selected;
    const bool has = s_snap.have_telemetry && s_snap.ctrl_online;
    bool ok = false;

    if (edit_this) {
        ok = true;
        switch (idx) {
        case 0:
            fmt_x100(s_edit.temp_c_x100, value, sizeof(value));
            snprintf(sub, sizeof(sub), "клик — сохранить");
            break;
        case 1:
            snprintf(value, sizeof(value), "%u", s_edit.rh_x100 / 100);
            snprintf(sub, sizeof(sub), "клик — сохранить");
            break;
        case 2:
            snprintf(value, sizeof(value), "%u", s_edit.co2_ppm);
            snprintf(sub, sizeof(sub), "клик — сохранить");
            break;
        case 3:
            snprintf(value, sizeof(value), "%u", s_edit.lux);
            snprintf(sub, sizeof(sub), "клик — сохранить");
            break;
        default:
            snprintf(value, sizeof(value), "%u", s_edit.soil_pct);
            snprintf(sub, sizeof(sub), "клик — сохранить");
            break;
        }
        vcolor = C_AMBER;
    } else {
        switch (idx) {
        case 0:
            ok = has && sensor_ok(FABRIC_SENSOR_SHT);
            if (ok) {
                fmt_x100(s_snap.telemetry.temp_c_x100, value, sizeof(value));
                char tv[16];
                fmt_x100(s_snap.target.temp_c_x100, tv, sizeof(tv));
                snprintf(sub, sizeof(sub), "цель %s C", tv);
            }
            break;
        case 1:
            ok = has && sensor_ok(FABRIC_SENSOR_SHT);
            if (ok) {
                snprintf(value, sizeof(value), "%u",
                         s_snap.telemetry.rh_x100 / 100);
                snprintf(sub, sizeof(sub), "цель %u%%",
                         s_snap.target.rh_x100 / 100);
            }
            break;
        case 2:
            ok = has && sensor_ok(FABRIC_SENSOR_CO2);
            if (ok) {
                snprintf(value, sizeof(value), "%u",
                         s_snap.telemetry.co2_ppm);
                snprintf(sub, sizeof(sub), "цель %u ppm",
                         s_snap.target.co2_ppm);
            }
            break;
        case 3:
            ok = has && sensor_ok(FABRIC_SENSOR_LIGHT);
            if (ok) {
                snprintf(value, sizeof(value), "%u", s_snap.telemetry.lux);
                snprintf(sub, sizeof(sub), "цель %u лк", s_snap.target.lux);
            }
            break;
        case 4:
            ok = has && sensor_ok(FABRIC_SENSOR_SOIL);
            if (ok) {
                snprintf(value, sizeof(value), "%u",
                         s_snap.telemetry.soil_pct);
                snprintf(sub, sizeof(sub), "цель %u%%",
                         s_snap.target.soil_pct);
            }
            break;
        default:
            ok = has && sensor_ok(FABRIC_SENSOR_SCALE);
            if (ok) {
                fmt_kg(s_snap.telemetry.water_g, value, sizeof(value));
                snprintf(sub, sizeof(sub), "бак");
            }
            break;
        }
        if (!ok) {
            vcolor = C_DIM;
        }
    }

    display_text(x + 9, y + 17, value, &fabric_font_huge, vcolor, bg);
    const int vw = display_text_width(value, &fabric_font_huge);
    display_text(x + 13 + vw, y + 27, s_units[idx], &fabric_font_body_b,
                 C_MUTED, bg);

    display_text(x + 9, y + 43, sub, &fabric_font_caption,
                 edit_this ? C_AMBER : C_DIM, bg);

    uint16_t level = (ok && !edit_this) ? level_of(idx) : 0;
    display_round_rect(x + 9, y + 56, CARD_W - 18, 5, 2, C_TRACK, C_TRACK);
    if (level > 0) {
        int fill = (int)((uint32_t)(CARD_W - 18) * level / 1000u);
        if (fill < 5) {
            fill = 5;
        }
        display_round_rect(x + 9, y + 56, fill, 5, 2, card_color(idx),
                           card_color(idx));
    }
}

static void draw_strip(void)
{
    display_fill_rect(0, STRIP_Y, DISPLAY_W, STRIP_H, C_BG);
    for (int i = 0; i < FABRIC_PWM_CHANNELS + FABRIC_RELAY_CHANNELS; i++) {
        const int x = 6 + i * 42;
        const bool relay = i >= FABRIC_PWM_CHANNELS;
        const char *label =
            relay ? s_relay_labels[i - FABRIC_PWM_CHANNELS] : s_act_labels[i];
        display_round_rect(x, STRIP_Y + 2, 40, STRIP_H - 6, 4, C_CARD,
                           C_BORDER);
        text_c(x + 20, STRIP_Y + 5, label, &fabric_font_caption, C_MUTED,
               C_CARD);

        if (!relay) {
            const uint16_t level =
                (s_snap.have_telemetry && s_snap.ctrl_online)
                    ? s_snap.telemetry.pwm[i]
                    : 0;
            display_round_rect(x + 5, STRIP_Y + 22, 30, 6, 3, C_TRACK, C_TRACK);
            int fill = (int)(30u * level / 1000u);
            if (level > 0 && fill < 6) {
                fill = 6;
            }
            if (fill > 0) {
                display_round_rect(x + 5, STRIP_Y + 22, fill, 6, 3,
                                   value_color(i), value_color(i));
            }
            char pct[8];
            snprintf(pct, sizeof(pct), "%u", (unsigned)((level + 5) / 10));
            text_c(x + 20, STRIP_Y + 33, pct, &fabric_font_num_small,
                   level ? C_TEXT : C_DIM, C_CARD);
        } else {
            const int bit = i - FABRIC_PWM_CHANNELS;
            const bool on = s_snap.have_telemetry && s_snap.ctrl_online &&
                            (s_snap.telemetry.relays & (1u << bit));
            display_disc(x + 20, STRIP_Y + 31, 7, on ? C_EMERALD : C_SLATE);
            text_c(x + 20, STRIP_Y + 38, on ? "ON" : "OFF",
                   &fabric_font_caption, on ? C_EMERALD : C_DIM, C_CARD);
        }
    }
}

static uint16_t value_color(int i)
{
    switch (i) {
    case FABRIC_ACT_HEATER:
        return C_AMBER_D;
    case FABRIC_ACT_LIGHT:
        return C_AMBER;
    case FABRIC_ACT_PELTIER:
        return C_SKY;
    case FABRIC_ACT_FLOW_FAN:
    case FABRIC_ACT_AIO_FAN:
    case FABRIC_ACT_WORK_FAN:
    case FABRIC_ACT_MIX_FAN:
        return C_INDIGO;
    default:
        return C_EMERALD;
    }
}

static void draw_frame(void)
{
    display_clear(C_BG);
    s_cache.valid = false;
    draw_header();
    draw_strip();
}

/* --- update ------------------------------------------------------------- */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void save_edit(void)
{
    fabric_target_sanitize(&s_edit);
    state_set_target(&s_edit);
    s_editing = false;
    s_last_enc_ms = now_ms();
}

void ui_handle_encoder(enc_event_t event)
{
    if (event == ENC_EVENT_NONE) {
        return;
    }

    if (!s_main_drawn) {
        s_splash_until = 0;
        s_splash_done = false;
        return;
    }

    const int64_t now = now_ms();
    s_last_enc_ms = now;

    if (!s_editing) {
        if (event == ENC_EVENT_CW || event == ENC_EVENT_CCW) {
            const int dir = event == ENC_EVENT_CW ? 1 : -1;
            s_selected = (s_selected + dir + 5) % 5;
            s_cache.valid = false;
        } else if (event == ENC_EVENT_CLICK) {
            if (state_get_target(&s_edit)) {
                s_editing = true;
                s_cache.valid = false;
            }
        } else if (event == ENC_EVENT_LONG) {
            fabric_target_t t;
            if (state_get_target(&t)) {
                t.power = t.power ? 0 : 1;
                state_set_target(&t);
                s_cache.valid = false;
            }
        }
        return;
    }

    if (event == ENC_EVENT_CLICK) {
        save_edit();
        s_cache.valid = false;
        return;
    }
    if (event == ENC_EVENT_LONG) {
        s_editing = false;
        s_cache.valid = false;
        return;
    }

    const int dir = event == ENC_EVENT_CW ? 1 : -1;
    int32_t v;
    switch (s_selected) {
    case 0:
        v = (int32_t)s_edit.temp_c_x100 + 50 * dir;
        s_edit.temp_c_x100 = (int16_t)v;
        break;
    case 1:
        v = (int32_t)s_edit.rh_x100 + 100 * dir;
        if (v < 0) {
            v = 0;
        }
        s_edit.rh_x100 = (uint16_t)v;
        break;
    case 2:
        v = (int32_t)s_edit.co2_ppm + 50 * dir;
        if (v < 0) {
            v = 0;
        }
        s_edit.co2_ppm = (uint16_t)v;
        break;
    case 3:
        v = (int32_t)s_edit.lux + 25 * dir;
        if (v < 0) {
            v = 0;
        }
        s_edit.lux = (uint16_t)v;
        break;
    default:
        v = (int32_t)s_edit.soil_pct + dir;
        if (v < 0) {
            v = 0;
        }
        s_edit.soil_pct = (uint8_t)v;
        break;
    }
    fabric_target_sanitize(&s_edit);
    s_cache.valid = false;
}

void ui_update(void)
{
    const int64_t now = now_ms();

    if (s_editing && now - s_last_enc_ms > EDIT_TIMEOUT_MS) {
        save_edit();
        s_cache.valid = false;
    }

    if (!s_main_drawn) {
        if (!s_splash_done) {
            if (now < s_splash_until) {
                return;
            }
            s_splash_done = true;
        }
        draw_frame();
        s_main_drawn = true;
    }

    state_snapshot(&s_snap);

    if (!s_editing) {
        /* The menu highlights the target currently being edited. */
    }

    const char *ssid;
    const app_config_t *cfg = config_get();
    char ssid_buf[33];
    ssid = (s_snap.sta_connected && cfg->sta_ssid[0]) ? cfg->sta_ssid
                                                       : config_ap_ssid();
    snprintf(ssid_buf, sizeof(ssid_buf), "%s", ssid);

    const bool header_changed =
        !s_cache.valid || s_cache.power != s_snap.target.power ||
        s_cache.ctrl_online != s_snap.ctrl_online ||
        s_cache.faults != s_snap.telemetry.faults ||
        s_cache.ctrl_rssi != s_snap.ctrl_rssi ||
        strcmp(s_cache.ssid, ssid_buf) != 0;

    if (header_changed) {
        draw_header();
    }

    if (!s_cache.valid || s_cache.selected != s_selected ||
        s_cache.editing != s_editing ||
        s_cache.ctrl_online != s_snap.ctrl_online) {
        for (int i = 0; i < 6; i++) {
            draw_card(i, i == s_selected && i < 5, s_editing && i == s_selected);
        }
    } else {
        const uint16_t values[6] = {
            (uint16_t)s_snap.telemetry.temp_c_x100,
            s_snap.telemetry.rh_x100,
            s_snap.telemetry.co2_ppm,
            s_snap.telemetry.lux,
            s_snap.telemetry.soil_pct,
            (uint16_t)(s_snap.telemetry.water_g / 100),
        };
        const uint16_t cached[6] = {
            (uint16_t)s_cache.temp, s_cache.rh, s_cache.co2,
            s_cache.lux,           s_cache.soil, s_cache.water,
        };
        const uint16_t targets[5] = {
            (uint16_t)s_snap.target.temp_c_x100, s_snap.target.rh_x100,
            s_snap.target.co2_ppm, s_snap.target.lux, s_snap.target.soil_pct,
        };
        const uint16_t cached_targets[5] = {
            (uint16_t)s_cache.temp_target, s_cache.rh_target,
            s_cache.co2_target, s_cache.lux_target, s_cache.soil_target,
        };
        for (int i = 0; i < 6; i++) {
            bool changed = values[i] != cached[i];
            if (i < 5 && targets[i] != cached_targets[i]) {
                changed = true;
            }
            if (changed) {
                draw_card(i, i == s_selected && i < 5,
                          s_editing && i == s_selected);
            }
        }
    }

    const bool strip_changed =
        !s_cache.valid || s_cache.ctrl_online != s_snap.ctrl_online ||
        memcmp(s_cache.pwm, s_snap.telemetry.pwm, sizeof(s_cache.pwm)) != 0 ||
        s_cache.relays != s_snap.telemetry.relays;
    if (strip_changed) {
        draw_strip();
    }

    s_cache.valid = true;
    s_cache.power = s_snap.target.power != 0;
    s_cache.ctrl_online = s_snap.ctrl_online;
    s_cache.faults = s_snap.telemetry.faults;
    s_cache.ctrl_rssi = s_snap.ctrl_rssi;
    snprintf(s_cache.ssid, sizeof(s_cache.ssid), "%s", ssid_buf);
    s_cache.temp = s_snap.telemetry.temp_c_x100;
    s_cache.rh = s_snap.telemetry.rh_x100;
    s_cache.co2 = s_snap.telemetry.co2_ppm;
    s_cache.lux = s_snap.telemetry.lux;
    s_cache.soil = s_snap.telemetry.soil_pct;
    s_cache.water = (uint16_t)(s_snap.telemetry.water_g / 100);
    s_cache.temp_target = s_snap.target.temp_c_x100;
    s_cache.rh_target = s_snap.target.rh_x100;
    s_cache.co2_target = s_snap.target.co2_ppm;
    s_cache.lux_target = s_snap.target.lux;
    s_cache.soil_target = s_snap.target.soil_pct;
    memcpy(s_cache.pwm, s_snap.telemetry.pwm, sizeof(s_cache.pwm));
    s_cache.relays = s_snap.telemetry.relays;
    s_cache.selected = s_selected;
    s_cache.editing = s_editing;
}
