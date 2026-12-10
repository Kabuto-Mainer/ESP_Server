#include "actuators.h"

#include "pca9685.h"
#include "pcf8574.h"

void actuators_init(void)
{
    pca9685_init();
    pcf8574_init();
    actuators_off();
}

void actuators_apply(const climate_out_t *out)
{
    if (out == NULL) {
        actuators_off();
        return;
    }
    pca9685_set_all(out->pwm);
    pcf8574_set(out->relays);
}

void actuators_off(void)
{
    pca9685_off();
    pcf8574_set(0);
}
