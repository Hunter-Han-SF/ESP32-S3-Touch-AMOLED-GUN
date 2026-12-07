#include "board_audio.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include "assets_audio.h"
#include "bsp/esp32_s3_touch_amoled_2_16.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

/* Audio counterpart of web/src/audio.ts: recorded cues with the web gains and
 * rates, synthesized UI tones and the brass clink that follows a shot. */

static const char *TAG = "board_audio";

enum {
    AUDIO_SR = 32000, MIX_FRAMES = 256, MAX_VOICES = 6, QUEUE_LENGTH = 12,
    DEFAULT_VOL = 85, MASTER_Q8 = 210 /* 0.82 */,
};

typedef enum { CMD_PLAY = 0, CMD_STOP } command_kind_t;

typedef struct {
    uint8_t kind, cue, variant;
    uint32_t cycle;
} command_t;

typedef enum { VOICE_NONE = 0, VOICE_PCM, VOICE_TONE, VOICE_CLINK } voice_kind_t;

typedef struct {
    uint8_t kind, profile;
    const int16_t *pcm;
    uint32_t length, pos_fp, step_fp, index, total, cycle3;
    float gain, pitch;
    uint32_t rng;
    float previous_noise;
} voice_t;

typedef struct { float length, base, noise, level; } tone_t;

static esp_codec_dev_handle_t s_speaker;
static QueueHandle_t s_queue;
static atomic_bool s_muted;
static uint32_t s_cycle;

/* web voiceByModel, by catalog index: glock-17, desert-eagle, 1911, revolver. */
static const uint8_t k_voice[MODEL_COUNT] = {1, 0, 2, 3};

typedef struct { audio_clip_id_t clip; float gain, rate; } spec_t;

static const spec_t k_specs[CUE_COUNT][4] = {
    [CUE_PULSE] = {{CLIP_SHOT_DEAGLE, 1.00f, 0.99f}, {CLIP_SHOT_GLOCK, 0.72f, 1.01f},
                   {CLIP_SHOT_1911, 0.84f, 1.00f}, {CLIP_SHOT_REVOLVER, 0.98f, 1.00f}},
    [CUE_SLIDE] = {{CLIP_SLIDE_PULL_DEAGLE, 0.94f, 1}, {CLIP_SLIDE_PULL_GLOCK, 0.78f, 1},
                   {CLIP_SLIDE_PULL_STEEL, 0.86f, 1}, {CLIP_REV_OPEN, 0.82f, 1}},
    [CUE_RETURN] = {{CLIP_SLIDE_RELEASE_DEAGLE, 0.96f, 1}, {CLIP_SLIDE_RELEASE_GLOCK, 0.80f, 1},
                    {CLIP_SLIDE_RELEASE_STEEL, 0.88f, 1}, {CLIP_REV_CLOSE, 0.82f, 1}},
    [CUE_TRANSFER] = {{CLIP_MAG_OUT_STEEL, 0.85f, 0.90f}, {CLIP_MAG_OUT_POLY, 0.78f, 1},
                      {CLIP_MAG_OUT_STEEL, 0.82f, 1}, {CLIP_REV_OPEN, 0.84f, 1}},
    [CUE_DOCK] = {{CLIP_MAG_IN_STEEL, 0.92f, 0.90f}, {CLIP_MAG_IN_POLY, 0.82f, 1},
                  {CLIP_MAG_IN_STEEL, 0.88f, 1}, {CLIP_REV_CLOSE, 0.86f, 1}},
    [CUE_EMPTY] = {{CLIP_DRY_1911, 0.82f, 0.90f}, {CLIP_DRY_POLY, 0.76f, 1},
                   {CLIP_DRY_1911, 0.80f, 1}, {CLIP_DRY_REVOLVER, 0.82f, 1}},
    [CUE_DIAL] = {{CLIP_REV_STEP, 0.78f, 1}},
    [CUE_SLOT] = {{CLIP_REV_LOAD, 0.82f, 0.97f}},
    [CUE_SETTLE] = {{CLIP_REV_CLOSE, 0.85f, 1}},
};

/* web uiProfiles in CUE_FULL, CUE_SPREAD, CUE_CLOSE, CUE_SWITCH order. */
static const uint8_t k_tone_profile[CUE_COUNT] = {
    [CUE_FULL] = 1, [CUE_SPREAD] = 2, [CUE_CLOSE] = 3, [CUE_SWITCH] = 4,
};
static const tone_t k_tones[4] = {
    {0.13f, 510, 0.08f, 0.26f}, {0.22f, 700, 0.33f, 0.20f},
    {0.12f, 620, 0.40f, 0.31f}, {0.08f, 460, 0.12f, 0.17f},
};
static const float k_tone_pitch[4] = {0.86f, 0.97f, 1.08f, 1.20f};
static const float k_clink_pitch[4] = {0.88f, 1.02f, 0.94f, 1.00f};

static voice_t *alloc_voice(voice_t *voices)
{
    for (int i = 0; i < MAX_VOICES; i++) {
        if (voices[i].kind == VOICE_NONE) return &voices[i];
    }
    return &voices[0]; /* Steal voice 0 if full */
}

static void start_clip(voice_t *voices, audio_clip_id_t id, float gain, float rate)
{
    if (id >= CLIP_COUNT) return;
    voice_t *v = alloc_voice(voices);
    memset(v, 0, sizeof(*v));
    v->kind = VOICE_PCM;
    v->pcm = g_audio_clips[id].samples;
    v->length = g_audio_clips[id].length;
    v->step_fp = (uint32_t)(rate * g_audio_clips[id].sample_rate * 65536.0f / AUDIO_SR);
    v->gain = gain;
}

static void start_tone(voice_t *voices, exhibit_cue_t cue, uint8_t variant)
{
    const tone_t *tone = &k_tones[k_tone_profile[cue] - 1];
    voice_t *v = alloc_voice(voices);
    memset(v, 0, sizeof(*v));
    v->kind = VOICE_TONE;
    v->profile = k_tone_profile[cue] - 1;
    v->total = (uint32_t)(tone->length * AUDIO_SR);
    v->rng = 317u + variant;
    v->pitch = k_tone_pitch[variant];
}

static void start_clink(voice_t *voices, uint8_t variant, uint32_t cycle)
{
    voice_t *v = alloc_voice(voices);
    memset(v, 0, sizeof(*v));
    v->kind = VOICE_CLINK;
    v->total = (uint32_t)(0.52f * AUDIO_SR);
    v->cycle3 = cycle % 3u;
    v->pitch = k_clink_pitch[variant];
    v->gain = 0.85f;
}

static void apply_command(const command_t *cmd, voice_t *voices)
{
    if (cmd->kind == CMD_STOP) {
        memset(voices, 0, MAX_VOICES * sizeof(*voices));
        return;
    }
    if (cmd->cue >= CUE_COUNT) return;
    uint8_t variant = k_voice[cmd->variant % MODEL_COUNT];
    float jitter = 1.0f + ((float)(cmd->cycle % 3u) - 1.0f) * 0.015f;
    if (k_tone_profile[cmd->cue]) {
        start_tone(voices, (exhibit_cue_t)cmd->cue, variant);
        return;
    }
    const spec_t *spec = &k_specs[cmd->cue][variant];
    start_clip(voices, spec->clip, spec->gain,
               spec->rate * (cmd->cue == CUE_PULSE ? jitter : 1.0f)
               + (cmd->cue == CUE_SLOT ? (float)(cmd->cycle % 4u) * 0.025f : 0.0f));
    if (cmd->cue == CUE_PULSE && variant != 3) start_clink(voices, variant, cmd->cycle);
}

static inline float render_voice(voice_t *v)
{
    if (v->kind == VOICE_PCM) {
        uint32_t i0 = v->pos_fp >> 16;
        if (i0 >= v->length) {
            v->kind = VOICE_NONE;
            return 0.0f;
        }
        uint32_t frac = v->pos_fp & 0xFFFFu;
        float s0 = (float)v->pcm[i0] / 32768.0f;
        float s1 = (i0 + 1 < v->length) ? ((float)v->pcm[i0 + 1] / 32768.0f) : 0.0f;
        v->pos_fp += v->step_fp;
        return (s0 + (s1 - s0) * ((float)frac / 65536.0f)) * v->gain;
    }

    if (v->kind == VOICE_TONE) {
        if (v->index >= v->total) {
            v->kind = VOICE_NONE;
            return 0.0f;
        }
        const tone_t *tone = &k_tones[v->profile];
        float t = (float)v->index / AUDIO_SR;
        float norm = (float)v->index / (float)v->total;
        v->rng = 1664525u * v->rng + 1013904223u;
        float next = (float)(int32_t)v->rng / 2147483648.0f;
        float texture = next - v->previous_noise * 0.63f;
        v->previous_noise = next;
        float phase = 6.2831853f * t * tone->base * v->pitch * (1.0f - 0.7f * t);
        float harm = 6.2831853f * t * tone->base * v->pitch * 2.34f;
        float attack = fminf(1.0f, t * 760.0f);
        float decay = 1.0f - norm;
        ++v->index;
        return (sinf(phase) * (1.0f - tone->noise) + 0.31f * sinf(harm) + tone->noise * texture) *
               attack * decay * decay * decay * tone->level;
    }

    if (v->kind == VOICE_CLINK) {
        if (v->index >= v->total) {
            v->kind = VOICE_NONE;
            return 0.0f;
        }
        /* Three metallic strikes; the first two arrive slightly later each cycle. */
        static const float amps[3] = {0.065f, 0.042f, 0.022f};
        static const float hz[3] = {6400, 9250, 12600};
        float cycle = (float)v->cycle3;
        const float times[3] = {0.34f + cycle * 0.008f, 0.42f + cycle * 0.005f, 0.48f};
        float t = (float)v->index / AUDIO_SR;
        float value = 0.0f;
        for (int c = 0; c < 3; c++) {
            float tc = t - times[c];
            if (tc >= 0.0f && tc < 0.05f) {
                float envelope = fminf(1.0f, tc * 2000.0f) * expf(-tc * 100.0f);
                float value_at = 0.0f;
                for (int k = 0; k < 3; k++) {
                    value_at += sinf(6.2831853f * hz[k] * v->pitch * tc) * (k == 0 ? 0.45f : k == 1 ? 0.35f : 0.20f);
                }
                value += value_at * envelope * amps[c];
            }
        }
        ++v->index;
        return value * v->gain;
    }

    return 0.0f;
}

static void audio_task(void *arg)
{
    esp_codec_dev_handle_t speaker = arg;
    static voice_t voices[MAX_VOICES];
    static int16_t stereo[MIX_FRAMES * 2];
    bool codec_muted = false;
    for (;;) {
        bool muted = atomic_load(&s_muted);
        if (muted != codec_muted) {
            codec_muted = muted;
            esp_codec_dev_set_out_mute(speaker, muted);
            if (muted) memset(voices, 0, sizeof(voices));
            else esp_codec_dev_set_out_vol(speaker, DEFAULT_VOL);
        }
        bool active = false;
        for (int i = 0; i < MAX_VOICES; i++) active |= voices[i].kind != VOICE_NONE;
        command_t cmd;
        if (!active) {
            /* Sleep until the next cue; nothing is written while idle. */
            if (xQueueReceive(s_queue, &cmd, pdMS_TO_TICKS(20)) == pdTRUE) apply_command(&cmd, voices);
            continue;
        }
        while (xQueueReceive(s_queue, &cmd, 0) == pdTRUE) apply_command(&cmd, voices);
        for (int f = 0; f < MIX_FRAMES; f++) {
            float mix = 0.0f;
            for (int i = 0; i < MAX_VOICES; i++) {
                if (voices[i].kind != VOICE_NONE) mix += render_voice(&voices[i]);
            }
            mix = (mix * MASTER_Q8) / 256.0f;
            if (mix > 0.98f) mix = 0.98f;
            if (mix < -0.98f) mix = -0.98f;
            int16_t sample = (int16_t)(mix * 32767.0f);
            stereo[2 * f] = stereo[2 * f + 1] = sample;
        }
        esp_codec_dev_write(speaker, stereo, sizeof(stereo));
    }
}

esp_err_t board_audio_start(void)
{
    s_speaker = bsp_audio_codec_speaker_init();
    if (!s_speaker) {
        ESP_LOGE(TAG, "Speaker init failed");
        return ESP_FAIL;
    }
    esp_codec_dev_sample_info_t format = {.bits_per_sample = 16, .channel = 2, .sample_rate = AUDIO_SR};
    if (esp_codec_dev_open(s_speaker, &format) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Speaker open failed");
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_speaker, DEFAULT_VOL);
    esp_codec_dev_set_out_mute(s_speaker, false);
    s_queue = xQueueCreate(QUEUE_LENGTH, sizeof(command_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(audio_task, "board_audio", 4096, s_speaker, 6, NULL, 0) != pdPASS) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "ES8311 speaker ready (%d Hz stereo, %d clips)", AUDIO_SR, CLIP_COUNT);
    return ESP_OK;
}

void board_audio_play(exhibit_cue_t cue, uint8_t shown_model)
{
    if (!s_queue || atomic_load(&s_muted) || cue >= CUE_COUNT) return;
    command_t cmd = {.kind = CMD_PLAY, .cue = (uint8_t)cue,
                     .variant = shown_model < MODEL_COUNT ? shown_model : 0, .cycle = s_cycle++};
    xQueueSend(s_queue, &cmd, 0);
}

void board_audio_stop(void)
{
    if (!s_queue) return;
    command_t cmd = {.kind = CMD_STOP};
    xQueueReset(s_queue);
    xQueueSend(s_queue, &cmd, 0);
}

void board_audio_set_muted(bool muted)
{
    atomic_store(&s_muted, muted);
}
