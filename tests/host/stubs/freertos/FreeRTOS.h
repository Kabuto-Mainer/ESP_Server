#pragma once
#include <assert.h>
#include <stdint.h>

#define portMAX_DELAY 0xFFFFFFFFu
#define configASSERT(x) assert(x)
#define pdMS_TO_TICKS(x) (x)
#define pdTRUE 1
#define pdFALSE 0

typedef void *SemaphoreHandle_t;
typedef uint32_t TickType_t;
