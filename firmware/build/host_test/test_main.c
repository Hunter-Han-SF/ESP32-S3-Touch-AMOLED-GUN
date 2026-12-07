/* Renderer3d host test: a synthetic VAT2 atlas with every kind (including
 * crops) exercised through the public API. Build with run.sh. */
#define _GNU_SOURCE
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_timer.h"
#include "renderer3d.h"

/* Linked against renderer3d.c in host mode. */
const uint8_t *atlas_start;
const uint8_t *atlas_end;

int host_log_contains(const char *needle);   /* from host_shim.c */
extern long host_notify_count;               /* from host_shim.c */

/* ------------------------------------------------------------------ */
/* exhibit_state helpers, exactly per the exhibit_state.h contract     */
/* ------------------------------------------------------------------ */

const exhibit_model_t exhibit_models[MODEL_COUNT] = {
    {"glock-17", "Glock 17", 17, STYLE_MAGAZINE},
    {"desert-eagle", "Desert Eagle", 7, STYLE_MAGAZINE},
    {"1911", "1911", 7, STYLE_MAGAZINE},
    {"revolver", "Revolver", 6, STYLE_REVOLVER},
};

bool exhibit_selecting(const exhibit_state_t *s)
{
    return s->candidate >= 0;
}

uint8_t exhibit_shown_index(const exhibit_state_t *s)
{
    return exhibit_selecting(s) ? (uint8_t)s->candidate : s->index;
}

bool exhibit_empty_slide(const exhibit_state_t *s)
{
    return !exhibit_selecting(s) && s->ammo_mode == AMMO_RELOAD &&
           exhibit_models[s->index].style == STYLE_MAGAZINE &&
           s->balance[s->index] == 0;
}

uint32_t exhibit_action_total_ms(const exhibit_state_t *s)
{
    switch (s->action.kind) {
    case ACTION_SWAP: return TIMING_SWAP_MS;
    case ACTION_SLOTS: {
        uint8_t cap = exhibit_models[s->index].capacity;
        uint32_t rounds_left = cap > s->action.initial ? cap - s->action.initial - 1 : 0;
        return TIMING_FIRST_SLOT_MS + rounds_left * TIMING_SLOT_MS + TIMING_SETTLE_MS;
    }
    case ACTION_FULL: return TIMING_FULL_MS;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Atlas table                                                         */
/* ------------------------------------------------------------------ */

#define MAX_TREC 4096
typedef struct {
    uint8_t model, kind, step, variant;
    int pitch, yaw, cx, cy, cw, ch;
    uint32_t offset, length;
} trec_t;

static trec_t trecs[MAX_TREC];
static int trec_count;
static uint8_t *bin_buffer;
static size_t bin_size;

static uint32_t host_crc32(uint32_t crc, const uint8_t *buf, size_t len)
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

static void load_bin(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    if (fseek(f, 0, SEEK_END) != 0) exit(2);
    bin_size = (size_t)ftell(f);
    if (fseek(f, 0, SEEK_SET) != 0) exit(2);
    free(bin_buffer);
    bin_buffer = malloc(bin_size);
    if (!bin_buffer || fread(bin_buffer, 1, bin_size, f) != bin_size) exit(2);
    fclose(f);
    atlas_start = bin_buffer;
    atlas_end = bin_buffer + bin_size;
}

static void parse_bin(void)
{
    uint32_t count = (uint32_t)bin_buffer[8] | ((uint32_t)bin_buffer[9] << 8) |
                     ((uint32_t)bin_buffer[10] << 16) | ((uint32_t)bin_buffer[11] << 24);
    trec_count = 0;
    for (uint32_t i = 0; i < count && trec_count < MAX_TREC; ++i) {
        const uint8_t *p = bin_buffer + 12 + 20 * i;
        trec_t *r = &trecs[trec_count++];
        r->model = p[0];
        r->kind = p[1];
        r->pitch = (int8_t)p[2];
        r->yaw = (int16_t)(p[3] | (p[4] << 8));
        r->step = p[5];
        r->variant = p[6];
        r->offset = (uint32_t)p[7] | ((uint32_t)p[8] << 8) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 24);
        r->length = (uint32_t)p[11] | ((uint32_t)p[12] << 8) | ((uint32_t)p[13] << 16) | ((uint32_t)p[14] << 24);
        r->cx = p[15];
        r->cy = p[16];
        r->cw = p[17];
        r->ch = p[18];
    }
}

static int find_trec(int model, int kind, int step, int variant, int pitch, int yaw)
{
    for (int i = 0; i < trec_count; ++i) {
        const trec_t *r = &trecs[i];
        if (r->model == model && r->kind == kind && r->step == step &&
            r->variant == variant && r->pitch == pitch && r->yaw == yaw) return i;
    }
    return -1;
}

static uint32_t payload_crc(const trec_t *r)
{
    return host_crc32(0, bin_buffer + r->offset, r->length);
}

/* ------------------------------------------------------------------ */
/* Expected pixels (replicates the stub decoder + renderer dither)     */
/* ------------------------------------------------------------------ */

static const uint8_t bayer[8][8] = {
    { 0, 48, 12, 60,  3, 51, 15, 63}, {32, 16, 44, 28, 35, 19, 47, 31},
    { 8, 56,  4, 52, 11, 59,  7, 55}, {40, 24, 36, 20, 43, 27, 39, 23},
    { 2, 50, 14, 62,  1, 49, 13, 61}, {34, 18, 46, 30, 33, 17, 45, 29},
    {10, 58,  6, 54,  9, 57,  5, 53}, {42, 26, 38, 22, 41, 25, 37, 21},
};

static unsigned quant_level(unsigned v, unsigned levels)
{
    unsigned s = v * levels;
    return s + s / 255;
}

static uint16_t exp_pixel(uint32_t crc, int i, int y_abs, int x_abs)
{
    uint32_t h = crc * 2654435761u + (uint32_t)i * 97u;
    unsigned r = (h >> 3) & 0xff, g = (h >> 11) & 0xff, b = (h >> 19) & 0xff;
    unsigned bias = 254u - 4u * bayer[y_abs & 7][x_abs & 7];
    unsigned r5 = (quant_level(r, 31) + bias) >> 8;
    unsigned g6 = (quant_level(g, 63) + bias) >> 8;
    unsigned b5 = (quant_level(b, 31) + bias) >> 8;
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static uint16_t *expected_fb;
static uint16_t crop_scratch[160 * 120];

static void exp_image(uint32_t crc, int w, int h, int x_abs, int y_abs, uint16_t *out)
{
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            out[(size_t)y * w + x] = exp_pixel(crc, y * w + x, y_abs + y, x_abs + x);
        }
    }
}

static void exp_composite(int base_idx, int crop_idx)
{
    const trec_t *b = &trecs[base_idx];
    exp_image(payload_crc(b), b->cw ? b->cw : RENDER_W, b->ch ? b->ch : RENDER_H,
              0, 0, expected_fb);
    if (crop_idx >= 0) {
        const trec_t *c = &trecs[crop_idx];
        exp_image(payload_crc(c), c->cw, c->ch, c->cx, c->cy, crop_scratch);
        for (int y = 0; y < c->ch; ++y) {
            memcpy(expected_fb + (size_t)(c->cy + y) * RENDER_W + c->cx,
                   crop_scratch + (size_t)y * c->cw, (size_t)c->cw * sizeof(uint16_t));
        }
    }
}

static uint32_t crc_of(const uint16_t *fb)
{
    return host_crc32(0, (const uint8_t *)fb, RENDER_W * RENDER_H * sizeof(uint16_t));
}

/* ------------------------------------------------------------------ */
/* Test plumbing                                                       */
/* ------------------------------------------------------------------ */

static int failures, checks_run;
static quat_t QID = {0, 0, 0, 1};

static void CHECK_MSG(bool cond, const char *what)
{
    checks_run++;
    if (!cond) {
        failures++;
        printf("FAIL(%d): %s\n", checks_run, what);
    }
}

#define CHECK(cond) CHECK_MSG((cond), #cond)

static void expect_frame(renderer3d_t *r, const char *what, int model, int kind,
                         int step, int variant, int pitch, int yaw)
{
    int idx = find_trec(model, kind, step, variant, pitch, yaw);
    CHECK_MSG(idx >= 0, what);
    if (idx < 0) return;
    exp_composite(idx, -1);
    CHECK_MSG(crc_of(expected_fb) == crc_of(renderer3d_framebuffer(r)), what);
}

static void expect_composite(renderer3d_t *r, const char *what,
                             int b_model, int b_kind, int b_step, int b_variant,
                             int b_pitch, int b_yaw,
                             int c_model, int c_kind, int c_step, int c_variant,
                             int c_pitch, int c_yaw)
{
    int b = find_trec(b_model, b_kind, b_step, b_variant, b_pitch, b_yaw);
    int c = find_trec(c_model, c_kind, c_step, c_variant, c_pitch, c_yaw);
    CHECK_MSG(b >= 0 && c >= 0, what);
    if (b < 0 || c < 0) return;
    exp_composite(b, c);
    CHECK_MSG(crc_of(expected_fb) == crc_of(renderer3d_framebuffer(r)), what);
}

static exhibit_state_t base_state(int index)
{
    exhibit_state_t s;
    memset(&s, 0, sizeof(s));
    s.candidate = -1;
    s.index = (uint8_t)index;
    s.ammo_mode = AMMO_RELOAD;
    for (int i = 0; i < MODEL_COUNT; ++i) s.balance[i] = exhibit_models[i].capacity;
    return s;
}

static bool do_draw(renderer3d_t *r, exhibit_state_t *s, uint32_t now, float dt, bool immediate)
{
    uint32_t us = 0;
    return renderer3d_draw(r, s, QID, 0.0f, false, now, dt, immediate, &us);
}

static bool do_draw_detent(renderer3d_t *r, exhibit_state_t *s, float drag, uint32_t now, float dt)
{
    uint32_t us = 0;
    /* Immediate so per-step frame expectations stay deterministic. */
    return renderer3d_draw(r, s, QID, drag, true, now, dt, true, &us);
}

static bool do_draw_pose(renderer3d_t *r, exhibit_state_t *s, quat_t pose, uint32_t now,
                         float dt, bool immediate)
{
    uint32_t us = 0;
    return renderer3d_draw(r, s, pose, 0.0f, false, now, dt, immediate, &us);
}

/* Observation quaternion for Euler(pitch, yaw, 0, 'YXZ'). */
static quat_t pose_quat(float pitch_deg, float yaw_deg)
{
    float hp = pitch_deg * 0.00872664626f, hy = yaw_deg * 0.00872664626f;
    quat_t qx = {sinf(hp), 0.0f, 0.0f, cosf(hp)};
    quat_t qy = {0.0f, sinf(hy), 0.0f, cosf(hy)};
    quat_t q;
    q.w = qy.w * qx.w - qy.x * qx.x - qy.y * qx.y - qy.z * qx.z;
    q.x = qy.w * qx.x + qy.x * qx.w + qy.y * qx.z - qy.z * qx.y;
    q.y = qy.w * qx.y + qy.y * qx.w + qy.z * qx.x - qy.x * qx.z;
    q.z = qy.w * qx.z + qy.z * qx.w + qy.x * qx.y - qy.y * qx.x;
    return q;
}

static void sleep_ms(int ms)
{
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/* Wait until the decode worker has been quiet for a while: the prefetch tiers
 * (timeline, flash stickies, neighbours, sticky set) run after a draw returns. */
static void settle_worker(void)
{
    long last = -1;
    int quiet = 0;
    for (int i = 0; i < 4000 && quiet < 6; ++i) {
        sleep_ms(2);
        if (jpeg_stub_decode_count == last) ++quiet;
        else quiet = 0;
        last = jpeg_stub_decode_count;
    }
    CHECK_MSG(quiet >= 6, "decode worker goes quiet");
}

/* ------------------------------------------------------------------ */
/* The tests                                                           */
/* ------------------------------------------------------------------ */

static void test_picker_and_view(renderer3d_t *r)
{
    exhibit_state_t s = base_state(0);
    s.candidate = 0;                       /* selecting */
    CHECK(do_draw(r, &s, 1000, 0.0f, true));
    CHECK(renderer3d_view_ready(r));
    expect_frame(r, "picker frame", 0, 1, 0, 0, 126, 0);

    s.candidate = -1;
    CHECK(do_draw(r, &s, 1016, 0.0f, true));
    CHECK(renderer3d_view_ready(r));
    expect_frame(r, "assembled hero", 0, 0, 0, 0, 0, 0);

    /* Idle draws produce no copy, no worker wake, and keep the framebuffer
     * pointer stable. The flash stickies of this pose count as pending work
     * until the worker has decoded them, so let it settle first. */
    const uint16_t *fb = renderer3d_framebuffer(r);
    uint32_t before = crc_of(fb);
    settle_worker();
    uint32_t us = 999999;
    long notifies = host_notify_count;
    bool changed = renderer3d_draw(r, &s, QID, 0.0f, false, 1032, 0.016f, false, &us);
    CHECK(!changed);
    CHECK(before == crc_of(fb));
    CHECK(renderer3d_framebuffer(r) == fb);
    CHECK(us < 10000);   /* nothing to decode, nothing to copy */
    CHECK_MSG(host_notify_count == notifies, "all-cached draw does not wake the worker");
}

static void test_spread_lerp(renderer3d_t *r)
{
    exhibit_state_t s = base_state(0);

    /* on_model_changed snaps into the exploded view. */
    renderer3d_on_model_changed(r, 0, true);
    s.mode = MODE_EXPLODED;
    CHECK(do_draw(r, &s, 2000, 0.016f, true));
    expect_frame(r, "snapped exploded xview hero", 0, 9, 0, 0, 0, 0);

    renderer3d_on_model_changed(r, 0, false);
    s.mode = MODE_INTERACTIVE;
    CHECK(do_draw(r, &s, 2100, 0.016f, true));
    expect_frame(r, "snapped collapsed view", 0, 0, 0, 0, 0, 0);

    /* Pure lerp rise crosses SPREAD steps 1..3 at the nearest row pose. */
    s.mode = MODE_EXPLODED;                /* no snap: the transition runs */
    float spread = 0.0f;
    uint32_t now = 3000;
    int seen1 = 0, seen2 = 0, seen3 = 0;
    for (int i = 0; i < 80; ++i) {
        do_draw(r, &s, now, 0.01f, true);   /* deterministic per-step frames */
        now += 10;
        spread += (1.0f - spread) * (1.0f - expf(-10.0f * 0.01f));
        if (spread >= 0.875f) {
            expect_frame(r, "xview after spread", 0, 9, 0, 0, 0, 0);
            seen3 = 2;
            break;
        }
        int step = (int)lround(spread * 4.0f);
        if (step < 1) continue;
        expect_frame(r, "spread step", 0, 8, step, 0, 0, 0);
        if (step == 1) seen1 = 1;
        if (step == 2) seen2 = 1;
        if (step == 3) seen3 = 1;
    }
    CHECK(seen1);
    CHECK(seen2);
    CHECK(seen3);
}

static void test_swap(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 0, false);
    exhibit_state_t s = base_state(0);
    s.action.kind = ACTION_SWAP;
    s.action.start = 4000;
    s.action.initial = 5;
    CHECK(do_draw(r, &s, 4130, 0.0f, true));   /* age 130 -> step 1 */
    expect_frame(r, "swap step 1 variant 0", 0, 4, 1, 0, 0, 0);

    s.balance[0] = 0;
    s.slide_retracted[0] = true;
    CHECK(do_draw(r, &s, 4140, 0.0f, true));
    expect_frame(r, "swap step 1 variant 1", 0, 4, 1, 1, 0, 0);

    /* Variant 0 exists only at the hero pose: a look from another row pose
     * still lands on it via the any-pose fallback. */
    s.balance[0] = exhibit_models[0].capacity;
    s.slide_retracted[0] = false;
    s.action.start = 4500;
    CHECK(do_draw_pose(r, &s, pose_quat(0.0f, 12.0f), 4630, 0.0f, true));
    expect_frame(r, "swap variant 0 falls back to hero pose", 0, 4, 1, 0, 0, 0);

    /* Past the swap window the empty retracted slide rises into SLIDE 3. */
    s.action.start = 4000;
    s.balance[0] = 0;
    s.slide_retracted[0] = true;
    CHECK(do_draw(r, &s, 4800, 0.3f, true));   /* age 800; big dt snaps slide */
    expect_frame(r, "slide level 3 after swap", 0, 6, 3, 0, 0, 0);
}

static void test_slots(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 3, false);
    static const struct { uint32_t age; int phase; } cases0[] = {
        {50, 0}, {100, 1}, {300, 3}, {360, 2}, {450, 3}, {600, 2}, {700, 3},
        {1720, 3}, {1750, 4}, {1830, 5},
    };
    exhibit_state_t s = base_state(3);
    for (unsigned i = 0; i < sizeof(cases0) / sizeof(cases0[0]); ++i) {
        s.action.kind = ACTION_SLOTS;
        s.action.start = 5000;
        s.action.initial = 0;
        do_draw(r, &s, 5000 + cases0[i].age, 0.0f, true);   // same-phase ticks change nothing
        expect_frame(r, "slots phase initial=0", 3, 5, cases0[i].phase, 0, 0, 0);
    }
    /* Different initial count: total = 350 + 2*245 + 300 = 1140 ms. */
    static const struct { uint32_t age; int phase; } cases3[] = {
        {50, 0}, {100, 1}, {360, 2}, {450, 3}, {1020, 4}, {1090, 5},
    };
    for (unsigned i = 0; i < sizeof(cases3) / sizeof(cases3[0]); ++i) {
        s.action.kind = ACTION_SLOTS;
        s.action.start = 6000;
        s.action.initial = 3;
        CHECK(do_draw(r, &s, 6000 + cases3[i].age, 0.0f, true));
        expect_frame(r, "slots phase initial=3", 3, 5, cases3[i].phase, 0, 0, 0);
    }
    s.action.kind = ACTION_NONE;
}

static void test_shot(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 0, false);
    exhibit_state_t s = base_state(0);
    renderer3d_trigger_shot(r, 0, 7000);
    CHECK(do_draw(r, &s, 7100, 0.0f, true));   /* age 100 -> step 2 */
    expect_frame(r, "shot full step 2", 0, 2, 2, 0, 0, 0);
    CHECK(do_draw(r, &s, 7300, 0.0f, true));   /* age 300 -> step 5 crop */
    expect_composite(r, "shot composite over view",
                     0, 0, 0, 0, 0, 0,   /* base VIEW hero */
                     0, 2, 5, 0, 0, 0);  /* crop SHOT step 5 */
    CHECK(renderer3d_view_ready(r));

    /* Locked (last round): SHOT_LAST fulls, then a crop over SLIDE 3. */
    s.balance[0] = 0;
    s.slide_retracted[0] = true;
    renderer3d_trigger_shot(r, 0, 8000);
    CHECK(do_draw(r, &s, 8040, 0.0f, true));   /* step 1 shared with SHOT */
    expect_frame(r, "locked shared step 1", 0, 2, 1, 0, 0, 0);
    CHECK(do_draw(r, &s, 8100, 0.0f, true));   /* step 2 -> SHOT_LAST full */
    expect_frame(r, "locked full step 2", 0, 3, 2, 0, 0, 0);
    CHECK(do_draw(r, &s, 8165, 0.0f, true));   /* step 4 -> SHOT full */
    expect_frame(r, "locked full step 4", 0, 2, 4, 0, 0, 0);
    CHECK(do_draw(r, &s, 8300, 0.0f, true));   /* step 5 crop over SLIDE 3 */
    expect_composite(r, "locked composite over slide",
                     0, 6, 3, 0, 0, 0,   /* base SLIDE 3 */
                     0, 3, 5, 0, 0, 0);  /* crop SHOT_LAST step 5 */
    renderer3d_reset_effects(r);
    s.slide_retracted[0] = false;

    /* Crops away from the low corner: the largest box sits at (280,160). */
    renderer3d_trigger_shot(r, 0, 8500);
    CHECK(do_draw(r, &s, 9345, 0.0f, true));   /* age 845 -> step 11 */
    expect_composite(r, "large crop at high coordinates",
                     0, 0, 0, 0, 0, 0,
                     0, 2, 11, 0, 0, 0);
    renderer3d_reset_effects(r);

    /* Faded pistol tail: degenerate 1x1 casing crop. */
    exhibit_state_t s1 = base_state(1);
    renderer3d_trigger_shot(r, 1, 9500);
    CHECK(do_draw(r, &s1, 10345, 0.0f, true));
    expect_composite(r, "1x1 tail crop over view",
                     1, 0, 0, 0, 0, 0,
                     1, 2, 11, 0, 0, 0);
    renderer3d_reset_effects(r);

    /* The revolver ejects no brass: every casing crop is degenerate. */
    exhibit_state_t s3 = base_state(3);
    renderer3d_trigger_shot(r, 3, 10500);
    CHECK(do_draw(r, &s3, 10800, 0.0f, true));   /* age 300 -> step 5 */
    expect_composite(r, "revolver 1x1 crop over view",
                     3, 0, 0, 0, 0, 0,
                     3, 2, 5, 0, 0, 0);
    renderer3d_reset_effects(r);
}

static void test_slide_and_sway(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 0, false);
    exhibit_state_t s = base_state(0);
    s.balance[0] = 0;

    /* Detent drag snaps the slide; levels map through round(slide / .88 * 3).
     * The slide is not latched here, so the drag alone sets the target. */
    s.slide_retracted[0] = false;
    do_draw_detent(r, &s, 1.0f, 9000, 0.016f);
    expect_frame(r, "slide level 3", 0, 6, 3, 0, 0, 0);
    do_draw_detent(r, &s, 0.5f, 9016, 0.016f);
    expect_frame(r, "slide level 2", 0, 6, 2, 0, 0, 0);
    do_draw_detent(r, &s, 0.3f, 9032, 0.016f);
    expect_frame(r, "slide level 1", 0, 6, 1, 0, 0, 0);

    /* Rising rate 24 precision: one 10 ms step from a snapped zero. */
    s.slide_retracted[0] = true;
    renderer3d_on_model_changed(r, 0, false);   /* zeroes slide */
    do_draw(r, &s, 9200, 0.01f, true);
    float slide = 0.88f * (1.0f - expf(-24.0f * 0.01f));
    int level = (int)lround(slide / 0.88f * 3.0f);
    if (level < 1) level = 1;
    CHECK_MSG(level == 1, "rising rate lands on level 1");
    expect_frame(r, "slide level 1 rate 24", 0, 6, 1, 0, 0, 0);

    /* Released but still retracted: the slide rests open at level 3. */
    do_draw_detent(r, &s, 0.0f, 9300, 1.0f);
    expect_frame(r, "slide rest level 3", 0, 6, 3, 0, 0, 0);

    /* Sway on a loaded magazine model; rate 10 needs a few frames. */
    exhibit_state_t w = base_state(0);
    uint32_t now = 9500;
    for (int i = 0; i < 8; ++i) {
        now += 16;
        do_draw_detent(r, &w, 0.6f, now, 0.016f);
    }
    expect_frame(r, "sway half step 2", 0, 7, 2, 0, 0, 0);
    for (int i = 0; i < 40; ++i) {
        now += 16;
        do_draw_detent(r, &w, 1.0f, now, 0.016f);
    }
    expect_frame(r, "sway full step 3", 0, 7, 3, 0, 0, 0);
    for (int i = 0; i < 40; ++i) {
        now += 16;
        do_draw_detent(r, &w, -0.5f, now, 0.016f);
    }
    expect_frame(r, "sway negative half step 1", 0, 7, 1, 0, 0, 0);

    /* Settled drag returns to the assembled view. */
    for (int i = 0; i < 120; ++i) {
        now += 16;
        do_draw_detent(r, &w, 0.0f, now, 0.016f);
    }
    expect_frame(r, "sway settled to view", 0, 0, 0, 0, 0, 0);
}

/* Revolver dial: a detent drag turns the cylinder with the finger. */
static void test_dial(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 3, false);
    exhibit_state_t s = base_state(3);
    CHECK(do_draw(r, &s, 20000, 0.0f, true));
    expect_frame(r, "revolver seated drum", 3, 0, 0, 0, 0, 0);

    /* The drum turns by the drag fraction of a chamber and repeats every
     * chamber, so the chamber count only matters through its fraction. */
    static const struct { int steps; float drag; int step; } cases[] = {
        {0, 0.0625f, 1}, {0, 0.2f, 2}, {0, 0.3f, 2}, {0, 0.4f, 3}, {0, 0.5f, 4},
        {0, 0.75f, 6}, {0, 0.93f, 7}, {0, 0.99f, 0}, {0, 1.0f, 0},
        {0, -0.03f, 0}, {0, -0.125f, 7}, {0, -0.5f, 4}, {0, -0.8f, 2}, {0, -0.96f, 0},
        {3, 0.3f, 2}, {5, 0.87f, 7}, {6, 0.5f, 4}, {6, 0.0f, 0},
    };
    uint32_t now = 20100;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        s.cylinder_steps = (int8_t)cases[i].steps;
        do_draw_detent(r, &s, cases[i].drag, now, 0.016f);
        now += 16;
        if (cases[i].step == 0) {
            expect_frame(r, "dial seated within half a step", 3, 0, 0, 0, 0, 0);
        } else {
            expect_composite(r, "dial crop over view", 3, 0, 0, 0, 0, 0,
                             3, 10, cases[i].step, 0, 0, 0);
        }
    }

    /* Released: the drum settles onto the chamber count at rate 38. */
    renderer3d_on_model_changed(r, 3, false);   /* drum back at zero */
    s.cylinder_steps = 1;
    CHECK(do_draw(r, &s, 21000, 0.02f, true));
    expect_composite(r, "dial settling one tick", 3, 0, 0, 0, 0, 0, 3, 10, 4, 0, 0, 0);
    CHECK(do_draw(r, &s, 21020, 0.02f, true));
    expect_composite(r, "dial settling two ticks", 3, 0, 0, 0, 0, 0, 3, 10, 6, 0, 0, 0);
    for (int i = 0; i < 20; ++i) do_draw(r, &s, 21040u + (uint32_t)i * 20u, 0.02f, true);
    expect_frame(r, "dial seated on the chamber", 3, 0, 0, 0, 0, 0);

    /* The turned drum rides on the assembled view of the same pose. */
    s.cylinder_steps = 3;
    uint32_t us = 0;
    CHECK(renderer3d_draw(r, &s, pose_quat(0.0f, 12.0f), 0.3f, true, 22000, 0.016f, true, &us));
    expect_composite(r, "dial crop over the yawed view", 3, 0, 0, 0, 0, 12, 3, 10, 2, 0, 0, 12);

    /* Exploded: the dial gives way to the orbit view. */
    s.mode = MODE_EXPLODED;
    renderer3d_on_model_changed(r, 3, true);
    CHECK(do_draw(r, &s, 23000, 0.0f, true));
    expect_frame(r, "no dial on the exploded view", 3, 9, 0, 0, 0, 0);
    s.mode = MODE_INTERACTIVE;
    renderer3d_on_model_changed(r, 3, false);

    /* A pinned dial crop holds as base + crop like any other crop record. */
    s.cylinder_steps = 0;
    renderer3d_debug_hold(r, 10, 3, 0, 0, 5, 0);
    CHECK(do_draw(r, &s, 24000, 0.016f, true));
    expect_composite(r, "debug hold dial crop over view", 3, 0, 0, 0, 0, 0, 3, 10, 5, 0, 0, 0);
    CHECK(renderer3d_view_ready(r));
    renderer3d_debug_release(r);
    CHECK(do_draw(r, &s, 24100, 0.016f, true));
    expect_frame(r, "released to the seated drum", 3, 0, 0, 0, 0, 0);
}

static void test_fallback_and_black(renderer3d_t *r)
{
    static uint16_t zeros[RENDER_W * RENDER_H];

    /* Model switch with a pending decode: black, never another model. */
    renderer3d_on_model_changed(r, 1, true);
    exhibit_state_t s = base_state(1);
    s.mode = MODE_EXPLODED;
    jpeg_stub_delay_next_ms = 600;
    int64_t t0 = esp_timer_get_time();
    CHECK(do_draw_pose(r, &s, pose_quat(0.0f, 0.0f), 11000, 0.0f, false));
    CHECK_MSG(esp_timer_get_time() - t0 < 300000, "non-immediate draw did not stall");
    CHECK_MSG(crc_of(renderer3d_framebuffer(r)) == crc_of(zeros), "black on pending model");
    CHECK(!renderer3d_view_ready(r));

    sleep_ms(700);
    CHECK(do_draw_pose(r, &s, pose_quat(0.0f, 0.0f), 11200, 0.0f, true));
    expect_frame(r, "model 1 xview hero", 1, 9, 0, 0, 0, 0);
    CHECK(renderer3d_view_ready(r));

    /* Same family at another pose while the wanted pose decodes: the nearest
     * cached XVIEW keeps showing. */
    jpeg_stub_delay_next_ms = 600;
    do_draw_pose(r, &s, pose_quat(0.0f, 12.0f), 11300, 0.0f, false);
    expect_frame(r, "family fallback keeps hero", 1, 9, 0, 0, 0, 0);
    CHECK(!renderer3d_view_ready(r));
    sleep_ms(700);
    CHECK(do_draw_pose(r, &s, pose_quat(0.0f, 12.0f), 11400, 0.0f, true));
    expect_frame(r, "xview at yaw 12", 1, 9, 0, 0, 0, 12);
    CHECK(renderer3d_view_ready(r));

    /* Panning on: the fallback is the nearest cached pose, a visible change. */
    jpeg_stub_delay_next_ms = 600;
    do_draw_pose(r, &s, pose_quat(0.0f, -12.0f), 11500, 0.0f, false);
    expect_frame(r, "family fallback nearest cached", 1, 9, 0, 0, 0, 0);
    CHECK(!renderer3d_view_ready(r));
    sleep_ms(700);
    CHECK(do_draw_pose(r, &s, pose_quat(0.0f, -12.0f), 11600, 0.0f, true));
    expect_frame(r, "xview at yaw -12", 1, 9, 0, 0, 0, -12);
    CHECK(renderer3d_view_ready(r));

    /* Picker pending: nothing else may appear in the selector. */
    exhibit_state_t p = base_state(1);
    p.candidate = 1;
    jpeg_stub_delay_next_ms = 400;
    do_draw(r, &p, 11700, 0.0f, false);
    CHECK_MSG(crc_of(renderer3d_framebuffer(r)) == crc_of(zeros), "black while picker pending");
    CHECK(!renderer3d_view_ready(r));
    sleep_ms(500);
    CHECK(do_draw(r, &p, 11800, 0.0f, true));
    expect_frame(r, "picker of model 1", 1, 1, 0, 0, 126, 0);
    CHECK(renderer3d_view_ready(r));
    p.candidate = -1;
}

static void test_sticky_and_eviction(renderer3d_t *r)
{
    /* Prime the sticky set via a locked shot. */
    renderer3d_on_model_changed(r, 0, false);
    exhibit_state_t s = base_state(0);
    s.balance[0] = 0;
    s.slide_retracted[0] = true;
    renderer3d_trigger_shot(r, 0, 12000);
    CHECK(do_draw(r, &s, 12300, 0.0f, true));
    expect_composite(r, "locked composite primed",
                     0, 6, 3, 0, 0, 0,
                     0, 3, 5, 0, 0, 0);
    renderer3d_reset_effects(r);

    /* Churn the LRU pool with exploded pans over every XVIEW pose. */
    renderer3d_on_model_changed(r, 0, true);
    s.mode = MODE_EXPLODED;
    for (int pitch = -10; pitch <= 10; pitch += 10) {
        for (int yaw = -12; yaw <= 12; yaw += 12) {
            do_draw_pose(r, &s, pose_quat((float)pitch, (float)yaw), 12400, 0.0f, true);
        }
    }

    /* Sticky frames follow the pose, so re-prime at the rest pose first; a
     * second identical draw must then decode nothing (LRU churn never touches
     * the sticky slots). The worker finishes the rest-pose prefetch in the
     * background, so wait for it to go quiet before sampling the count. */
    renderer3d_on_model_changed(r, 0, false);
    s.mode = MODE_INTERACTIVE;
    s.slide_retracted[0] = true;
    if (getenv("JPEG_STUB_TRACE")) fprintf(stderr, "MARK re-prime\n");
    renderer3d_trigger_shot(r, 0, 13000);
    CHECK(do_draw(r, &s, 13300, 0.0f, true));
    expect_composite(r, "sticky composite after churn",
                     0, 6, 3, 0, 0, 0,
                     0, 3, 5, 0, 0, 0);
    settle_worker();
    long before = jpeg_stub_decode_count;
    if (getenv("JPEG_STUB_TRACE")) fprintf(stderr, "MARK sticky-repeat before=%ld\n", before);
    renderer3d_trigger_shot(r, 0, 13400);
    /* Same age, same composite: no pixel change is the correct outcome. */
    do_draw(r, &s, 13700, 0.0f, true);
    expect_composite(r, "sticky composite repeat",
                     0, 6, 3, 0, 0, 0,
                     0, 3, 5, 0, 0, 0);
    CHECK_MSG(jpeg_stub_decode_count == before, "sticky set never re-decoded under churn");
    renderer3d_reset_effects(r);

    /* LRU frames were recycled: the first swept XVIEW needs a re-decode. */
    renderer3d_on_model_changed(r, 0, true);
    s.mode = MODE_EXPLODED;
    before = jpeg_stub_decode_count;
    CHECK(do_draw_pose(r, &s, pose_quat(-10.0f, -12.0f), 13400, 0.0f, true));
    CHECK_MSG(jpeg_stub_decode_count > before, "evicted LRU frame re-decoded");
    s.mode = MODE_INTERACTIVE;
}

static void test_torn_refill(renderer3d_t *r)
{
    /* Fill the LRU pool with XVIEW poses of model 2; (0,12) goes first so it
     * ends up as both the nearest cached pose and the oldest slot. */
    renderer3d_on_model_changed(r, 2, true);
    exhibit_state_t s = base_state(2);
    s.mode = MODE_EXPLODED;
    static const int order[][2] = {
        {0, 12}, {-10, -12}, {-10, 0}, {-10, 12},
        {0, -12}, {0, 0}, {10, 0}, {10, -12},
    };
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        do_draw_pose(r, &s, pose_quat((float)order[i][0], (float)order[i][1]), 12000, 0.0f, true);
    }

    /* The miss parks the (0,12) slot for a slow decode: the immediate draw
     * times out and its fallback must skip the parked frame entirely. */
    jpeg_stub_delay_next_ms = 800;
    CHECK(do_draw_pose(r, &s, pose_quat(10.0f, 12.0f), 12100, 0.0f, true));
    expect_frame(r, "fallback skips the parked slot", 2, 9, 0, 0, 10, 0);
    CHECK(!renderer3d_view_ready(r));

    sleep_ms(900);
    CHECK(do_draw_pose(r, &s, pose_quat(10.0f, 12.0f), 12200, 0.0f, true));
    expect_frame(r, "parked slot now serves the new pose", 2, 9, 0, 0, 10, 12);
    CHECK(renderer3d_view_ready(r));
}

static void test_debug_hold(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 2, false);
    exhibit_state_t s = base_state(2);
    CHECK(do_draw(r, &s, 14000, 0.0f, true));
    expect_frame(r, "model 2 view", 2, 0, 0, 0, 0, 0);

    renderer3d_debug_hold(r, 2, 2, 0, 0, 3, 0);   /* ATLAS_SHOT step 3 */
    CHECK(do_draw(r, &s, 14100, 0.016f, true));
    expect_frame(r, "debug hold shot step 3", 2, 2, 3, 0, 0, 0);
    CHECK(renderer3d_view_ready(r));
    do_draw(r, &s, 14200, 0.016f, false);
    expect_frame(r, "debug hold steady", 2, 2, 3, 0, 0, 0);

    renderer3d_debug_release(r);
    CHECK(do_draw(r, &s, 14300, 0.016f, true));
    expect_frame(r, "released to view", 2, 0, 0, 0, 0, 0);

    /* Crop records hold as base + crop at the same pose. */
    renderer3d_debug_hold(r, 3, 0, 0, 0, 5, 0);   /* SHOT_LAST crop step 5 */
    CHECK(do_draw(r, &s, 14400, 0.016f, true));
    expect_composite(r, "debug hold crop over slide",
                     0, 6, 3, 0, 0, 0,
                     0, 3, 5, 0, 0, 0);
    CHECK(renderer3d_view_ready(r));
    renderer3d_debug_hold(r, 2, 3, 0, 0, 5, 0);   /* revolver 1x1 SHOT crop */
    CHECK(do_draw(r, &s, 14500, 0.016f, true));
    expect_composite(r, "debug hold degenerate crop over view",
                     3, 0, 0, 0, 0, 0,
                     3, 2, 5, 0, 0, 0);
    renderer3d_debug_release(r);
    CHECK(do_draw(r, &s, 14600, 0.016f, true));
    expect_frame(r, "released again to view", 2, 0, 0, 0, 0, 0);

    /* A hold on a record the atlas lacks falls through cleanly. */
    renderer3d_debug_hold(r, 4, 3, 0, 0, 0, 0);   /* SWAP on the revolver */
    exhibit_state_t s3 = base_state(3);
    CHECK(do_draw(r, &s3, 14700, 0.0f, true));
    expect_frame(r, "missing hold falls through", 3, 0, 0, 0, 0, 0);
    renderer3d_debug_release(r);
}

static void test_startup_checks(renderer3d_t *r)
{
    renderer3d_on_model_changed(r, 0, false);
    /* Idle draws spaced beyond CHECK_IDLE_MS let the worker run the checks. */
    exhibit_state_t s = base_state(0);
    for (int i = 0; i < 40; ++i) {
        do_draw(r, &s, 15000u + (uint32_t)i * 160u, 0.0f, false);
        sleep_ms(160);
        if (host_log_contains("checks complete passed=32/32")) break;
    }
    CHECK(host_log_contains("checks complete passed=32/32"));
    CHECK(host_log_contains("check kind=view model=0"));
    CHECK(host_log_contains("check kind=picker model=3"));
    CHECK(host_log_contains("check kind=swap model=2"));
    CHECK(host_log_contains("check kind=slots model=3"));
    CHECK(host_log_contains("check kind=dial model=3"));
}

/* ------------------------------------------------------------------ */
/* Validation failures                                                 */
/* ------------------------------------------------------------------ */

static void patch_magic(uint8_t *b, size_t n)
{
    (void)n;
    b[3] = '1';   /* VAT1 */
}

static void patch_width(uint8_t *b, size_t n)
{
    (void)n;
    b[4] = 0xdf;  /* 479 */
}

static void patch_count_zero(uint8_t *b, size_t n)
{
    (void)n;
    memset(b + 8, 0, 4);
}

static void patch_offset(uint8_t *b, size_t n)
{
    (void)n;
    memset(b + 12 + 7, 0, 4);   /* first record offset -> 0 (inside the table) */
}

static void patch_length(uint8_t *b, size_t n)
{
    (void)n;
    memset(b + 12 + 11, 0xff, 4);   /* first record length -> beyond the file */
}

static void patch_first_sof2(uint8_t *b, size_t n)
{
    (void)n;
    uint32_t offset = (uint32_t)b[12 + 7] | ((uint32_t)b[12 + 8] << 8) |
                      ((uint32_t)b[12 + 9] << 16) | ((uint32_t)b[12 + 10] << 24);
    for (uint32_t i = 0; offset + i + 1 < bin_size && i < 400; ++i) {
        if (b[offset + i] == 0xff && b[offset + i + 1] == 0xc0) {
            b[offset + i + 1] = 0xc2;   /* progressive */
            return;
        }
    }
}

static void patch_slide_away(uint8_t *b, size_t n)
{
    /* Move every model 0 SLIDE record to the revolver so model 0 misses the
     * required SLIDE coverage (no duplicate poses arise). */
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off] == 0 && b[off + 1] == 6) b[off] = 3;
    }
}

static void patch_duplicate(uint8_t *b, size_t n)
{
    /* Turn a model 0 VIEW oblique into the hero pose: duplicate record. */
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off] == 0 && b[off + 1] == 0 && b[off + 2] == 0 &&
            b[off + 3] == 0xF4 && b[off + 4] == 0xFF) {
            b[off + 3] = 0;   /* yaw -12 -> 0 */
            b[off + 4] = 0;
            return;
        }
    }
}

static void patch_crop_out(uint8_t *b, size_t n)
{
    (void)n;
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off + 17] != 0) {
            b[off + 18] = 255;   /* crop height leaves the frame */
            return;
        }
    }
}

static void patch_half_crop(uint8_t *b, size_t n)
{
    (void)n;
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off + 17] != 0) {
            b[off + 18] = 0;   /* crop w set, h zero */
            return;
        }
    }
}

static void patch_dial_to_pistol(uint8_t *b, size_t n)
{
    /* Only the revolver has a drum: a dial record on a magazine model is out
     * of range. */
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off] == 3 && b[off + 1] == 10) {
            b[off] = 0;
            return;
        }
    }
}

static void patch_dial_step_zero(uint8_t *b, size_t n)
{
    /* Step 0 is the assembled view itself and is not stored. */
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off] == 3 && b[off + 1] == 10) {
            b[off + 5] = 0;
            return;
        }
    }
}

static void patch_dial_away(uint8_t *b, size_t n)
{
    /* File every dial record as a VIEW crop at its own unused yaw: no
     * duplicates, but the revolver loses its required dial coverage. */
    int taken = 0;
    for (size_t off = 12; off + 20 <= n; off += 20) {
        if (b[off + 1] == 10) {
            b[off + 1] = 0;
            int yaw = 200 + taken++;   /* clear of every recorded pose */
            b[off + 3] = (uint8_t)(yaw & 0xff);
            b[off + 4] = (uint8_t)(yaw >> 8);
        }
    }
}

static void test_validation(const char *path)
{
    load_bin(path);
    parse_bin();
    renderer3d_t *good = renderer3d_create();
    CHECK_MSG(good != NULL, "synthetic atlas validates");
    renderer3d_destroy(good);
    CHECK_MSG(host_psram_bytes == 0, "destroy releases all PSRAM");

    static const struct {
        const char *name;
        void (*fn)(uint8_t *, size_t);
    } cases[] = {
        {"bad magic", patch_magic},
        {"wrong width", patch_width},
        {"zero count", patch_count_zero},
        {"offset into table", patch_offset},
        {"length past file", patch_length},
        {"progressive jpeg", patch_first_sof2},
        {"missing slide records", patch_slide_away},
        {"duplicate pose", patch_duplicate},
        {"crop leaves frame", patch_crop_out},
        {"half crop", patch_half_crop},
        {"dial on a pistol", patch_dial_to_pistol},
        {"dial step zero", patch_dial_step_zero},
    };
    uint8_t *golden = malloc(bin_size);
    if (!golden) exit(2);
    memcpy(golden, bin_buffer, bin_size);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memcpy(bin_buffer, golden, bin_size);
        cases[i].fn(bin_buffer, bin_size);
        char what[160];
        snprintf(what, sizeof(what), "create rejects: %s", cases[i].name);
        CHECK_MSG(renderer3d_create() == NULL, what);
        snprintf(what, sizeof(what), "failed create leaks PSRAM: %s", cases[i].name);
        CHECK_MSG(host_psram_bytes == 0, what);
    }
    memcpy(bin_buffer, golden, bin_size);
    patch_dial_away(bin_buffer, bin_size);
    CHECK_MSG(renderer3d_create() == NULL, "create rejects: missing dial records");
    CHECK_MSG(host_log_contains("VAT2 missing ATLAS_DIAL step"), "missing dial coverage is reported");
    CHECK_MSG(host_psram_bytes == 0, "failed create leaks PSRAM: missing dial records");
    free(golden);
}

/* ------------------------------------------------------------------ */

static int print_summary(void)
{
    printf("\n== %d checks, %d failures ==\n", checks_run, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <vat2.bin>\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    expected_fb = malloc(RENDER_W * RENDER_H * sizeof(uint16_t));
    if (!expected_fb) return 2;

    load_bin(argv[1]);
    parse_bin();

    printf("atlas: %d records, %zu bytes\n", trec_count, bin_size);
    renderer3d_t *r = renderer3d_create();
    CHECK_MSG(r != NULL, "renderer create");
    if (!r) return print_summary();
    CHECK_MSG(host_psram_peak <= 7000000u, "psram budget of 7.0 MB");
    printf("psram: live=%zu peak=%zu\n", host_psram_bytes, host_psram_peak);

    test_picker_and_view(r);
    test_spread_lerp(r);
    test_swap(r);
    test_slots(r);
    test_shot(r);
    test_slide_and_sway(r);
    test_dial(r);
    test_fallback_and_black(r);
    test_sticky_and_eviction(r);
    test_torn_refill(r);
    test_debug_hold(r);
    test_startup_checks(r);

    const uint16_t *fb = renderer3d_framebuffer(r);
    renderer3d_destroy(r);
    CHECK_MSG(fb != NULL, "framebuffer was stable");
    CHECK_MSG(host_psram_bytes == 0, "destroy releases all PSRAM");

    test_validation(argv[1]);

    return print_summary();
}
