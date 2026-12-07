/* Host stub for FreeRTOS.h: pthreads + POSIX semaphores. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;

#define pdTRUE     1
#define pdFALSE    0
#define pdPASS     1
#define pdFAIL     0
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define tskIDLE_PRIORITY 0

/* IDF's remaining-ticks timeout helper. */
typedef struct { int64_t start_us; } TimeOut_t;
void vTaskSetTimeOutState(TimeOut_t *timeout);
BaseType_t xTaskCheckForTimeOut(TimeOut_t *timeout, TickType_t *remaining);
