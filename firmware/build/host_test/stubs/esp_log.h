/* Host stub for esp_log.h: plain stderr logging, mirrored to a ring the test
 * can assert on. */
#pragma once
#include <stdio.h>

void host_log_emit(char level, const char *tag, const char *format, ...);

#define ESP_LOGE(tag, ...) host_log_emit('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) host_log_emit('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_log_emit('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) host_log_emit('D', tag, __VA_ARGS__)
