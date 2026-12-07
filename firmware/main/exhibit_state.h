#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MODEL_COUNT 4
#define EXHIBIT_MAX_BALANCE 17

/* Web timing in milliseconds, from web/src/state.ts. */
enum {
    TIMING_SWAP_MS = 780,
    TIMING_FIRST_SLOT_MS = 350,
    TIMING_SLOT_MS = 245,
    TIMING_SETTLE_MS = 300,
    TIMING_FULL_MS = 430,
};

typedef enum { STYLE_MAGAZINE = 0, STYLE_REVOLVER } exhibit_style_t;
typedef enum { MODE_INTERACTIVE = 0, MODE_EXPLODED } exhibit_mode_t;
typedef enum { AMMO_RELOAD = 0, AMMO_UNLIMITED } exhibit_ammo_mode_t;
typedef enum { ACTION_NONE = 0, ACTION_SWAP, ACTION_SLOTS, ACTION_FULL } exhibit_action_kind_t;

/* Same order as the web Cue type. */
typedef enum {
    CUE_TRANSFER = 0, CUE_DOCK, CUE_SLOT, CUE_SETTLE, CUE_FULL, CUE_PULSE, CUE_EMPTY,
    CUE_SLIDE, CUE_RETURN, CUE_DIAL, CUE_SPREAD, CUE_CLOSE, CUE_SWITCH, CUE_COUNT,
} exhibit_cue_t;

typedef struct {
    const char *id;
    const char *name;
    uint8_t capacity;
    exhibit_style_t style;
} exhibit_model_t;

extern const exhibit_model_t exhibit_models[MODEL_COUNT];

typedef struct {
    exhibit_action_kind_t kind; /* ACTION_NONE while idle */
    uint32_t start;
    uint8_t initial;
} exhibit_action_t;

/* Field-for-field port of the web ExhibitState. The renderer reads index,
 * candidate, mode, action, ammo_mode, balance and slide_retracted. */
typedef struct {
    uint8_t index;
    int8_t candidate; /* -1 while the selector is closed */
    exhibit_mode_t mode;
    exhibit_ammo_mode_t ammo_mode;
    bool asleep;
    bool muted;
    exhibit_action_t action;
    uint8_t balance[MODEL_COUNT];
    uint32_t shots[MODEL_COUNT];
    bool slide_retracted[MODEL_COUNT];
    int8_t cylinder_steps;
    uint32_t last_time;
} exhibit_state_t;

typedef void (*exhibit_cue_fn_t)(void *ctx, exhibit_cue_t cue);

void exhibit_state_init(exhibit_state_t *s);
bool exhibit_selecting(const exhibit_state_t *s);
uint8_t exhibit_shown_index(const exhibit_state_t *s);
bool exhibit_action_active(const exhibit_state_t *s);
/* Magazine model, reload ammo mode and an empty balance, selector closed. */
bool exhibit_empty_slide(const exhibit_state_t *s);
bool exhibit_slide_retracted(const exhibit_state_t *s);
uint8_t exhibit_cylinder_index(const exhibit_state_t *s);
bool exhibit_available(const exhibit_state_t *s);
/* Duration of the running action; zero while idle. */
uint32_t exhibit_action_total_ms(const exhibit_state_t *s);

void exhibit_sync(exhibit_state_t *s, uint32_t now, bool play_cues, exhibit_cue_fn_t cue, void *ctx);
bool exhibit_tap(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx);
bool exhibit_swipe(exhibit_state_t *s, int direction, exhibit_cue_fn_t cue, void *ctx);
void exhibit_refill(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx);
void exhibit_interrupt(exhibit_state_t *s, uint32_t now);
void exhibit_set_ammo_mode(exhibit_state_t *s, exhibit_ammo_mode_t mode, uint32_t now);
void exhibit_open_selector(exhibit_state_t *s, uint32_t now);
void exhibit_preview(exhibit_state_t *s, uint8_t index, exhibit_cue_fn_t cue, void *ctx);
void exhibit_confirm_selection(exhibit_state_t *s, exhibit_cue_fn_t cue, void *ctx);
void exhibit_cancel_selection(exhibit_state_t *s);
void exhibit_next(exhibit_state_t *s, uint32_t now, uint8_t index, exhibit_cue_fn_t cue, void *ctx);
void exhibit_toggle_mode(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx);
void exhibit_toggle_power(exhibit_state_t *s, uint32_t now);
