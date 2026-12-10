#include "fabric_proto.h"

#include <stdio.h>
#include <string.h>

#include "fabric_json.h"

uint16_t fabric_crc16(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint16_t crc = 0xFFFF;

    while (len--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void fabric_msg_init(fabric_msg_t *msg, fabric_msg_type_t type, uint16_t seq,
                     uint32_t uptime_ms)
{
    memset(msg, 0, sizeof(*msg));
    msg->hdr.magic = FABRIC_MAGIC;
    msg->hdr.version = FABRIC_PROTO_VERSION;
    msg->hdr.type = (uint8_t)type;
    msg->hdr.seq = seq;
    msg->hdr.len = (uint16_t)sizeof(*msg);
    msg->hdr.uptime_ms = uptime_ms;
}

void fabric_msg_finalize(fabric_msg_t *msg)
{
    msg->hdr.len = (uint16_t)sizeof(*msg);
    msg->crc = fabric_crc16(msg, offsetof(fabric_msg_t, crc));
}

bool fabric_msg_valid(const void *data, size_t len)
{
    if (data == NULL || len != sizeof(fabric_msg_t)) {
        return false;
    }

    const fabric_msg_t *msg = (const fabric_msg_t *)data;
    if (msg->hdr.magic != FABRIC_MAGIC ||
        msg->hdr.version != FABRIC_PROTO_VERSION ||
        msg->hdr.len != (uint16_t)len || msg->hdr.type < FABRIC_MSG_HELLO ||
        msg->hdr.type > FABRIC_MSG_COMMAND) {
        return false;
    }

    uint16_t crc = fabric_crc16(data, offsetof(fabric_msg_t, crc));
    return crc == msg->crc;
}

uint16_t fabric_level_clamp(uint16_t level)
{
    return level > FABRIC_LEVEL_MAX ? FABRIC_LEVEL_MAX : level;
}

void fabric_target_clamp(fabric_target_t *t)
{
    if (t->temp_c_x100 < FABRIC_TEMP_MIN_X100) {
        t->temp_c_x100 = FABRIC_TEMP_MIN_X100;
    }
    if (t->temp_c_x100 > FABRIC_TEMP_MAX_X100) {
        t->temp_c_x100 = FABRIC_TEMP_MAX_X100;
    }
    if (t->rh_x100 > FABRIC_RH_MAX_X100) {
        t->rh_x100 = FABRIC_RH_MAX_X100;
    }
    if (t->co2_ppm < FABRIC_CO2_MIN_PPM) {
        t->co2_ppm = FABRIC_CO2_MIN_PPM;
    }
    if (t->co2_ppm > FABRIC_CO2_MAX_PPM) {
        t->co2_ppm = FABRIC_CO2_MAX_PPM;
    }
    if (t->lux > FABRIC_LUX_MAX) {
        t->lux = FABRIC_LUX_MAX;
    }
    if (t->soil_pct > FABRIC_SOIL_MAX) {
        t->soil_pct = FABRIC_SOIL_MAX;
    }
    for (int i = 0; i < FABRIC_PWM_CHANNELS; i++) {
        t->pwm[i] = fabric_level_clamp(t->pwm[i]);
    }
    t->relays &= 0x0Fu;
    t->loop_mask &= FABRIC_LOOP_ALL;
    t->flags &= FABRIC_TARGET_FLAG_MANUAL;
    t->power = t->power ? 1 : 0;
}

void fabric_target_sanitize(fabric_target_t *t)
{
    fabric_target_clamp(t);
    memset(t->reserved, 0, sizeof(t->reserved));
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

bool fabric_target_apply_patch(fabric_target_t *t, const char *json,
                               bool *critical, char *err, size_t err_cap)
{
    if (err != NULL && err_cap > 0) {
        err[0] = '\0';
    }
    if (t == NULL || json == NULL) {
        if (err != NULL && err_cap > 0) {
            snprintf(err, err_cap, "empty body");
        }
        return false;
    }

    fabric_target_t v = *t;
    bool touched = false;
    bool immediate = false;
    uint32_t u;
    int32_t i;
    bool b;

    if (json_boolish(json, "power", &b)) {
        v.power = b ? 1 : 0;
        touched = true;
        immediate = true;
    }
    if (fabric_json_get_u32(json, "loop_mask", &u)) {
        v.loop_mask = (uint8_t)u;
        touched = true;
        immediate = true;
    }
    if (json_boolish(json, "manual", &b)) {
        if (b) {
            v.flags |= FABRIC_TARGET_FLAG_MANUAL;
        } else {
            v.flags &= (uint8_t)~FABRIC_TARGET_FLAG_MANUAL;
        }
        touched = true;
        immediate = true;
    }
    if (fabric_json_get_i32(json, "temp_c_x100", &i)) {
        v.temp_c_x100 = (int16_t)i;
        touched = true;
    }
    if (fabric_json_get_u32(json, "rh_x100", &u)) {
        v.rh_x100 = (uint16_t)u;
        touched = true;
    }
    if (fabric_json_get_u32(json, "co2", &u)) {
        v.co2_ppm = (uint16_t)u;
        touched = true;
    }
    if (fabric_json_get_u32(json, "lux", &u)) {
        v.lux = (uint16_t)u;
        touched = true;
    }
    if (fabric_json_get_u32(json, "soil_pct", &u)) {
        v.soil_pct = (uint8_t)u;
        touched = true;
    }
    if (fabric_json_get_u32(json, "relays", &u)) {
        v.relays = (uint8_t)u;
        touched = true;
    }

    uint16_t pwm[FABRIC_PWM_CHANNELS];
    size_t n = 0;
    if (fabric_json_get_u16_array(json, "pwm", pwm, FABRIC_PWM_CHANNELS, &n) &&
        n > 0) {
        for (size_t k = 0; k < n && k < FABRIC_PWM_CHANNELS; k++) {
            v.pwm[k] = pwm[k];
        }
        touched = true;
    }

    if (!touched) {
        if (err != NULL && err_cap > 0) {
            snprintf(err, err_cap, "no known fields");
        }
        return false;
    }

    fabric_target_sanitize(&v);
    *t = v;
    if (critical != NULL) {
        *critical = immediate;
    }
    return true;
}

const char *fabric_loop_name(uint8_t loop_bit)
{
    switch (loop_bit) {
    case FABRIC_LOOP_TEMP:
        return "temp";
    case FABRIC_LOOP_RH:
        return "rh";
    case FABRIC_LOOP_CO2:
        return "co2";
    case FABRIC_LOOP_LIGHT:
        return "light";
    case FABRIC_LOOP_SOIL:
        return "soil";
    default:
        return "?";
    }
}

const char *fabric_msg_type_name(uint8_t type)
{
    switch (type) {
    case FABRIC_MSG_HELLO:
        return "hello";
    case FABRIC_MSG_ANNOUNCE:
        return "announce";
    case FABRIC_MSG_TARGET:
        return "target";
    case FABRIC_MSG_TELEMETRY:
        return "telemetry";
    case FABRIC_MSG_COMMAND:
        return "command";
    default:
        return "unknown";
    }
}

const char *fabric_cmd_name(uint8_t cmd)
{
    switch (cmd) {
    case FABRIC_CMD_TARE:
        return "tare";
    case FABRIC_CMD_SCALE_REF:
        return "scale_ref";
    case FABRIC_CMD_SOIL_DRY:
        return "soil_dry";
    case FABRIC_CMD_SOIL_WET:
        return "soil_wet";
    case FABRIC_CMD_CLEAR_FAULTS:
        return "clear_faults";
    case FABRIC_CMD_SET_TANK:
        return "set_tank";
    default:
        return "none";
    }
}
