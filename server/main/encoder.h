#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ENC_EVENT_NONE = 0,
    ENC_EVENT_CW,
    ENC_EVENT_CCW,
    ENC_EVENT_CLICK,
    ENC_EVENT_LONG,
} enc_event_t;

void encoder_init(void);

/* Call at ~50 Hz; returns at most one event. */
enc_event_t encoder_poll(void);

#ifdef __cplusplus
}
#endif
