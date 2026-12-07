#include "renderer3d.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "exhibit_atlas.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#ifdef RENDERER3D_HOST_TEST
/* The host test links these pointers against a loaded atlas file. */
extern const uint8_t *atlas_start;
extern const uint8_t *atlas_end;
extern const char *jpeg_stub_last_fail;
#else
extern const uint8_t atlas_start[] asm("_binary_exterior_views_bin_start");
extern const uint8_t atlas_end[] asm("_binary_exterior_views_bin_end");
#endif
#if defined(__has_include)
#if __has_include("exterior_atlas_manifest.h")
#include "exterior_atlas_manifest.h"
#endif
#endif

static const char *TAG = "exterior";

enum {
    NONE = -1,
    VAT2_HEADER_BYTES = 12,
    VAT2_RECORD_BYTES = 20,
    MAX_RECORDS = 8192,
    FRAME_BYTES = RENDER_W * RENDER_H * (int)sizeof(uint16_t),
    RGB_BYTES = RENDER_W * RENDER_H * 3,
    STICKY_SHOT_FULLS = ATLAS_SHOT_FULL_STEPS,                  /* 5: SHOT steps 0..4 */
    STICKY_LAST_FULLS = 2,                                      /* SHOT_LAST steps 2..3 */
    STICKY_SLIDES = ATLAS_SLIDE_LEVELS,                         /* SLIDE steps 1..3 */
    STICKY_FULLS = STICKY_SHOT_FULLS + STICKY_LAST_FULLS + STICKY_SLIDES,
    STICKY_SHOT_CROPS = ATLAS_SHOT_STEPS - ATLAS_SHOT_FULL_STEPS,   /* SHOT crops 5..11 */
    STICKY_LAST_CROPS = ATLAS_SHOT_STEPS - ATLAS_SHOT_FULL_STEPS,   /* SHOT_LAST crops 5..11 */
    STICKY_CROPS = STICKY_SHOT_CROPS + STICKY_LAST_CROPS,
    /* One chamber of turned-cylinder crops for the current pose. */
    DIAL_FIRST = STICKY_FULLS + STICKY_CROPS,
    STICKY_DIAL = ATLAS_DIAL_STEPS - 1,
    STICKY_ALL = DIAL_FIRST + STICKY_DIAL,
    MIN_LRU_SLOTS = 3,
    MAX_LRU_SLOTS = 8,
    TIMELINE_MAX = 12,
    NEIGHBOUR_MAX = 6,
    STICKY_FLASHES = 3,           /* SHOT 0, SHOT 2 and the slide-back LAST 2 */
    /* want base + crop, timeline, the flash stickies, the dial, neighbours */
    ORDER_MAX = 2 + TIMELINE_MAX + STICKY_FLASHES + STICKY_DIAL + NEIGHBOUR_MAX,
    CHECK_IDLE_MS = 125,
    IMMEDIATE_WAIT_MS = 400,
    SHOT_DECODE_MS = 60,        /* one uncached full-frame decode plus a UI tick */
    SHOT_LOOKAHEAD_MS = 200,    /* queue shot steps this far beyond the decode time */
    CHECK_TIME_LIMIT_US = 250000,
    PSRAM_BUDGET = 7000000,
};

/* Web float thresholds (state.ts / scene.ts). */
static const float slide_limit_f = 0.88f;
static const float spread_row_min = 0.125f;
static const float spread_xview_min = 0.875f;
static const float slide_show_min = 0.08f;
static const float sway_half_min = 0.25f;
static const float sway_full_min = 0.75f;
static const float lerp_snap = 0.001f;

typedef struct { float x, y, z; } direction_t;

/* One VAT2 record. The JPEG payload lives in flash-mapped rodata. */
typedef struct {
    const uint8_t *jpeg;
    direction_t direction;
    int next;                 /* next record of the same (model, kind), NONE ends */
    int32_t length;
    int16_t yaw;
    uint16_t crop_w, crop_h;
    int crop_x, crop_y;       /* unsigned bytes in the file; keep the full range */
    int8_t pitch;
    uint8_t model, kind, step, variant;
    bool crop, bad;
} record_t;

/* A decoded frame. Sticky slots are dedicated (SHOT/SHOT_LAST fulls, SLIDE, the
 * shot crops and the turned-cylinder crops); the rest form the general LRU pool. */
typedef struct {
    uint16_t *pixels;
    int record;
    uint32_t stamp;
    uint32_t decode_us, convert_us;
    bool pinned;
} slot_t;

/* Startup self-check entries, decoded between interactive requests. */
typedef struct {
    uint8_t kind, step, variant;
    int pitch, yaw;
    uint8_t model;
} check_item_t;

struct renderer3d {
    /* Atlas index, immutable after create except for the bad flags. */
    record_t *records;
    uint32_t record_count;
    int head[MODEL_COUNT][ATLAS_KIND_COUNT];
    uint32_t fulls, crops;
    int max_crop_bytes, dial_crop_bytes;
    uint8_t required_total, required_found;

    /* Memory. */
    uint16_t *fb;                    /* Stable LVGL image, written only by the UI. */
    uint8_t *rgb;                    /* PSRAM scratch, used only by the decoder worker. */
    uint16_t level5[256], level6[256];
    slot_t *lru;
    int lru_n;
    slot_t sticky_full[STICKY_FULLS];
    slot_t sticky_crop[STICKY_CROPS];
    slot_t sticky_dial[STICKY_DIAL];
    int sticky_desired[STICKY_ALL];  /* record per sticky slot for the current model/pose */

    /* Worker plumbing. */
    SemaphoreHandle_t lock, ready, stopped;
    TaskHandle_t worker;
    bool stopping;
    bool trace;                     /* log every presented frame change */
    int want_base, want_crop;        /* tier 1 */
    int timeline[TIMELINE_MAX];      /* tier 2 */
    int timeline_n;
    int neighbours[NEIGHBOUR_MAX];   /* tier 5 */
    int neighbours_n;
    uint32_t stamp;

    /* Startup self-check. */
    check_item_t checks[40];
    int check_count, check_idx, check_passed;
    bool run_checks;

    /* UI-owned presentation state. Cached decoder output always stays pristine. */
    int held;                        /* debug hold record (full frame) */
    int held_crop;                   /* debug hold crop, NONE for full frames */
    float spread, slide, sway;
    float cylinder;                  /* drum pose in chambers: steps plus the drag */
    bool shot_active;
    bool shot_locked;             /* the running take ends with the slide locked back */
    float spread_target;          /* 1 while exploded: the spread lerp moves towards it */
    bool allow_stale;             /* an immediate draw waits for exactly what it wants */
    bool seen_interactive;           /* mode observed by the most recent draw */
    uint8_t shot_model;
    uint32_t shot_start_ms;
    int wanted_base, wanted_crop;
    int presented_base, presented_crop;
    bool presented_black, first_presented;
};

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return read_le16(p) | ((uint32_t)read_le16(p + 2) << 16);
}

static float clamp01(float v)
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static int clamp_int(int v, int low, int high)
{
    return v < low ? low : (v > high ? high : v);
}

/* An atlas record describes the observation BEFORE ExhibitScene inverts it.
 * The positive-Z camera ray for Euler(pitch, yaw, 0, 'YXZ') is yaw-periodic. */
static direction_t recorded_direction(int pitch, int yaw)
{
    const float radians = 0.017453292519943295f;
    float p = pitch * radians, y = (yaw % 360) * radians;
    float horizontal = (pitch == 90 || pitch == -90) ? 0.0f : cosf(p);
    return (direction_t){horizontal * sinf(y), -sinf(p), horizontal * cosf(y)};
}

static direction_t camera_direction(quat_t q)
{
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, ww = q.w * q.w;
    float norm = xx + yy + zz + ww;
    if (!(norm > 1e-12f) || !isfinite(norm)) return (direction_t){0, 0, 1};
    return (direction_t){
        2.0f * (q.x * q.z + q.w * q.y) / norm,
        2.0f * (q.y * q.z - q.w * q.x) / norm,
        (ww + zz - xx - yy) / norm,
    };
}

static float dot(direction_t a, direction_t b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static float clampf(float v, float low, float high)
{
    return v < low ? low : (v > high ? high : v);
}

/* Identity while selecting; the orbit clamps interactively, but keep the frame
 * choice inside the row/full pose range even if a caller hands us more. */
static direction_t pose_direction(quat_t q, bool selecting, bool exploded)
{
    const float radians = 0.017453292519943295f;
    if (selecting) return (direction_t){0, 0, 1};
    direction_t d = camera_direction(q);
    if (exploded) return d;
    float py = asinf(clampf(-d.y, -1.0f, 1.0f));   /* atlas pitch convention: y = -sin(pitch) */
    float yw = atan2f(d.x, d.z);
    float pitch_limit = 10.0f * radians, yaw_limit = 18.0f * radians;
    py = clampf(py, -pitch_limit, pitch_limit);
    yw = clampf(yw, -yaw_limit, yaw_limit);
    float horizontal = cosf(py);
    return (direction_t){horizontal * sinf(yw), -sinf(py), horizontal * cosf(yw)};
}

/* Verify SOF0 before passing data to the baseline decoder. Skip APP, DQT and
 * other length-delimited segments, including any embedded thumbnail JPEG.
 * Also reports the coded dimensions so the atlas can be validated eagerly. */
static bool jpeg_dims(const uint8_t *p, size_t size, int *width, int *height)
{
    *width = *height = 0;
    if (size < 4 || p[0] != 0xff || p[1] != 0xd8 ||
        p[size - 2] != 0xff || p[size - 1] != 0xd9) return false;
    size_t pos = 2;
    while (pos < size && p[pos] == 0xff) {
        do { ++pos; } while (pos < size && p[pos] == 0xff);
        if (size - pos < 3) return false;
        uint8_t marker = p[pos++];
        size_t length = ((size_t)p[pos] << 8) | p[pos + 1];
        if (length < 2 || length > size - pos) return false;
        if (marker == 0xc0) {
            if (length < 8 || p[pos + 2] != 8) return false;
            *height = (p[pos + 3] << 8) | p[pos + 4];
            *width = (p[pos + 5] << 8) | p[pos + 6];
            return true;
        }
        if (marker == 0xda || marker == 0xd9 || (marker >= 0xc1 && marker <= 0xcf &&
            marker != 0xc4 && marker != 0xcc)) return false;
        pos += length;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Atlas indexing                                                      */
/* ------------------------------------------------------------------ */

static int find_view_index(const renderer3d_t *r, uint8_t model, uint8_t kind, int pitch, int yaw)
{
    for (int i = r->head[model][kind]; i != NONE; i = r->records[i].next) {
        const record_t *v = &r->records[i];
        if (v->pitch == pitch && v->yaw == yaw) return i;
    }
    return NONE;
}

/* Same pose for one kind would make the picks ambiguous; stepped kinds may
 * repeat a pose across steps, so those also compare step and variant. */
static bool pose_taken(const renderer3d_t *r, uint8_t model, uint8_t kind, int pitch, int yaw,
                       uint8_t step, uint8_t variant)
{
    bool stepped = kind != ATLAS_VIEW && kind != ATLAS_PICKER && kind != ATLAS_XVIEW;
    for (int i = r->head[model][kind]; i != NONE; i = r->records[i].next) {
        const record_t *v = &r->records[i];
        if (v->pitch != pitch || v->yaw != yaw) continue;
        if (!stepped || (v->step == step && v->variant == variant)) return true;
    }
    return false;
}

/* Nearest record of (model, kind, step, variant) by camera ray dot product.
 * max_abs_pitch bounds the pose family: 0 keeps the row poses, 10 adds the
 * full poses, 90 means any pose. Falls back to any pose when the bounded set
 * is empty so a sparser atlas still renders. */
static int find_record(const renderer3d_t *r, uint8_t model, uint8_t kind, uint8_t step,
                       uint8_t variant, direction_t direction, int max_abs_pitch)
{
    bool stepped = kind != ATLAS_VIEW && kind != ATLAS_PICKER && kind != ATLAS_XVIEW;
    int best = NONE;
    float score = -2.0f;
    for (int pass = 0; pass < 2 && best == NONE; ++pass) {
        if (pass == 1 && max_abs_pitch >= 90) break;
        int bound = pass == 0 ? max_abs_pitch : 90;
        for (int i = r->head[model][kind]; i != NONE; i = r->records[i].next) {
            const record_t *v = &r->records[i];
            if (v->bad || abs(v->pitch) > bound) continue;
            if (stepped && (v->step != step || v->variant != variant)) continue;
            float candidate = dot(v->direction, direction);
            if (candidate > score) { best = i; score = candidate; }
        }
    }
    return best;
}

static int find_hero(const renderer3d_t *r, uint8_t model, uint8_t kind)
{
    return find_view_index(r, model, kind, 0, 0);
}

/* Required coverage per model: the records the priorities and the startup
 * checks depend on. Magazine models drive SWAP/SLIDE/SWAY/SHOT_LAST; the
 * revolver drives SLOTS and needs only SHOT. */
static uint8_t style_of(uint8_t model)
{
    return exhibit_models[model].style;
}

static void require(renderer3d_t *r, bool present, const char *what, uint8_t model,
                    bool *missing_logged)
{
    r->required_total++;
    if (present) {
        r->required_found++;
    } else if (!*missing_logged) {
        ESP_LOGE(TAG, "VAT2 missing %s for model %u", what, model);
        *missing_logged = true;
    }
}

static bool index_atlas(renderer3d_t *r, const uint8_t *data, size_t size)
{
    if (size < VAT2_HEADER_BYTES || memcmp(data, ATLAS_MAGIC, 4) ||
        read_le16(data + 4) != RENDER_W || read_le16(data + 6) != RENDER_H) {
        ESP_LOGE(TAG, "invalid VAT2 header or image dimensions");
        return false;
    }
    uint32_t count = read_le32(data + 8);
    if (!count || count > MAX_RECORDS || count > (size - VAT2_HEADER_BYTES) / VAT2_RECORD_BYTES) {
        ESP_LOGE(TAG, "invalid VAT2 record count %" PRIu32, count);
        return false;
    }
    const size_t table_end = VAT2_HEADER_BYTES + count * VAT2_RECORD_BYTES;
    r->records = heap_caps_calloc(count, sizeof(record_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->records) return false;
    r->record_count = count;
    for (int m = 0; m < MODEL_COUNT; ++m) {
        for (int k = 0; k < ATLAS_KIND_COUNT; ++k) r->head[m][k] = NONE;
    }

    bool missing_logged = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *p = data + VAT2_HEADER_BYTES + i * VAT2_RECORD_BYTES;
        uint8_t model = p[0], kind = p[1];
        int8_t pitch = (int8_t)p[2];
        int16_t yaw = (int16_t)read_le16(p + 3);
        uint8_t step = p[5], variant = p[6];
        uint32_t offset = read_le32(p + 7), length = read_le32(p + 11);
        uint8_t cx = p[15], cy = p[16], cw = p[17], ch = p[18];
        if (model >= MODEL_COUNT || kind >= ATLAS_KIND_COUNT || offset < table_end ||
            offset > size || length < 4 || length > INT_MAX || length > size - offset) {
            ESP_LOGE(TAG, "invalid VAT2 record %" PRIu32, i);
            return false;
        }
        bool crop = cw != 0 || ch != 0;
        if (crop && (cw == 0 || ch == 0)) {
            ESP_LOGE(TAG, "half-cropped VAT2 record %" PRIu32, i);
            return false;
        }
        if ((int)cx + cw > RENDER_W || (int)cy + ch > RENDER_H) {
            ESP_LOGE(TAG, "VAT2 crop %" PRIu32 " leaves the frame", i);
            return false;
        }
        if (kind == ATLAS_PICKER && (pitch != ATLAS_PICKER_PITCH || yaw != 0)) {
            ESP_LOGE(TAG, "VAT2 picker record %" PRIu32 " off the selector pose", i);
            return false;
        }
        bool step_ok = true;
        switch (kind) {
        case ATLAS_SHOT: step_ok = step < ATLAS_SHOT_STEPS; break;
        case ATLAS_SHOT_LAST:
            step_ok = step >= ATLAS_SHOT_LAST_FIRST &&
                      step < ATLAS_SHOT_LAST_FIRST + ATLAS_SHOT_LAST_STEPS; break;
        case ATLAS_SWAP: step_ok = step < ATLAS_SWAP_STEPS && variant < 2; break;
        case ATLAS_SLOTS: step_ok = step < ATLAS_SLOTS_STEPS; break;
        case ATLAS_SLIDE: step_ok = step >= 1 && step <= ATLAS_SLIDE_LEVELS; break;
        case ATLAS_SWAY: step_ok = step < ATLAS_SWAY_STEPS; break;
        case ATLAS_SPREAD:
            step_ok = step >= 1 && step <= ATLAS_SPREAD_LEVELS; break;
        case ATLAS_DIAL:
            step_ok = crop && step >= 1 && step < ATLAS_DIAL_STEPS &&
                      style_of(model) == STYLE_REVOLVER; break;
        default: break;
        }
        if (!step_ok) {
            ESP_LOGE(TAG, "VAT2 record %" PRIu32 " out of range (kind=%u step=%u variant=%u)",
                     i, kind, step, variant);
            return false;
        }
        int width = 0, height = 0;
        if (!jpeg_dims(data + offset, length, &width, &height) ||
            width != (crop ? cw : RENDER_W) || height != (crop ? ch : RENDER_H)) {
            ESP_LOGE(TAG, "VAT2 record %" PRIu32 " is not a baseline JPEG of its size", i);
            return false;
        }
        if (pose_taken(r, model, kind, pitch, yaw, step, variant)) {
            ESP_LOGE(TAG, "duplicate VAT2 pose model=%u kind=%u pitch=%d yaw=%d step=%u variant=%u",
                     model, kind, pitch, yaw, step, variant);
            return false;
        }
        /* Prepend to the (model, kind) list; the table order is irrelevant. */
        record_t *v = &r->records[i];
        v->model = model;
        v->kind = kind;
        v->pitch = pitch;
        v->yaw = yaw;
        v->step = step;
        v->variant = variant;
        v->jpeg = data + offset;
        v->length = (int32_t)length;
        v->crop = crop;
        v->crop_x = cx;
        v->crop_y = cy;
        v->crop_w = cw;
        v->crop_h = ch;
        v->direction = recorded_direction(pitch, yaw);
        v->next = r->head[model][kind];
        r->head[model][kind] = (int)i;
        if (crop) {
            r->crops++;
            int bytes = (int)cw * (int)ch * (int)sizeof(uint16_t);
            if (bytes > r->max_crop_bytes) r->max_crop_bytes = bytes;
            if (kind == ATLAS_DIAL && bytes > r->dial_crop_bytes) r->dial_crop_bytes = bytes;
        } else {
            r->fulls++;
        }
    }

    /* Required records per model. */
    for (uint8_t m = 0; m < MODEL_COUNT; ++m) {
        bool magazine = style_of(m) == STYLE_MAGAZINE;
        require(r, find_hero(r, m, ATLAS_VIEW) != NONE, "ATLAS_VIEW hero", m, &missing_logged);
        require(r, find_view_index(r, m, ATLAS_PICKER, ATLAS_PICKER_PITCH, 0) != NONE,
                "ATLAS_PICKER", m, &missing_logged);
        require(r, find_hero(r, m, ATLAS_XVIEW) != NONE, "ATLAS_XVIEW hero", m, &missing_logged);
        for (uint8_t s = 0; s < ATLAS_SHOT_FULL_STEPS; ++s) {
            require(r, find_record(r, m, ATLAS_SHOT, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                    "ATLAS_SHOT full step", m, &missing_logged);
        }
        for (uint8_t s = ATLAS_SHOT_FULL_STEPS; s < ATLAS_SHOT_STEPS; ++s) {
            require(r, find_record(r, m, ATLAS_SHOT, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                    "ATLAS_SHOT crop step", m, &missing_logged);
        }
        for (uint8_t s = 1; s <= ATLAS_SPREAD_LEVELS; ++s) {
            require(r, find_record(r, m, ATLAS_SPREAD, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                    "ATLAS_SPREAD step", m, &missing_logged);
        }
        if (magazine) {
            for (uint8_t s = ATLAS_SHOT_LAST_FIRST;
                 s < ATLAS_SHOT_LAST_FIRST + ATLAS_SHOT_LAST_STEPS; ++s) {
                require(r, find_record(r, m, ATLAS_SHOT_LAST, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_SHOT_LAST step", m, &missing_logged);
            }
            /* The bake covers every step of the locked-back variant and keeps
             * the forward variant at the hero pose only. */
            for (uint8_t s = 0; s < ATLAS_SWAP_STEPS; ++s) {
                require(r, find_record(r, m, ATLAS_SWAP, s, 1, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_SWAP variant 1 step", m, &missing_logged);
            }
            require(r, find_record(r, m, ATLAS_SWAP, 0, 0, (direction_t){0, 0, 1}, 90) != NONE,
                    "ATLAS_SWAP variant 0", m, &missing_logged);
            for (uint8_t s = 1; s <= ATLAS_SLIDE_LEVELS; ++s) {
                require(r, find_record(r, m, ATLAS_SLIDE, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_SLIDE step", m, &missing_logged);
            }
            for (uint8_t s = 0; s < ATLAS_SWAY_STEPS; ++s) {
                require(r, find_record(r, m, ATLAS_SWAY, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_SWAY step", m, &missing_logged);
            }
        } else {
            for (uint8_t s = 0; s < ATLAS_SLOTS_STEPS; ++s) {
                require(r, find_record(r, m, ATLAS_SLOTS, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_SLOTS step", m, &missing_logged);
            }
            for (uint8_t s = 1; s < ATLAS_DIAL_STEPS; ++s) {
                require(r, find_record(r, m, ATLAS_DIAL, s, 0, (direction_t){0, 0, 1}, 90) != NONE,
                        "ATLAS_DIAL step", m, &missing_logged);
            }
        }
    }

    uint32_t expected_fulls = 0, expected_crops = 0;
    for (uint8_t m = 0; m < MODEL_COUNT; ++m) {
        bool magazine = style_of(m) == STYLE_MAGAZINE;
        expected_fulls += 3 + ATLAS_SHOT_FULL_STEPS + ATLAS_SPREAD_LEVELS +
                          (magazine ? 2 + 12 + 3 + 4 : ATLAS_SLOTS_STEPS);
        expected_crops += magazine
            ? (ATLAS_SHOT_STEPS - ATLAS_SHOT_FULL_STEPS) + (ATLAS_SHOT_LAST_STEPS - 2)
            : (ATLAS_SHOT_STEPS - ATLAS_SHOT_FULL_STEPS) + (ATLAS_DIAL_STEPS - 1);
    }
    if (r->fulls < expected_fulls || r->crops < expected_crops) {
        ESP_LOGE(TAG, "VAT2 too small: fulls=%" PRIu32 " crops=%" PRIu32, r->fulls, r->crops);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Decoding                                                            */
/* ------------------------------------------------------------------ */

static jpeg_error_t decode_record_pixels(const record_t *v)
{
    int coded_w = 0, coded_h = 0;
    if (!jpeg_dims(v->jpeg, (size_t)v->length, &coded_w, &coded_h)) return JPEG_ERR_UNSUPPORT_STD;
    int want_w = v->crop ? v->crop_w : RENDER_W;
    int want_h = v->crop ? v->crop_h : RENDER_H;
    if (coded_w != want_w || coded_h != want_h) return JPEG_ERR_BAD_DATA;
    return JPEG_ERR_OK;
}

/* The S3 stores the packed uint16_t in LVGL's native little-endian order.
 * A Bayer cell rounds each channel up in proportion to its remainder / 255.
 * Sampling all channels at the same phase keeps a neutral gradient neutral.
 * Crops dither at their absolute position so the pattern lines up with the
 * base frame. */
static void dither_row(const renderer3d_t *r, const uint8_t *rgb, uint16_t *out, int width,
                       int y_abs, int x_abs)
{
    static const uint8_t bayer[8][8] = {
        { 0, 48, 12, 60,  3, 51, 15, 63}, {32, 16, 44, 28, 35, 19, 47, 31},
        { 8, 56,  4, 52, 11, 59,  7, 55}, {40, 24, 36, 20, 43, 27, 39, 23},
        { 2, 50, 14, 62,  1, 49, 13, 61}, {34, 18, 46, 30, 33, 17, 45, 29},
        {10, 58,  6, 54,  9, 57,  5, 53}, {42, 26, 38, 22, 41, 25, 37, 21},
    };
    const uint8_t *rank = bayer[y_abs & 7];
    /* x_abs only phases the dither; the caller supplies the exact row start. */
    for (int x = 0; x < width; ++x) {
        unsigned bias = 254u - 4u * rank[(x_abs + x) & 7];
        unsigned red = (r->level5[*rgb++] + bias) >> 8;
        unsigned green = (r->level6[*rgb++] + bias) >> 8;
        unsigned blue = (r->level5[*rgb++] + bias) >> 8;
        out[x] = (uint16_t)((red << 11) | (green << 5) | blue);
    }
}

static void convert_frame(const renderer3d_t *r, uint16_t *dest)
{
    for (int y = 0; y < RENDER_H; ++y) {
        dither_row(r, r->rgb + (size_t)y * RENDER_W * 3, dest + (size_t)y * RENDER_W, RENDER_W, y, 0);
    }
}

static void convert_crop(const renderer3d_t *r, const record_t *v, uint16_t *dest)
{
    for (int y = 0; y < v->crop_h; ++y) {
        dither_row(r, r->rgb + (size_t)y * v->crop_w * 3, dest + (size_t)y * v->crop_w,
                   v->crop_w, v->crop_y + y, v->crop_x);
    }
}

/* Decode + dither into a slot (or just measure, when dest is NULL). */
static bool decode_record(renderer3d_t *r, const record_t *v, uint16_t *dest,
                          uint32_t *jpeg_us, uint32_t *convert_us)
{
    jpeg_error_t err = decode_record_pixels(v);
    if (err != JPEG_ERR_OK) return false;

    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB888;
    jpeg_dec_handle_t dec = NULL;
    err = jpeg_dec_open(&config, &dec);
    if (err != JPEG_ERR_OK) return false;

    /* esp_new_jpeg uses a mutable pointer type for its read-only input. */
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)v->jpeg, .inbuf_len = (int)v->length};
    jpeg_dec_header_info_t header = {0};
    int needed = 0;
    int64_t start = esp_timer_get_time();
    err = jpeg_dec_parse_header(dec, &io, &header);
    if (err == JPEG_ERR_OK && (header.width != (v->crop ? v->crop_w : RENDER_W) ||
                               header.height != (v->crop ? v->crop_h : RENDER_H)))
        err = JPEG_ERR_BAD_DATA;
    if (err == JPEG_ERR_OK) err = jpeg_dec_get_outbuf_len(dec, &needed);
    size_t expect = (size_t)(v->crop ? v->crop_w : RENDER_W) * (v->crop ? v->crop_h : RENDER_H) * 3;
    if (err == JPEG_ERR_OK && needed != (int)expect) err = JPEG_ERR_BAD_DATA;
    if (err == JPEG_ERR_OK) {
        io.outbuf = r->rgb;
        err = jpeg_dec_process(dec, &io);
        if (err == JPEG_ERR_OK && io.out_size != (int)expect) err = JPEG_ERR_BAD_DATA;
    }
    int64_t decoded_at = esp_timer_get_time();
    if (err == JPEG_ERR_OK && dest) {
        if (v->crop) convert_crop(r, v, dest);
        else convert_frame(r, dest);
    }
    *jpeg_us = (uint32_t)(decoded_at - start);
    *convert_us = (uint32_t)(esp_timer_get_time() - decoded_at);
    jpeg_dec_close(dec);
    return err == JPEG_ERR_OK;
}

/* Decode without caching, CRC the dithered RGB565 stream. Used by the startup
 * self-check so checks never evict presentation frames. */
static uint32_t measure_record(renderer3d_t *r, const record_t *v, uint32_t *jpeg_us,
                               uint32_t *convert_us, bool *varied)
{
    uint16_t line[RENDER_W];
    int width = v->crop ? v->crop_w : RENDER_W;
    int height = v->crop ? v->crop_h : RENDER_H;
    uint32_t crc = 0;
    *varied = false;
    if (!decode_record(r, v, NULL, jpeg_us, convert_us)) return 0;
    int64_t start = esp_timer_get_time();
    uint16_t first = 0;
    for (int y = 0; y < height; ++y) {
        dither_row(r, r->rgb + (size_t)y * width * 3, line, width,
                   v->crop ? v->crop_y + y : y, v->crop ? v->crop_x : 0);
        crc = esp_rom_crc32_le(crc, (const uint8_t *)line, (size_t)width * 2u);
        if (y == 0) first = line[0];
        else if (!*varied) *varied = line[width - 1] != first;
    }
    *convert_us += (uint32_t)(esp_timer_get_time() - start);
    return crc;
}

/* ------------------------------------------------------------------ */
/* Cache                                                               */
/* ------------------------------------------------------------------ */

static slot_t *sticky_slot(renderer3d_t *r, int uid)
{
    if (uid < STICKY_FULLS) return &r->sticky_full[uid];
    if (uid < DIAL_FIRST) return &r->sticky_crop[uid - STICKY_FULLS];
    return &r->sticky_dial[uid - DIAL_FIRST];
}

static int sticky_uid_of(const renderer3d_t *r, int record)
{
    for (int i = 0; i < STICKY_ALL; ++i) {
        if (r->sticky_desired[i] == record) return i;
    }
    return NONE;
}

static slot_t *slot_at(renderer3d_t *r, int uid)
{
    if (uid == NONE) return NULL;
    if (uid < r->lru_n) return &r->lru[uid];
    return sticky_slot(r, uid - r->lru_n);
}

static int cached_slot(renderer3d_t *r, int record)
{
    if (record == NONE) return NONE;
    for (int i = 0; i < r->lru_n + STICKY_ALL; ++i) {
        slot_t *s = slot_at(r, i);
        if (s && s->record == record) return i;
    }
    return NONE;
}

/* The record keys that must never serve as eviction victims. */
static bool protected_record(const renderer3d_t *r, int record)
{
    if (record == NONE) return false;
    if (record == r->want_base || record == r->want_crop) return true;
    if (record == r->presented_base || record == r->presented_crop) return true;
    for (int i = 0; i < r->timeline_n; ++i) {
        if (r->timeline[i] == record) return true;
    }
    for (int i = 0; i < r->neighbours_n; ++i) {
        if (r->neighbours[i] == record) return true;
    }
    return false;
}

/* Only the worker recycles LRU slots. Sticky slots are never recycled, only
 * refilled; a slot the UI is copying stays untouched for that round. */
static slot_t *lru_victim(renderer3d_t *r)
{
    slot_t *plain = NULL, *loose = NULL;
    uint32_t plain_stamp = UINT32_MAX, loose_stamp = UINT32_MAX;
    for (int i = 0; i < r->lru_n; ++i) {
        slot_t *s = &r->lru[i];
        if (s->pinned) continue;
        if (s->record == NONE) return s;
        if (s->stamp < plain_stamp) { plain_stamp = s->stamp; plain = s; }
        if (s->stamp < loose_stamp && !protected_record(r, s->record)) {
            loose_stamp = s->stamp; loose = s;
        }
    }
    return loose ? loose : plain;
}

/* ------------------------------------------------------------------ */
/* Frame selection (mirrors the web priorities)                        */
/* ------------------------------------------------------------------ */

static const uint32_t shot_age_ms[ATLAS_SHOT_STEPS] = ATLAS_SHOT_AGE_MS;
static const uint32_t swap_age_ms[ATLAS_SWAP_STEPS] = ATLAS_SWAP_AGE_MS;
static const uint32_t slots_phase_ms[ATLAS_SLOTS_STEPS] = ATLAS_SLOTS_PHASE_MS;

static int shot_step_for(uint32_t age)
{
    for (int s = ATLAS_SHOT_STEPS - 1; s >= 0; --s) {
        if (age >= shot_age_ms[s]) return s;
    }
    return 0;
}

static int swap_step_for(uint32_t age)
{
    for (int s = ATLAS_SWAP_STEPS - 1; s >= 0; --s) {
        if (age >= swap_age_ms[s]) return s;
    }
    return 0;
}

/* The record that presents step `s` of the running take: the slide-back fulls
 * of ATLAS_SHOT_LAST for locked steps 2..3, its crops from step 5, else SHOT. */
static int shot_take_record(const renderer3d_t *r, uint8_t shown, bool locked, int step, direction_t dir)
{
    bool last = locked && step >= ATLAS_SHOT_LAST_FIRST &&
                (step < ATLAS_SHOT_FULL_STEPS - 1 || step >= ATLAS_SHOT_FULL_STEPS);
    return find_record(r, shown, last ? ATLAS_SHOT_LAST : ATLAS_SHOT, (uint8_t)step, 0, dir, 10);
}

/* 0..1 open the cylinder, 2 turn per round, 3 settled, 4..5 close. */
static int slots_phase_for(const exhibit_state_t *state, uint32_t age, uint32_t total)
{
    if (age >= total - ATLAS_SLOTS_FINAL_MS) return 5;
    if (age >= total - ATLAS_SLOTS_LATE_MS) return 4;
    if (age < ATLAS_SLOTS_OPEN_MS) return 0;
    if (age < slots_phase_ms[1]) return 1;
    if (age < TIMING_FIRST_SLOT_MS) return 3;
    uint8_t capacity = exhibit_models[state->index].capacity;
    uint32_t rounds = capacity > state->action.initial
        ? (uint32_t)(capacity - state->action.initial) : 1u;
    uint32_t k = (age - TIMING_FIRST_SLOT_MS) / TIMING_SLOT_MS;
    if (k >= rounds) return 3;
    uint32_t in_turn = age - (TIMING_FIRST_SLOT_MS + k * TIMING_SLOT_MS);
    return in_turn < ATLAS_SLOTS_TURN_MS ? 2 : 3;
}

static int sway_step_for(float sway)
{
    if (sway >= sway_full_min) return 3;
    if (sway >= sway_half_min) return 2;
    if (sway <= -sway_full_min) return 0;
    return 1;
}

/* The ATLAS_DIAL record that turns the cylinder of the VIEW record `base` by
 * `step` of a chamber; NONE for a pose without dial frames. */
static int dial_at(const renderer3d_t *r, uint8_t shown, int base, uint8_t step)
{
    if (base == NONE || step == 0) return NONE;
    const record_t *b = &r->records[base];
    for (int i = r->head[shown][ATLAS_DIAL]; i != NONE; i = r->records[i].next) {
        const record_t *v = &r->records[i];
        if (!v->bad && v->pitch == b->pitch && v->yaw == b->yaw && v->step == step) return i;
    }
    return NONE;
}

/* The dial frame for a drum pose in chambers. The drum repeats every chamber,
 * so only the fraction of one selects the frame; a pose within half a step of
 * the seated angle (either side) shows the assembled view itself. */
static int dial_step_for(float cylinder)
{
    float chamber = cylinder - floorf(cylinder);
    return (int)lroundf(chamber * (float)ATLAS_DIAL_STEPS) % ATLAS_DIAL_STEPS;
}

static void push_job(int *list, int *count, int max, int record)
{
    if (record == NONE || *count >= max) return;
    for (int i = 0; i < *count; ++i) {
        if (list[i] == record) return;
    }
    list[(*count)++] = record;
}

/* Which sticky records belong to the current model and nearest poses. */
static void plan_sticky(renderer3d_t *r, uint8_t shown, bool magazine, direction_t dir)
{
    for (int i = 0; i < STICKY_SHOT_FULLS; ++i) {
        r->sticky_desired[i] = find_record(r, shown, ATLAS_SHOT, (uint8_t)i, 0, dir, 10);
    }
    for (int i = 0; i < STICKY_LAST_FULLS; ++i) {
        r->sticky_desired[STICKY_SHOT_FULLS + i] =
            magazine ? find_record(r, shown, ATLAS_SHOT_LAST, (uint8_t)(ATLAS_SHOT_LAST_FIRST + i), 0, dir, 10) : NONE;
    }
    for (int i = 0; i < STICKY_SLIDES; ++i) {
        r->sticky_desired[STICKY_SHOT_FULLS + STICKY_LAST_FULLS + i] =
            magazine ? find_record(r, shown, ATLAS_SLIDE, (uint8_t)(1 + i), 0, dir, 0) : NONE;
    }
    for (int i = 0; i < STICKY_SHOT_CROPS; ++i) {
        r->sticky_desired[STICKY_FULLS + i] =
            find_record(r, shown, ATLAS_SHOT, (uint8_t)(ATLAS_SHOT_FULL_STEPS + i), 0, dir, 10);
    }
    for (int i = 0; i < STICKY_LAST_CROPS; ++i) {
        r->sticky_desired[STICKY_FULLS + STICKY_SHOT_CROPS + i] =
            magazine ? find_record(r, shown, ATLAS_SHOT_LAST,
                                   (uint8_t)(ATLAS_SHOT_FULL_STEPS + i), 0, dir, 10) : NONE;
    }
    /* One chamber of dial angles over the assembled pose nearest the device. */
    int view = find_record(r, shown, ATLAS_VIEW, 0, 0, dir, 90);
    for (int k = 1; k < ATLAS_DIAL_STEPS; ++k) {
        r->sticky_desired[DIAL_FIRST + k - 1] = magazine ? NONE : dial_at(r, shown, view, (uint8_t)k);
    }
}

/* The presented frame for the current inputs: base record plus optional crop.
 * Also fills the worker's follow-up lists for this frame's timeline. */
static void plan_frame(renderer3d_t *r, const exhibit_state_t *state, uint8_t shown,
                       bool selecting, bool interactive, bool exploded_mode,
                       direction_t dir, uint32_t now_ms, int *out_base, int *out_crop)
{
    *out_base = NONE;
    *out_crop = NONE;
    r->timeline_n = 0;
    r->neighbours_n = 0;

    if (r->held != NONE) {
        *out_base = r->held;
        *out_crop = r->held_crop;
        push_job(r->neighbours, &r->neighbours_n, NEIGHBOUR_MAX,
                 find_record(r, shown, ATLAS_VIEW, 0, 0, dir, 90));
        return;
    }
    if (selecting) {
        *out_base = find_view_index(r, shown, ATLAS_PICKER, ATLAS_PICKER_PITCH, 0);
        return;
    }

    const exhibit_model_t *model = &exhibit_models[shown];
    bool magazine = model->style == STYLE_MAGAZINE;
    plan_sticky(r, shown, magazine, dir);

    /* 3. Exploded or spreading. */
    if (exploded_mode || r->spread >= spread_row_min) {
        if (r->spread >= spread_xview_min) {
            *out_base = find_record(r, shown, ATLAS_XVIEW, 0, 0, dir, 90);
            return;
        }
        if (r->spread >= spread_row_min) {
            int step = clamp_int((int)lroundf(r->spread * 4.0f), 1, ATLAS_SPREAD_LEVELS);
            *out_base = find_record(r, shown, ATLAS_SPREAD, (uint8_t)step, 0, dir, 0);
            /* Coming frames in order of need: up to the orbit view while
             * spreading, down to the assembled view while collapsing. */
            bool rising = r->spread_target > r->spread;
            for (int k = 1; k < ATLAS_SPREAD_LEVELS; ++k) {
                int s = rising ? step + k : step - k;
                if (s < 1 || s > ATLAS_SPREAD_LEVELS) continue;
                push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                         find_record(r, shown, ATLAS_SPREAD, (uint8_t)s, 0, dir, 0));
            }
            push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                     rising ? find_record(r, shown, ATLAS_XVIEW, 0, 0, dir, 90)
                            : find_record(r, shown, ATLAS_VIEW, 0, 0, dir, 90));
            return;
        }
        /* Exploded but barely spread: assembled view below. */
    }

    uint32_t age = state->action.kind == ACTION_NONE ? 0 : now_ms - state->action.start;

    /* 4. Swap animation. */
    if (interactive && state->action.kind == ACTION_SWAP && age < TIMING_SWAP_MS) {
        int step = swap_step_for(age);
        uint8_t variant = (state->balance[shown] == 0 && state->slide_retracted[shown]) ? 1u : 0u;
        *out_base = find_record(r, shown, ATLAS_SWAP, (uint8_t)step, variant, dir, 0);
        for (int s = step + 1; s < ATLAS_SWAP_STEPS; ++s) {
            push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                     find_record(r, shown, ATLAS_SWAP, (uint8_t)s, variant, dir, 0));
        }
        return;
    }
    /* 5. Revolver loading. */
    if (interactive && state->action.kind == ACTION_SLOTS) {
        uint32_t total = exhibit_action_total_ms(state);
        if (age < total) {
            int phase = slots_phase_for(state, age, total);
            *out_base = find_record(r, shown, ATLAS_SLOTS, (uint8_t)phase, 0, dir, 0);
            for (int s = phase + 1; s < ATLAS_SLOTS_STEPS; ++s) {
                push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                         find_record(r, shown, ATLAS_SLOTS, (uint8_t)s, 0, dir, 0));
            }
            return;
        }
    }
    /* 6. Shot effect. */
    if (interactive && r->shot_active && r->shot_model == shown) {
        uint32_t shot_age = now_ms - r->shot_start_ms;
        if (shot_age < ATLAS_SHOT_END_MS) {
            bool locked = magazine && exhibit_empty_slide(state) && state->slide_retracted[state->index];
            r->shot_locked = locked;
            int step = shot_step_for(shot_age);
            if (step < ATLAS_SHOT_FULL_STEPS) {
                /* Locked steps 2..3 present the slide-back fulls; step 4 keeps
                 * the shared ATLAS_SHOT frame. */
                *out_base = shot_take_record(r, shown, locked, step, dir);
            } else {
                *out_crop = shot_take_record(r, shown, locked, step, dir);
                *out_base = locked
                    ? find_record(r, shown, ATLAS_SLIDE, ATLAS_SLIDE_LEVELS, 0, dir, 0)
                    : find_record(r, shown, ATLAS_VIEW, 0, 0, dir, 10);
            }
            /* Queue the coming steps whose window is still open when a decode
             * started now would finish (see shot_frame_expiring). */
            for (int s = step + 1; s < ATLAS_SHOT_STEPS && r->timeline_n < TIMELINE_MAX; ++s) {
                uint32_t closes = s + 1 < ATLAS_SHOT_STEPS ? shot_age_ms[s + 1] : ATLAS_SHOT_END_MS;
                if (shot_age_ms[s] > shot_age + SHOT_DECODE_MS + SHOT_LOOKAHEAD_MS) break;
                if (closes < shot_age + SHOT_DECODE_MS) continue;
                /* The slide-back base of the crop tail loads before the shared step 4
                 * and the crops: a cold last round then never shows the slide forward. */
                if (locked && s == ATLAS_SHOT_FULL_STEPS - 1) {
                    push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                             find_record(r, shown, ATLAS_SLIDE, ATLAS_SLIDE_LEVELS, 0, dir, 0));
                }
                push_job(r->timeline, &r->timeline_n, TIMELINE_MAX,
                         shot_take_record(r, shown, locked, s, dir));
            }
            return;
        }
    }
    /* 7. Slide play. */
    if (r->slide >= slide_show_min) {
        int level = clamp_int((int)lroundf(r->slide / slide_limit_f * (float)ATLAS_SLIDE_LEVELS),
                              1, ATLAS_SLIDE_LEVELS);
        *out_base = find_record(r, shown, ATLAS_SLIDE, (uint8_t)level, 0, dir, 0);
        return;
    }
    /* 8. Sway. */
    if (fabsf(r->sway) >= sway_half_min) {
        *out_base = find_record(r, shown, ATLAS_SWAY, (uint8_t)sway_step_for(r->sway), 0, dir, 0);
        return;
    }
    /* 9. Assembled view, plus optional neighbours for the worker: the four
     * nearest other VIEW poses and the nearest XVIEW. The turned cylinder
     * rides on the view of the same pose. */
    *out_base = find_record(r, shown, ATLAS_VIEW, 0, 0, dir, 90);
    if (model->style == STYLE_REVOLVER) {
        *out_crop = dial_at(r, shown, *out_base, (uint8_t)dial_step_for(r->cylinder));
    }
    int near_idx[4];
    float near_score[4];
    int near_count = 0;
    for (int i = r->head[shown][ATLAS_VIEW]; i != NONE; i = r->records[i].next) {
        if (i == *out_base || r->records[i].bad) continue;
        float score = dot(r->records[i].direction, dir);
        int pos = near_count;
        if (pos == 4) {
            if (score <= near_score[3]) continue;
            pos = 3;
        } else {
            ++near_count;
        }
        while (pos > 0 && near_score[pos - 1] < score) {
            near_idx[pos] = near_idx[pos - 1];
            near_score[pos] = near_score[pos - 1];
            --pos;
        }
        near_idx[pos] = i;
        near_score[pos] = score;
    }
    for (int i = 0; i < near_count && r->neighbours_n < NEIGHBOUR_MAX - 1; ++i) {
        push_job(r->neighbours, &r->neighbours_n, NEIGHBOUR_MAX - 1, near_idx[i]);
    }
    push_job(r->neighbours, &r->neighbours_n, NEIGHBOUR_MAX,
             find_record(r, shown, ATLAS_XVIEW, 0, 0, dir, 90));
}

/* ------------------------------------------------------------------ */
/* Presentation                                                        */
/* ------------------------------------------------------------------ */

/* Until the wanted frame finishes, show the closest cached frame of the same
 * model: the same step at another pose, then the base view family. Never
 * another model and never a picker frame outside the selector. */
static slot_t *fallback_slot(renderer3d_t *r, int wanted, direction_t dir, bool selecting)
{
    const record_t *w = &r->records[wanted];
    slot_t *best = NULL;
    float score = -2.0f;
    /* Pass 1: same family (kind, step, variant) at another pose. */
    for (int i = 0; i < r->lru_n + STICKY_FULLS; ++i) {
        slot_t *s = slot_at(r, i);
        if (!s || s->record == NONE) continue;
        const record_t *v = &r->records[s->record];
        if (v->model != w->model || v->pitch == ATLAS_PICKER_PITCH) continue;
        if (v->kind != w->kind || v->step != w->step || v->variant != w->variant) continue;
        float candidate = dot(v->direction, dir);
        if (candidate > score) { score = candidate; best = s; }
    }
    if (best) return best;
    /* Spread transition: steps are 35..110 ms apart while a decode takes 50 ms,
     * and the orbit view or the assembled view at the ends may still be loading
     * too. Until the wanted frame arrives keep the frame on screen (it is the
     * previous step of the same transition), else the cached frame nearest in
     * spread; the gun never flashes assembled while the parts are still apart or
     * the other way round. */
    if ((w->kind == ATLAS_SPREAD || w->kind == ATLAS_XVIEW || w->kind == ATLAS_VIEW) && r->presented_base != NONE) {
        const record_t *shown = &r->records[r->presented_base];
        bool transitioning = r->spread > lerp_snap && r->spread < 1.0f - lerp_snap;
        if (transitioning && shown->model == w->model && !shown->crop &&
            (shown->kind == ATLAS_VIEW || shown->kind == ATLAS_SPREAD || shown->kind == ATLAS_XVIEW)) {
            slot_t *kept = slot_at(r, cached_slot(r, r->presented_base));
            if (kept) return kept;
        }
    }
    if (w->kind == ATLAS_SPREAD) {
        float best_distance = 3.0f;
        for (int i = 0; i < r->lru_n + STICKY_FULLS; ++i) {
            slot_t *s = slot_at(r, i);
            if (!s || s->record == NONE) continue;
            const record_t *v = &r->records[s->record];
            if (v->model != w->model || v->crop || v->pitch == ATLAS_PICKER_PITCH) continue;
            float position = v->kind == ATLAS_VIEW ? 0.0f
                           : v->kind == ATLAS_SPREAD ? 0.25f * (float)v->step
                           : v->kind == ATLAS_XVIEW ? 1.0f : -1.0f;
            if (position < 0.0f) continue;
            float distance = fabsf(position - r->spread) - 0.05f * dot(v->direction, dir);
            if (distance < best_distance) {
                best_distance = distance;
                best = s;
            }
        }
        if (best) return best;
    }
    /* Pass 1b: while a shot take is still decoding (a tap right after a model or
     * pose change), show its latest earlier full frame at the nearest pose
     * instead of dropping to the assembled view, so flash and slide still play. */
    if (w->kind == ATLAS_SHOT || w->kind == ATLAS_SHOT_LAST) {
        int best_step = -1;
        for (int i = 0; i < r->lru_n + STICKY_FULLS; ++i) {
            slot_t *s = slot_at(r, i);
            if (!s || s->record == NONE) continue;
            const record_t *v = &r->records[s->record];
            if (v->model != w->model || v->crop || v->variant != w->variant || v->step >= w->step) continue;
            /* Slide-back frames belong to a locked take only. */
            if (v->kind != ATLAS_SHOT && !(v->kind == ATLAS_SHOT_LAST && r->shot_locked)) continue;
            float candidate = dot(v->direction, dir);
            if ((int)v->step > best_step || ((int)v->step == best_step && candidate > score)) {
                best_step = v->step;
                score = candidate;
                best = s;
            }
        }
        if (best) return best;
    }
    /* Pass 2: the assembled view of this model, then any other full frame. */
    for (int pass = 0; pass < 2 && !best; ++pass) {
        score = -2.0f;
        for (int i = 0; i < r->lru_n + STICKY_FULLS; ++i) {
            slot_t *s = slot_at(r, i);
            if (!s || s->record == NONE) continue;
            const record_t *v = &r->records[s->record];
            if (v->model != w->model || v->crop || v->pitch == ATLAS_PICKER_PITCH) continue;
            if (pass == 0 && v->kind != ATLAS_VIEW) continue;
            if (pass == 1 && v->kind == ATLAS_PICKER && !selecting) continue;
            float candidate = dot(v->direction, dir);
            if (candidate > score) { score = candidate; best = s; }
        }
    }
    return best;
}

/* Startup self-check: one hero of each critical kind per model. */
static void build_checks(renderer3d_t *r)
{
    static const struct {
        uint8_t kind, step, variant;
        bool magazine_only;
    } spec[] = {
        {ATLAS_VIEW, 0, 0, false},
        {ATLAS_PICKER, 0, 0, false},
        {ATLAS_XVIEW, 0, 0, false},
        {ATLAS_SHOT, 0, 0, false},
        {ATLAS_SHOT, ATLAS_SHOT_FULL_STEPS, 0, false},   /* one crop */
        {ATLAS_SPREAD, 2, 0, false},
        {ATLAS_SWAP, 2, 1, true},
        {ATLAS_SLIDE, ATLAS_SLIDE_LEVELS, 0, true},
        {ATLAS_SLOTS, 1, 0, false},
        {ATLAS_DIAL, 1, 0, false},
    };
    r->check_count = 0;
    for (uint8_t m = 0; m < MODEL_COUNT; ++m) {
        bool magazine = style_of(m) == STYLE_MAGAZINE;
        for (unsigned i = 0; i < sizeof(spec) / sizeof(spec[0]); ++i) {
            if (spec[i].magazine_only && !magazine) continue;
            if ((spec[i].kind == ATLAS_SLOTS || spec[i].kind == ATLAS_DIAL) && magazine) continue;
            check_item_t *item = &r->checks[r->check_count++];
            item->kind = spec[i].kind;
            item->step = spec[i].step;
            item->variant = spec[i].variant;
            item->pitch = spec[i].kind == ATLAS_PICKER ? ATLAS_PICKER_PITCH : 0;
            item->yaw = 0;
            item->model = m;
        }
    }
}

static int check_record(const renderer3d_t *r, const check_item_t *item)
{
    for (int i = r->head[item->model][item->kind]; i != NONE; i = r->records[i].next) {
        const record_t *v = &r->records[i];
        if (v->pitch == item->pitch && v->yaw == item->yaw &&
            (v->kind == ATLAS_VIEW || v->kind == ATLAS_PICKER || v->kind == ATLAS_XVIEW ||
             (v->step == item->step && v->variant == item->variant))) return i;
    }
    return NONE;
}

static void run_check(renderer3d_t *r, int index)
{
    const check_item_t *item = &r->checks[index];
    int record = check_record(r, item);
    static const char *kind_names[ATLAS_KIND_COUNT] = {
        "view", "picker", "shot", "shot_last", "swap", "slots", "slide", "sway", "spread", "xview", "dial",
    };
    if (record == NONE || r->records[record].bad) {
        ESP_LOGW(TAG, "check kind=%s model=%u step=%u crc=0 decode_us=0 jpeg_us=0 convert_us=0 ok=0",
                 kind_names[item->kind], item->model, item->step);
        return;
    }
    uint32_t jpeg_us = 0, convert_us = 0;
    bool varied = false;
    uint32_t crc = measure_record(r, &r->records[record], &jpeg_us, &convert_us, &varied);
    uint32_t decode_us = jpeg_us + convert_us;
    /* Degenerate 1x1 crops (no ejected brass) have no second pixel to vary. */
    const record_t *checked = &r->records[record];
    bool varied_ok = varied || (checked->crop && checked->crop_w * checked->crop_h < 8);
    bool ok = crc != 0 && varied_ok && decode_us > 0 && decode_us < CHECK_TIME_LIMIT_US;
    if (ok) r->check_passed++;
    ESP_LOGI(TAG, "check kind=%s model=%u step=%u crc=%08" PRIx32 " decode_us=%" PRIu32
             " jpeg_us=%" PRIu32 " convert_us=%" PRIu32 " ok=%d",
             kind_names[item->kind], item->model, item->step, crc, decode_us, jpeg_us, convert_us, ok);
}

/* ------------------------------------------------------------------ */
/* Worker                                                              */
/* ------------------------------------------------------------------ */

/* Under the lock: the presentation and prefetch records in priority order. The
 * flash frames of the take (SHOT steps 0 and 2, plus the slide-back LAST step 2
 * for a last round) load before the dial angles and the view neighbours, so a
 * tap right after a model or pose change shows the muzzle flash early; the
 * dial angles are a few milliseconds of crops and a drag may come at any
 * time; the remaining sticky frames follow the neighbours. */
static int build_order(const renderer3d_t *r, int *order)
{
    static const int flash_uids[STICKY_FLASHES] = {0, 2, STICKY_SHOT_FULLS};
    int count = 0;
    order[count++] = r->want_base;
    order[count++] = r->want_crop;
    for (int i = 0; i < r->timeline_n; ++i) order[count++] = r->timeline[i];
    for (int i = 0; i < STICKY_FLASHES; ++i) order[count++] = r->sticky_desired[flash_uids[i]];
    for (int i = 0; i < STICKY_DIAL; ++i) order[count++] = r->sticky_desired[DIAL_FIRST + i];
    for (int i = 0; i < r->neighbours_n; ++i) order[count++] = r->neighbours[i];
    return count;
}

/* A full shot frame whose display window closes before a decode started now
 * would finish is not worth chasing: the worker takes the queued coming steps
 * instead, so a shot fired while its frames are still cold plays from the first
 * frame that can still make its window. Crops decode in a few milliseconds. */
static bool shot_frame_expiring(const renderer3d_t *r, int rec)
{
    const record_t *v = &r->records[rec];
    if (!r->shot_active || v->crop || (v->kind != ATLAS_SHOT && v->kind != ATLAS_SHOT_LAST) ||
        v->step + 1 >= ATLAS_SHOT_STEPS || v->model != r->shot_model) {
        return false;
    }
    uint32_t age = (uint32_t)(esp_timer_get_time() / 1000) - r->shot_start_ms;
    return shot_age_ms[v->step + 1] < age + SHOT_DECODE_MS;
}

/* Likewise for the spread transition: the lerp (rate 10) has moved on to
 * another step when a decode started now completes, so the worker takes the
 * queued coming frame instead. */
static bool spread_frame_staling(const renderer3d_t *r, int rec)
{
    const record_t *v = &r->records[rec];
    if (v->kind != ATLAS_SPREAD || r->spread_target == r->spread) return false;
    float ahead = r->spread + 0.4512f * (r->spread_target - r->spread);   /* 1 - e^-6 */
    int step = clamp_int((int)lroundf(ahead * 4.0f), 1, ATLAS_SPREAD_LEVELS);
    return step != (int)v->step;
}

/* Under the lock: is there decode work in the presentation tiers? The UI
 * notifies the worker only then, so idle ticks never interrupt the startup
 * self-checks. */
static bool job_pending(const renderer3d_t *r)
{
    int order[ORDER_MAX];
    int count = build_order(r, order);
    for (int i = 0; i < count; ++i) {
        int rec = order[i];
        if (rec != NONE && !r->records[rec].bad && cached_slot((renderer3d_t *)r, rec) == NONE) return true;
    }
    return false;
}

/* Under the lock: pick the highest-priority missing frame. Sticky desired
 * records decode straight into their dedicated slot. */
static bool pick_job(renderer3d_t *r, int *record, slot_t **slot)
{
    int order[ORDER_MAX];
    int count = build_order(r, order);
    for (int i = 0; i < count; ++i) {
        int rec = order[i];
        if (rec == NONE || r->records[rec].bad || cached_slot(r, rec) != NONE) continue;
        if (i == 0 && !r->allow_stale &&
            (shot_frame_expiring(r, rec) || spread_frame_staling(r, rec))) continue;
        int uid = sticky_uid_of(r, rec);
        slot_t *target;
        if (uid != NONE) {
            target = sticky_slot(r, uid);
            if (target->pinned || target->record == rec) continue;
        } else {
            target = lru_victim(r);
            if (!target || target->pinned) continue;
        }
        /* Park the slot while its pixels are being overwritten: cached_slot
         * and the fallbacks must not hand out the half-decoded frame. */
        target->record = NONE;
        *record = rec;
        *slot = target;
        return true;
    }
    for (int i = 0; i < STICKY_ALL; ++i) {
        int rec = r->sticky_desired[i];
        if (rec == NONE || r->records[rec].bad) continue;
        slot_t *target = sticky_slot(r, i);
        if (target->record == rec || target->pinned) continue;
        target->record = NONE;
        *record = rec;
        *slot = target;
        return true;
    }
    return false;
}

static void decode_worker(void *arg)
{
    renderer3d_t *r = arg;
    bool idle = false;
    for (;;) {
        xSemaphoreTake(r->lock, portMAX_DELAY);
        if (r->stopping) {
            xSemaphoreGive(r->lock);
            xSemaphoreGive(r->stopped);
            vTaskDelete(NULL);
            return;
        }
        int record = NONE;
        slot_t *slot = NULL;
        bool job = pick_job(r, &record, &slot);
        bool check_pending = r->run_checks && r->check_idx < r->check_count;
        if (!job && !check_pending) {
            xSemaphoreGive(r->lock);
            idle = ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == 0;
            continue;
        }
        if (!job && check_pending) {
            xSemaphoreGive(r->lock);
            idle = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(CHECK_IDLE_MS)) == 0;
            xSemaphoreTake(r->lock, portMAX_DELAY);
            job = pick_job(r, &record, &slot);   /* an interactive request may have won */
            if (!job && idle && r->check_idx < r->check_count) {
                int index = r->check_idx++;
                xSemaphoreGive(r->lock);
                run_check(r, index);
                xSemaphoreTake(r->lock, portMAX_DELAY);
                bool done = r->check_idx >= r->check_count;
                int passed = r->check_passed;
                int total = r->check_count;
                xSemaphoreGive(r->lock);
                if (done) ESP_LOGI(TAG, "checks complete passed=%d/%d", passed, total);
                continue;
            }
            xSemaphoreGive(r->lock);
            if (!job) continue;
            idle = false;
        } else {
            xSemaphoreGive(r->lock);
            idle = false;
        }

        const record_t *v = &r->records[record];
        uint32_t jpeg_us = 0, convert_us = 0;
        bool ok = decode_record(r, v, slot->pixels, &jpeg_us, &convert_us);
        xSemaphoreTake(r->lock, portMAX_DELAY);
        if (ok) {
            slot->record = record;
            slot->decode_us = jpeg_us + convert_us;
            slot->convert_us = convert_us;
            slot->stamp = ++r->stamp;
        } else {
            r->records[record].bad = true;
            slot->record = NONE;
            ESP_LOGE(TAG, "decode failed model=%u kind=%u step=%u pitch=%d yaw=%d%s%s",
                     v->model, v->kind, v->step, v->pitch, v->yaw,
#ifdef RENDERER3D_HOST_TEST
                     " reason=", jpeg_stub_last_fail ? jpeg_stub_last_fail : "?"
#else
                     "", ""
#endif
             );
        }
        xSemaphoreGive(r->lock);
        xSemaphoreGive(r->ready);
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

renderer3d_t *renderer3d_create(void)
{
    renderer3d_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!r) return NULL;
    for (int m = 0; m < MODEL_COUNT; ++m) {
        for (int k = 0; k < ATLAS_KIND_COUNT; ++k) r->head[m][k] = NONE;
    }
    for (int i = 0; i < STICKY_ALL; ++i) r->sticky_desired[i] = NONE;
    r->want_base = r->want_crop = NONE;
    r->held = r->held_crop = NONE;
    r->presented_base = r->presented_crop = NONE;
    r->wanted_base = r->wanted_crop = NONE;
    if (!index_atlas(r, atlas_start, (uintptr_t)atlas_end - (uintptr_t)atlas_start)) goto fail;
    ESP_LOGI(TAG,
             "VAT2 %dx%d records=%" PRIu32 " fulls=%" PRIu32 " crops=%" PRIu32
             " bytes=%zu required=%u/%u",
             RENDER_W, RENDER_H, r->record_count, r->fulls, r->crops,
             (size_t)((uintptr_t)atlas_end - (uintptr_t)atlas_start),
             r->required_found, r->required_total);
    if (r->required_found != r->required_total) goto fail;

    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    size_t psram = (size_t)FRAME_BYTES + RGB_BYTES + (size_t)STICKY_FULLS * FRAME_BYTES +
                   (size_t)STICKY_CROPS * (size_t)r->max_crop_bytes +
                   (size_t)STICKY_DIAL * (size_t)r->dial_crop_bytes + r->record_count * sizeof(record_t);
    int lru_n = MAX_LRU_SLOTS;
    if (psram + (size_t)MAX_LRU_SLOTS * FRAME_BYTES > PSRAM_BUDGET) {
        lru_n = (int)((PSRAM_BUDGET - psram) / FRAME_BYTES);
        if (lru_n < MIN_LRU_SLOTS) {
            ESP_LOGE(TAG, "VAT2 crops leave no room for the frame pool");
            goto fail;
        }
    }
    r->lru_n = lru_n;
    psram += (size_t)lru_n * FRAME_BYTES;
    r->fb = heap_caps_aligned_calloc(16, 1, FRAME_BYTES, caps);
    r->rgb = heap_caps_aligned_alloc(16, RGB_BYTES, caps);
    r->lru = heap_caps_calloc((size_t)lru_n, sizeof(slot_t), caps);
    if (!r->fb || !r->rgb || !r->lru) goto fail;
    for (int i = 0; i < lru_n; ++i) {
        r->lru[i].record = NONE;
        r->lru[i].pixels = heap_caps_aligned_alloc(16, FRAME_BYTES, caps);
        if (!r->lru[i].pixels) goto fail;
    }
    for (int i = 0; i < STICKY_FULLS; ++i) {
        r->sticky_full[i].record = NONE;
        r->sticky_full[i].pixels = heap_caps_aligned_alloc(16, FRAME_BYTES, caps);
        if (!r->sticky_full[i].pixels) goto fail;
    }
    if (r->max_crop_bytes > 0) {
        for (int i = 0; i < STICKY_CROPS; ++i) {
            r->sticky_crop[i].record = NONE;
            r->sticky_crop[i].pixels = heap_caps_aligned_alloc(16, (size_t)r->max_crop_bytes, caps);
            if (!r->sticky_crop[i].pixels) goto fail;
        }
    }
    if (r->dial_crop_bytes > 0) {
        for (int i = 0; i < STICKY_DIAL; ++i) {
            r->sticky_dial[i].record = NONE;
            r->sticky_dial[i].pixels = heap_caps_aligned_alloc(16, (size_t)r->dial_crop_bytes, caps);
            if (!r->sticky_dial[i].pixels) goto fail;
        }
    }
    for (unsigned i = 0; i < 256; ++i) {
        /* High byte is the quantized level, low byte is its remainder / 255. */
        unsigned s5 = i * 31, s6 = i * 63;
        r->level5[i] = (uint16_t)(s5 + s5 / 255);
        r->level6[i] = (uint16_t)(s6 + s6 / 255);
    }
    build_checks(r);
    r->lock = xSemaphoreCreateMutex();
    r->ready = xSemaphoreCreateBinary();
    r->stopped = xSemaphoreCreateBinary();
    if (!r->lock || !r->ready || !r->stopped) goto fail;
    if (xTaskCreate(decode_worker, "exterior_jpeg", 6144, r, tskIDLE_PRIORITY + 2, &r->worker) != pdPASS)
        goto fail;
    ESP_LOGI(TAG, "psram=%zu lru=%d checks=%d", psram, r->lru_n, r->check_count);
    return r;
fail:
    renderer3d_destroy(r);
    return NULL;
}

void renderer3d_destroy(renderer3d_t *r)
{
    if (!r) return;
    if (r->worker) {
        xSemaphoreTake(r->lock, portMAX_DELAY);
        r->stopping = true;
        xTaskNotifyGive(r->worker);
        xSemaphoreGive(r->lock);
        xSemaphoreTake(r->stopped, portMAX_DELAY);
    }
    if (r->stopped) vSemaphoreDelete(r->stopped);
    if (r->ready) vSemaphoreDelete(r->ready);
    if (r->lock) vSemaphoreDelete(r->lock);
    if (r->lru) {
        for (int i = 0; i < r->lru_n; ++i) heap_caps_free(r->lru[i].pixels);
        heap_caps_free(r->lru);
    }
    for (int i = 0; i < STICKY_FULLS; ++i) heap_caps_free(r->sticky_full[i].pixels);
    for (int i = 0; i < STICKY_CROPS; ++i) heap_caps_free(r->sticky_crop[i].pixels);
    for (int i = 0; i < STICKY_DIAL; ++i) heap_caps_free(r->sticky_dial[i].pixels);
    heap_caps_free(r->fb);
    heap_caps_free(r->rgb);
    heap_caps_free(r->records);
    heap_caps_free(r);
}

void renderer3d_reset_effects(renderer3d_t *r)
{
    if (r) r->shot_active = false;
}

void renderer3d_on_model_changed(renderer3d_t *r, uint8_t model_idx, bool exploded)
{
    (void)model_idx;
    if (!r) return;
    r->spread = exploded ? 1.0f : 0.0f;
    r->shot_active = false;
    r->slide = 0.0f;
    r->sway = 0.0f;
    r->cylinder = 0.0f;
}

void renderer3d_trigger_shot(renderer3d_t *r, uint8_t model_idx, uint32_t now_ms)
{
    if (!r || model_idx >= MODEL_COUNT) return;
    /* pressKey in exploded mode toggles back to interactive and fires at once;
     * baked frames cannot compose the collapse with the shot, so snap the
     * spread when the shot lands on a collapsing view. */
    if (r->spread > 0.0f && r->seen_interactive) r->spread = 0.0f;
    r->shot_model = model_idx;
    r->shot_start_ms = now_ms;
    r->shot_active = true;
    r->shot_locked = false;      /* plan_frame sets it from the state on each draw */
}

void renderer3d_debug_hold(renderer3d_t *r, uint8_t kind, uint8_t model, int pitch, int yaw,
                           uint8_t step, uint8_t variant)
{
    if (!r || model >= MODEL_COUNT || kind >= ATLAS_KIND_COUNT) return;
    for (int i = r->head[model][kind]; i != NONE; i = r->records[i].next) {
        const record_t *v = &r->records[i];
        if (v->pitch != pitch || v->yaw != yaw || v->step != step || v->variant != variant) continue;
        if (!v->crop) {
            r->held = i;
            r->held_crop = NONE;
            return;
        }
        /* A held crop composites over its runtime base at the same pose. */
        int base = kind == ATLAS_SHOT_LAST
            ? find_record(r, model, ATLAS_SLIDE, ATLAS_SLIDE_LEVELS, 0, v->direction, 0)
            : find_view_index(r, model, ATLAS_VIEW, pitch, yaw);
        if (base != NONE && !r->records[base].crop) {
            r->held = base;
            r->held_crop = i;
            return;
        }
        ESP_LOGW(TAG, "debug hold: no base for crop model=%u kind=%u pitch=%d yaw=%d step=%u",
                 model, kind, pitch, yaw, step);
        return;
    }
    ESP_LOGW(TAG, "debug hold: no record model=%u kind=%u pitch=%d yaw=%d step=%u variant=%u",
             model, kind, pitch, yaw, step, variant);
}

void renderer3d_debug_release(renderer3d_t *r)
{
    if (r) {
        r->held = NONE;
        r->held_crop = NONE;
        r->trace = false;
    }
}

void renderer3d_set_trace(renderer3d_t *r, bool enabled)
{
    if (r) r->trace = enabled;
}

/* ------------------------------------------------------------------ */
/* Draw                                                                */
/* ------------------------------------------------------------------ */

static float approach(float dt, float rate)
{
    return 1.0f - expf(-rate * dt);
}

static void update_mechanics(renderer3d_t *r, const exhibit_state_t *state, bool selecting,
                             bool interactive, float drag, bool tracking_detent, float dt_s)
{
    /* Spread (rate 10), snapped on model change, huge dt and while selecting. */
    float spread_target = !selecting && state->mode == MODE_EXPLODED ? 1.0f : 0.0f;
    r->spread_target = spread_target;
    float k10 = selecting || dt_s >= 1.0f ? 1.0f : approach(dt_s, 10.0f);
    r->spread += (spread_target - r->spread) * k10;
    if (fabsf(r->spread - spread_target) < lerp_snap) r->spread = spread_target;

    /* Slide (rate 24 rising, 26 falling), snapped under the finger. */
    const exhibit_model_t *model = &exhibit_models[state->index];
    bool empty_slide = interactive && state->ammo_mode == AMMO_RELOAD &&
                       model->style == STYLE_MAGAZINE &&
                       state->balance[state->index] == 0;
    float slide_target = empty_slide
        ? slide_limit_f * clamp01((float)state->slide_retracted[state->index] +
                                  (tracking_detent ? drag : 0.0f))
        : 0.0f;
    float k_slide = (tracking_detent || selecting || dt_s >= 1.0f) ? 1.0f
        : approach(dt_s, slide_target > r->slide ? 24.0f : 26.0f);
    r->slide += (slide_target - r->slide) * k_slide;
    if (fabsf(r->slide - slide_target) < lerp_snap) r->slide = slide_target;

    /* Sway (rate 10) for a magazine model whose slide is not empty. */
    float sway_target = interactive && model->style == STYLE_MAGAZINE && !empty_slide
        ? drag : 0.0f;
    r->sway += (sway_target - r->sway) * k10;
    if (fabsf(r->sway - sway_target) < lerp_snap) r->sway = sway_target;

    /* Cylinder (rate 38, directly under a detent drag): the chamber count plus
     * the drag, for the revolver only while interactive. */
    float cylinder_target = interactive && model->style == STYLE_REVOLVER
        ? (float)state->cylinder_steps + (tracking_detent ? drag : 0.0f) : 0.0f;
    float k_cylinder = (tracking_detent || selecting || dt_s >= 1.0f) ? 1.0f : approach(dt_s, 38.0f);
    r->cylinder += (cylinder_target - r->cylinder) * k_cylinder;
    if (fabsf(r->cylinder - cylinder_target) < lerp_snap) r->cylinder = cylinder_target;
}

static void clear_pins(renderer3d_t *r)
{
    for (int i = 0; i < r->lru_n; ++i) r->lru[i].pinned = false;
    for (int i = 0; i < STICKY_FULLS; ++i) r->sticky_full[i].pinned = false;
    for (int i = 0; i < STICKY_CROPS; ++i) r->sticky_crop[i].pinned = false;
    for (int i = 0; i < STICKY_DIAL; ++i) r->sticky_dial[i].pinned = false;
}

static void composite(const renderer3d_t *r, slot_t *base, slot_t *crop, const record_t *crop_record)
{
    memcpy(r->fb, base->pixels, FRAME_BYTES);
    if (crop && crop_record) {
        for (int y = 0; y < crop_record->crop_h; ++y) {
            memcpy(r->fb + (size_t)(crop_record->crop_y + y) * RENDER_W + crop_record->crop_x,
                   crop->pixels + (size_t)y * crop_record->crop_w,
                   (size_t)crop_record->crop_w * sizeof(uint16_t));
        }
    }
}

bool renderer3d_draw(renderer3d_t *r, const exhibit_state_t *state, quat_t camera_pose,
                     float drag, bool tracking_detent, uint32_t now_ms, float dt_s,
                     bool immediate, uint32_t *out_render_us)
{
    if (out_render_us) *out_render_us = 0;
    if (!r || !state || state->index >= MODEL_COUNT) return false;
    int64_t start = esp_timer_get_time();
    if (dt_s < 0.0f) dt_s = 0.0f;

    uint8_t shown = exhibit_shown_index(state);
    if (shown >= MODEL_COUNT) return false;
    bool selecting = exhibit_selecting(state);
    bool exploded_mode = !selecting && state->mode == MODE_EXPLODED;
    bool interactive = !selecting && state->mode == MODE_INTERACTIVE;
    direction_t dir = pose_direction(camera_pose, selecting, exploded_mode);

    update_mechanics(r, state, selecting, interactive, drag, tracking_detent, dt_s);
    r->seen_interactive = interactive;
    /* A shot fired while the collapse lerp is still running snaps the spread:
     * the SHOT frames present from age 0 instead of composing both. */
    if (interactive && r->shot_active && r->spread > 0.0f) r->spread = 0.0f;

    int base = NONE, crop = NONE;
    plan_frame(r, state, shown, selecting, interactive, exploded_mode, dir, now_ms, &base, &crop);
    r->wanted_base = base;
    r->wanted_crop = crop;

    /* Publish the worker's wish list. Wake it only when a presentation or
     * prefetch frame is actually missing, so idle ticks never steal the
     * worker from the startup self-checks. */
    xSemaphoreTake(r->lock, portMAX_DELAY);
    clear_pins(r);
    r->want_base = base;
    r->want_crop = crop;
    if (job_pending(r)) xTaskNotifyGive(r->worker);

    /* An immediate draw waits for the exact wanted frames, even for a shot or
     * spread step whose window is closing (capture, first paint). */
    r->allow_stale = immediate;
    if (immediate) {
        TickType_t remaining = pdMS_TO_TICKS(IMMEDIATE_WAIT_MS);
        TimeOut_t timeout;
        vTaskSetTimeOutState(&timeout);
        for (;;) {
            bool have_base = base == NONE || cached_slot(r, base) != NONE || r->records[base].bad;
            bool have_crop = crop == NONE || cached_slot(r, crop) != NONE || r->records[crop].bad;
            if (have_base && have_crop) break;
            xSemaphoreGive(r->lock);
            bool woke = xSemaphoreTake(r->ready, remaining) == pdTRUE;
            xSemaphoreTake(r->lock, portMAX_DELAY);
            if (!woke || xTaskCheckForTimeOut(&timeout, &remaining)) break;
        }
    }

    /* Resolve what to present: the wanted record, or the closest cached frame
     * of the same model while the wanted one is still pending. */
    slot_t *base_slot = base != NONE ? slot_at(r, cached_slot(r, base)) : NULL;
    if (!base_slot && base != NONE && !selecting) {
        /* The selector only ever shows its own still; other frames fall back
         * within the model's family. */
        base_slot = fallback_slot(r, base, dir, selecting);
    }
    slot_t *crop_slot = NULL;
    const record_t *crop_record = NULL;
    if (base_slot && base_slot->record == base && crop != NONE && !r->records[crop].bad) {
        crop_slot = slot_at(r, cached_slot(r, crop));
        if (crop_slot) {
            crop_record = &r->records[crop];
        } else if (r->presented_base == base && r->presented_crop != NONE &&
                   r->records[crop].kind == ATLAS_DIAL && r->records[r->presented_crop].kind == ATLAS_DIAL) {
            /* The next dial angle is still decoding, a few milliseconds: keep
             * the angle on screen rather than flash the seated drum for a tick. */
            crop_slot = slot_at(r, cached_slot(r, r->presented_crop));
            if (crop_slot) crop_record = &r->records[crop_slot->record];
        }
    }
    if (base_slot) base_slot->pinned = true;
    if (crop_slot) crop_slot->pinned = true;
    if (base_slot) base_slot->stamp = ++r->stamp;
    if (crop_slot) crop_slot->stamp = ++r->stamp;
    xSemaphoreGive(r->lock);

    int presented_base = base_slot ? base_slot->record : NONE;
    int presented_crop = crop_slot ? crop_slot->record : NONE;
    bool black = presented_base == NONE;
    bool changed = presented_base != r->presented_base ||
                   presented_crop != r->presented_crop ||
                   black != r->presented_black;
    if (changed) {
        if (black) {
            memset(r->fb, 0, FRAME_BYTES);
        } else {
            composite(r, base_slot, crop_slot, crop_record);
        }
        r->presented_base = presented_base;
        r->presented_crop = presented_crop;
        r->presented_black = black;
        if (r->trace && !black) {
            const record_t *v = &r->records[presented_base];
            const record_t *wanted = base != NONE ? &r->records[base] : NULL;
            /* A dial frame is a crop: name the presented and wanted crop too. */
            const record_t *shown_crop = presented_crop != NONE ? &r->records[presented_crop] : NULL;
            const record_t *wanted_crop_record = crop != NONE ? &r->records[crop] : NULL;
            ESP_LOGI(TAG, "present model=%u kind=%u pitch=%d yaw=%d step=%u crop=%d age_ms=%" PRIu32
                     " draw_us=%" PRIu32 " spread_um=%u want=%d:%d fallback=%d"
                     " shown_crop=%d:%d want_crop=%d:%d",
                     v->model, v->kind, v->pitch, v->yaw, v->step, presented_crop != NONE,
                     r->shot_active && r->shot_model == v->model ? now_ms - r->shot_start_ms : 0u,
                     (uint32_t)(esp_timer_get_time() - start), (unsigned)lroundf(r->spread * 1000.0f),
                     wanted ? (int)wanted->kind : -1, wanted ? (int)wanted->step : -1,
                     base_slot->record != base,
                     shown_crop ? (int)shown_crop->kind : -1, shown_crop ? (int)shown_crop->step : -1,
                     wanted_crop_record ? (int)wanted_crop_record->kind : -1,
                     wanted_crop_record ? (int)wanted_crop_record->step : -1);
        }
        if (!r->first_presented && !black) {
            const record_t *v = &r->records[presented_base];
            uint32_t crc = esp_rom_crc32_le(0, (const uint8_t *)r->fb, FRAME_BYTES);
            ESP_LOGI(TAG, "first_presented model=%u kind=%u pitch=%d yaw=%d step=%u rgb565le_crc32=%08" PRIx32
                     " decode_us=%" PRIu32 " jpeg_us=%" PRIu32 " convert_us=%" PRIu32,
                     v->model, v->kind, v->pitch, v->yaw, v->step, crc,
                     base_slot->decode_us, base_slot->decode_us - base_slot->convert_us,
                     base_slot->convert_us);
            r->first_presented = true;
            xSemaphoreTake(r->lock, portMAX_DELAY);
            r->run_checks = true;
            xTaskNotifyGive(r->worker);
            xSemaphoreGive(r->lock);
        }
    }

    /* Release the copy pins; they protected the memcpy above. */
    xSemaphoreTake(r->lock, portMAX_DELAY);
    if (base_slot) base_slot->pinned = false;
    if (crop_slot) crop_slot->pinned = false;
    xSemaphoreGive(r->lock);

    if (out_render_us) *out_render_us = (uint32_t)(esp_timer_get_time() - start);
    return changed;
}

bool renderer3d_view_ready(const renderer3d_t *r)
{
    return r && r->wanted_base != NONE &&
           r->presented_base == r->wanted_base &&
           r->presented_crop == r->wanted_crop;
}

const uint16_t *renderer3d_framebuffer(const renderer3d_t *r)
{
    return r ? r->fb : NULL;
}
