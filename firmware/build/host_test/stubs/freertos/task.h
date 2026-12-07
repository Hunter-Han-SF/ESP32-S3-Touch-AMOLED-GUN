/* Host stub for task.h: a pthread per task with a notify semaphore. */
#pragma once
#include "FreeRTOS.h"

typedef struct host_task *TaskHandle_t;

BaseType_t xTaskCreate(void (*entry)(void *), const char *name, int stack_words,
                       void *arg, UBaseType_t priority, TaskHandle_t *handle);
void vTaskDelete(TaskHandle_t handle);   /* NULL deletes the calling task */
void xTaskNotifyGive(TaskHandle_t handle);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks_ms);
