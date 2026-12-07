/* Field-for-field port of web/src/state.ts (ExhibitState). Every function,
 * guard order, timing constant and cue mirrors the TypeScript source so the
 * web acceptance scenarios (W03, W04, W05) replay identically on the device. */

#include <stddef.h>

#include "exhibit_state.h"

/* Display order matches the exterior frame atlas and the web model wheel. */
const exhibit_model_t exhibit_models[MODEL_COUNT] = {
    {"glock-17",     "Glock 17", EXHIBIT_MAX_BALANCE, STYLE_MAGAZINE},
    {"desert-eagle", "沙漠之鹰",  7, STYLE_MAGAZINE},
    {"1911",         "1911",      7, STYLE_MAGAZINE},
    {"revolver",     "左轮",      6, STYLE_REVOLVER},
};

static void play(exhibit_cue_fn_t cue, void *ctx, exhibit_cue_t cue_id)
{
    if (cue) cue(ctx, cue_id);
}

void exhibit_state_init(exhibit_state_t *s)
{
    *s = (exhibit_state_t){.candidate = -1};
    for (unsigned i = 0; i < MODEL_COUNT; ++i) {
        s->balance[i] = exhibit_models[i].capacity;
    }
}

bool exhibit_selecting(const exhibit_state_t *s)
{
    return s->candidate >= 0;
}

uint8_t exhibit_shown_index(const exhibit_state_t *s)
{
    return exhibit_selecting(s) ? (uint8_t)s->candidate : s->index;
}

bool exhibit_action_active(const exhibit_state_t *s)
{
    return s->action.kind != ACTION_NONE;
}

bool exhibit_empty_slide(const exhibit_state_t *s)
{
    return !exhibit_selecting(s) && s->ammo_mode == AMMO_RELOAD &&
           exhibit_models[s->index].style == STYLE_MAGAZINE && s->balance[s->index] == 0;
}

bool exhibit_slide_retracted(const exhibit_state_t *s)
{
    return s->slide_retracted[s->index];
}

uint8_t exhibit_cylinder_index(const exhibit_state_t *s)
{
    /* ((steps % capacity) + capacity) % capacity, computed wide enough to
     * stay exact for negative step counts. */
    int capacity = exhibit_models[s->index].capacity;
    int steps = s->cylinder_steps;
    return (uint8_t)(((steps % capacity) + capacity) % capacity);
}

bool exhibit_available(const exhibit_state_t *s)
{
    return !s->asleep && !exhibit_selecting(s) && s->mode == MODE_INTERACTIVE && !exhibit_action_active(s);
}

uint32_t exhibit_action_total_ms(const exhibit_state_t *s)
{
    switch (s->action.kind) {
    case ACTION_SWAP:
        return TIMING_SWAP_MS;
    case ACTION_FULL:
        return TIMING_FULL_MS;
    case ACTION_SLOTS: {
        uint8_t capacity = exhibit_models[s->index].capacity;
        return (uint32_t)TIMING_FIRST_SLOT_MS + (uint32_t)(capacity - 1u - s->action.initial) * TIMING_SLOT_MS +
               TIMING_SETTLE_MS;
    }
    default:
        return 0;
    }
}

void exhibit_sync(exhibit_state_t *s, uint32_t now, bool play_cues, exhibit_cue_fn_t cue, void *ctx)
{
    if (now > s->last_time) s->last_time = now;
    if (!exhibit_action_active(s)) return;
    uint32_t elapsed = s->last_time - s->action.start;
    if (s->action.kind == ACTION_FULL) {
        if (elapsed >= TIMING_FULL_MS) s->action.kind = ACTION_NONE;
        return;
    }
    uint8_t index = s->index;
    uint8_t capacity = exhibit_models[index].capacity;
    if (s->action.kind == ACTION_SWAP) {
        if (elapsed >= TIMING_SWAP_MS) {
            s->balance[index] = capacity;
            s->slide_retracted[index] = false;
            s->action.kind = ACTION_NONE;
            if (play_cues) play(cue, ctx, CUE_DOCK);
        }
        return;
    }
    /* ACTION_SLOTS: one extra magazine round per slot interval, then settle.
     * steps = 1 + floor((elapsed - firstSlot) / slot), clamped to zero below
     * the first slot exactly like the JavaScript floor of a negative. */
    int32_t steps = 0;
    if (elapsed >= TIMING_FIRST_SLOT_MS) {
        steps = 1 + (int32_t)((elapsed - TIMING_FIRST_SLOT_MS) / TIMING_SLOT_MS);
    }
    int32_t target = (int32_t)s->action.initial + steps;
    if (target > (int32_t)capacity) target = capacity;
    while (s->balance[index] < target) {
        s->balance[index]++;
        s->cylinder_steps = (int8_t)(s->cylinder_steps + 1);
        if (play_cues) play(cue, ctx, CUE_SLOT);
    }
    uint32_t total = (uint32_t)TIMING_FIRST_SLOT_MS + (uint32_t)(capacity - 1u - s->action.initial) * TIMING_SLOT_MS +
                     TIMING_SETTLE_MS;
    if (elapsed >= total) {
        s->action.kind = ACTION_NONE;
        if (play_cues) play(cue, ctx, CUE_SETTLE);
    }
}

bool exhibit_tap(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx)
{
    exhibit_sync(s, now, true, cue, ctx);
    if (!exhibit_available(s)) return false;
    if (s->ammo_mode == AMMO_RELOAD) {
        if (s->balance[s->index] == 0) {
            play(cue, ctx, CUE_EMPTY);
            return false;
        }
        s->balance[s->index]--;
        if (exhibit_empty_slide(s)) s->slide_retracted[s->index] = true;
    }
    if (exhibit_models[s->index].style == STYLE_REVOLVER) {
        s->cylinder_steps = (int8_t)(s->cylinder_steps + 1);
    }
    s->shots[s->index]++;
    play(cue, ctx, CUE_PULSE);
    return true;
}

bool exhibit_swipe(exhibit_state_t *s, int direction, exhibit_cue_fn_t cue, void *ctx)
{
    if (!exhibit_available(s)) return false;
    if (exhibit_models[s->index].style == STYLE_REVOLVER) {
        s->cylinder_steps = (int8_t)(s->cylinder_steps + direction);
        play(cue, ctx, CUE_DIAL);
        return true;
    }
    bool retract = direction > 0;
    if (!exhibit_empty_slide(s) || s->slide_retracted[s->index] == retract) return false;
    s->slide_retracted[s->index] = retract;
    play(cue, ctx, retract ? CUE_SLIDE : CUE_RETURN);
    return true;
}

void exhibit_refill(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx)
{
    exhibit_sync(s, now, true, cue, ctx);
    if (!exhibit_available(s) || s->ammo_mode == AMMO_UNLIMITED) return;
    const exhibit_model_t *model = &exhibit_models[s->index];
    exhibit_action_kind_t kind = s->balance[s->index] == model->capacity ? ACTION_FULL
                                 : model->style == STYLE_REVOLVER       ? ACTION_SLOTS
                                                                        : ACTION_SWAP;
    s->action.kind = kind;
    s->action.start = s->last_time;
    s->action.initial = s->balance[s->index];
    play(cue, ctx, kind == ACTION_FULL ? CUE_FULL : CUE_TRANSFER);
}

void exhibit_interrupt(exhibit_state_t *s, uint32_t now)
{
    /* Complete the pending action silently, exactly like sync(now, false). */
    exhibit_sync(s, now, false, NULL, NULL);
    s->action.kind = ACTION_NONE;
}

void exhibit_set_ammo_mode(exhibit_state_t *s, exhibit_ammo_mode_t mode, uint32_t now)
{
    if (s->asleep || exhibit_selecting(s) || mode == s->ammo_mode) return;
    exhibit_interrupt(s, now);
    s->ammo_mode = mode;
}

void exhibit_open_selector(exhibit_state_t *s, uint32_t now)
{
    if (s->asleep || exhibit_selecting(s)) return;
    exhibit_interrupt(s, now);
    s->candidate = (int8_t)s->index;
}

void exhibit_preview(exhibit_state_t *s, uint8_t index, exhibit_cue_fn_t cue, void *ctx)
{
    if (s->asleep || !exhibit_selecting(s) || index >= MODEL_COUNT || (int8_t)index == s->candidate) return;
    s->candidate = (int8_t)index;
    play(cue, ctx, CUE_SWITCH);
}

void exhibit_confirm_selection(exhibit_state_t *s, exhibit_cue_fn_t cue, void *ctx)
{
    if (s->asleep || !exhibit_selecting(s)) return;
    s->index = (uint8_t)s->candidate;
    s->candidate = -1;
    s->mode = MODE_INTERACTIVE;
    play(cue, ctx, CUE_CLOSE);
}

void exhibit_cancel_selection(exhibit_state_t *s)
{
    s->candidate = -1;
}

void exhibit_next(exhibit_state_t *s, uint32_t now, uint8_t index, exhibit_cue_fn_t cue, void *ctx)
{
    if (s->asleep || exhibit_selecting(s) || index == s->index || index >= MODEL_COUNT) return;
    exhibit_interrupt(s, now);
    s->index = index;
    play(cue, ctx, CUE_SWITCH);
}

void exhibit_toggle_mode(exhibit_state_t *s, uint32_t now, exhibit_cue_fn_t cue, void *ctx)
{
    if (s->asleep || exhibit_selecting(s)) return;
    exhibit_interrupt(s, now);
    s->mode = s->mode == MODE_INTERACTIVE ? MODE_EXPLODED : MODE_INTERACTIVE;
    play(cue, ctx, s->mode == MODE_EXPLODED ? CUE_SPREAD : CUE_CLOSE);
}

void exhibit_toggle_power(exhibit_state_t *s, uint32_t now)
{
    exhibit_interrupt(s, now);
    exhibit_cancel_selection(s);
    s->asleep = !s->asleep;
}
