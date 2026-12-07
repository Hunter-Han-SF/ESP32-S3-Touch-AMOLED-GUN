/* Host test for firmware/main/exhibit_state.c (run with gcc, no IDF).
 *
 * Replays the W03, W04 and W05 steps from shared/scenarios.json and asserts
 * balances, actions and the exact cue sequences, plus ports of the
 * web/tests/exhibit.test.mjs state tests: unlimited fire, slide lock on the
 * last round, swipe rules, selector confirm without consuming ammo,
 * interruptions on mode/power/ammo changes and negative cylinder steps.
 *
 * Build & run from this directory:
 *   gcc -std=c11 -Wall -Wextra -Werror -I../../main test_exhibit_state.c \
 *       ../../main/exhibit_state.c -o test_exhibit_state.exe
 *   ./test_exhibit_state.exe [path/to/shared/scenarios.json]
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exhibit_state.h"

static int s_checks, s_failures;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        ++s_checks;                                                           \
        if (!(cond)) {                                                        \
            ++s_failures;                                                     \
            printf("FAIL %s:%d: ", __func__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
        }                                                                     \
    } while (0)

static const char *CUE_NAMES[CUE_COUNT] = {
    "transfer", "dock", "slot", "settle", "full", "pulse", "empty",
    "slide", "return", "dial", "spread", "close", "switch",
};

static int cue_from_name(const char *name)
{
    for (int i = 0; i < CUE_COUNT; ++i) {
        if (strcmp(CUE_NAMES[i], name) == 0) return i;
    }
    return -1;
}

enum { EV_REFILL, EV_SYNC, EV_TAP, EV_TOGGLE_MODE, EV_TOGGLE_POWER, EV_NEXT, EV_INTERRUPT };
static const char *EVENT_NAMES[] = {"refill", "sync", "tap", "toggleMode", "togglePower", "next", "interrupt"};

static int event_from_name(const char *name)
{
    for (unsigned i = 0; i < sizeof(EVENT_NAMES) / sizeof(EVENT_NAMES[0]); ++i) {
        if (strcmp(EVENT_NAMES[i], name) == 0) return (int)i;
    }
    return -1;
}

typedef struct {
    exhibit_state_t state;
    exhibit_cue_t cues[1024];
    unsigned cue_count;
} harness_t;

static void capture_cue(void *ctx, exhibit_cue_t cue)
{
    harness_t *h = ctx;
    if (h->cue_count < sizeof(h->cues) / sizeof(h->cues[0])) h->cues[h->cue_count++] = cue;
}

static bool harness_tap(harness_t *h, uint32_t now)
{
    return exhibit_tap(&h->state, now, capture_cue, h);
}
static void harness_refill(harness_t *h, uint32_t now)
{
    exhibit_refill(&h->state, now, capture_cue, h);
}
static void harness_sync(harness_t *h, uint32_t now)
{
    exhibit_sync(&h->state, now, true, capture_cue, h);
}
static bool harness_swipe(harness_t *h, int direction)
{
    return exhibit_swipe(&h->state, direction, capture_cue, h);
}
static void harness_toggle_mode(harness_t *h, uint32_t now)
{
    exhibit_toggle_mode(&h->state, now, capture_cue, h);
}
static void harness_confirm(harness_t *h)
{
    exhibit_confirm_selection(&h->state, capture_cue, h);
}
static void harness_preview(harness_t *h, uint8_t index)
{
    exhibit_preview(&h->state, index, capture_cue, h);
}
static void harness_next(harness_t *h, uint32_t now, uint8_t index)
{
    exhibit_next(&h->state, now, index, capture_cue, h);
}

/* ---------------------------------------------------------------- scenario file */

typedef struct {
    uint32_t time;
    int event;
    int balance;
    bool full;
} scenario_step_t;

typedef struct {
    char id[40];
    int model;
    int balance;
    scenario_step_t steps[64];
    unsigned step_count;
    int cues[128];
    unsigned cue_count;
} scenario_t;

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *text = malloc((size_t)size + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }
    if (fread(text, 1, (size_t)size, file) != (size_t)size) {
        free(text);
        fclose(file);
        return NULL;
    }
    text[size] = 0;
    fclose(file);
    return text;
}

/* p points at "[[0,"refill",2],...]" */
static bool parse_steps(const char *p, scenario_t *sc)
{
    p = strchr(p, '[');
    if (!p) return false;
    ++p;
    while (*p && *p != ']') {
        if (*p != '[') {
            ++p;
            continue;
        }
        ++p;
        char *end = NULL;
        scenario_step_t step = {0};
        step.time = strtoul(p, &end, 10);
        p = end;
        p = strchr(p, '"');
        if (!p) return false;
        ++p;
        char name[24] = {0};
        size_t n = 0;
        while (*p && *p != '"') {
            if (n + 1 < sizeof(name)) name[n++] = *p;
            ++p;
        }
        step.event = event_from_name(name);
        p = strchr(p, ',');
        if (!p) return false;
        ++p;
        while (*p == ' ') ++p;
        if (*p == '"') {
            step.full = true;
            p = strchr(p + 1, '"');
            if (!p) return false;
            ++p;
        } else {
            step.balance = (int)strtol(p, &end, 10);
            p = end;
        }
        p = strchr(p, ']');
        if (!p) return false;
        ++p;
        if (step.event >= 0 && sc->step_count < sizeof(sc->steps) / sizeof(sc->steps[0])) {
            sc->steps[sc->step_count++] = step;
        }
    }
    return true;
}

/* p points at "["transfer","dock"]" */
static bool parse_cues(const char *p, scenario_t *sc)
{
    p = strchr(p, '[');
    if (!p) return false;
    ++p;
    while (*p && *p != ']') {
        if (*p != '"') {
            ++p;
            continue;
        }
        ++p;
        char name[24] = {0};
        size_t n = 0;
        while (*p && *p != '"') {
            if (n + 1 < sizeof(name)) name[n++] = *p;
            ++p;
        }
        int cue = cue_from_name(name);
        if (cue >= 0 && sc->cue_count < sizeof(sc->cues) / sizeof(sc->cues[0])) {
            sc->cues[sc->cue_count++] = (exhibit_cue_t)cue;
        }
        ++p;
    }
    return true;
}

static bool parse_string_value_after(const char *p, char *out, size_t size)
{
    p = strchr(p, '"');
    if (!p) return false;
    ++p;
    size_t n = 0;
    while (*p && *p != '"') {
        if (n + 1 < size) out[n++] = *p;
        ++p;
    }
    out[n] = 0;
    return *p == '"';
}

static int parse_long_key(const char *line, const char *key)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(line, pattern);
    return p ? (int)strtol(p + strlen(pattern), NULL, 10) : -1;
}

static unsigned parse_scenarios(const char *text, scenario_t *out, unsigned max)
{
    unsigned count = 0;
    const char *line = text;
    while (*line && count < max) {
        const char *eol = strchr(line, '\n');
        size_t len = eol ? (size_t)(eol - line) : strlen(line);
        char buffer[1024];
        if (len >= sizeof(buffer)) len = sizeof(buffer) - 1;
        memcpy(buffer, line, len);
        buffer[len] = 0;
        line = eol ? eol + 1 : line + len;

        const char *id = strstr(buffer, "\"id\"");
        if (!id || strstr(buffer, "\"steps\"") == NULL) continue;
        scenario_t *sc = &out[count];
        memset(sc, 0, sizeof(*sc));
        if (!parse_string_value_after(id, sc->id, sizeof(sc->id))) continue;
        sc->model = parse_long_key(buffer, "model");
        sc->balance = parse_long_key(buffer, "balance");
        const char *steps = strstr(buffer, "\"steps\"");
        const char *cues = strstr(buffer, "\"cues\"");
        if (!steps || !cues || !parse_steps(steps, sc) || !parse_cues(cues, sc)) continue;
        ++count;
    }
    return count;
}

/* ---------------------------------------------------------------- scenario replay */

static void run_scenario(const scenario_t *sc, uint8_t target)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    h.state.index = target;
    h.state.balance[target] = (uint8_t)sc->balance;

    for (unsigned i = 0; i < sc->step_count; ++i) {
        const scenario_step_t *step = &sc->steps[i];
        switch (step->event) {
        case EV_REFILL:
            harness_refill(&h, step->time);
            break;
        case EV_SYNC:
            harness_sync(&h, step->time);
            break;
        case EV_TAP:
            harness_tap(&h, step->time);
            break;
        case EV_TOGGLE_MODE:
            harness_toggle_mode(&h, step->time);
            break;
        case EV_TOGGLE_POWER:
            exhibit_toggle_power(&h.state, step->time);
            break;
        case EV_NEXT:
            harness_next(&h, step->time, (uint8_t)((h.state.index + 1u) % MODEL_COUNT));
            break;
        case EV_INTERRUPT:
            exhibit_interrupt(&h.state, step->time);
            break;
        default:
            CHECK(false, "%s: unknown event %d", sc->id, step->event);
            break;
        }
        uint8_t expected = step->full ? exhibit_models[target].capacity : (uint8_t)step->balance;
        CHECK(h.state.balance[h.state.index] == expected, "%s / %s: %s at %ums gives balance %u, want %u",
              sc->id, exhibit_models[target].id, EVENT_NAMES[step->event], step->time,
              h.state.balance[h.state.index], expected);
    }
    CHECK(h.state.action.kind == ACTION_NONE, "%s / %s: action %d still running at end", sc->id,
          exhibit_models[target].id, (int)h.state.action.kind);
    CHECK(h.cue_count == sc->cue_count, "%s / %s: %u cues, want %u", sc->id, exhibit_models[target].id,
          h.cue_count, sc->cue_count);
    for (unsigned i = 0; i < sc->cue_count && i < h.cue_count; ++i) {
        CHECK((int)h.cues[i] == sc->cues[i], "%s / %s: cue %u is %s, want %s", sc->id, exhibit_models[target].id, i,
              CUE_NAMES[h.cues[i]], CUE_NAMES[sc->cues[i]]);
    }
}

/* ---------------------------------------------------------------- ported tests */

/* web: 'the model wheel previews independently, confirms once and leaves the next press to fire' */
static void test_selector_confirm_without_ammo(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    CHECK(h.state.index == 0, "starts on the glock");

    exhibit_open_selector(&h.state, 0);
    CHECK(exhibit_selecting(&h.state), "selector open");
    CHECK(exhibit_shown_index(&h.state) == 0, "shows the glock");
    harness_preview(&h, 1);
    CHECK(exhibit_shown_index(&h.state) == 1, "previews the desert-eagle");
    CHECK(h.state.index == 0, "keeps the glock selected");
    CHECK(!harness_tap(&h, 10), "tap is blocked in the selector");
    harness_refill(&h, 10);
    harness_toggle_mode(&h, 10);
    CHECK(h.state.action.kind == ACTION_NONE, "refill is blocked in the selector");
    harness_confirm(&h);
    CHECK(!exhibit_selecting(&h.state), "selector closed");
    CHECK(h.state.mode == MODE_INTERACTIVE, "back to interactive");
    CHECK(h.state.balance[h.state.index] == 7, "confirm consumes no ammo");
    CHECK(h.cue_count == 2 && h.cues[0] == CUE_SWITCH && h.cues[1] == CUE_CLOSE,
          "cues are [switch, close], got %u cues", h.cue_count);
    CHECK(harness_tap(&h, 20), "next press fires");
    CHECK(h.state.balance[h.state.index] == 6, "ammo consumed by the tap");
    unsigned pulses = 0;
    for (unsigned i = 0; i < h.cue_count; ++i) pulses += h.cues[i] == CUE_PULSE;
    CHECK(pulses == 1, "one pulse cue");

    exhibit_open_selector(&h.state, 30);
    harness_preview(&h, 3);
    exhibit_cancel_selection(&h.state);
    CHECK(exhibit_shown_index(&h.state) == 1, "cancel keeps the desert-eagle");
    CHECK(h.state.balance[1] == 6, "cancel keeps the balance");
    harness_toggle_mode(&h, 40);
    exhibit_open_selector(&h.state, 45);
    harness_preview(&h, 0);
    harness_confirm(&h);
    CHECK(h.state.mode == MODE_INTERACTIVE, "confirm resets the mode");
    CHECK(h.state.balance[0] == 17, "glock balance untouched");
    exhibit_open_selector(&h.state, 50);
    harness_preview(&h, 2);
    exhibit_toggle_power(&h.state, 60);
    exhibit_toggle_power(&h.state, 70);
    CHECK(!exhibit_selecting(&h.state), "power cycling closes the selector");
    CHECK(h.state.index == 0, "power cycling keeps the glock");
}

/* web: 'unlimited fire works from empty and restores each finite balance and slide endpoint' */
static void test_unlimited_mode(void)
{
    for (uint8_t index = 0; index < MODEL_COUNT; ++index) {
        harness_t h = {0};
        exhibit_state_init(&h.state);
        h.state.index = index;
        uint8_t capacity = exhibit_models[index].capacity;
        for (unsigned i = 0; i < capacity; ++i) CHECK(harness_tap(&h, i), "model %u tap %u", index, i);
        bool retracted = exhibit_slide_retracted(&h.state);
        exhibit_set_ammo_mode(&h.state, AMMO_UNLIMITED, 100);
        CHECK(!exhibit_empty_slide(&h.state), "model %u: unlimited clears the empty slide", index);
        int initial_step = h.state.cylinder_steps;
        for (unsigned i = 0; i < 25; ++i) CHECK(harness_tap(&h, 101 + i), "model %u unlimited tap %u", index, i);
        CHECK(h.state.balance[index] == 0, "model %u: unlimited keeps the balance at zero", index);
        if (exhibit_models[index].style == STYLE_REVOLVER) {
            CHECK(h.state.cylinder_steps == initial_step + 25, "model %u: dial advances in unlimited", index);
        } else {
            CHECK(!harness_swipe(&h, -1), "model %u: no slide reset in unlimited", index);
        }
        harness_refill(&h, 150);
        CHECK(h.state.action.kind == ACTION_NONE, "model %u: refill ignored in unlimited", index);
        harness_next(&h, 200, (uint8_t)((index + 1u) % MODEL_COUNT));
        uint8_t other = h.state.balance[h.state.index];
        CHECK(harness_tap(&h, 201), "model %u: other model fires", index);
        CHECK(h.state.balance[h.state.index] == other, "model %u: other balance untouched", index);
        harness_next(&h, 205, index);
        exhibit_set_ammo_mode(&h.state, AMMO_RELOAD, 210);
        CHECK(h.state.balance[index] == 0, "model %u: reload restores the empty balance", index);
        CHECK(exhibit_slide_retracted(&h.state) == retracted, "model %u: slide endpoint restored", index);
        CHECK(exhibit_empty_slide(&h.state) == (exhibit_models[index].style == STYLE_MAGAZINE),
              "model %u: empty slide state", index);
        CHECK(!harness_tap(&h, 211), "model %u: dry fire from empty", index);
    }
}

/* web: 'changing fire modes cancels a pending refill and retains completed revolver slots' */
static void test_fire_mode_interrupts_refill(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    CHECK(harness_tap(&h, 0), "first tap");
    harness_refill(&h, 10);
    exhibit_set_ammo_mode(&h.state, AMMO_UNLIMITED, 30);
    harness_sync(&h, 1500);
    CHECK(h.state.balance[0] == 16, "interrupted swap keeps 16, got %u", h.state.balance[0]);
    exhibit_set_ammo_mode(&h.state, AMMO_RELOAD, 1510);
    harness_next(&h, 1520, 3);
    h.state.balance[h.state.index] = 1;
    harness_refill(&h, 1530);
    exhibit_set_ammo_mode(&h.state, AMMO_UNLIMITED, 1530 + TIMING_FIRST_SLOT_MS);
    harness_sync(&h, 4000);
    CHECK(h.state.balance[h.state.index] == 2, "one silent slot completes before the switch, got %u",
          h.state.balance[h.state.index]);
}

/* web: 'W05 switching and elapsed-frame catch-up preserve per-model values and suppress stale cues' */
static void test_w05_switching_catchup(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    h.state.index = 3;
    h.state.balance[3] = 2;
    harness_refill(&h, 0);
    harness_sync(&h, 595);
    harness_sync(&h, 595);
    harness_refill(&h, 610);
    harness_next(&h, 690, 0);
    CHECK(h.state.balance[0] == exhibit_models[0].capacity, "catch-up fills the glock");
    harness_sync(&h, 1710);
    harness_next(&h, 1810, 3);
    CHECK(h.state.balance[3] == 4, "revolver keeps 4");
    static const exhibit_cue_t want[] = {CUE_TRANSFER, CUE_SLOT, CUE_SLOT, CUE_SWITCH, CUE_SWITCH};
    CHECK(h.cue_count == 5, "five cues so far, got %u", h.cue_count);
    for (unsigned i = 0; i < 5 && i < h.cue_count; ++i) CHECK(h.cues[i] == want[i], "cue %u", i);
    harness_refill(&h, 1811);
    harness_sync(&h, 3900);
    CHECK(h.state.balance[3] == 6, "second run completes");
    CHECK(h.cue_count == 9, "nine cues total, got %u", h.cue_count);
    static const exhibit_cue_t tail[] = {CUE_TRANSFER, CUE_SLOT, CUE_SLOT, CUE_SETTLE};
    for (unsigned i = 0; i < 4; ++i) CHECK(h.cues[h.cue_count - 4 + i] == tail[i], "tail cue %u", i);
}

/* web: 'the cylinder indexes both ways across complete turns at full and empty balances' */
static void test_cylinder_swipe_rules(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    h.state.index = 3;
    uint8_t capacity = exhibit_models[3].capacity;
    for (uint8_t balance_of = capacity; ; balance_of = 0) {
        h.state.balance[3] = balance_of;
        int before = h.state.cylinder_steps;
        h.cue_count = 0;
        for (int pass = 0; pass < 2; ++pass) {
            int direction = pass == 0 ? 1 : -1;
            for (unsigned i = 0; i < (unsigned)(2 * capacity + 1); ++i) {
                CHECK(harness_swipe(&h, direction), "swipe %d at balance %u", direction, balance_of);
                CHECK(exhibit_cylinder_index(&h.state) < capacity, "cylinder index in range");
            }
        }
        CHECK(h.state.cylinder_steps == before, "full turn cycle is net zero");
        CHECK(h.state.balance[3] == balance_of, "balance untouched by swipes");
        CHECK(h.cue_count == (unsigned)(4 * capacity + 2), "%u dial cues, got %u", 4 * capacity + 2, h.cue_count);
        for (unsigned i = 0; i < h.cue_count; ++i) CHECK(h.cues[i] == CUE_DIAL, "cue %u is a dial", i);
        if (balance_of == 0) break;
    }
    CHECK(harness_swipe(&h, -1), "extra swipe");
    CHECK(exhibit_cylinder_index(&h.state) == capacity - 1, "negative step wraps to the last chamber");
    harness_refill(&h, 0);
    CHECK(!harness_swipe(&h, 1), "swipe blocked during slots");
    harness_sync(&h, TIMING_FIRST_SLOT_MS);
    exhibit_interrupt(&h.state, TIMING_FIRST_SLOT_MS + 1);
    CHECK(exhibit_cylinder_index(&h.state) == 0, "the slot fill turned the cylinder");
    CHECK(harness_tap(&h, 400), "revolver fires");
    CHECK(exhibit_cylinder_index(&h.state) == 1, "tap advances the cylinder");
}

/* web: swipe rules keep a magazine slide locked at each endpoint and cue only
 * actual changes; per-model endpoints survive switching and a full swap. */
static void test_slide_lock_endpoints(void)
{
    for (uint8_t index = 0; index < MODEL_COUNT; ++index) {
        if (exhibit_models[index].style != STYLE_MAGAZINE) continue;
        harness_t h = {0};
        exhibit_state_init(&h.state);
        h.state.index = index;
        uint8_t capacity = exhibit_models[index].capacity;
        CHECK(!harness_swipe(&h, 1), "full magazine refuses the pull");
        for (unsigned i = 0; i < capacity; ++i) CHECK(harness_tap(&h, i), "model %u tap %u", index, i);
        CHECK(exhibit_slide_retracted(&h.state), "last round locks the slide back");
        h.cue_count = 0;
        for (unsigned i = 0; i < 12; ++i) {
            CHECK(!harness_swipe(&h, 1), "already retracted");
            CHECK(harness_swipe(&h, -1), "reset works");
            CHECK(!harness_swipe(&h, -1), "double reset refused");
            CHECK(!exhibit_slide_retracted(&h.state), "slide forward");
            CHECK(harness_swipe(&h, 1), "pull works");
            CHECK(h.state.balance[index] == 0, "no ammo created by swipes");
        }
        CHECK(h.cue_count == 24, "24 slide cues, got %u", h.cue_count);
        for (unsigned i = 0; i < h.cue_count; ++i) {
            exhibit_cue_t want = (i % 2) == 0 ? CUE_RETURN : CUE_SLIDE;
            CHECK(h.cues[i] == want, "cue %u", i);
        }
        harness_refill(&h, 100);
        CHECK(!harness_swipe(&h, -1), "swipe blocked during the swap");
        exhibit_interrupt(&h.state, 200);
        harness_next(&h, 210, (uint8_t)((index + 1u) % MODEL_COUNT));
        CHECK(!exhibit_slide_retracted(&h.state), "other model starts clean");
        harness_next(&h, 220, index);
        CHECK(exhibit_slide_retracted(&h.state), "original endpoint kept per model");
        harness_refill(&h, 230);
        harness_sync(&h, 230 + TIMING_SWAP_MS);
        CHECK(!exhibit_slide_retracted(&h.state), "the dock resets the slide");
        CHECK(h.state.balance[index] == capacity, "swap refills");
    }
}

/* dedicated negative cylinder steps (int8 storage keeps the modular index) */
static void test_negative_cylinder_steps(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    h.state.index = 3;
    uint8_t capacity = exhibit_models[3].capacity;
    for (int i = 1; i <= 2 * capacity + 1; ++i) {
        CHECK(harness_swipe(&h, -1), "swipe -1 #%d", i);
        CHECK(exhibit_cylinder_index(&h.state) < capacity, "index in range");
        CHECK((int)exhibit_cylinder_index(&h.state) == ((capacity - (i % capacity)) % capacity),
              "negative step %d indexes %u", i, exhibit_cylinder_index(&h.state));
    }
    CHECK(h.state.balance[3] == capacity, "balance untouched");
    h.cue_count = 0;
    CHECK(harness_swipe(&h, -1), "one more");
    CHECK(h.cue_count == 1 && h.cues[0] == CUE_DIAL, "dial cue only");
}

/* web: 'each firearm tracks its own independent shot count' */
static void test_per_model_shots(void)
{
    harness_t h = {0};
    exhibit_state_init(&h.state);
    for (unsigned i = 0; i < MODEL_COUNT; ++i) CHECK(h.state.shots[i] == 0, "shots start at zero");
    CHECK(h.state.shots[0] == 0, "fired 0");
    CHECK(h.state.shots[exhibit_shown_index(&h.state)] == 0, "shownFired 0");

    for (unsigned i = 0; i < 3; ++i) CHECK(harness_tap(&h, i), "tap %u", i);
    CHECK(h.state.shots[0] == 3, "three glock shots");

    harness_next(&h, 10, 1);
    for (unsigned i = 0; i < 7; ++i) CHECK(harness_tap(&h, 20 + i), "eagle tap %u", i);
    CHECK(!harness_tap(&h, 30), "eagle dry fire");
    CHECK(h.state.shots[1] == 7, "eagle shots");

    exhibit_set_ammo_mode(&h.state, AMMO_UNLIMITED, 40);
    for (unsigned i = 0; i < 5; ++i) CHECK(harness_tap(&h, 50 + i), "unlimited tap %u", i);
    CHECK(h.state.shots[1] == 12, "unlimited shots count");

    exhibit_set_ammo_mode(&h.state, AMMO_RELOAD, 60);
    harness_next(&h, 70, 2);
    CHECK(harness_tap(&h, 71), "1911 tap");
    CHECK(harness_tap(&h, 72), "1911 tap");
    harness_next(&h, 80, 3);
    for (unsigned i = 0; i < 4; ++i) CHECK(harness_tap(&h, 90 + i), "revolver tap %u", i);
    CHECK(h.state.shots[0] == 3 && h.state.shots[1] == 12 && h.state.shots[2] == 2 && h.state.shots[3] == 4,
          "independent tallies");

    harness_toggle_mode(&h, 100);
    CHECK(!harness_tap(&h, 101), "no fire in exploded mode");
    harness_toggle_mode(&h, 110);
    harness_refill(&h, 120);
    CHECK(!harness_tap(&h, 125), "no fire during slots");
    harness_sync(&h, 3000);
    exhibit_toggle_power(&h.state, 3010);
    CHECK(!harness_tap(&h, 3020), "no fire while asleep");
    exhibit_toggle_power(&h.state, 3030);
    exhibit_open_selector(&h.state, 3040);
    harness_preview(&h, 0);
    CHECK(h.state.shots[exhibit_shown_index(&h.state)] == 3, "shownFired follows the preview");
    CHECK(h.state.shots[3] == 4, "fired stays on the revolver");
    exhibit_cancel_selection(&h.state);
    CHECK(h.state.shots[0] == 3 && h.state.shots[1] == 12 && h.state.shots[2] == 2 && h.state.shots[3] == 4,
          "tallies intact");
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "../../../shared/scenarios.json";
    char *text = read_file(path);
    if (!text) {
        printf("FAIL cannot read %s\n", path);
        return 2;
    }
    scenario_t scenarios[16];
    unsigned count = parse_scenarios(text, scenarios, sizeof(scenarios) / sizeof(scenarios[0]));
    free(text);
    CHECK(count >= 6, "parsed %u scenarios from %s", count, path);

    for (unsigned i = 0; i < count; ++i) {
        /* web/tests/exhibit.test.mjs runs W03 over the three magazine models. */
        if (strncmp(scenarios[i].id, "W03", 3) == 0) {
            for (uint8_t target = 0; target < 3; ++target) run_scenario(&scenarios[i], target);
        } else if (scenarios[i].model >= 0 && scenarios[i].model < MODEL_COUNT) {
            run_scenario(&scenarios[i], (uint8_t)scenarios[i].model);
        }
    }

    test_selector_confirm_without_ammo();
    test_unlimited_mode();
    test_fire_mode_interrupts_refill();
    test_w05_switching_catchup();
    test_cylinder_swipe_rules();
    test_slide_lock_endpoints();
    test_negative_cylinder_steps();
    test_per_model_shots();

    printf("%d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
