#include "display_capture.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "board_display.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "exhibit_atlas.h"
#include "exhibit_state.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui_app.h"
#include "zlib.h"

static void send_screen(const uint8_t *pixels, size_t size)
{
    static const char hex[] = "0123456789abcdef";
    enum { CHUNK = 256 };
    uLongf encoded_size = compressBound(size);
    uint8_t *encoded = heap_caps_malloc(encoded_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!encoded || compress2(encoded, &encoded_size, pixels, size, Z_BEST_SPEED) != Z_OK) {
        heap_caps_free(encoded);
        puts("SNAP ERROR compression failed");
        return;
    }
    char line[32 + 2 * CHUNK];
    int n = snprintf(line, sizeof(line), "\nZFRAME %u %u %lu %08" PRIx32 "\n",
                     BSP_LCD_H_RES, BSP_LCD_V_RES, (unsigned long)encoded_size, esp_rom_crc32_le(0, pixels, size));
    write(STDOUT_FILENO, line, n);
    for (size_t offset = 0; offset < encoded_size; offset += CHUNK) {
        size_t len = encoded_size - offset < CHUNK ? encoded_size - offset : CHUNK;
        n = snprintf(line, sizeof(line), "PART %zu ", offset);
        for (size_t i = 0; i < len; i++) {
            uint8_t b = encoded[offset + i];
            line[n++] = hex[b >> 4];
            line[n++] = hex[b & 15];
        }
        line[n++] = '\n';
        /* One VFS write per record keeps other tasks' log lines between records. */
        if (write(STDOUT_FILENO, line, n) != n) break;
        if ((offset / CHUNK) % 16 == 15) vTaskDelay(1);
    }
    const char end[] = "END FRAME\n";
    write(STDOUT_FILENO, end, sizeof(end) - 1);
    heap_caps_free(encoded);
}

typedef enum { REQUEST_SCREEN = 0, REQUEST_VIEW, REQUEST_FRAME, REQUEST_FIRE, REQUEST_FIRE_FREE,
               REQUEST_TOGGLE, REQUEST_DIAL, REQUEST_DIAL_FREE } request_kind_t;

typedef struct {
    request_kind_t kind;
    int model, pitch, yaw, picker; /* SNAP model pitch yaw surface; TOGG model exploded */
    int frame_kind, step, variant;  /* SNAPF model kind pitch yaw step variant */
    int rounds, age;                /* FIRE model rounds age; FIREF[C] model rounds */
    int drag;                       /* DIAL model steps drag_q8; DIALF px ticks direction */
    bool cold;                      /* FIREFC/TOGGC: act before this model's frames are cached */
} capture_request_t;

static bool parse(const char *line, capture_request_t *r)
{
    char extra;
    *r = (capture_request_t){.kind = REQUEST_SCREEN};
    if (strcmp(line, "SNAP") == 0) return true;
    if (strncmp(line, "SNAP ", 5) == 0) {
        r->kind = REQUEST_VIEW;
        return sscanf(line, "SNAP %d %d %d %d %c", &r->model, &r->pitch, &r->yaw, &r->picker, &extra) == 4 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->pitch >= -90 && r->pitch <= 90 &&
               r->yaw >= -180 && r->yaw <= 180 && r->picker >= 0 && r->picker <= 2;
    }
    if (strncmp(line, "SNAPF ", 6) == 0) {
        r->kind = REQUEST_FRAME;
        return sscanf(line, "SNAPF %d %d %d %d %d %d %c", &r->model, &r->frame_kind, &r->pitch, &r->yaw,
                      &r->step, &r->variant, &extra) == 6 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->frame_kind >= 0 && r->frame_kind < ATLAS_KIND_COUNT &&
               r->pitch >= -ATLAS_PICKER_PITCH && r->pitch <= ATLAS_PICKER_PITCH && r->yaw >= -180 && r->yaw <= 180 &&
               r->step >= 0 && r->step <= 255 && r->variant >= 0 && r->variant <= 255;
    }
    if (strncmp(line, "FIRE ", 5) == 0) {
        r->kind = REQUEST_FIRE;
        return sscanf(line, "FIRE %d %d %d %c", &r->model, &r->rounds, &r->age, &extra) == 3 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->rounds >= 0 && r->rounds <= EXHIBIT_MAX_BALANCE &&
               r->age >= 0 && r->age < ATLAS_SHOT_END_MS;
    }
    if (strncmp(line, "TOGG ", 5) == 0 || strncmp(line, "TOGGC ", 6) == 0) {
        r->kind = REQUEST_TOGGLE;
        r->cold = line[4] == 'C';
        return sscanf(line + (r->cold ? 6 : 5), "%d %d %c", &r->model, &r->picker, &extra) == 2 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->picker >= 0 && r->picker <= 1;
    }
    if (strncmp(line, "DIALF ", 6) == 0) {
        r->kind = REQUEST_DIAL_FREE;
        /* DIALF model px ticks direction [strokes] */
        r->variant = 1;
        int fields = sscanf(line, "DIALF %d %d %d %d %d %c", &r->model, &r->drag, &r->step, &r->age,
                            &r->variant, &extra);
        return (fields == 4 || fields == 5) &&
               r->model >= 0 && r->model < MODEL_COUNT && r->drag >= 1 && r->drag <= 60 &&
               r->step >= 1 && r->step <= 200 && (r->age == -1 || r->age == 1) && r->variant >= 1 && r->variant <= 4;
    }
    if (strncmp(line, "DIAL ", 5) == 0) {
        r->kind = REQUEST_DIAL;
        return sscanf(line, "DIAL %d %d %d %c", &r->model, &r->step, &r->drag, &extra) == 3 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->step >= -128 && r->step <= 127 &&
               r->drag >= -256 && r->drag <= 256;
    }
    if (strncmp(line, "FIREF ", 6) == 0 || strncmp(line, "FIREFC ", 7) == 0) {
        r->kind = REQUEST_FIRE_FREE;
        r->cold = line[5] == 'C';
        return sscanf(line + (r->cold ? 7 : 6), "%d %d %c", &r->model, &r->rounds, &extra) == 2 &&
               r->model >= 0 && r->model < MODEL_COUNT && r->rounds > 0 && r->rounds <= EXHIBIT_MAX_BALANCE;
    }
    return false;
}

static void capture(const capture_request_t *request)
{
    size_t size = BSP_LCD_H_RES * BSP_LCD_V_RES * sizeof(uint16_t);
    uint8_t *frame = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame) {
        puts("SNAP ERROR insufficient display memory");
        return;
    }
    esp_err_t err = ESP_OK;
    bool held = request->kind != REQUEST_SCREEN && request->kind != REQUEST_DIAL_FREE;
    bool read = request->kind != REQUEST_FIRE_FREE && request->kind != REQUEST_TOGGLE &&
                request->kind != REQUEST_DIAL_FREE;
    if (request->kind == REQUEST_VIEW &&
        !ui_app_debug_show(request->model, request->pitch, request->yaw, request->picker)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (request->kind == REQUEST_FRAME &&
               !ui_app_debug_frame(request->model, request->frame_kind, request->pitch, request->yaw,
                                   request->step, request->variant)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (request->kind == REQUEST_FIRE &&
               !ui_app_debug_fire(request->model, request->rounds, request->age)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (request->kind == REQUEST_FIRE_FREE) {
        /* The effect plays at its natural pace; the trace lines go to this port. */
        if (!ui_app_debug_arm_shot(request->model, request->rounds)) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            if (!request->cold) vTaskDelay(pdMS_TO_TICKS(900));
            if (!ui_app_debug_fire_now()) err = ESP_ERR_INVALID_STATE;
            vTaskDelay(pdMS_TO_TICKS(1200));
        }
    } else if (request->kind == REQUEST_TOGGLE) {
        /* The spread transition plays at its natural pace; the trace goes to
         * this port. Warm: let the hero's prefetch finish first, like a held
         * model. Cold (TOGGC): toggle while those frames are still loading. */
        if (!ui_app_debug_arm_toggle(request->model, request->picker)) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            if (!request->cold) vTaskDelay(pdMS_TO_TICKS(900));
            if (!ui_app_debug_toggle_now()) err = ESP_ERR_INVALID_STATE;
            vTaskDelay(pdMS_TO_TICKS(1500));
        }
    } else if (request->kind == REQUEST_DIAL) {
        if (!ui_app_debug_dial(request->model, request->step, request->drag)) err = ESP_ERR_INVALID_STATE;
    } else if (request->kind == REQUEST_DIAL_FREE) {
        /* The drag plays at its natural pace; the trace lines go to this port.
         * The stage settles again before release so the end of the trace is read. */
        if (!ui_app_debug_dial_free(request->model, request->drag, request->step, request->age, request->variant)) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            vTaskDelay(pdMS_TO_TICKS(400));
        }
    }
    if (err == ESP_OK && read) err = board_display_capture(frame, size);
    if (held) ui_app_debug_release();
    if (err != ESP_OK) printf("SNAP ERROR %s\n", esp_err_to_name(err));
    else if (read) send_screen(frame, size);
    else if (request->kind == REQUEST_TOGGLE) puts("TOGG done");
    else if (request->kind == REQUEST_DIAL_FREE) puts("DIALF done");
    else puts("FIREF done");
    heap_caps_free(frame);
}

static void listen_for_capture(void *arg)
{
    (void)arg;
    char input[48], line[48];
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        ssize_t count = read(STDIN_FILENO, input, sizeof(input));
        for (ssize_t i = 0; i < count; i++) {
            if (input[i] == '\n' || input[i] == '\r') {
                line[used] = 0;
                capture_request_t request;
                /* SNAP, SNAPF, FIRE, FIREF, TOGG and DIAL requests hold a view until it has been read. */
                if (!overflow && (strncmp(line, "SNAP", 4) == 0 || strncmp(line, "FIRE", 4) == 0 ||
                                  strncmp(line, "TOGG", 4) == 0 || strncmp(line, "DIAL", 4) == 0)) {
                    if (parse(line, &request)) capture(&request);
                    else puts("SNAP ERROR invalid request");
                }
                used = 0;
                overflow = false;
            } else if (used + 1 < sizeof(line)) {
                line[used++] = input[i];
            } else {
                overflow = true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void display_capture_start(void)
{
    if (xTaskCreate(listen_for_capture, "display_capture", 12288, NULL, 2, NULL) != pdPASS) {
        ESP_LOGW("display_capture", "USB screen capture unavailable");
    }
}
