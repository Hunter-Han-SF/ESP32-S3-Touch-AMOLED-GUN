/* Host JPEG decoder stub: deterministic pixels from the payload, with
 * testable delays. Pixel(i) of a payload with CRC c and w*h pixels:
 *   h = c * 2654435761 + i * 97        (uint32 wrapping)
 *   r = h >> 3, g = h >> 11, b = h >> 19   (each taken mod 256)
 * The test replicates this to build expected frames. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "esp_jpeg_dec.h"
#include "esp_rom_crc.h"

volatile int jpeg_stub_delay_next_ms;
volatile long jpeg_stub_decode_count;
const char *jpeg_stub_last_fail;

struct jpeg_dec_handle {
    jpeg_dec_config_t config;
    int width, height;
};

/* jpeg_dec_handle_t is a pointer to this struct on the host. */

static void nano_sleep(int ms)
{
    if (ms <= 0) return;
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/* Minimal SOF0 scan (mirrors the renderer's jpeg_dims walk). */
static int parse_sof(const uint8_t *p, int size, int *width, int *height)
{
    *width = *height = 0;
    if (size < 4 || p[0] != 0xff || p[1] != 0xd8) return 0;
    int pos = 2;
    while (pos < size && p[pos] == 0xff) {
        do { ++pos; } while (pos < size && p[pos] == 0xff);
        if (size - pos < 3) return 0;
        uint8_t marker = p[pos++];
        int length = (p[pos] << 8) | p[pos + 1];
        if (marker == 0xc0) {
            if (length < 8) return 0;
            *height = (p[pos + 3] << 8) | p[pos + 4];
            *width = (p[pos + 5] << 8) | p[pos + 6];
            return 1;
        }
        pos += length;
    }
    return 0;
}

jpeg_error_t jpeg_dec_open(const jpeg_dec_config_t *config, jpeg_dec_handle_t *handle)
{
    struct jpeg_dec_handle *h = calloc(1, sizeof(*h));
    if (!h) return JPEG_ERR_MEM;
    h->config = *config;
    *handle = h;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_dec_parse_header(jpeg_dec_handle_t handle, jpeg_dec_io_t *io,
                                   jpeg_dec_header_info_t *info)
{
    nano_sleep(jpeg_stub_delay_next_ms);
    jpeg_stub_delay_next_ms = 0;
    if (!parse_sof(io->inbuf, io->inbuf_len, &handle->width, &handle->height)) {
        jpeg_stub_last_fail = "parse_sof";
        return JPEG_ERR_UNSUPPORT_STD;
    }
    info->width = handle->width;
    info->height = handle->height;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_dec_get_outbuf_len(jpeg_dec_handle_t handle, int *len)
{
    *len = handle->width * handle->height * 3;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_dec_process(jpeg_dec_handle_t handle, jpeg_dec_io_t *io)
{
    int pixels = handle->width * handle->height;
    int need = pixels * 3;
    if (handle->config.output_type != JPEG_PIXEL_FORMAT_RGB888) {
        jpeg_stub_last_fail = "config";
        return JPEG_ERR_UNSUPPORT_STD;
    }
    if (!io->outbuf) {
        jpeg_stub_last_fail = "outbuf";
        return JPEG_ERR_BAD_DATA;
    }
    uint32_t crc = esp_rom_crc32_le(0, io->inbuf, (size_t)io->inbuf_len);
    uint8_t *out = io->outbuf;
    for (int i = 0; i < pixels; ++i) {
        uint32_t h = crc * 2654435761u + (uint32_t)i * 97u;
        *out++ = (uint8_t)(h >> 3);
        *out++ = (uint8_t)(h >> 11);
        *out++ = (uint8_t)(h >> 19);
    }
    io->out_size = need;
    ++jpeg_stub_decode_count;
    if (getenv("JPEG_STUB_TRACE")) {
        fprintf(stderr, "DECODE %ld ptr=%p len=%d %dx%d\n", jpeg_stub_decode_count, (const void *)io->inbuf,
                io->inbuf_len, handle->width, handle->height);
    }
    return JPEG_ERR_OK;
}

void jpeg_dec_close(jpeg_dec_handle_t handle)
{
    free(handle);
}
