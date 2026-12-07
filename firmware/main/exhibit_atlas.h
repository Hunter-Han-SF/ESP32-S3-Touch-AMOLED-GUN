#pragma once

/* Contract between the frame baker (firmware/tools/exterior_atlas) and the
 * renderer. pack.py mirrors these tables and emits exterior_atlas_manifest.h
 * with compile-time checks for every value it uses.
 *
 * VAT2 file: header <4sHHI> = "VAT2", width, height, record count, followed by
 * that many 20-byte records and then the baseline JPEG payloads:
 *   <BBbhBBIIBBBBx> model, kind, pitch, yaw, step, variant,
 *                   offset (absolute), length, crop x, y, w, h
 * A record with crop w = h = 0 is a full 480x320 frame. Otherwise its JPEG is
 * crop_w x crop_h and is drawn over a base frame at (crop_x, crop_y). */

#include <stdint.h>

#define ATLAS_MAGIC "VAT2"
#define ATLAS_RECORD_BYTES 20
#define ATLAS_PICKER_PITCH 126

typedef enum {
    ATLAS_VIEW = 0,      /* Assembled, limited tilt. pitch/yaw = observation. */
    ATLAS_PICKER = 1,    /* Selector still, pitch = ATLAS_PICKER_PITCH. */
    ATLAS_SHOT = 2,      /* One round. step indexes ATLAS_SHOT_AGE_MS. */
    ATLAS_SHOT_LAST = 3, /* Final round: the slide stays back. Steps 2 and 3 only. */
    ATLAS_SWAP = 4,      /* Magazine out and in. step indexes ATLAS_SWAP_AGE_MS. */
    ATLAS_SLOTS = 5,     /* Revolver loading. step indexes ATLAS_SLOTS_PHASE_MS. */
    ATLAS_SLIDE = 6,     /* Locked slide at ATLAS_SLIDE_LOCK * step / ATLAS_SLIDE_LEVELS. */
    ATLAS_SWAY = 7,      /* Slide drag play, sway = ATLAS_SWAY_Q8[step] / 256. */
    ATLAS_SPREAD = 8,    /* Explode or collapse, level = step / (ATLAS_SPREAD_LEVELS + 1). */
    ATLAS_XVIEW = 9,     /* Exploded, full orbit. pitch/yaw = observation. */
    ATLAS_DIAL = 10,     /* Revolver cylinder turned by step / ATLAS_DIAL_STEPS of a
                          * chamber: a crop over ATLAS_VIEW at the same pose. */
    ATLAS_KIND_COUNT
} atlas_kind_t;

/* ATLAS_SHOT steps below ATLAS_SHOT_FULL_STEPS are full frames. The rest are
 * casing crops over the base frame, which is ATLAS_VIEW at the same pose.
 * The effect ends at ATLAS_SHOT_END_MS. ATLAS_SHOT_LAST stores steps 2..11
 * for the final round and shares steps 0..1 with ATLAS_SHOT: two full frames,
 * then crops over ATLAS_SLIDE level ATLAS_SLIDE_LEVELS at the same pose.
 * ATLAS_SWAP variant 1 has the slide locked back, variant 0 has it forward.
 * ATLAS_SLOTS was recorded from empty: 0..1 opening, 2 cylinder turning,
 * 3 cylinder settled, 4..5 closing. */
#define ATLAS_SHOT_AGE_MS {0, 40, 80, 120, 160, 240, 320, 400, 500, 620, 760, 840}
#define ATLAS_SHOT_STEPS 12
#define ATLAS_SHOT_FULL_STEPS 5
#define ATLAS_SHOT_END_MS 880
#define ATLAS_SHOT_LAST_STEPS 10
#define ATLAS_SHOT_LAST_FIRST 2

#define ATLAS_SWAP_AGE_MS {60, 120, 280, 560, 640, 760}
#define ATLAS_SWAP_STEPS 6

#define ATLAS_SLOTS_PHASE_MS {120, 260, 380, 500, 1740, 1820}
#define ATLAS_SLOTS_STEPS 6
#define ATLAS_SLOTS_OPEN_MS 80
#define ATLAS_SLOTS_TURN_MS 90
#define ATLAS_SLOTS_LATE_MS 135
#define ATLAS_SLOTS_FINAL_MS 55

#define ATLAS_SLIDE_LEVELS 3
#define ATLAS_SLIDE_LOCK_Q8 225 /* 0.88 */

#define ATLAS_SWAY_STEPS 4
#define ATLAS_SWAY_Q8 {-256, -128, 128, 256}

#define ATLAS_SPREAD_LEVELS 3

/* The cylinder repeats every chamber, so ATLAS_DIAL stores one chamber of
 * angles, steps 1..ATLAS_DIAL_STEPS - 1 (step 0 is the ATLAS_VIEW frame), and
 * any turned pose maps onto it by the fraction of a chamber. */
#define ATLAS_DIAL_STEPS 8
