#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "exhibit_orbit.h"
#include "exhibit_state.h"

/* Native RGB565 little-endian image, displayed at (0, 80) or at (0, 0) in the picker. */
#define RENDER_W 480
#define RENDER_H 320

typedef struct renderer3d renderer3d_t;

/* Allocates the framebuffers and the decode worker from PSRAM. Returns NULL when
 * the embedded exterior_views.bin fails VAT2 validation (see exhibit_atlas.h);
 * the summary line in the log names the reason. */
renderer3d_t *renderer3d_create(void);
void renderer3d_destroy(renderer3d_t *r);

/* Snap the presentation to a model change: spread snaps to the exploded target,
 * the running shot is cancelled and slide and sway reset to zero. */
void renderer3d_on_model_changed(renderer3d_t *r, uint8_t model_idx, bool exploded);
/* Start the pre-baked shot effect for the model on the next draws. */
void renderer3d_trigger_shot(renderer3d_t *r, uint8_t model_idx, uint32_t now_ms);
/* Cancel the running shot; sway settles back on its own. */
void renderer3d_reset_effects(renderer3d_t *r);

/* Present exactly this atlas record until renderer3d_debug_release, regardless
 * of state. (kind, model, pitch, yaw, step, variant) select the record. */
void renderer3d_debug_hold(renderer3d_t *r, uint8_t kind, uint8_t model, int pitch, int yaw,
                           uint8_t step, uint8_t variant);
void renderer3d_debug_release(renderer3d_t *r);
/* Diagnostics: log every presented frame change as
 * "present model=.. kind=.. pitch=.. yaw=.. step=.. crop=.. age_ms=.. draw_us=.."
 * until release or the next call. */
void renderer3d_set_trace(renderer3d_t *r, bool enabled);

/* Call from the UI task or under its lock. camera_pose is the observation
 * quaternion (identity while selecting, clamped to roughly +-18 deg yaw and
 * +-10 deg pitch interactively, the full orientation when exploded). drag is
 * the horizontal detent drag in -1..1. Returns true only when live pixels
 * change. An immediate draw waits up to 400 ms for a cache miss, e.g. for
 * first paint or a capture. */
bool renderer3d_draw(
    renderer3d_t *r,
    const exhibit_state_t *state,
    quat_t camera_pose,
    float drag,
    bool tracking_detent,
    uint32_t now_ms,
    float dt_s,
    bool immediate,
    uint32_t *out_render_us
);

/* Under the same UI lock, true only when what is on screen equals exactly what
 * the last draw wanted (base record and crop, or the debug hold). */
bool renderer3d_view_ready(const renderer3d_t *r);
/* Stable for the renderer lifetime, RENDER_W * 2 bytes per row. */
const uint16_t *renderer3d_framebuffer(const renderer3d_t *r);
