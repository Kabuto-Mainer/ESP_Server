#pragma once
/* Minimal ESP-IDF stubs for the host-side UI renderer. */
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERROR_CHECK(x)                                                     \
    do {                                                                       \
        esp_err_t err__ = (x);                                                 \
        if (err__ != ESP_OK) {                                                 \
            abort();                                                           \
        }                                                                      \
    } while (0)
