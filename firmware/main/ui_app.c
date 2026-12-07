/* Exhibit UI and input surface, ported from web/src/main.ts. The state machine
 * lives in exhibit_state.c (a port of web/src/state.ts); this file wires the
 * stage gestures, physical keys, diagnostics and the 480x480 chrome so the
 * device behaves like the web simulator. */

#include "ui_app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_audio.h"
#include "board_display.h"
#include "board_hw.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "exhibit_atlas.h"
#include "exhibit_orbit.h"
#include "exhibit_state.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "renderer3d.h"
#include "ui_fonts.h"

enum {
    SCREEN_W = 480, SCREEN_H = 480,
    HEADER_H = 80, FOOTER_Y = HEADER_H + RENDER_H,
    INSET = 21, WHEEL_W = SCREEN_W - 2 * INSET, ROW_H = 29,
    /* Web input thresholds from main.ts / state.ts. */
    GESTURE_SLOP = 12,          /* gestureAxis: hypot(dx, dy) < 12 has no axis */
    PULSE_TAP_MS = 600,         /* quick no-axis release fires */
    DETENT_STROKE_PX = 48,      /* DetentDrag: one stop per 48 px stroke */
    SLIDE_DRAG_PX = 105,        /* plain slide drag: clamp(dx / 105) */
    TOUCH_SLOP = 8, SWIPE_DISTANCE = 15, PICKER_TAP_MS = 550,
    EXPLODED_NOTICE_MS = 2500,
    INK = 0xf3efe6, MUTED = 0xb5b6af, AMBER = 0xf2b66b,
};
_Static_assert(RENDER_W == SCREEN_W && RENDER_H == 320, "The exhibit requires the 480x320 stage atlas");

static const char *TAG = "ui_app";
static exhibit_state_t s_state;
static exhibit_orbit_t s_orbit;
static renderer3d_t *s_renderer;
static lv_timer_t *s_timer;
static lv_obj_t *s_root, *s_stage, *s_stage_image, *s_picker;
static lv_obj_t *s_header, *s_footer, *s_header_art, *s_mode, *s_tally, *s_title, *s_sound_icon, *s_feedback, *s_loading;
static lv_obj_t *s_balance, *s_balance_label, *s_count, *s_slots[EXHIBIT_MAX_BALANCE];
static lv_obj_t *s_ammo_modes, *s_reload_btn, *s_unlimited_btn, *s_explode_btn, *s_explode_label;
static lv_obj_t *s_icon_layers, *s_icon_bars[3], *s_icon_box;
static lv_obj_t *s_position, *s_wheel, *s_track, *s_rows[3];
static lv_image_dsc_t s_stage_dsc, s_header_dsc;
static uint16_t *s_header_pixels;
static int s_header_palette = -1;

static uint32_t s_imu_samples, s_prev_ms, s_notice_until;
static char s_notice_text[64];
static bool s_rebase_next_sample = true;
static bool s_waiting_for_view, s_load_warning, s_ui_valid;
static uint32_t s_requested_ms, s_ui_key;
static float s_drag_amount;
static bool s_debug_active, s_asleep_hold;
static bool s_debug_fire;          /* diagnostics: hold the shot at s_debug_fire_age */
static uint16_t s_debug_fire_age;
static exhibit_state_t s_resume_state;
static quat_t s_resume_pose, s_debug_pose;
static uint32_t s_debug_touch_epoch;
static uint32_t s_stats_ms, s_ticks, s_draws;
static uint64_t s_draw_us;

/* One web pointer at a time. */
typedef enum { TOUCH_NONE, TOUCH_STAGE, TOUCH_WHEEL, TOUCH_PREVIEW } touch_target_t;
typedef enum { AXIS_PENDING, AXIS_X, AXIS_Y } touch_axis_t;

/* Port of the web DetentDrag: one stop per stroke, measured from the furthest
 * point reached after the previous stop. */
typedef struct {
    int anchor;
    int8_t latched;
    float offset;
} detent_drag_t;

static struct {
    touch_target_t target;
    bool interactive; /* mode was interactive at pointerdown */
    touch_axis_t axis;
    lv_point_t start, last;
    uint32_t start_ms;
    detent_drag_t detent; /* revolver dial or empty-slide detent */
    bool detent_tracking;
    detent_drag_t slide_cue; /* plain slide cue drag */
    bool slide_cue_on;
    bool slide_open;
} s_touch;

typedef enum {
    CONTROL_MODELS, CONTROL_CENTER, CONTROL_SOUND,
    CONTROL_EXPLODE, CONTROL_RELOAD, CONTROL_UNLIMITED, CONTROL_BACK,
} control_t;

static void release_debug(bool immediate);
static bool present_current(bool immediate);
static uint8_t adjacent_model(uint8_t index, int direction);

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Web: cue => { if (!state.asleep && !document.hidden) audio.play(cue, state.shownModel.id); } */
static void on_cue(void *ctx, exhibit_cue_t cue)
{
    (void)ctx;
    if (!s_state.asleep && !s_state.muted && !s_debug_active) {
        board_audio_play(cue, exhibit_shown_index(&s_state));
    }
}

static void set_feedback(const char *text)
{
    if (!text) text = "";
    if (strcmp(text, lv_label_get_text(s_feedback)) == 0) return;
    if (!text[0]) {
        lv_label_set_text(s_feedback, "");
        lv_obj_add_flag(s_feedback, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(s_feedback, text);
    lv_obj_remove_flag(s_feedback, LV_OBJ_FLAG_HIDDEN);
}

/* Timed announcement, cleared by endInteraction paths (web statusUntil = 0). */
static void notice(const char *text, uint32_t duration_ms)
{
    snprintf(s_notice_text, sizeof(s_notice_text), "%s", text);
    s_notice_until = now_ms() + duration_ms;
}

static void clear_notice(void)
{
    s_notice_until = 0;
}

static lv_image_dsc_t rgb565_image(const void *pixels, uint16_t w, uint16_t h)
{
    return (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = w, .h = h, .stride = w * sizeof(uint16_t)},
        .data_size = (uint32_t)w * h * sizeof(uint16_t), .data = pixels,
    };
}

static unsigned header_channel(uint8_t from, uint8_t to, float t, uint8_t highlight,
                               float sheen, unsigned maximum, unsigned bias)
{
    float value = from + (to - from) * t;
    value += (highlight - value) * sheen;
    unsigned scaled = (unsigned)(value + 0.5f) * maximum;
    return (scaled + scaled / 255u + bias) >> 8;
}

/* Continue the web lighting with the stage decoder's native RGB565 quantization.
 * Stage row zero follows screen row 79, exactly ten 8-row Bayer periods. */
static void update_header_light(bool lighter)
{
    if (s_header_palette == (int)lighter) return;
    s_header_palette = lighter;
    static const uint8_t bayer[8][8] = {
        { 0, 48, 12, 60,  3, 51, 15, 63}, {32, 16, 44, 28, 35, 19, 47, 31},
        { 8, 56,  4, 52, 11, 59,  7, 55}, {40, 24, 36, 20, 43, 27, 39, 23},
        { 2, 50, 14, 62,  1, 49, 13, 61}, {34, 18, 46, 30, 33, 17, 45, 29},
        {10, 58,  6, 54,  9, 57,  5, 53}, {42, 26, 38, 22, 41, 25, 37, 21},
    };
    const lv_color_t colors[] = {
        lv_color_hex(lighter ? 0x797d78 : 0x585c59), lv_color_hex(lighter ? 0x686e69 : 0x454a48),
        lv_color_hex(lighter ? 0x484e4b : 0x363a39), lv_color_hex(0x292d2d), lv_color_hex(0x1d2021),
    };
    const float stops[] = {0.0f, 0.27f, 0.56f, 0.84f, 1.0f};
    uint16_t *pixel = s_header_pixels;
    for (unsigned y = 0; y < HEADER_H; ++y) {
        float py = (y + 0.5f) / SCREEN_H;
        float dy = (py - 0.43f) / 0.57f;
        for (unsigned x = 0; x < SCREEN_W; ++x) {
            float px = (x + 0.5f) / SCREEN_W;
            float dx = (px - 0.46f) / 0.54f;
            float r = sqrtf((dx * dx + dy * dy) * 0.5f);
            unsigned i = 0;
            while (i < 3 && r > stops[i + 1]) ++i;
            float t = (r - stops[i]) / (stops[i + 1] - stops[i]);
            float sheen = (12.0f / 255) * fmaxf(0, 1 - (px * 0.318f + py * 0.682f) / 0.28f);
            unsigned bias = 254u - 4u * bayer[y & 7][x & 7];
            lv_color_t a = colors[i], b = colors[i + 1];
            unsigned red   = header_channel(a.red, b.red, t, 0xf2, sheen, 31, bias);
            unsigned green = header_channel(a.green, b.green, t, 0xef, sheen, 63, bias);
            unsigned blue  = header_channel(a.blue, b.blue, t, 0xdf, sheen, 31, bias);
            *pixel++ = (uint16_t)((red << 11) | (green << 5) | blue);
        }
    }
    lv_obj_invalidate(s_header_art);
}

static void update_imu(void)
{
    quat_t sample;
    bool valid;
    uint32_t samples;
    board_hw_get_imu(&sample, &valid, &samples);
    if (!valid || samples == s_imu_samples) return;
    s_imu_samples = samples;
    if (s_rebase_next_sample) {
        s_orbit.base = exhibit_orbit_facing(&s_orbit);
        exhibit_orbit_set_device(&s_orbit, sample);
        s_orbit.reference = s_orbit.source;
        s_rebase_next_sample = false;
    } else {
        exhibit_orbit_set_device(&s_orbit, sample);
    }
}

static float clampf(float value, float low, float high)
{
    return value < low ? low : value > high ? high : value;
}

/* web DetentDrag.move: 0 while |offset| < 1, then one +-1 stop per stroke. */
static int detent_move(detent_drag_t *d, int x)
{
    if (d->latched == 1) d->anchor = d->anchor > x ? d->anchor : x;
    if (d->latched == -1) d->anchor = d->anchor < x ? d->anchor : x;
    d->offset = (float)(x - d->anchor) / DETENT_STROKE_PX;
    if (fabsf(d->offset) < 1.0f) return 0;
    d->latched = d->offset > 0 ? 1 : -1;
    d->anchor = x;
    d->offset = 0.0f;
    return d->latched;
}

static bool draw_stage(uint32_t time, float dt, bool immediate)
{
    quat_t pose = quat_identity();
    if (!exhibit_selecting(&s_state)) {
        pose = s_debug_active ? s_debug_pose : exhibit_orbit_perspective(&s_orbit, s_state.mode == MODE_EXPLODED);
    }
    /* Keep re-anchoring the running shot so every draw presents the same age. */
    if (s_debug_active && s_debug_fire) {
        renderer3d_trigger_shot(s_renderer, s_state.index, time - s_debug_fire_age);
    }
    uint32_t elapsed_us = 0;
    if (!renderer3d_draw(s_renderer, &s_state, pose, s_drag_amount, s_touch.detent_tracking, time, dt,
                         immediate, &elapsed_us)) return false;
    lv_obj_invalidate(s_stage_image);
    ++s_draws;
    s_draw_us += elapsed_us;
    return true;
}

/* ------------------------------------------------------------------ repaint */

static void update_mute(void)
{
    lv_label_set_text_static(s_sound_icon, s_state.muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_color(s_sound_icon, lv_color_hex(s_state.muted ? AMBER : INK), 0);
}

static void mark_ammo_mode(lv_obj_t *button, bool selected)
{
    lv_obj_set_style_bg_color(button, lv_color_hex(selected ? 0x513e28 : 0x171a19), 0);
    lv_obj_set_style_border_color(button, lv_color_hex(selected ? 0xad8250 : 0x171a19), 0);
    lv_obj_set_style_text_color(button, lv_color_hex(selected ? 0xffcf8e : 0xc4c5ba), 0);
}

/* Web paint(): action progress wins, then the timed announcement. */
static void update_feedback(uint32_t now)
{
    const char *message = NULL;
    switch (s_state.action.kind) {
    case ACTION_SWAP: message = "整组补充中"; break;
    case ACTION_SLOTS: message = "逐格补充中"; break;
    case ACTION_FULL: message = "余量已满"; break;
    default: break;
    }
    if (!message && s_notice_until > now) message = s_notice_text;
    set_feedback(message);
}

/* Web #slots: straight dots, dense above ten rounds, a 17x17 ring on the
 * revolver with one 3 px dot per chamber. */
static void update_slots(bool exploded, bool selecting, bool unlimited)
{
    const exhibit_model_t *model = &exhibit_models[s_state.index];
    uint8_t capacity = model->capacity;
    uint8_t remaining = s_state.balance[s_state.index];
    bool circular = model->style == STYLE_REVOLVER;
    bool dense = capacity > 10;
    int width = circular ? 3 : dense ? 3 : 6;
    int gap = dense ? 1 : 2;
    for (unsigned i = 0; i < EXHIBIT_MAX_BALANCE; ++i) {
        bool visible = !exploded && !selecting && !unlimited && i < capacity;
        lv_obj_set_flag(s_slots[i], LV_OBJ_FLAG_HIDDEN, !visible);
        lv_obj_set_style_bg_color(s_slots[i], lv_color_hex(i < remaining ? AMBER : 0x585d57), 0);
        if (!visible) continue;
        if (circular) {
            float angle = (float)i * 60.0f * 3.14159265f / 180.0f;
            int x = 3 + (int)lroundf(8.5f + 6.0f * sinf(angle)) - 1;
            int y = 44 + (int)lroundf(8.5f - 6.0f * cosf(angle)) - 1;
            lv_obj_set_pos(s_slots[i], x, y);
            lv_obj_set_size(s_slots[i], 3, 3);
        } else {
            lv_obj_set_pos(s_slots[i], (int)i * (width + gap), 49);
            lv_obj_set_size(s_slots[i], width, 4);
        }
    }
}

/* Web paint(): everything below runs only when the painted state changed. */
static void repaint(uint32_t now)
{
    bool selecting = exhibit_selecting(&s_state);
    bool exploded = !selecting && s_state.mode == MODE_EXPLODED;
    bool unlimited = s_state.ammo_mode == AMMO_UNLIMITED;
    uint8_t shown = exhibit_shown_index(&s_state);

    uint32_t key = 2166136261u;
#define DIGEST(value) do { key ^= (uint32_t)(value); key *= 16777619u; } while (0)
    DIGEST(s_state.index);
    DIGEST(shown);
    DIGEST(selecting);
    DIGEST(exploded);
    DIGEST(unlimited);
    DIGEST(s_state.balance[s_state.index]);
    for (unsigned i = 0; i < MODEL_COUNT; ++i) DIGEST(s_state.shots[i]);
    DIGEST(s_state.asleep);
    DIGEST(s_state.muted);
    DIGEST(s_state.action.kind);
#undef DIGEST
    if (s_ui_valid && key == s_ui_key) {
        update_feedback(now);
        return;
    }
    s_ui_valid = true;
    s_ui_key = key;

    lv_obj_set_flag(s_header, LV_OBJ_FLAG_HIDDEN, selecting);
    lv_obj_set_flag(s_footer, LV_OBJ_FLAG_HIDDEN, selecting);
    lv_obj_set_flag(s_picker, LV_OBJ_FLAG_HIDDEN, !selecting);
    lv_obj_set_y(s_stage, selecting ? 0 : HEADER_H);
    lv_label_set_text_static(s_title, exhibit_models[shown].name);
    lv_label_set_text_static(s_mode, selecting ? "型号选择" : exploded ? "爆炸视图" : "互动模式");
    lv_label_set_text_fmt(s_tally, "射击 #f2b66b %lu# 次", (unsigned long)s_state.shots[shown]);
    update_header_light(shown == 0);
    if (selecting) {
        /* Wheel rows and the 01 / 04 position, as in the old update_layout. */
        lv_label_set_text_fmt(s_position, "%02u / %02u", (unsigned)(shown + 1u), (unsigned)MODEL_COUNT);
        for (int i = 0; i < 3; ++i) {
            lv_label_set_text_static(s_rows[i], exhibit_models[adjacent_model(shown, i - 1)].name);
        }
    }
    /* Web paint(): the orbit hint replaces the whole balance block, and the
     * ammo modes are hidden, so the hint may span both. */
    lv_obj_set_width(s_balance, exploded ? 208 - INSET : 77);
    lv_label_set_text_static(s_balance_label, exploded ? "转动设备环视" : "余量");
    if (unlimited) lv_label_set_text_static(s_count, "∞");
    else {
        lv_label_set_text_fmt(s_count, "%u / %u", (unsigned)s_state.balance[s_state.index],
                              (unsigned)exhibit_models[s_state.index].capacity);
    }
    lv_obj_set_flag(s_count, LV_OBJ_FLAG_HIDDEN, exploded || selecting);
    update_slots(exploded, selecting, unlimited);
    lv_obj_set_flag(s_ammo_modes, LV_OBJ_FLAG_HIDDEN, exploded || selecting);
    mark_ammo_mode(s_reload_btn, !unlimited);
    mark_ammo_mode(s_unlimited_btn, unlimited);
    lv_label_set_text_static(s_explode_label, exploded ? "收拢" : "展开");
    lv_obj_set_style_border_color(s_explode_btn, lv_color_hex(exploded ? 0xb48c58 : 0x666b64), 0);
    lv_obj_set_style_text_color(s_explode_btn, lv_color_hex(exploded ? 0xffd49c : INK), 0);
    uint32_t icon_color = exploded ? 0xffd49c : (uint32_t)INK;
    for (unsigned i = 0; i < 3; ++i) {
        lv_obj_set_style_bg_color(s_icon_bars[i], lv_color_hex(icon_color), 0);
    }
    lv_obj_set_style_border_color(s_icon_box, lv_color_hex(icon_color), 0);
    lv_obj_set_flag(s_icon_layers, LV_OBJ_FLAG_HIDDEN, exploded);
    lv_obj_set_flag(s_icon_box, LV_OBJ_FLAG_HIDDEN, !exploded);
    update_mute();
    update_feedback(now);
}

/* snap=true also snaps the renderer to the new model/UI surface (spread target,
 * shot cancelled, slide and sway reset) for model or selector changes. Mode
 * toggles pass snap=false so the ATLAS_SPREAD transition keeps playing, like
 * the web's toggleMode, which never resets the scene. */
static bool present_view(bool immediate, bool snap)
{
    uint32_t now = now_ms();
    repaint(now);
    uint8_t index = exhibit_shown_index(&s_state);
    bool selecting = exhibit_selecting(&s_state);
    lv_obj_set_style_bg_color(s_stage, lv_color_hex(selecting || index == 0 ? 0x575d58 : 0x363b39), 0);
    if (snap) {
        renderer3d_on_model_changed(s_renderer, index, !selecting && s_state.mode == MODE_EXPLODED);
    }
    return present_current(immediate);
}

static bool present_current(bool immediate)
{
    uint32_t now = now_ms();
    s_requested_ms = now;
    draw_stage(s_requested_ms, 0.0f, immediate);
    s_waiting_for_view = !renderer3d_view_ready(s_renderer);
    lv_obj_set_flag(s_stage_image, LV_OBJ_FLAG_HIDDEN, s_waiting_for_view);
    lv_obj_add_flag(s_loading, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text_static(s_loading, "载入中");
    s_load_warning = false;
    return !s_waiting_for_view;
}

/* ------------------------------------------------------------- interactions */

static void end_touch(void)
{
    /* finishGesture: drop the drag and release the exploded-mode orbit grip. */
    if (s_touch.target == TOUCH_STAGE && !s_touch.interactive) exhibit_orbit_release(&s_orbit);
    if (s_touch.target == TOUCH_WHEEL) lv_obj_set_y(s_track, 0);
    s_touch.target = TOUCH_NONE;
    s_touch.detent_tracking = false;
    s_touch.slide_cue_on = false;
    s_drag_amount = 0.0f;
}

/* Web endInteraction: reset the touch state, stop the audio, reset effects and
 * drop pending announcements. */
static void end_interaction(void)
{
    end_touch();
    board_audio_stop();
    renderer3d_reset_effects(s_renderer);
    clear_notice();
}

static void cancel_physical_touch(void)
{
    end_touch();
    lv_indev_t *indev = board_display_get_touch();
    if (indev && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) lv_indev_wait_release(indev);
}

/* web triggerPulse */
static void trigger_pulse(void)
{
    if (!exhibit_available(&s_state)) return;
    uint32_t now = now_ms();
    if (exhibit_tap(&s_state, now, on_cue, NULL)) {
        renderer3d_trigger_shot(s_renderer, s_state.index, now);
        draw_stage(now, 0.0f, false);
    } else {
        notice("余量为空", 750);
    }
    repaint(now);
}

/* Holding the old view during browsing also preserves it if the visitor goes back. */
static void open_picker(void)
{
    end_touch();
    lv_obj_set_y(s_track, 0);
    exhibit_orbit_hold(&s_orbit);
    exhibit_open_selector(&s_state, now_ms());
}

static void close_picker_core(bool confirm)
{
    end_touch();
    update_imu();
    exhibit_orbit_release(&s_orbit);
    if (confirm) {
        exhibit_confirm_selection(&s_state, on_cue, NULL);
        exhibit_orbit_reset(&s_orbit);
    } else {
        exhibit_cancel_selection(&s_state);
    }
}

static void close_selector(bool confirm)
{
    if (!exhibit_selecting(&s_state) || s_state.asleep) return;
    end_interaction();
    lv_obj_set_y(s_track, 0);
    close_picker_core(confirm);
    present_view(false, true);
}

/* web switchModel: preview while selecting, otherwise next() */
static void switch_model(uint8_t index)
{
    if (s_state.asleep || index == exhibit_shown_index(&s_state)) return;
    end_interaction();
    if (exhibit_selecting(&s_state)) exhibit_preview(&s_state, index, on_cue, NULL);
    else exhibit_next(&s_state, now_ms(), index, on_cue, NULL);
    present_view(false, true);
}

static uint8_t adjacent_model(uint8_t index, int direction)
{
    return (uint8_t)((index + MODEL_COUNT + direction) % MODEL_COUNT);
}

static void browse(int direction)
{
    switch_model(adjacent_model(exhibit_shown_index(&s_state), direction));
}

/* web pressBoot */
static void press_boot(void)
{
    if (s_state.asleep) return;
    if (exhibit_selecting(&s_state)) {
        browse(1);
        return;
    }
    end_interaction();
    open_picker();
    present_view(false, true);
}

static void apply_mode_toggle(void)
{
    /* Start all-around viewing at the angle currently visible in the limited view. */
    quat_t pose = exhibit_orbit_perspective(&s_orbit, false);
    exhibit_toggle_mode(&s_state, now_ms(), on_cue, NULL);
    exhibit_orbit_reset(&s_orbit);
    if (s_state.mode == MODE_EXPLODED) s_orbit.base = pose;
}

/* web toggleMode */
static void toggle_mode_path(void)
{
    if (s_state.asleep || exhibit_selecting(&s_state)) return;
    end_interaction();
    apply_mode_toggle();
    if (s_state.mode == MODE_EXPLODED) notice("拖动或转板环视 · 按住画面换握", EXPLODED_NOTICE_MS);
    present_view(false, false);
}

/* web pressKey */
static void press_key(void)
{
    if (s_state.asleep) return;
    if (exhibit_selecting(&s_state)) {
        close_selector(true);
        return;
    }
    if (s_state.mode == MODE_EXPLODED) toggle_mode_path();
    end_touch();
    trigger_pulse();
}

/* web recenter */
static void recenter(void)
{
    if (s_state.asleep) return;
    end_touch();
    update_imu();
    exhibit_orbit_reset(&s_orbit);
    draw_stage(now_ms(), 0.0f, true);
    notice("视角已回正", 750);
}

static void set_ammo_mode_path(exhibit_ammo_mode_t mode)
{
    if (s_state.asleep || exhibit_selecting(&s_state) || mode == s_state.ammo_mode) return;
    end_interaction();
    exhibit_set_ammo_mode(&s_state, mode, now_ms());
    present_view(true, false);
}

static void toggle_mute(void)
{
    s_state.muted = !s_state.muted;
    board_audio_set_muted(s_state.muted);
    if (s_state.muted) board_audio_stop();
    repaint(now_ms());
}

static void on_control(lv_event_t *event)
{
    if (s_state.asleep) return;
    if (s_debug_active) {
        release_debug(false);
        return;
    }
    control_t control = (control_t)(uintptr_t)lv_event_get_user_data(event);
    switch (control) {
    case CONTROL_MODELS:
        press_boot();
        return;
    case CONTROL_CENTER:
        recenter();
        return;
    case CONTROL_SOUND:
        toggle_mute();
        return;
    case CONTROL_EXPLODE:
        if (!exhibit_selecting(&s_state)) toggle_mode_path();
        return;
    case CONTROL_RELOAD:
        set_ammo_mode_path(AMMO_RELOAD);
        return;
    case CONTROL_UNLIMITED:
        set_ammo_mode_path(AMMO_UNLIMITED);
        return;
    case CONTROL_BACK:
        if (exhibit_selecting(&s_state)) close_selector(false);
        return;
    default:
        return;
    }
}

/* ------------------------------------------------------------- stage pointer */

static lv_point_t stage_point(lv_point_t screen)
{
    lv_area_t area;
    lv_obj_get_coords(s_stage, &area);
    return (lv_point_t){.x = screen.x - area.x1, .y = screen.y - area.y1};
}

/* web moveStagePointer */
static void track_stage(lv_point_t p)
{
    int dx = p.x - s_touch.start.x;
    int dy = p.y - s_touch.start.y;
    if (s_touch.axis == AXIS_PENDING) {
        if (dx * dx + dy * dy < GESTURE_SLOP * GESTURE_SLOP) return;
        s_touch.axis = abs(dx) >= abs(dy) ? AXIS_X : AXIS_Y;
        if (s_touch.interactive && s_touch.axis == AXIS_X) {
            if (exhibit_models[s_state.index].style == STYLE_REVOLVER) {
                s_touch.detent = (detent_drag_t){.anchor = s_touch.start.x, .latched = 0, .offset = 0};
                s_touch.detent_tracking = true;
            } else if (exhibit_empty_slide(&s_state)) {
                s_touch.detent = (detent_drag_t){.anchor = s_touch.start.x,
                                                 .latched = exhibit_slide_retracted(&s_state) ? 1 : -1,
                                                 .offset = 0};
                s_touch.detent_tracking = true;
            } else {
                s_touch.slide_cue = (detent_drag_t){.anchor = p.x, .latched = dx >= 0 ? 1 : -1, .offset = 0};
                s_touch.slide_cue_on = true;
                s_touch.slide_open = true;
                on_cue(NULL, CUE_SLIDE);
            }
        }
    }
    if (!s_touch.interactive) {
        exhibit_orbit_drag(&s_orbit, (p.x - s_touch.last.x) * 0.0105f, (p.y - s_touch.last.y) * 0.0105f);
    } else if (s_touch.axis == AXIS_X) {
        if (s_touch.detent_tracking) {
            int direction = detent_move(&s_touch.detent, p.x);
            s_drag_amount = s_touch.detent.offset;
            if (direction && exhibit_swipe(&s_state, direction, on_cue, NULL)) {
                char text[48];
                if (exhibit_models[s_state.index].style == STYLE_REVOLVER) {
                    snprintf(text, sizeof(text), "转轮 %u / %u",
                             (unsigned)exhibit_cylinder_index(&s_state) + 1u,
                             (unsigned)exhibit_models[s_state.index].capacity);
                } else {
                    snprintf(text, sizeof(text), "%s",
                             exhibit_slide_retracted(&s_state) ? "滑套已拉开" : "滑套已复位");
                }
                notice(text, 550);
                uint32_t now = now_ms();
                draw_stage(now, 0.0f, false);
                repaint(now);
            }
        } else {
            s_drag_amount = clampf((float)dx / SLIDE_DRAG_PX, -1.0f, 1.0f);
            int stroke = s_touch.slide_cue_on ? detent_move(&s_touch.slide_cue, p.x) : 0;
            if (stroke == 1) {
                s_touch.slide_open = true;
                on_cue(NULL, CUE_SLIDE);
            } else if (stroke == -1) {
                s_touch.slide_open = false;
                on_cue(NULL, CUE_RETURN);
            }
        }
    }
    s_touch.last = p;
}

/* web pointerup */
static void stage_release(lv_point_t p)
{
    uint32_t now = now_ms();
    track_stage(p);
    bool interactive = s_touch.interactive;
    touch_axis_t axis = s_touch.axis;
    bool detent = s_touch.detent_tracking;
    bool slide_open = s_touch.slide_open;
    float drag = s_drag_amount;
    end_touch();
    if (interactive && exhibit_available(&s_state)) {
        if (axis == AXIS_Y) {
            exhibit_refill(&s_state, now, on_cue, NULL);
        } else if (axis == AXIS_X) {
            if (!detent && (slide_open || fabsf(drag) > 0.15f)) on_cue(NULL, CUE_RETURN);
        } else if (now - s_touch.start_ms < PULSE_TAP_MS) {
            trigger_pulse();
        }
    }
    repaint(now);
}

/* Selector wheel drag: move the rows, browse by swipe, tap rows to act. */
static void track_picker(lv_point_t p)
{
    int dx = p.x - s_touch.start.x;
    int dy = p.y - s_touch.start.y;
    if (s_touch.axis == AXIS_PENDING && dx * dx + dy * dy >= TOUCH_SLOP * TOUCH_SLOP) {
        s_touch.axis = abs(dy) >= abs(dx) ? AXIS_Y : AXIS_X;
    }
    if (s_touch.target == TOUCH_WHEEL && s_touch.axis == AXIS_Y) {
        lv_obj_set_y(s_track, LV_CLAMP(-ROW_H, dy, ROW_H));
    }
}

static void on_surface_touch(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESS_LOST) {
        end_touch();
        return;
    }
    if (s_state.asleep || (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED)) return;
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        if (s_debug_active) {
            release_debug(false);
            return;
        }
        if (s_touch.target != TOUCH_NONE) return; /* web: one pointer at a time */
        if (exhibit_selecting(&s_state)) {
            s_touch.target = lv_event_get_current_target(event) == s_wheel ? TOUCH_WHEEL : TOUCH_PREVIEW;
        } else {
            bool interactive = s_state.mode == MODE_INTERACTIVE;
            if (interactive && !exhibit_available(&s_state)) return;
            s_touch.target = TOUCH_STAGE;
            s_touch.interactive = interactive;
            if (!interactive) exhibit_orbit_hold(&s_orbit);
            p = stage_point(p);
        }
        s_touch.start = s_touch.last = p;
        s_touch.start_ms = now_ms();
        s_touch.axis = AXIS_PENDING;
        s_touch.detent_tracking = false;
        s_touch.slide_cue_on = false;
        s_touch.slide_open = false;
        return;
    }
    touch_target_t target = s_touch.target;
    if (target == TOUCH_NONE) return;
    if (target == TOUCH_STAGE) {
        lv_point_t sp = stage_point(p);
        if (code == LV_EVENT_PRESSING) {
            track_stage(sp);
        } else {
            stage_release(sp);
        }
        return;
    }
    track_picker(p);
    if (code != LV_EVENT_RELEASED) return;
    touch_axis_t axis = s_touch.axis;
    bool tap = axis == AXIS_PENDING && now_ms() - s_touch.start_ms < PICKER_TAP_MS;
    int distance = axis == AXIS_X ? p.x - s_touch.start.x : p.y - s_touch.start.y;
    end_touch();
    if (!tap) {
        if (abs(distance) >= SWIPE_DISTANCE && (target == TOUCH_PREVIEW || axis == AXIS_Y)) {
            browse(distance < 0 ? 1 : -1);
        }
        return;
    }
    if (target == TOUCH_PREVIEW) {
        browse(1);
        return;
    }
    lv_area_t area;
    lv_obj_get_content_coords(s_wheel, &area);
    if (p.x < area.x1 || p.x > area.x2 || p.y < area.y1 || p.y > area.y2) return;
    int row = (p.y - area.y1) / ROW_H;
    if (row == 1) {
        close_selector(true);
    } else {
        browse(row == 0 ? -1 : 1);
    }
}

/* ------------------------------------------------------------------- power */

/* web freezeForPause + resumeFromPause around togglePower */
static void toggle_sleep(void)
{
    uint32_t now = now_ms();
    cancel_physical_touch();
    if (!s_state.asleep) {
        end_touch();
        exhibit_interrupt(&s_state, now);
        clear_notice();
        board_audio_stop();
        renderer3d_reset_effects(s_renderer);
        if (!s_asleep_hold) {
            exhibit_orbit_hold(&s_orbit);
            s_asleep_hold = true;
        }
        exhibit_toggle_power(&s_state, now);
        board_hw_set_sleep(true);
        board_audio_set_muted(true);
        board_display_set_power(false, 0);
    } else {
        exhibit_toggle_power(&s_state, now);
        board_hw_get_imu(NULL, NULL, &s_imu_samples);
        board_hw_set_sleep(false);
        board_audio_set_muted(s_state.muted);
        if (s_asleep_hold) {
            exhibit_orbit_release(&s_orbit);
            s_asleep_hold = false;
        }
        s_rebase_next_sample = true;
        s_prev_ms = now;
        present_view(false, true);
        board_display_set_power(true, 92);
        s_stats_ms = now_ms();
        s_ticks = s_draws = 0;
        s_draw_us = 0;
    }
}

static void handle_buttons(void)
{
    board_ev_t event;
    while (board_hw_poll_event(&event)) {
        release_debug(false);
        if (event == BOARD_EV_PWR_SHORT) {
            toggle_sleep();
            continue;
        }
        if (s_state.asleep) continue;
        cancel_physical_touch();
        if (event == BOARD_EV_BOOT_SHORT) {
            press_boot();
        } else if (event == BOARD_EV_KEY_SHORT) {
            press_key();
        } else if (event == BOARD_EV_KEY_LONG) {
            recenter();
        }
    }
}

static void frame_timer(lv_timer_t *timer)
{
    (void)timer;
    handle_buttons();
    if (s_state.asleep) return;
    if (s_debug_active && board_touch_epoch() != s_debug_touch_epoch) release_debug(false);
    uint32_t time = now_ms();
    float dt = fminf((time - s_prev_ms) * 0.001f, 0.06f);
    s_prev_ms = time;
    exhibit_sync(&s_state, time, true, on_cue, NULL);
    update_imu();
    if (s_waiting_for_view || !exhibit_selecting(&s_state)) {
        draw_stage(time, dt, false);
    }
    if (s_waiting_for_view) {
        if (renderer3d_view_ready(s_renderer)) {
            s_waiting_for_view = false;
            lv_obj_remove_flag(s_stage_image, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_loading, LV_OBJ_FLAG_HIDDEN);
        } else {
            uint32_t waiting = time - s_requested_ms;
            if (waiting >= 180) lv_obj_remove_flag(s_loading, LV_OBJ_FLAG_HIDDEN);
            if (waiting >= 1500 && !s_load_warning) {
                s_load_warning = true;
                lv_label_set_text_static(s_loading, "预览暂不可用");
            }
        }
    }
    update_feedback(time);
    ++s_ticks;
    if (time - s_stats_ms >= 5000u) {
        float seconds = (time - s_stats_ms) * 0.001f;
        const char *mode = exhibit_selecting(&s_state) ? "picker" :
                           s_state.mode == MODE_EXPLODED ? "exploded" : "interactive";
        ESP_LOGI(TAG, "perf: tick=%.1f Hz, draws=%.1f FPS, avg_draw=%.2f ms, imu_samples=%lu, dram=%u B, psram=%u B, model=%s(%s)",
                 s_ticks / seconds, s_draws / seconds, s_draws ? s_draw_us * 0.001f / s_draws : 0.0f,
                 (unsigned long)s_imu_samples, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), exhibit_models[exhibit_shown_index(&s_state)].id, mode);
        s_stats_ms = time;
        s_ticks = s_draws = 0;
        s_draw_us = 0;
    }
}

/* ------------------------------------------------------------ construction */

static void place(lv_obj_t *obj, int x, int y, int w, int h)
{
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
}

static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    place(obj, x, y, w, h);
    return obj;
}

static void surface(lv_obj_t *obj, uint32_t bg, uint32_t border, int radius)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    if (border) {
        lv_obj_set_style_border_width(obj, 1, 0);
        lv_obj_set_style_border_color(obj, lv_color_hex(border), 0);
    }
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_label_set_text_static(obj, text);
    lv_obj_set_style_text_font(obj, font, 0);
    if (color) lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, control_t control)
{
    lv_obj_t *obj = lv_button_create(parent);
    place(obj, x, y, w, h);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x555247), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(obj, on_control, LV_EVENT_CLICKED, (void *)(uintptr_t)control);
    return obj;
}

static void inline_row(lv_obj_t *obj, lv_flex_align_t align, int gap)
{
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(obj, align, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(obj, gap, 0);
}

static void make_touch_surface(lv_obj_t *obj)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(obj, on_surface_touch, LV_EVENT_ALL, NULL);
}

static void build_header(void)
{
    s_header = panel(s_root, 0, 0, SCREEN_W, HEADER_H);
    s_header_dsc = rgb565_image(s_header_pixels, SCREEN_W, HEADER_H);
    s_header_art = lv_image_create(s_header);
    lv_image_set_src(s_header_art, &s_header_dsc);
    lv_obj_set_pos(s_header_art, 0, 0);
    lv_obj_remove_flag(s_header_art, LV_OBJ_FLAG_CLICKABLE);

    surface(panel(s_header, INSET, 24, 13, 3), AMBER, 0, 1);
    s_mode = label(s_header, "", &ui_font_14, 0xe0ded3);
    lv_obj_set_pos(s_mode, INSET + 20, 17);
    s_tally = label(s_header, "", &ui_font_14, 0xc9cabf);
    lv_label_set_recolor(s_tally, true);
    surface(s_tally, 0x292c2b, 0x595e56, 4);
    lv_obj_set_style_pad_hor(s_tally, 6, 0);
    lv_obj_set_style_pad_ver(s_tally, 1, 0);
    lv_obj_set_pos(s_tally, INSET + 88, 14);

    lv_obj_t *title_button = button(s_header, INSET, 35, LV_SIZE_CONTENT, 43, CONTROL_MODELS);
    lv_obj_set_style_min_width(title_button, 100, 0);
    inline_row(title_button, LV_FLEX_ALIGN_START, 8);
    s_title = label(title_button, "", &ui_font_34, INK);
    label(title_button, LV_SYMBOL_DOWN, LV_FONT_DEFAULT, 0xbfc1b7);

    lv_obj_t *tools = panel(s_header, SCREEN_W - INSET - 117, 16, 117, 46);
    surface(tools, 0x2a2d2c, 0x62665f, 7);
    lv_obj_t *center = button(tools, 0, 0, 71, 44, CONTROL_CENTER);
    inline_row(center, LV_FLEX_ALIGN_CENTER, 6);
    label(center, LV_SYMBOL_REFRESH, LV_FONT_DEFAULT, INK);
    label(center, "回正", &ui_font_14, INK);
    surface(panel(tools, 71, 10, 1, 24), 0x555951, 0, 0);
    lv_obj_t *sound = button(tools, 72, 0, 43, 44, CONTROL_SOUND);
    s_sound_icon = label(sound, "", LV_FONT_DEFAULT, INK);
    lv_obj_center(s_sound_icon);
}

static void build_footer(void)
{
    s_footer = panel(s_root, 0, FOOTER_Y, SCREEN_W, SCREEN_H - FOOTER_Y);
    surface(s_footer, 0x282c2b, 0, 0);
    lv_obj_set_style_bg_grad_color(s_footer, lv_color_hex(0x222626), 0);
    lv_obj_set_style_bg_grad_dir(s_footer, LV_GRAD_DIR_HOR, 0);
    surface(panel(s_footer, 0, 0, SCREEN_W, 1), 0x545852, 0, 0);

    s_balance = panel(s_footer, INSET, 10, 77, 59);
    s_balance_label = label(s_balance, "余量", &ui_font_14, 0xc0c1b8);
    s_count = label(s_balance, "", &ui_font_22, 0xfaf5e9);
    lv_obj_set_pos(s_count, 0, 19);
    for (unsigned i = 0; i < EXHIBIT_MAX_BALANCE; ++i) {
        s_slots[i] = panel(s_balance, 0, 49, 3, 4);
        surface(s_slots[i], AMBER, 0, 1);
    }

    s_ammo_modes = panel(s_footer, 106, 17, 102, 46);
    surface(s_ammo_modes, 0x171a19, 0x4c504b, 6);
    s_reload_btn = button(s_ammo_modes, 2, 2, 47, 40, CONTROL_RELOAD);
    s_unlimited_btn = button(s_ammo_modes, 51, 2, 47, 40, CONTROL_UNLIMITED);
    surface(s_reload_btn, 0x513e28, 0xad8250, 4);
    surface(s_unlimited_btn, 0x171a19, 0x171a19, 4);
    lv_obj_center(label(s_reload_btn, "换弹", &ui_font_14, 0));
    lv_obj_center(label(s_unlimited_btn, "无限", &ui_font_14, 0));

    /* Web #explode-toggle: layers icon collapsed, box icon exploded. */
    s_explode_btn = button(s_footer, SCREEN_W - INSET - 78, 17, 78, 46, CONTROL_EXPLODE);
    surface(s_explode_btn, 0x343837, 0x666b64, 6);
    inline_row(s_explode_btn, LV_FLEX_ALIGN_CENTER, 6);
    s_icon_layers = panel(s_explode_btn, 0, 0, 18, 15);
    static const int bar_y[3] = {0, 6, 12};
    for (unsigned i = 0; i < 3; ++i) {
        s_icon_bars[i] = panel(s_icon_layers, 1, bar_y[i], 16, 2);
        surface(s_icon_bars[i], INK, 0, 0);
    }
    s_icon_box = panel(s_explode_btn, 1, 0, 16, 15);
    lv_obj_set_style_radius(s_icon_box, 2, 0);
    lv_obj_set_style_border_width(s_icon_box, 2, 0);
    lv_obj_set_style_border_color(s_icon_box, lv_color_hex(INK), 0);
    s_explode_label = label(s_explode_btn, "展开", &ui_font_14, 0);
}

static void build_picker(void)
{
    s_picker = panel(s_root, 0, RENDER_H, SCREEN_W, SCREEN_H - RENDER_H);
    surface(s_picker, 0x2d302e, 0, 0);
    lv_obj_set_style_bg_grad_color(s_picker, lv_color_hex(0x202422), 0);
    lv_obj_set_style_bg_grad_dir(s_picker, LV_GRAD_DIR_HOR, 0);
    surface(panel(s_picker, 0, 0, SCREEN_W, 1), 0x74766b, 0, 0);
    lv_obj_t *back = button(s_picker, INSET, 1, 82, 37, CONTROL_BACK);
    inline_row(back, LV_FLEX_ALIGN_START, 6);
    label(back, "←", &ui_font_14, 0xe0ded3);
    label(back, "返回", &ui_font_14, 0xe0ded3);
    lv_obj_align(label(s_picker, "选择型号", &ui_font_18, INK), LV_ALIGN_TOP_MID, 0, 10);
    s_position = label(s_picker, "", &ui_font_14, AMBER);
    lv_obj_align(s_position, LV_ALIGN_TOP_RIGHT, -INSET, 11);

    s_wheel = panel(s_picker, INSET, 38, WHEEL_W, ROW_H * 3 + 2);
    surface(s_wheel, 0x1b1e1d, 0x4c504b, 7);
    make_touch_surface(s_wheel);
    lv_obj_t *band = panel(s_wheel, 0, ROW_H, WHEEL_W - 2, ROW_H);
    surface(band, 0x3f392e, 0x67563c, 0);
    lv_obj_set_style_border_side(band, LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM, 0);
    surface(panel(band, 0, 0, 3, ROW_H - 2), AMBER, 0, 0);
    surface(panel(band, WHEEL_W - 5, 0, 3, ROW_H - 2), AMBER, 0, 0);
    s_track = panel(s_wheel, 0, 0, WHEEL_W - 2, ROW_H * 3);
    for (int i = 0; i < 3; ++i) {
        lv_obj_t *row = panel(s_track, 0, ROW_H * i, WHEEL_W - 2, ROW_H);
        s_rows[i] = label(row, "", i == 1 ? &ui_font_22 : &ui_font_14, i == 1 ? 0xfff2d8 : 0xb2b4a9);
        lv_obj_center(s_rows[i]);
    }
    lv_obj_align(label(s_picker, "滑动或 BOOT 切换 · 点按中行或 KEY 确认", &ui_font_14, 0xcbccc1),
                 LV_ALIGN_TOP_MID, 0, 134);
}

static void build_ui(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(screen, 0, 0);
    s_root = panel(screen, 0, 0, SCREEN_W, SCREEN_H);
    surface(s_root, 0x292d2d, 0, 0);
    s_stage = panel(s_root, 0, HEADER_H, RENDER_W, RENDER_H);
    surface(s_stage, 0x575d58, 0, 0);
    make_touch_surface(s_stage);
    s_stage_image = lv_image_create(s_stage);
    lv_image_set_src(s_stage_image, &s_stage_dsc);
    lv_obj_set_pos(s_stage_image, 0, 0);
    lv_obj_remove_flag(s_stage_image, LV_OBJ_FLAG_CLICKABLE);
    s_loading = label(s_stage, "载入中", &ui_font_14, INK);
    lv_obj_center(s_loading);
    s_feedback = label(s_stage, "", &ui_font_14, 0xffd496);
    surface(s_feedback, 0x1a1d1d, 0x746348, 4);
    lv_obj_set_style_pad_hor(s_feedback, 12, 0);
    lv_obj_set_style_pad_ver(s_feedback, 4, 0);
    lv_obj_add_flag(s_feedback, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_feedback, LV_ALIGN_BOTTOM_MID, 0, -5);
    build_header();
    build_footer();
    build_picker();
}

esp_err_t ui_app_start(void)
{
    if (esp_lv_adapter_lock(2000) != ESP_OK) return ESP_ERR_TIMEOUT;
    if (s_timer) {
        esp_lv_adapter_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    exhibit_state_init(&s_state);
    exhibit_orbit_init(&s_orbit);
    s_rebase_next_sample = true;
    s_header_palette = -1;
    s_header_pixels = heap_caps_aligned_alloc(16, SCREEN_W * HEADER_H * sizeof(*s_header_pixels),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_header_pixels) {
        esp_lv_adapter_unlock();
        return ESP_ERR_NO_MEM;
    }
    s_renderer = renderer3d_create();
    if (!s_renderer) {
        heap_caps_free(s_header_pixels);
        s_header_pixels = NULL;
        esp_lv_adapter_unlock();
        return ESP_ERR_NO_MEM;
    }
    s_stage_dsc = rgb565_image(renderer3d_framebuffer(s_renderer), RENDER_W, RENDER_H);
    build_ui();
    s_prev_ms = s_stats_ms = now_ms();
    bool ready = present_view(true, true);
    s_timer = lv_timer_create(frame_timer, 20, NULL);
    esp_err_t result = s_timer ? ESP_OK : ESP_ERR_NO_MEM;
    if (result == ESP_OK) {
        board_display_set_power(true, 92);
        ESP_LOGI(TAG, "Exhibit ready, stage %dx%d, first frame %s", RENDER_W, RENDER_H, ready ? "ready" : "pending");
    } else {
        lv_obj_delete(s_root);
        s_root = NULL;
        renderer3d_destroy(s_renderer);
        s_renderer = NULL;
        heap_caps_free(s_header_pixels);
        s_header_pixels = NULL;
    }
    esp_lv_adapter_unlock();
    return result;
}

/* ------------------------------------------------------------- diagnostics */

static void release_debug(bool immediate)
{
    if (!s_debug_active) return;
    cancel_physical_touch();
    renderer3d_debug_release(s_renderer);
    renderer3d_set_trace(s_renderer, false);
    s_debug_active = false;
    s_debug_fire = false;
    s_state = s_resume_state;
    update_imu();
    exhibit_orbit_release(&s_orbit);
    exhibit_orbit_reset(&s_orbit);
    s_orbit.base = s_resume_pose;
    if (exhibit_selecting(&s_state)) exhibit_orbit_hold(&s_orbit);
    present_view(immediate, true);
}

bool ui_app_debug_show(uint8_t model_index, int pitch_deg, int yaw_deg, int surface)
{
    bool picker = surface == DEBUG_SELECTOR;
    if (model_index >= MODEL_COUNT || pitch_deg < -90 || pitch_deg > 90 || yaw_deg < -180 || yaw_deg > 180 ||
        surface < DEBUG_INTERACTIVE || surface > DEBUG_EXPLODED ||
        (surface == DEBUG_SELECTOR && (pitch_deg || yaw_deg))) {
        return false;
    }
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    uint32_t touch_epoch = board_touch_epoch();
    bool ready = false;
    if (s_timer && !s_state.asleep && !(touch_epoch & 1u)) {
        end_touch();
        if (!s_debug_active) {
            update_imu();
            s_resume_state = s_state;
            s_resume_pose = exhibit_orbit_facing(&s_orbit);
        }
        s_debug_touch_epoch = touch_epoch;
        s_debug_active = true; /* diagnostics stay silent (on_cue gate) */
        s_debug_fire = false;
        if (!exhibit_selecting(&s_state)) open_picker();
        exhibit_preview(&s_state, model_index, on_cue, NULL);
        if (!picker) close_picker_core(true);
        /* Non-selector views observe the given pose on the interactive page, or
         * on the exploded orbit for DEBUG_EXPLODED (the renderer picks the
         * nearest recorded orbit frame, as it does for a turned device). */
        if (surface == DEBUG_EXPLODED) s_state.mode = MODE_EXPLODED;
        const float radians = 0.01745329252f;
        s_debug_pose = quat_from_euler_yxz(pitch_deg * radians, yaw_deg * radians, 0);
        ready = present_view(true, true);
        if (ready) {
            lv_obj_invalidate(s_root);
            lv_refr_now(lv_obj_get_display(s_root));
        } else {
            release_debug(false);
        }
    }
    esp_lv_adapter_unlock();
    return ready;
}

/* Renders one pinned atlas frame (SNAPF). Exploded chrome for kinds 8 and 9,
 * interactive otherwise; no sound and no counter changes. */
bool ui_app_debug_frame(uint8_t model, uint8_t kind, int pitch_deg, int yaw_deg, uint8_t step, uint8_t variant)
{
    if (model >= MODEL_COUNT || kind >= ATLAS_KIND_COUNT || pitch_deg < -ATLAS_PICKER_PITCH ||
        pitch_deg > ATLAS_PICKER_PITCH || yaw_deg < -180 || yaw_deg > 180) return false;
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    uint32_t touch_epoch = board_touch_epoch();
    bool ready = false;
    if (s_timer && !s_state.asleep && !(touch_epoch & 1u)) {
        end_touch();
        if (!s_debug_active) {
            update_imu();
            s_resume_state = s_state;
            s_resume_pose = exhibit_orbit_facing(&s_orbit);
        }
        bool exploded = kind == ATLAS_SPREAD || kind == ATLAS_XVIEW;
        if (exhibit_selecting(&s_state)) {
            exhibit_cancel_selection(&s_state);
            exhibit_orbit_release(&s_orbit);
            exhibit_orbit_reset(&s_orbit);
        }
        s_state.index = model;
        s_state.mode = exploded ? MODE_EXPLODED : MODE_INTERACTIVE;
        s_debug_pose = quat_identity();
        s_debug_touch_epoch = touch_epoch;
        s_debug_active = true;
        renderer3d_debug_hold(s_renderer, kind, model, pitch_deg, yaw_deg, step, variant);
        ready = present_view(true, true);
        if (ready) {
            lv_obj_invalidate(s_root);
            lv_refr_now(lv_obj_get_display(s_root));
        } else {
            release_debug(false);
        }
    }
    esp_lv_adapter_unlock();
    return ready;
}

void ui_app_debug_release(void)
{
    if (esp_lv_adapter_lock(1500) != ESP_OK) return;
    if (s_debug_active) {
        release_debug(true);
        lv_refr_now(lv_obj_get_display(s_root));
    }
    esp_lv_adapter_unlock();
}

/* Diagnostic shot setup shared by FIRE and FIREF: the hero view of `model` in
 * reload mode with `rounds` rounds left, interactive, idle. False when the
 * screen is asleep, busy or already being touched. */
static bool debug_arm_shot(uint8_t model, uint8_t rounds)
{
    if (s_timer && !s_state.asleep && !(board_touch_epoch() & 1u)) {
        end_touch();
        if (!s_debug_active) {
            update_imu();
            s_resume_state = s_state;
            s_resume_pose = exhibit_orbit_facing(&s_orbit);
        }
        if (exhibit_selecting(&s_state)) {
            exhibit_cancel_selection(&s_state);
            exhibit_orbit_release(&s_orbit);
            exhibit_orbit_reset(&s_orbit);
        }
        s_state.index = model;
        s_state.mode = MODE_INTERACTIVE;
        s_state.action.kind = ACTION_NONE;
        s_state.ammo_mode = AMMO_RELOAD;
        s_state.balance[model] = rounds;
        s_state.slide_retracted[model] = false;
        s_state.cylinder_steps = 0;
        s_debug_pose = quat_identity();
        s_debug_touch_epoch = board_touch_epoch();
        s_debug_active = true; /* diagnostics stay silent (on_cue gate) */
        return true;
    }
    return false;
}

/* Fires through the real tap path (FIRE): the model is shown in reload mode with
 * `rounds` rounds left, trigger_pulse() runs unchanged (balance, slide lock,
 * tally), and the shot is then held at age_ms so the screen can be read back.
 * The shot is silent like every diagnostic; counters change as for a real shot. */
bool ui_app_debug_fire(uint8_t model, uint8_t rounds, uint16_t age_ms)
{
    if (model >= MODEL_COUNT || rounds == 0 || rounds > exhibit_models[model].capacity ||
        age_ms >= ATLAS_SHOT_END_MS) {
        return false;
    }
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool ready = false;
    if (debug_arm_shot(model, rounds)) {
        s_debug_fire_age = age_ms;
        present_view(true, true);
        s_debug_fire = true;
        trigger_pulse();
        ready = present_current(true);
        if (ready) {
            lv_obj_invalidate(s_root);
            lv_refr_now(lv_obj_get_display(s_root));
        } else {
            release_debug(false);
        }
    }
    esp_lv_adapter_unlock();
    return ready;
}

/* Shows the hero view of `model` in reload mode with `rounds` rounds left, ready
 * for ui_app_debug_fire_now (FIREF/FIREFC). Diagnostics stay silent; counters
 * change as for a real shot and are restored on release. */
bool ui_app_debug_arm_shot(uint8_t model, uint8_t rounds)
{
    if (model >= MODEL_COUNT || rounds == 0 || rounds > exhibit_models[model].capacity) return false;
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool ready = false;
    if (debug_arm_shot(model, rounds)) {
        s_debug_fire = false;
        ready = present_view(true, true);
        if (!ready) release_debug(false);
    }
    esp_lv_adapter_unlock();
    return ready;
}

/* Fires through the real tap path without holding anything (FIREF): the effect
 * plays at its natural pace under the frame timer and every presented frame is
 * logged until release, which the caller delays past the effect. */
bool ui_app_debug_fire_now(void)
{
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool fired = false;
    if (s_debug_active && !s_debug_fire) {
        renderer3d_set_trace(s_renderer, true);
        fired = exhibit_available(&s_state);
        if (fired) trigger_pulse();
    }
    esp_lv_adapter_unlock();
    return fired;
}

/* TOGG/TOGGC: show the hero view of `model` exploded (to_exploded 0) or
 * assembled, then run the real toggle_mode_path() through
 * ui_app_debug_toggle_now. The spread transition plays at its natural pace and
 * every presented frame is logged until release, which the caller delays. */
bool ui_app_debug_arm_toggle(uint8_t model, int to_exploded)
{
    if (model >= MODEL_COUNT || (to_exploded != 0 && to_exploded != 1)) return false;
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool ready = false;
    if (debug_arm_shot(model, 1)) {
        if (!to_exploded) s_state.mode = MODE_EXPLODED;
        ready = present_view(true, true);
        if (!ready) release_debug(false);
    }
    esp_lv_adapter_unlock();
    return ready;
}

bool ui_app_debug_toggle_now(void)
{
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool toggled = false;
    if (s_debug_active) {
        renderer3d_set_trace(s_renderer, true);
        toggle_mode_path();
        toggled = true;
    }
    esp_lv_adapter_unlock();
    return toggled;
}

/* DIAL: the hero view of the revolver with the drum at `steps` chambers plus a
 * detent drag of drag_q8 / 256, exactly as while a finger drags the dial. Held
 * until release so the screen can be read back. Silent; counters do not
 * change. drag_q8 accepts -256..256. */
bool ui_app_debug_dial(uint8_t model, int steps, int drag_q8)
{
    if (model >= MODEL_COUNT || exhibit_models[model].style != STYLE_REVOLVER || abs(drag_q8) > 256) {
        return false;
    }
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool ready = false;
    if (debug_arm_shot(model, 1)) {
        s_state.balance[model] = exhibit_models[model].capacity;
        s_state.cylinder_steps = (int8_t)steps;
        s_drag_amount = (float)drag_q8 / 256.0f;
        s_touch.detent_tracking = true;
        ready = present_view(true, true);
        if (ready) {
            lv_obj_invalidate(s_root);
            lv_refr_now(lv_obj_get_display(s_root));
        } else {
            release_debug(false);
        }
    }
    esp_lv_adapter_unlock();
    return ready;
}

/* DIALF: a finger crossing the stage by `px_per_tick` pixels every 20 ms for
 * `ticks` ticks, towards +x (direction 1) or -x, through the same press, move
 * and release paths as the touch driver. With strokes > 1 the finger reverses
 * after every stroke without lifting, as a return stroke. The frames cache
 * first, like a model that has been held. Every presented frame is logged
 * until release, which the caller delays past the drag. */
bool ui_app_debug_dial_free(uint8_t model, int px_per_tick, int ticks, int direction, int strokes)
{
    if (model >= MODEL_COUNT || exhibit_models[model].style != STYLE_REVOLVER || px_per_tick < 1 ||
        px_per_tick > 60 || ticks < 1 || ticks > 200 || (direction != -1 && direction != 1) ||
        strokes < 1 || strokes > 4 || (uint32_t)ticks * (uint32_t)strokes > 200) {
        return false;
    }
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    bool ready = false;
    if (debug_arm_shot(model, 1)) {
        s_state.balance[model] = exhibit_models[model].capacity;
        ready = present_view(true, true);
        if (ready) {
            renderer3d_set_trace(s_renderer, true);
        } else {
            release_debug(false);
        }
    }
    esp_lv_adapter_unlock();
    if (!ready) return false;
    vTaskDelay(pdMS_TO_TICKS(900));

    lv_point_t p = {.x = direction > 0 ? 100 : 380, .y = 160};
    if (esp_lv_adapter_lock(1500) != ESP_OK) return false;
    /* on_surface_touch: PRESSED on the interactive stage. */
    s_touch.target = TOUCH_STAGE;
    s_touch.interactive = true;
    s_touch.start = s_touch.last = p;
    s_touch.start_ms = now_ms();
    s_touch.axis = AXIS_PENDING;
    s_touch.detent_tracking = false;
    s_touch.slide_cue_on = false;
    s_touch.slide_open = false;
    esp_lv_adapter_unlock();
    /* One position every 20 ms on an absolute schedule, whatever the drawing cost. */
    int way = direction;
    uint32_t due = now_ms();
    for (int i = 1; i <= ticks * strokes; ++i) {
        if ((i - 1) % ticks == 0 && i > 1) way = -way;   /* return stroke */
        due += 20;
        uint32_t wait = (int32_t)(due - now_ms());
        if ((int32_t)wait > 0) vTaskDelay(pdMS_TO_TICKS(wait));
        p.x += way * px_per_tick;
        if (esp_lv_adapter_lock(1500) != ESP_OK) break;
        track_stage(p);             /* PRESSING */
        esp_lv_adapter_unlock();
    }
    if (esp_lv_adapter_lock(1500) == ESP_OK) {
        stage_release(p);           /* RELEASED */
        esp_lv_adapter_unlock();
    }
    return true;
}
