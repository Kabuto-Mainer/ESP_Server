#include "climate.h"

#include <string.h>

#include "ctrl_store.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "climate";

#define TEMP_LOOP_MIN_PWM 100

typedef struct {
    uint32_t now;
    bool heating;
    bool cooling;
    uint32_t mode_since;
    uint32_t aio_until;
    bool hum_on;
    uint32_t hum_off_until;
    bool pump_on;
    uint32_t pump_on_since;
    uint32_t pump_soak_until;
    uint16_t light_pwm;
    uint32_t light_at;
    bool co2_vent;
    bool rh_vent;
    uint16_t latched_faults;
    climate_sample_t last;
} climate_state_t;

static climate_state_t s;

static int32_t round_x100(float value)
{
    return (int32_t)(value * 100.0f + (value >= 0.0f ? 0.5f : -0.5f));
}

static uint16_t clamp_pwm(int32_t value)
{
    if (value < 0) {
        return 0;
    }
    if (value > FABRIC_LEVEL_MAX) {
        return FABRIC_LEVEL_MAX;
    }
    return (uint16_t)value;
}

void climate_reset(void)
{
    memset(&s, 0, sizeof(s));
}

void climate_init(void)
{
    climate_reset();
}

static void set_fault(climate_out_t *out, uint16_t fault)
{
    out->faults |= fault;
}

void climate_step(const fabric_target_t *target, const climate_sample_t *sample,
                  uint32_t dt_ms, climate_out_t *out)
{
    if (target == NULL || sample == NULL || out == NULL) {
        return;
    }

    s.now += dt_ms;
    s.last = *sample;

    memset(out, 0, sizeof(*out));
    out->faults = s.latched_faults;

    if (!target->power) {
        s.heating = false;
        s.cooling = false;
        s.hum_on = false;
        s.pump_on = false;
        s.co2_vent = false;
        s.rh_vent = false;
        s.light_pwm = 0;
        out->status = FABRIC_STATUS_MANUAL;
        return;
    }

    ctrl_settings_t cfg = ctrl_settings_get();
    const uint32_t water_ml = sample->water_g;
    const bool tank_low =
        sample->scale_ok && water_ml < cfg.tank_low_ml;

    /* --- health and safety ------------------------------------------------ */
    if (sample->sht_ok) {
        out->status |= FABRIC_SENSOR_SHT;
    } else {
        set_fault(out, FABRIC_FAULT_SHT);
    }
    if (sample->light_ok) {
        out->status |= FABRIC_SENSOR_LIGHT;
    } else {
        set_fault(out, FABRIC_FAULT_LIGHT);
    }
    if (sample->co2_ok) {
        out->status |= FABRIC_SENSOR_CO2;
    } else {
        set_fault(out, FABRIC_FAULT_CO2);
    }
    if (sample->soil_ok) {
        out->status |= FABRIC_SENSOR_SOIL;
    } else {
        set_fault(out, FABRIC_FAULT_SOIL);
    }
    if (sample->scale_ok) {
        out->status |= FABRIC_SENSOR_SCALE;
    } else {
        set_fault(out, FABRIC_FAULT_SCALE);
    }
    if (tank_low) {
        set_fault(out, FABRIC_FAULT_TANK_LOW);
    }

    const bool overtemp =
        sample->sht_ok && round_x100(sample->temp_c) > CONFIG_CTRL_OVERTEMP_X100;
    if (overtemp) {
        set_fault(out, FABRIC_FAULT_OVERTEMP);
        s.latched_faults |= FABRIC_FAULT_OVERTEMP;
    }

    const bool manual = (target->flags & FABRIC_TARGET_FLAG_MANUAL) != 0;
    if (manual) {
        memcpy(out->pwm, target->pwm, sizeof(out->pwm));
        out->relays = (uint8_t)(target->relays & 0x0F);
        if (overtemp) {
            out->pwm[FABRIC_ACT_HEATER] = 0;
            out->pwm[FABRIC_ACT_PELTIER] = FABRIC_LEVEL_MAX;
            out->pwm[FABRIC_ACT_AIO_FAN] = FABRIC_LEVEL_MAX;
            out->relays |= 1u << FABRIC_RELAY_AIO_PUMP;
        } else if (!sample->sht_ok) {
            out->pwm[FABRIC_ACT_HEATER] = 0;
            out->pwm[FABRIC_ACT_PELTIER] = 0;
        }
        if (tank_low || !sample->scale_ok) {
            out->relays &= (uint8_t)~(1u << FABRIC_RELAY_HUMIDIFIER);
            out->relays &= (uint8_t)~(1u << FABRIC_RELAY_WATER_PUMP);
        }
        out->status |= FABRIC_STATUS_MANUAL;
        if (out->faults != 0) {
            out->status |= FABRIC_STATUS_SAFETY;
        }
        return;
    }

    uint16_t pwm[FABRIC_PWM_CHANNELS] = {0};
    uint8_t relays = 0;

    /* --- temperature ------------------------------------------------------ */
    if ((target->loop_mask & FABRIC_LOOP_TEMP) && sample->sht_ok &&
        !overtemp) {
        const int32_t error =
            (int32_t)target->temp_c_x100 - round_x100(sample->temp_c);
        const int32_t deadband = CONFIG_CTRL_TEMP_DEADBAND_X100;
        bool want_heat = error > deadband;
        bool want_cool = error < -deadband;

        if (want_heat && !s.heating) {
            if (s.cooling &&
                s.now - s.mode_since < CONFIG_CTRL_PELTIER_REST_MS) {
                want_heat = false;
            } else {
                s.heating = true;
                s.cooling = false;
                s.mode_since = s.now;
            }
        }
        if (want_cool && !s.cooling) {
            if (s.heating &&
                s.now - s.mode_since < CONFIG_CTRL_PELTIER_REST_MS) {
                want_cool = false;
            } else {
                s.cooling = true;
                s.heating = false;
                s.mode_since = s.now;
            }
        }
        if (!want_heat && !want_cool) {
            s.heating = false;
            s.cooling = false;
        }

        if (s.heating && want_heat) {
            int32_t level = error * CONFIG_CTRL_TEMP_KP_MILLI / 1000;
            if (level < TEMP_LOOP_MIN_PWM) {
                level = TEMP_LOOP_MIN_PWM;
            }
            pwm[FABRIC_ACT_HEATER] = clamp_pwm(level);
            pwm[FABRIC_ACT_WORK_FAN] = 600;
        }
        if (s.cooling && want_cool) {
            int32_t level = -error * CONFIG_CTRL_TEMP_KP_MILLI / 1000;
            if (level < TEMP_LOOP_MIN_PWM) {
                level = TEMP_LOOP_MIN_PWM;
            }
            pwm[FABRIC_ACT_PELTIER] = clamp_pwm(level);
            pwm[FABRIC_ACT_WORK_FAN] = 600;
            pwm[FABRIC_ACT_AIO_FAN] = FABRIC_LEVEL_MAX;
            relays |= 1u << FABRIC_RELAY_AIO_PUMP;
            s.aio_until = s.now + 60000;
        }
    } else {
        s.heating = false;
        s.cooling = false;
    }

    if (overtemp) {
        pwm[FABRIC_ACT_HEATER] = 0;
        pwm[FABRIC_ACT_PELTIER] = FABRIC_LEVEL_MAX;
        pwm[FABRIC_ACT_AIO_FAN] = FABRIC_LEVEL_MAX;
        pwm[FABRIC_ACT_WORK_FAN] = 600;
        relays |= 1u << FABRIC_RELAY_AIO_PUMP;
        s.aio_until = s.now + 60000;
        s.heating = false;
        s.cooling = true;
    }

    /* Peltier hot side keeps running for a minute after cooling stops. */
    if (s.now < s.aio_until) {
        pwm[FABRIC_ACT_AIO_FAN] = FABRIC_LEVEL_MAX;
        relays |= 1u << FABRIC_RELAY_AIO_PUMP;
    }

    /* --- humidity --------------------------------------------------------- */
    if ((target->loop_mask & FABRIC_LOOP_RH) && sample->sht_ok &&
        sample->scale_ok && !tank_low) {
        const int32_t rh = round_x100(sample->rh);
        const int32_t goal = target->rh_x100;
        const int32_t db = CONFIG_CTRL_RH_DEADBAND_X100;

        if (rh > goal + 2 * db) {
            s.rh_vent = true;
        } else if (rh < goal + db) {
            s.rh_vent = false;
        }

        if (!s.hum_on && rh < goal - db && !s.rh_vent && !s.co2_vent &&
            s.now >= s.hum_off_until) {
            s.hum_on = true;
        }
        if (s.hum_on && (rh >= goal || s.rh_vent || s.co2_vent)) {
            s.hum_on = false;
            s.hum_off_until = s.now + 30000;
        }
    } else {
        s.hum_on = false;
        s.rh_vent = false;
    }

    /* --- CO2 and ventilation --------------------------------------------- */
    if ((target->loop_mask & FABRIC_LOOP_CO2) && sample->co2_ok) {
        const int32_t db = CONFIG_CTRL_CO2_DEADBAND_PPM;
        if ((int32_t)sample->co2_ppm > (int32_t)target->co2_ppm + db) {
            s.co2_vent = true;
        } else if ((int32_t)sample->co2_ppm <
                   (int32_t)target->co2_ppm - db) {
            s.co2_vent = false;
        }
    } else {
        s.co2_vent = false;
    }

    bool vent = s.co2_vent || s.rh_vent;
    if (vent) {
        /* Do not cool the box through RH ventilation while it is already
         * below the temperature setpoint; CO2 still wins. */
        const bool too_cold =
            sample->sht_ok &&
            round_x100(sample->temp_c) < target->temp_c_x100 - 100;
        if (!sample->sht_ok || (too_cold && !s.co2_vent)) {
            vent = false;
        }
    }
    if (vent) {
        relays |= 1u << FABRIC_RELAY_VALVES;
        pwm[FABRIC_ACT_FLOW_FAN] = FABRIC_LEVEL_MAX;
        s.hum_on = false;
    }

    if (s.hum_on) {
        relays |= 1u << FABRIC_RELAY_HUMIDIFIER;
    }

    /* --- light ------------------------------------------------------------ */
    if ((target->loop_mask & FABRIC_LOOP_LIGHT) && sample->light_ok &&
        target->lux > 0) {
        if (s.now - s.light_at >= CONFIG_CTRL_LIGHT_PERIOD_MS) {
            s.light_at = s.now;
            const int32_t error =
                (int32_t)target->lux - (int32_t)(sample->lux + 0.5f);
            if (error > 20) {
                s.light_pwm = (uint16_t)(s.light_pwm + CONFIG_CTRL_LIGHT_STEP);
            } else if (error < -20) {
                s.light_pwm =
                    (s.light_pwm > CONFIG_CTRL_LIGHT_STEP)
                        ? (uint16_t)(s.light_pwm - CONFIG_CTRL_LIGHT_STEP)
                        : 0;
            }
            if (s.light_pwm > FABRIC_LEVEL_MAX) {
                s.light_pwm = FABRIC_LEVEL_MAX;
            }
        }
        pwm[FABRIC_ACT_LIGHT] = s.light_pwm;
    } else {
        s.light_pwm = 0;
    }

    /* --- soil / irrigation ------------------------------------------------ */
    if ((target->loop_mask & FABRIC_LOOP_SOIL) && sample->soil_ok &&
        sample->scale_ok && !tank_low && target->soil_pct > 0) {
        if (!s.pump_on && sample->soil_pct + 2 < target->soil_pct &&
            s.now >= s.pump_soak_until) {
            s.pump_on = true;
            s.pump_on_since = s.now;
        }
        if (s.pump_on) {
            const bool reached = sample->soil_pct >= target->soil_pct;
            const bool timeout =
                s.now - s.pump_on_since >= CONFIG_CTRL_PUMP_MAX_MS;
            if (reached || timeout) {
                s.pump_on = false;
                s.pump_soak_until = s.now + CONFIG_CTRL_PUMP_SOAK_MS;
                if (timeout && !reached) {
                    set_fault(out, FABRIC_FAULT_PUMP_TIMEOUT);
                    s.latched_faults |= FABRIC_FAULT_PUMP_TIMEOUT;
                }
            }
        }
    } else {
        s.pump_on = false;
    }
    if (s.pump_on) {
        relays |= 1u << FABRIC_RELAY_WATER_PUMP;
    }

    /* --- air mixing ------------------------------------------------------- */
    if (pwm[FABRIC_ACT_HEATER] || pwm[FABRIC_ACT_PELTIER] ||
        pwm[FABRIC_ACT_LIGHT] || pwm[FABRIC_ACT_FLOW_FAN] || s.hum_on) {
        pwm[FABRIC_ACT_MIX_FAN] = 400;
    } else {
        pwm[FABRIC_ACT_MIX_FAN] = 200;
    }

    memcpy(out->pwm, pwm, sizeof(out->pwm));
    out->relays = relays;

    if (out->faults != 0) {
        out->status |= FABRIC_STATUS_SAFETY;
    }
}

void climate_handle_command(const fabric_command_t *cmd)
{
    if (cmd == NULL) {
        return;
    }
    ctrl_settings_t cfg = ctrl_settings_get();
    switch (cmd->cmd) {
    case FABRIC_CMD_TARE:
        ctrl_settings_set_scale(s.last.scale_raw,
                                cfg.scale_counts_per_g_milli);
        ESP_LOGI(TAG, "tare: offset=%ld", (long)s.last.scale_raw);
        break;
    case FABRIC_CMD_SCALE_REF: {
        const int32_t grams = cmd->value;
        const int32_t counts = s.last.scale_raw - cfg.scale_offset;
        if (grams > 0 && counts > 0) {
            const int32_t factor = (int32_t)((int64_t)counts * 1000 / grams);
            ctrl_settings_set_scale(cfg.scale_offset, factor);
            ESP_LOGI(TAG, "scale calibration: %ld counts for %ld g -> %ld/1000",
                     (long)counts, (long)grams, (long)factor);
        }
        break;
    }
    case FABRIC_CMD_SOIL_DRY:
        ctrl_settings_set_soil(s.last.soil_raw, cfg.soil_wet_raw);
        ESP_LOGI(TAG, "soil dry point: raw=%u", s.last.soil_raw);
        break;
    case FABRIC_CMD_SOIL_WET:
        ctrl_settings_set_soil(cfg.soil_dry_raw, s.last.soil_raw);
        ESP_LOGI(TAG, "soil wet point: raw=%u", s.last.soil_raw);
        break;
    case FABRIC_CMD_CLEAR_FAULTS:
        s.latched_faults = 0;
        ESP_LOGI(TAG, "faults cleared");
        break;
    case FABRIC_CMD_SET_TANK: {
        const uint32_t ml = (uint32_t)cmd->value;
        ctrl_settings_set_tank(ml, cfg.tank_low_ml);
        ESP_LOGI(TAG, "tank capacity: %lu ml", (unsigned long)ml);
        break;
    }
    default:
        break;
    }
}
