/* Host implementations of the ESP-IDF pieces renderer3d.c uses. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* ------------------------------------------------------------------ */
/* Heap                                                                */
/* ------------------------------------------------------------------ */

size_t host_psram_bytes;
size_t host_psram_peak;
long host_notify_count;   /* xTaskNotifyGive calls, test-visible */

typedef struct {
    size_t size;
    uint32_t caps;
    uint8_t pad[24];   /* keeps the returned pointer 16-byte aligned */
} host_block_t;

static void account_alloc(size_t size, uint32_t caps)
{
    if (caps & MALLOC_CAP_SPIRAM) {
        host_psram_bytes += size;
        if (host_psram_bytes > host_psram_peak) host_psram_peak = host_psram_bytes;
    }
}

static void *host_alloc(size_t size, size_t align, uint32_t caps)
{
    (void)align;   /* a 32-byte header keeps any glibc pointer 16-byte aligned */
    host_block_t *b = calloc(1, size + sizeof(host_block_t));
    if (!b) return NULL;
    b->size = size;
    b->caps = caps;
    account_alloc(size, caps);
    return (void *)((uintptr_t)b + sizeof(host_block_t));
}

static void host_free(void *p)
{
    if (!p) return;
    host_block_t *b = (host_block_t *)((uintptr_t)p - sizeof(host_block_t));
    if (b->caps & MALLOC_CAP_SPIRAM) host_psram_bytes -= b->size;
    free(b);
}

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    void *p = host_alloc(n * size, 16, caps);
    if (p) memset(p, 0, n * size);
    return p;
}

void *heap_caps_aligned_alloc(size_t align, size_t size, uint32_t caps)
{
    return host_alloc(size, align, caps);
}

void *heap_caps_aligned_calloc(size_t align, size_t n, size_t size, uint32_t caps)
{
    void *p = host_alloc(n * size, align, caps);
    if (p) memset(p, 0, n * size);
    return p;
}

void heap_caps_free(void *p)
{
    host_free(p);
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    (void)caps;
    return (size_t)64 << 20;
}

/* ------------------------------------------------------------------ */
/* Log                                                                 */
/* ------------------------------------------------------------------ */

#define HOST_LOG_RING 64
static char host_log_ring[HOST_LOG_RING][256];
static int host_log_head;

void host_log_emit(char level, const char *tag, const char *format, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, format);
    vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    fprintf(stderr, "[%c] %s: %s\n", level, tag, line);
    snprintf(host_log_ring[host_log_head], sizeof(host_log_ring[host_log_head]), "%s", line);
    host_log_head = (host_log_head + 1) % HOST_LOG_RING;
}

int host_log_contains(const char *needle)
{
    for (int i = 0; i < HOST_LOG_RING; ++i) {
        if (strstr(host_log_ring[i], needle)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* CRC32 (IEEE, reflected, like esp_rom_crc32_le)                      */
/* ------------------------------------------------------------------ */

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, size_t len)
{
    static uint32_t table[256];
    static int ready;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = 1;
    }
    crc ^= 0xffffffffu;
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ buf[i]) & 0xff] ^ (crc >> 8);
    return crc ^ 0xffffffffu;
}

/* ------------------------------------------------------------------ */
/* Timer                                                               */
/* ------------------------------------------------------------------ */

int64_t esp_timer_get_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* ------------------------------------------------------------------ */
/* Semaphores                                                          */
/* ------------------------------------------------------------------ */

enum host_sem_kind { HOST_MUTEX, HOST_BINARY };

struct host_semaphore {
    enum host_sem_kind kind;
    pthread_mutex_t mutex;
    sem_t sem;
};

/* sem_timedwait wants an absolute CLOCK_REALTIME deadline. */
static void abs_deadline(TickType_t ticks, struct timespec *ts)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += (time_t)(ticks / 1000);
    ts->tv_nsec += (long)(ticks % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    struct host_semaphore *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = HOST_MUTEX;
    pthread_mutex_init(&s->mutex, NULL);
    return s;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    struct host_semaphore *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = HOST_BINARY;
    sem_init(&s->sem, 0, 0);
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t handle, TickType_t ticks)
{
    struct host_semaphore *s = handle;
    if (s->kind == HOST_MUTEX) {
        pthread_mutex_lock(&s->mutex);
        return pdTRUE;
    }
    if (ticks == portMAX_DELAY) {
        while (sem_wait(&s->sem) == -1 && errno == EINTR) {}
        return pdTRUE;
    }
    struct timespec ts;
    abs_deadline(ticks, &ts);
    return sem_timedwait(&s->sem, &ts) == 0 ? pdTRUE : pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t handle)
{
    struct host_semaphore *s = handle;
    if (s->kind == HOST_MUTEX) {
        pthread_mutex_unlock(&s->mutex);
        return pdTRUE;
    }
    int value = 0;
    sem_getvalue(&s->sem, &value);
    if (value > 4) return pdTRUE;   /* keep the binary-ish semaphore bounded */
    return sem_post(&s->sem) == 0 ? pdTRUE : pdFALSE;
}

void vSemaphoreDelete(SemaphoreHandle_t handle)
{
    struct host_semaphore *s = handle;
    if (!s) return;
    if (s->kind == HOST_MUTEX) pthread_mutex_destroy(&s->mutex);
    else sem_destroy(&s->sem);
    free(s);
}

/* ------------------------------------------------------------------ */
/* Tasks                                                               */
/* ------------------------------------------------------------------ */

struct host_task {
    pthread_t thread;
    sem_t notify;
    void (*entry)(void *);
    void *arg;
    const char *name;
};

static _Thread_local struct host_task *host_current_task;

static void *host_trampoline(void *arg)
{
    struct host_task *t = arg;
    host_current_task = t;
    t->entry(t->arg);
    return NULL;
}

BaseType_t xTaskCreate(void (*entry)(void *), const char *name, int stack_words,
                       void *arg, UBaseType_t priority, TaskHandle_t *handle)
{
    (void)stack_words;
    (void)priority;
    struct host_task *t = calloc(1, sizeof(*t));
    if (!t) return pdFAIL;
    t->entry = entry;
    t->arg = arg;
    t->name = name;
    sem_init(&t->notify, 0, 0);
    if (pthread_create(&t->thread, NULL, host_trampoline, t) != 0) {
        free(t);
        return pdFAIL;
    }
    *handle = t;
    return pdPASS;
}

void vTaskDelete(TaskHandle_t handle)
{
    if (handle == NULL) pthread_exit(NULL);
    /* renderer3d only self-deletes; external delete is not needed on host. */
}

void xTaskNotifyGive(TaskHandle_t handle)
{
    ++host_notify_count;
    sem_post(&handle->notify);
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks)
{
    (void)clear_on_exit;
    struct host_task *t = host_current_task;
    if (!t) return 0;
    if (ticks == portMAX_DELAY) {
        while (sem_wait(&t->notify) == -1 && errno == EINTR) {}
        return 1;
    }
    struct timespec ts;
    abs_deadline(ticks, &ts);
    return sem_timedwait(&t->notify, &ts) == 0 ? 1 : 0;
}

void host_join_task(TaskHandle_t handle)
{
    pthread_join(handle->thread, NULL);
}

/* ------------------------------------------------------------------ */
/* Timeouts                                                            */
/* ------------------------------------------------------------------ */

void vTaskSetTimeOutState(TimeOut_t *timeout)
{
    timeout->start_us = esp_timer_get_time();
}

BaseType_t xTaskCheckForTimeOut(TimeOut_t *timeout, TickType_t *remaining)
{
    int64_t elapsed_ms = (esp_timer_get_time() - timeout->start_us) / 1000;
    if ((int64_t)*remaining <= elapsed_ms) {
        *remaining = 0;
        return pdTRUE;
    }
    *remaining -= (TickType_t)elapsed_ms;
    return pdFALSE;
}
