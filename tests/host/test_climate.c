/* Host-side tests for the climate control loop (no hardware). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "climate.h"
#include "ctrl_store.h"
#include "fabric_proto.h"
#include "sdkconfig.h"

/* --- settings stubs ----------------------------------------------------- */

static ctrl_settings_t s_cfg = {
    .magic = 0x43424C31u,
    .scale_offset = 0,
    .scale_counts_per_g_milli = 1000,
    .soil_dry_raw = 2600,
    .soil_wet_raw = 1100,
    .tank_capacity_ml = 5000,
    .tank_low_ml = 500,
};

ctrl_settings_t ctrl_settings_get(void)
{
    return s_cfg;
}

void ctrl_settings_set_scale(int32_t offset, int32_t factor)
{
    s_cfg.scale_offset = offset;
    s_cfg.scale_counts_per_g_milli = factor;
}

void ctrl_settings_set_soil(uint16_t dry, uint16_t wet)
{
    s_cfg.soil_dry_raw = dry;
    s_cfg.soil_wet_raw = wet;
}

void ctrl_settings_set_tank(uint32_t capacity, uint32_t low)
{
    s_cfg.tank_capacity_ml = capacity;
    s_cfg.tank_low_ml = low;
}

/* --- helpers ------------------------------------------------------------ */

static fabric_target_t target(void)
{
    fabric_target_t t;
    memset(&t, 0, sizeof(t));
    t.revision = 1;
    t.temp_c_x100 = 2400;
    t.rh_x100 = 6000;
    t.co2_ppm = 800;
    t.lux = 300;
    t.soil_pct = 50;
    t.loop_mask = FABRIC_LOOP_ALL;
    t.power = 1;
    return t;
}

static climate_sample_t sample(void)
{
    climate_sample_t s;
    memset(&s, 0, sizeof(s));
    s.valid = true;
    s.temp_c = 24.0f;
    s.rh = 60.0f;
    s.co2_ppm = 700;
    s.tvoc_ppb = 100;
    s.lux = 300.0f;
    s.soil_raw = 1800;
    s.soil_pct = 50;
    s.water_g = 3000;
    s.scale_raw = 3000;
    s.sht_ok = true;
    s.light_ok = true;
    s.co2_ok = true;
    s.soil_ok = true;
    s.scale_ok = true;
    return s;
}

static climate_out_t step(const fabric_target_t *t, const climate_sample_t *s,
                          uint32_t ms)
{
    climate_out_t out;
    climate_step(t, s, ms, &out);
    return out;
}

static void test_temperature(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.temp_c = 20.0f;

    climate_out_t out = step(&t, &s, 100);
    assert(out.pwm[FABRIC_ACT_HEATER] > 0);
    assert(out.pwm[FABRIC_ACT_PELTIER] == 0);
    assert(out.pwm[FABRIC_ACT_WORK_FAN] > 0);

    climate_reset();
    s.temp_c = 28.0f;
    out = step(&t, &s, 100);
    assert(out.pwm[FABRIC_ACT_PELTIER] > 0);
    assert(out.pwm[FABRIC_ACT_HEATER] == 0);
    assert(out.pwm[FABRIC_ACT_AIO_FAN] == FABRIC_LEVEL_MAX);
    assert(out.relays & (1u << FABRIC_RELAY_AIO_PUMP));

    /* In the deadband both outputs stay off. */
    climate_reset();
    s.temp_c = 24.0f;
    out = step(&t, &s, 100);
    assert(out.pwm[FABRIC_ACT_HEATER] == 0);
    assert(out.pwm[FABRIC_ACT_PELTIER] == 0);
}

static void test_overtemp(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.temp_c = 45.0f;

    climate_out_t out = step(&t, &s, 100);
    assert(out.faults & FABRIC_FAULT_OVERTEMP);
    assert(out.status & FABRIC_STATUS_SAFETY);
    assert(out.pwm[FABRIC_ACT_HEATER] == 0);
    assert(out.pwm[FABRIC_ACT_PELTIER] == FABRIC_LEVEL_MAX);
    assert(out.pwm[FABRIC_ACT_AIO_FAN] == FABRIC_LEVEL_MAX);

    /* The safety fault is latched until cleared. */
    s.temp_c = 24.0f;
    out = step(&t, &s, 100);
    assert(out.faults & FABRIC_FAULT_OVERTEMP);

    fabric_command_t cmd = {.cmd = FABRIC_CMD_CLEAR_FAULTS};
    climate_handle_command(&cmd);
    out = step(&t, &s, 100);
    assert((out.faults & FABRIC_FAULT_OVERTEMP) == 0);
}

static void test_humidity_and_ventilation(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.rh = 40.0f;

    climate_out_t out = step(&t, &s, 100);
    assert(out.relays & (1u << FABRIC_RELAY_HUMIDIFIER));
    assert(!(out.relays & (1u << FABRIC_RELAY_VALVES)));

    /* Too humid: ventilation opens valves and the flow fan. */
    climate_reset();
    s.rh = 76.0f;
    s.temp_c = 25.0f;
    out = step(&t, &s, 100);
    assert(out.relays & (1u << FABRIC_RELAY_VALVES));
    assert(out.pwm[FABRIC_ACT_FLOW_FAN] == FABRIC_LEVEL_MAX);
    assert(!(out.relays & (1u << FABRIC_RELAY_HUMIDIFIER)));

    /* CO2 above target also vents. */
    climate_reset();
    s = sample();
    s.co2_ppm = 1500;
    s.rh = 60.0f;
    out = step(&t, &s, 100);
    assert(out.relays & (1u << FABRIC_RELAY_VALVES));
    assert(out.pwm[FABRIC_ACT_FLOW_FAN] == FABRIC_LEVEL_MAX);
}

static void test_light(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.lux = 100.0f;

    climate_out_t out = step(&t, &s, 100);
    assert(out.pwm[FABRIC_ACT_LIGHT] == 0);
    for (int i = 0; i < 10; i++) {
        out = step(&t, &s, 100);
    }
    assert(out.pwm[FABRIC_ACT_LIGHT] > 0);
    assert(out.pwm[FABRIC_ACT_LIGHT] <= FABRIC_LEVEL_MAX);

    /* Zero setpoint turns the lamp off. */
    t.lux = 0;
    out = step(&t, &s, 100);
    assert(out.pwm[FABRIC_ACT_LIGHT] == 0);
}

static void test_soil_and_tank(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.soil_pct = 30;

    climate_out_t out = step(&t, &s, 100);
    assert(out.relays & (1u << FABRIC_RELAY_WATER_PUMP));

    /* Low tank inhibits the pump and the humidifier. */
    climate_reset();
    s = sample();
    s.soil_pct = 30;
    s.rh = 40.0f;
    s.water_g = 100;
    out = step(&t, &s, 100);
    assert(out.faults & FABRIC_FAULT_TANK_LOW);
    assert(!(out.relays & (1u << FABRIC_RELAY_WATER_PUMP)));
    assert(!(out.relays & (1u << FABRIC_RELAY_HUMIDIFIER)));
}

static void test_sensor_failure(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.sht_ok = false;
    s.valid = false;

    climate_out_t out = step(&t, &s, 100);
    assert(out.faults & FABRIC_FAULT_SHT);
    assert(out.pwm[FABRIC_ACT_HEATER] == 0);
    assert(out.pwm[FABRIC_ACT_PELTIER] == 0);
    assert(!(out.status & FABRIC_SENSOR_SHT));

    /* A failed scale blocks water consumers. */
    climate_reset();
    s = sample();
    s.scale_ok = false;
    out = step(&t, &s, 100);
    assert(out.faults & FABRIC_FAULT_SCALE);
    assert(!(out.relays & (1u << FABRIC_RELAY_WATER_PUMP)));
    assert(!(out.relays & (1u << FABRIC_RELAY_HUMIDIFIER)));
}

static void test_manual(void)
{
    climate_reset();
    fabric_target_t t = target();
    t.flags = FABRIC_TARGET_FLAG_MANUAL;
    t.pwm[FABRIC_ACT_HEATER] = 700;
    t.pwm[FABRIC_ACT_LIGHT] = 900;
    t.relays = (1u << FABRIC_RELAY_WATER_PUMP) | (1u << FABRIC_RELAY_VALVES);

    climate_sample_t s = sample();
    climate_out_t out = step(&t, &s, 100);
    assert(out.status & FABRIC_STATUS_MANUAL);
    assert(out.pwm[FABRIC_ACT_HEATER] == 700);
    assert(out.pwm[FABRIC_ACT_LIGHT] == 900);
    assert(out.relays & (1u << FABRIC_RELAY_WATER_PUMP));

    /* Safety still wins: low tank disables water consumers. */
    s.water_g = 100;
    out = step(&t, &s, 100);
    assert(!(out.relays & (1u << FABRIC_RELAY_WATER_PUMP)));
    assert(!(out.relays & (1u << FABRIC_RELAY_HUMIDIFIER)));
}

static void test_commands(void)
{
    climate_reset();
    fabric_target_t t = target();
    climate_sample_t s = sample();
    s.scale_raw = 1000;
    step(&t, &s, 100);

    fabric_command_t cmd = {.cmd = FABRIC_CMD_TARE};
    climate_handle_command(&cmd);
    assert(s_cfg.scale_offset == 1000);

    s.scale_raw = 2000;
    step(&t, &s, 100);
    cmd.cmd = FABRIC_CMD_SCALE_REF;
    cmd.value = 500;
    climate_handle_command(&cmd);
    assert(s_cfg.scale_counts_per_g_milli == 2000);

    s.soil_raw = 2400;
    step(&t, &s, 100);
    cmd.cmd = FABRIC_CMD_SOIL_DRY;
    climate_handle_command(&cmd);
    assert(s_cfg.soil_dry_raw == 2400);

    s.soil_raw = 900;
    step(&t, &s, 100);
    cmd.cmd = FABRIC_CMD_SOIL_WET;
    climate_handle_command(&cmd);
    assert(s_cfg.soil_wet_raw == 900);

    cmd.cmd = FABRIC_CMD_SET_TANK;
    cmd.value = 7500;
    climate_handle_command(&cmd);
    assert(s_cfg.tank_capacity_ml == 7500);
}

int main(void)
{
    test_temperature();
    test_overtemp();
    test_humidity_and_ventilation();
    test_light();
    test_soil_and_tank();
    test_sensor_failure();
    test_manual();
    test_commands();
    printf("climate tests: OK\n");
    return 0;
}
