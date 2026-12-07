/* Host stub for esp_heap_caps.h: plain malloc with PSRAM accounting. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define MALLOC_CAP_SPIRAM  1u
#define MALLOC_CAP_8BIT    2u
#define MALLOC_CAP_INTERNAL 4u

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void *heap_caps_aligned_alloc(size_t align, size_t size, uint32_t caps);
void *heap_caps_aligned_calloc(size_t align, size_t n, size_t size, uint32_t caps);
void heap_caps_free(void *p);
size_t heap_caps_get_free_size(uint32_t caps);

/* Test-visible accounting of live MALLOC_CAP_SPIRAM bytes. */
extern size_t host_psram_bytes;
extern size_t host_psram_peak;
