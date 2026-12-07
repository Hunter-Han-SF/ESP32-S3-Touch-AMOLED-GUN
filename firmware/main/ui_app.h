#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t ui_app_start(void);

/* Surfaces ui_app_debug_show can observe a pose on. */
enum { DEBUG_INTERACTIVE = 0, DEBUG_SELECTOR = 1, DEBUG_EXPLODED = 2 };

/* Local capture controls, called from a task. Model indices follow exhibit_models.
 * Pitch accepts -90..90 degrees, yaw -180..180. The selector always uses its home
 * preview (both angles zero); the interactive page clamps the observation pose
 * like a turned device, and the exploded page maps it to the nearest recorded
 * orbit frame. A successful call paints the requested frame and holds it until
 * release or input. A sequence restores the original view, preview and counters
 * when it ends.
 * Returns false for an invalid request, a sleeping/busy screen, or a timeout. */
bool ui_app_debug_show(uint8_t model_index, int pitch_deg, int yaw_deg, int surface);

/* Renders one pinned atlas frame from exhibit_atlas.h (SNAPF): the matching
 * chrome is shown (exploded footer and header for kinds 8 and 9, interactive
 * otherwise) and renderer3d_debug_hold pins the requested record. No sound and
 * no counter changes. Pitch accepts -ATLAS_PICKER_PITCH..ATLAS_PICKER_PITCH to
 * cover the selector record (126). Returns false for an invalid request, a
 * sleeping/busy screen, or when the frame is not ready yet. */
bool ui_app_debug_frame(uint8_t model, uint8_t kind, int pitch_deg, int yaw_deg, uint8_t step, uint8_t variant);
void ui_app_debug_release(void);

/* Fires through the real tap path (FIRE) and holds the shot at age_ms so the
 * screen can be read back: the hero view of `model` in reload mode with `rounds`
 * rounds left, then trigger_pulse() unchanged. rounds = 1 fires the last round,
 * so the locked-slide frames play. Silent; the tally and balance change like a
 * real shot and are restored on release. Returns false for an invalid request,
 * a sleeping/busy screen, or when the frame is not ready yet. */
bool ui_app_debug_fire(uint8_t model, uint8_t rounds, uint16_t age_ms);

/* FIREF/FIREFC: arm the hero view of `model` in reload mode with `rounds` rounds
 * left, then fire through the real tap path without holding anything. The effect
 * plays at its natural pace and every presented frame is logged ("present ...")
 * until release, which the caller must delay past the effect. */
bool ui_app_debug_arm_shot(uint8_t model, uint8_t rounds);
bool ui_app_debug_fire_now(void);

/* TOGG/TOGGC: show `model` exploded when to_exploded is 0, assembled otherwise
 * (arm), then run the real toggle_mode_path() (展开 / 收拢) through
 * ui_app_debug_toggle_now. The spread transition plays at its natural pace and
 * every presented frame is logged until release, which the caller must delay
 * past the transition. */
bool ui_app_debug_arm_toggle(uint8_t model, int to_exploded);
bool ui_app_debug_toggle_now(void);

/* DIAL: the revolver hero view with the drum at `steps` chambers plus a detent
 * drag of drag_q8 / 256 (-256..256), held until release so the screen can be
 * read back. Silent; counters do not change. Returns false for a non-revolver,
 * an out-of-range drag, a sleeping/busy screen, or when the frame is not ready. */
bool ui_app_debug_dial(uint8_t model, int steps, int drag_q8);

/* DIALF: a finger crossing the stage by px_per_tick pixels every 20 ms for
 * `ticks` ticks towards +x (direction 1) or -x (-1), through the same press,
 * move and release paths as the touch driver, after the frames have cached.
 * With strokes > 1 the finger reverses after every stroke without lifting (a
 * return stroke). Every presented frame is logged until release, which the
 * caller must delay past the drag. */
bool ui_app_debug_dial_free(uint8_t model, int px_per_tick, int ticks, int direction, int strokes);
