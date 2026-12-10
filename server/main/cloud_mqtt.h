#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void cloud_mqtt_init(void);

/* Re-creates the MQTT client from the current configuration. */
void cloud_mqtt_reload(void);

#ifdef __cplusplus
}
#endif
