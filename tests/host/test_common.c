/* Host-side unit tests for the shared protocol/JSON helpers.
 *
 * Build & run:  make -C tests/host
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "fabric_json.h"
#include "fabric_proto.h"

static void test_crc(void)
{
    assert(fabric_crc16("123456789", 9) == 0x29B1);
}

static void test_msg(void)
{
    fabric_msg_t msg;
    fabric_msg_init(&msg, FABRIC_MSG_TARGET, 42, 123456);
    msg.body.target.revision = 7;
    msg.body.target.temp_c_x100 = 2450;
    msg.body.target.loop_mask = FABRIC_LOOP_ALL;
    msg.body.target.power = 1;
    fabric_msg_finalize(&msg);

    assert(msg.hdr.magic == FABRIC_MAGIC);
    assert(msg.hdr.version == FABRIC_PROTO_VERSION);
    assert(msg.hdr.len == sizeof(msg));
    assert(fabric_msg_valid(&msg, sizeof(msg)));

    /* Wrong length. */
    assert(!fabric_msg_valid(&msg, sizeof(msg) - 1));

    /* Corrupted payload. */
    uint8_t *raw = (uint8_t *)&msg;
    raw[20] ^= 0xFF;
    assert(!fabric_msg_valid(&msg, sizeof(msg)));
    raw[20] ^= 0xFF;
    assert(fabric_msg_valid(&msg, sizeof(msg)));

    /* Corrupted CRC. */
    msg.crc ^= 1;
    assert(!fabric_msg_valid(&msg, sizeof(msg)));
    msg.crc ^= 1;

    /* Unknown type. */
    msg.hdr.type = 9;
    fabric_msg_finalize(&msg);
    assert(!fabric_msg_valid(&msg, sizeof(msg)));

    /* Command frames are part of the same fixed-size union. */
    fabric_msg_init(&msg, FABRIC_MSG_COMMAND, 1, 0);
    msg.body.command.cmd = FABRIC_CMD_SCALE_REF;
    msg.body.command.value = 500;
    fabric_msg_finalize(&msg);
    assert(fabric_msg_valid(&msg, sizeof(msg)));
}

static void test_target(void)
{
    fabric_target_t t;
    memset(&t, 0, sizeof(t));
    t.temp_c_x100 = -2000;
    t.rh_x100 = 12000;
    t.co2_ppm = 100;
    t.lux = 30000;
    t.soil_pct = 200;
    t.loop_mask = 0xFF;
    t.flags = 0xFF;
    t.power = 7;
    t.relays = 0xFF;
    t.pwm[0] = 1001;
    t.pwm[1] = 500;

    fabric_target_sanitize(&t);
    assert(t.temp_c_x100 == FABRIC_TEMP_MIN_X100);
    assert(t.rh_x100 == FABRIC_RH_MAX_X100);
    assert(t.co2_ppm == FABRIC_CO2_MIN_PPM);
    assert(t.lux == FABRIC_LUX_MAX);
    assert(t.soil_pct == FABRIC_SOIL_MAX);
    assert(t.loop_mask == FABRIC_LOOP_ALL);
    assert(t.flags == FABRIC_TARGET_FLAG_MANUAL);
    assert(t.power == 1);
    assert(t.relays == 0x0F);
    assert(t.pwm[0] == FABRIC_LEVEL_MAX);
    assert(t.pwm[1] == 500);

    assert(fabric_level_clamp(0) == 0);
    assert(fabric_level_clamp(1001) == FABRIC_LEVEL_MAX);

    assert(strcmp(fabric_loop_name(FABRIC_LOOP_TEMP), "temp") == 0);
    assert(strcmp(fabric_cmd_name(FABRIC_CMD_TARE), "tare") == 0);
    assert(strcmp(fabric_msg_type_name(FABRIC_MSG_COMMAND), "command") == 0);
}

static void test_target_patch(void)
{
    fabric_target_t t;
    memset(&t, 0, sizeof(t));
    t.revision = 7;
    t.power = 1;
    t.temp_c_x100 = 2400;
    t.rh_x100 = 6000;
    t.co2_ppm = 800;
    t.lux = 300;
    t.soil_pct = 50;
    t.loop_mask = FABRIC_LOOP_ALL;

    char err[64];
    bool critical = false;

    /* Empty / unknown fields. */
    assert(!fabric_target_apply_patch(&t, "{}", &critical, err, sizeof(err)));
    assert(strlen(err) > 0);
    assert(!fabric_target_apply_patch(&t, "{\"nope\":1}", NULL, NULL, 0));

    /* Power, loop mask and manual mode are critical. */
    assert(fabric_target_apply_patch(&t, "{\"power\":0}", &critical, err,
                                     sizeof(err)));
    assert(t.power == 0 && critical);
    assert(fabric_target_apply_patch(&t, "{\"loop_mask\":5}", &critical, err,
                                     sizeof(err)));
    assert(t.loop_mask == 5 && critical);
    assert(fabric_target_apply_patch(&t, "{\"manual\":1}", &critical, err,
                                     sizeof(err)));
    assert((t.flags & FABRIC_TARGET_FLAG_MANUAL) && critical);
    assert(fabric_target_apply_patch(&t, "{\"manual\":0}", &critical, err,
                                     sizeof(err)));
    assert(!(t.flags & FABRIC_TARGET_FLAG_MANUAL) && critical);

    /* Setpoints and numeric clamps. */
    assert(fabric_target_apply_patch(&t, "{\"temp_c_x100\":-5000}", &critical,
                                     err, sizeof(err)));
    assert(t.temp_c_x100 == FABRIC_TEMP_MIN_X100 && !critical);
    assert(fabric_target_apply_patch(&t, "{\"rh_x100\":20000}", &critical, err,
                                     sizeof(err)));
    assert(t.rh_x100 == FABRIC_RH_MAX_X100);
    assert(fabric_target_apply_patch(&t, "{\"co2\":900,\"lux\":450,"
                                     "\"soil_pct\":65}", &critical, err,
                                     sizeof(err)));
    assert(t.co2_ppm == 900 && t.lux == 450 && t.soil_pct == 65);

    /* Partial PWM array keeps the remaining channels. */
    assert(fabric_target_apply_patch(&t, "{\"pwm\":[10,20]}", &critical, err,
                                     sizeof(err)));
    assert(t.pwm[0] == 10 && t.pwm[1] == 20);
    assert(t.pwm[2] == 0);

    assert(fabric_target_apply_patch(&t, "{\"relays\":255}", &critical, err,
                                     sizeof(err)));
    assert(t.relays == 0x0F);

    /* Malformed payload. */
    assert(!fabric_target_apply_patch(&t, "{\"power\":", &critical, err,
                                      sizeof(err)));
    assert(!fabric_target_apply_patch(NULL, "{}", NULL, NULL, 0));
    assert(!fabric_target_apply_patch(&t, NULL, NULL, NULL, 0));
}

static void test_json_writer(void)
{
    char buf[256];
    fabric_jw_t w;
    fabric_jw_init(&w, buf, sizeof(buf));
    fabric_jw_char(&w, '{');
    fabric_jw_key(&w, "name");
    fabric_jw_str(&w, "Климат \"A\"\n");
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "n");
    fabric_jw_u32(&w, 12345);
    fabric_jw_char(&w, ',');
    fabric_jw_key(&w, "ok");
    fabric_jw_bool(&w, true);
    fabric_jw_char(&w, '}');
    fabric_jw_finish(&w);

    assert(strstr(buf, "\"name\":\"Климат \\\"A\\\"\\n\"") != NULL);
    assert(strstr(buf, "\"n\":12345") != NULL);
    assert(strstr(buf, "\"ok\":true") != NULL);

    /* Overflow must be flagged, never crash. */
    char small[8];
    fabric_jw_init(&w, small, sizeof(small));
    fabric_jw_raw(&w, "0123456789abcdef");
    fabric_jw_finish(&w);
    assert(!w.ok);
    assert(small[sizeof(small) - 1] == '\0');
}

static void test_json_reader(void)
{
    const char *json =
        "{ \"power\": 1, \"loop_mask\": 31, \"co2\": 800,"
        " \"pwm\": [1000, 250, 0, 999], \"note\": \"x, \\\"y\\\" }\","
        " \"nested\": {\"power\": 0, \"deep\": [1,2,{\"a\":3}]},"
        " \"name\": \"Климат\", \"neg\": -42, \"on\": true, \"off\": false,"
        " \"lux\": 450 }";

    uint32_t u = 0;
    int32_t i = 0;
    bool b = false;
    char s[64];
    uint16_t arr[8];
    size_t n = 0;

    assert(fabric_json_get_u32(json, "power", &u) && u == 1);
    assert(fabric_json_get_u32(json, "loop_mask", &u) && u == 31);
    assert(fabric_json_get_u32(json, "co2", &u) && u == 800);
    assert(fabric_json_get_u32(json, "lux", &u) && u == 450);
    assert(fabric_json_get_i32(json, "neg", &i) && i == -42);
    assert(fabric_json_get_bool(json, "on", &b) && b);
    assert(fabric_json_get_bool(json, "off", &b) && !b);
    assert(fabric_json_get_str(json, "name", s, sizeof(s)) &&
           strcmp(s, "Климат") == 0);
    assert(fabric_json_get_str(json, "note", s, sizeof(s)) &&
           strcmp(s, "x, \"y\" }") == 0);

    assert(fabric_json_get_u16_array(json, "pwm", arr, 8, &n));
    assert(n == 4);
    assert(arr[0] == 1000 && arr[1] == 250 && arr[2] == 0 && arr[3] == 999);

    assert(fabric_json_get_u32(json, "deep", &u) == false);
    assert(fabric_json_get_u32(json, "missing", &u) == false);
    assert(fabric_json_get_u32("[]", "a", &u) == false);
    assert(fabric_json_get_u32("", "a", &u) == false);

    assert(!fabric_json_get_u16_array(json, "name", arr, 8, &n));
    assert(!fabric_json_get_str(json, "power", s, sizeof(s)));
}

int main(void)
{
    test_crc();
    test_msg();
    test_target();
    test_target_patch();
    test_json_writer();
    test_json_reader();
    printf("common tests: OK (sizeof msg=%zu, target=%zu, telemetry=%zu)\n",
           sizeof(fabric_msg_t), sizeof(fabric_target_t),
           sizeof(fabric_telemetry_t));
    return 0;
}
