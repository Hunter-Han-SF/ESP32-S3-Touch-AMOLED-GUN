#pragma once
#include <stdint.h>
#include <stddef.h>

typedef enum {
    CLIP_SHOT_DEAGLE,
    CLIP_SHOT_GLOCK,
    CLIP_SHOT_1911,
    CLIP_SHOT_REVOLVER,
    CLIP_SLIDE_PULL_STEEL,
    CLIP_SLIDE_RELEASE_STEEL,
    CLIP_SLIDE_PULL_GLOCK,
    CLIP_SLIDE_RELEASE_GLOCK,
    CLIP_SLIDE_PULL_DEAGLE,
    CLIP_SLIDE_RELEASE_DEAGLE,
    CLIP_MAG_OUT_STEEL,
    CLIP_MAG_IN_STEEL,
    CLIP_MAG_OUT_POLY,
    CLIP_MAG_IN_POLY,
    CLIP_DRY_1911,
    CLIP_DRY_POLY,
    CLIP_DRY_REVOLVER,
    CLIP_REV_OPEN,
    CLIP_REV_LOAD,
    CLIP_REV_CLOSE,
    CLIP_REV_STEP,
    CLIP_COUNT
} audio_clip_id_t;

typedef struct {
    const int16_t *samples;
    uint32_t length;
    uint32_t sample_rate;
} audio_clip_t;

extern const audio_clip_t g_audio_clips[CLIP_COUNT];
