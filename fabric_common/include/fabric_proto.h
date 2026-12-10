/*
 * Fabric protocol: common definitions for the climate-box server
 * (display + encoder + web) and the controller (sensors + power outputs).
 *
 * Transport: ESP-NOW, fixed-size binary frames (little-endian / native Xtensa).
 * Every frame is wrapped into fabric_msg_t and protected by CRC16-CCITT.
 *
 * The protocol is intentionally a fixed-size union: it is easy to validate,
 * cannot be fragmented and fits into a single ESP-NOW frame.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FABRIC_MAGIC 0x4642u /* "FB" */
#define FABRIC_PROTO_VERSION 3

#define FABRIC_NAME_LEN 24
#define FABRIC_PWM_CHANNELS 7 /* PCA9685 channels 0..6 */
#define FABRIC_RELAY_CHANNELS 4 /* PCF8574 P0..P3 */

/* Levels are expressed in permille (0..1000). */
#define FABRIC_LEVEL_MAX 1000

/* Setpoint limits. Temperatures and humidity use x100 fixed point. */
#define FABRIC_TEMP_MIN_X100 (-1000) /* -10.00 C */
#define FABRIC_TEMP_MAX_X100 6000    /*  60.00 C */
#define FABRIC_RH_MAX_X100 10000     /* 100.00 % */
#define FABRIC_CO2_MIN_PPM 400
#define FABRIC_CO2_MAX_PPM 5000
#define FABRIC_LUX_MAX 20000
#define FABRIC_SOIL_MAX 100

/* Loop enable bits (fabric_target_t.loop_mask). */
#define FABRIC_LOOP_TEMP (1u << 0)
#define FABRIC_LOOP_RH (1u << 1)
#define FABRIC_LOOP_CO2 (1u << 2)
#define FABRIC_LOOP_LIGHT (1u << 3)
#define FABRIC_LOOP_SOIL (1u << 4)
#define FABRIC_LOOP_ALL 0x1Fu

/* Target flags. */
#define FABRIC_TARGET_FLAG_MANUAL (1u << 0) /* pwm[]/relays are direct commands */

/* Sensor health bits (telemetry status). */
#define FABRIC_SENSOR_SHT (1u << 0)
#define FABRIC_SENSOR_LIGHT (1u << 1)
#define FABRIC_SENSOR_CO2 (1u << 2)
#define FABRIC_SENSOR_SOIL (1u << 3)
#define FABRIC_SENSOR_SCALE (1u << 4)
#define FABRIC_STATUS_LINK_STALE (1u << 5)
#define FABRIC_STATUS_MANUAL (1u << 6)
#define FABRIC_STATUS_SAFETY (1u << 7)

/* Fault bits (telemetry faults). */
#define FABRIC_FAULT_OVERTEMP (1u << 0)
#define FABRIC_FAULT_TANK_LOW (1u << 1)
#define FABRIC_FAULT_SHT (1u << 2)
#define FABRIC_FAULT_LIGHT (1u << 3)
#define FABRIC_FAULT_CO2 (1u << 4)
#define FABRIC_FAULT_SOIL (1u << 5)
#define FABRIC_FAULT_SCALE (1u << 6)
#define FABRIC_FAULT_PUMP_TIMEOUT (1u << 7)
#define FABRIC_FAULT_LINK (1u << 8)

/* Logical actuator order, used by both boards for pwm[] and the UI. */
enum {
    FABRIC_ACT_HEATER = 0,
    FABRIC_ACT_LIGHT = 1,
    FABRIC_ACT_PELTIER = 2,
    FABRIC_ACT_FLOW_FAN = 3,
    FABRIC_ACT_AIO_FAN = 4,
    FABRIC_ACT_WORK_FAN = 5,
    FABRIC_ACT_MIX_FAN = 6,
};

/* Logical relay order, used by both boards for relays (bit mask). */
enum {
    FABRIC_RELAY_HUMIDIFIER = 0,
    FABRIC_RELAY_VALVES = 1,
    FABRIC_RELAY_WATER_PUMP = 2,
    FABRIC_RELAY_AIO_PUMP = 3,
};

typedef enum {
    FABRIC_MSG_HELLO = 1,    /* server -> broadcast: "I am here"          */
    FABRIC_MSG_ANNOUNCE = 2, /* controller -> server: MAC, fw, name       */
    FABRIC_MSG_TARGET = 3,   /* server -> controller: desired setpoints   */
    FABRIC_MSG_TELEMETRY = 4,/* controller -> server: measurements/state  */
    FABRIC_MSG_COMMAND = 5   /* server -> controller: service command     */
} fabric_msg_type_t;

typedef enum {
    FABRIC_ROLE_SERVER = 1,
    FABRIC_ROLE_CONTROLLER = 2
} fabric_role_t;

typedef enum {
    FABRIC_CMD_NONE = 0,
    FABRIC_CMD_TARE = 1,      /* value ignored: current raw becomes zero   */
    FABRIC_CMD_SCALE_REF = 2, /* value = reference weight, grams           */
    FABRIC_CMD_SOIL_DRY = 3,  /* current soil raw becomes the dry point    */
    FABRIC_CMD_SOIL_WET = 4,  /* current soil raw becomes the wet point    */
    FABRIC_CMD_CLEAR_FAULTS = 5,
    FABRIC_CMD_SET_TANK = 6,  /* value = tank capacity, millilitres        */
} fabric_cmd_t;

typedef struct __attribute__((packed)) {
    uint16_t magic;
    uint8_t version;
    uint8_t type;
    uint16_t seq; /* per-sender counter, wraps */
    uint16_t len; /* total frame length, including header and CRC */
    uint32_t uptime_ms;
} fabric_hdr_t;

/* HELLO (server) and ANNOUNCE (controller) share this body. */
typedef struct __attribute__((packed)) {
    uint8_t role;
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;
    uint8_t mac[6];
    uint32_t target_revision; /* revision the sender currently holds */
    uint8_t wifi_channel;     /* current Wi-Fi channel (server: HELLO) */
    uint8_t mode;             /* controller: applied loop_mask            */
    uint16_t reserved;
    char name[FABRIC_NAME_LEN]; /* UTF-8, NUL terminated */
} fabric_announce_t;

typedef struct __attribute__((packed)) {
    uint32_t revision;    /* monotonic, incremented on every change */
    int16_t temp_c_x100;  /* temperature setpoint, 0.01 C            */
    uint16_t rh_x100;     /* relative humidity setpoint, 0.01 %      */
    uint16_t co2_ppm;     /* CO2 setpoint                            */
    uint16_t lux;         /* illuminance setpoint                    */
    uint8_t soil_pct;     /* soil moisture setpoint, 0..100 %        */
    uint8_t loop_mask;    /* FABRIC_LOOP_*                           */
    uint8_t power;        /* master enable, 0/1                      */
    uint8_t flags;        /* FABRIC_TARGET_FLAG_*                    */
    uint16_t pwm[FABRIC_PWM_CHANNELS]; /* manual levels, 0..1000    */
    uint8_t relays;       /* manual relay bits, 0..0x0F              */
    uint8_t reserved[3];
} fabric_target_t;

typedef struct __attribute__((packed)) {
    uint32_t applied_revision;
    uint32_t uptime_ms;
    int16_t temp_c_x100;
    uint16_t rh_x100;
    uint16_t co2_ppm;
    uint16_t tvoc_ppb;
    uint16_t lux;
    uint16_t soil_raw;
    uint8_t soil_pct;
    uint8_t status;      /* FABRIC_SENSOR_* / FABRIC_STATUS_*         */
    uint16_t faults;     /* FABRIC_FAULT_*                            */
    uint32_t water_g;    /* tank weight, grams                        */
    uint16_t pwm[FABRIC_PWM_CHANNELS];
    uint8_t relays;      /* relay bits, 1 = on                        */
    int8_t rssi;         /* RSSI of the last received frame, dBm      */
    uint8_t reserved;
} fabric_telemetry_t;

typedef struct __attribute__((packed)) {
    uint8_t cmd; /* fabric_cmd_t */
    uint8_t reserved;
    uint16_t reserved2;
    int32_t value;
} fabric_command_t;

typedef struct __attribute__((packed)) {
    fabric_hdr_t hdr;
    union {
        fabric_announce_t announce;
        fabric_target_t target;
        fabric_telemetry_t telemetry;
        fabric_command_t command;
    } body;
    uint16_t crc;
} fabric_msg_t;

_Static_assert(sizeof(fabric_hdr_t) == 12, "fabric_hdr_t layout");
_Static_assert(sizeof(fabric_announce_t) <= 64, "fabric_announce_t layout");
_Static_assert(sizeof(fabric_msg_t) <= 250, "ESP-NOW payload limit");

uint16_t fabric_crc16(const void *data, size_t len);

/* Fill header fields; call fabric_msg_finalize() right before sending. */
void fabric_msg_init(fabric_msg_t *msg, fabric_msg_type_t type, uint16_t seq,
                     uint32_t uptime_ms);

/* Set len and CRC. */
void fabric_msg_finalize(fabric_msg_t *msg);

/* Validate magic/version/length/CRC. Requires the exact frame size. */
bool fabric_msg_valid(const void *data, size_t len);

/* Clamp a target into the valid ranges. */
void fabric_target_clamp(fabric_target_t *t);

/* Clamp and normalize reserved fields, ready for storing/applying. */
void fabric_target_sanitize(fabric_target_t *t);

/* Clamp a raw permille level to 0..1000. */
uint16_t fabric_level_clamp(uint16_t level);

/* Applies a flat JSON patch to a target in place. Recognised keys:
 * power, loop_mask, manual, temp_c_x100, rh_x100, co2, lux, soil_pct,
 * pwm (array of 7), relays. Missing keys keep their value; the result is
 * sanitized.
 *
 * Returns false when the JSON is malformed or contains no known keys.
 * *critical is set when power, loop_mask or manual changed (the caller may
 * persist such changes immediately). */
bool fabric_target_apply_patch(fabric_target_t *t, const char *json,
                               bool *critical, char *err, size_t err_cap);

/* Human readable names, used by logs and the UI. */
const char *fabric_loop_name(uint8_t loop_bit);
const char *fabric_msg_type_name(uint8_t type);
const char *fabric_cmd_name(uint8_t cmd);

#ifdef __cplusplus
}
#endif
