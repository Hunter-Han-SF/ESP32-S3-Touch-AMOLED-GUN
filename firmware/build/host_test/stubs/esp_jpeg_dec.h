/* Host stub for esp_jpeg_dec.h (espressif__esp_new_jpeg): a deterministic
 * decoder over the synthetic atlas payloads. */
#pragma once
#include <stdint.h>

typedef enum {
    JPEG_ERR_OK = 0,
    JPEG_ERR_BAD_DATA,
    JPEG_ERR_UNSUPPORT_STD,
    JPEG_ERR_MEM,
} jpeg_error_t;

typedef enum {
    JPEG_PIXEL_FORMAT_RGB888 = 1,
    JPEG_PIXEL_FORMAT_RGB565,
} jpeg_pixel_format_t;

typedef struct {
    jpeg_pixel_format_t output_type;
    int rotate;
} jpeg_dec_config_t;

#define DEFAULT_JPEG_DEC_CONFIG() ((jpeg_dec_config_t){ \
    .output_type = JPEG_PIXEL_FORMAT_RGB888, .rotate = 0 })

typedef struct jpeg_dec_handle *jpeg_dec_handle_t;

typedef struct {
    uint8_t *inbuf;
    int inbuf_len;
    uint8_t *outbuf;
    int out_size;
} jpeg_dec_io_t;

typedef struct {
    int width;
    int height;
} jpeg_dec_header_info_t;

jpeg_error_t jpeg_dec_open(const jpeg_dec_config_t *config, jpeg_dec_handle_t *handle);
jpeg_error_t jpeg_dec_parse_header(jpeg_dec_handle_t handle, jpeg_dec_io_t *io,
                                   jpeg_dec_header_info_t *info);
jpeg_error_t jpeg_dec_get_outbuf_len(jpeg_dec_handle_t handle, int *len);
jpeg_error_t jpeg_dec_process(jpeg_dec_handle_t handle, jpeg_dec_io_t *io);
void jpeg_dec_close(jpeg_dec_handle_t handle);

/* Test knobs: delay one decode (ms) and count all decodes. */
extern volatile int jpeg_stub_delay_next_ms;
extern volatile long jpeg_stub_decode_count;
extern const char *jpeg_stub_last_fail;
