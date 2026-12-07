#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MODEL_COUNT 4
#define MAX_MODEL_PARTS 9

typedef enum {
    PART_BODY = 0,
    PART_UPPER,
    PART_BARREL,
    PART_RECOIL,
    PART_STRIKER,
    PART_INSERT,
    PART_HAMMER,
    PART_DIAL,
    PART_CRANE,
    PART_PANEL,
    PART_TRIGGER,
} part_role_t;

typedef enum {
    RELOAD_MAGAZINE = 0,
    RELOAD_REVOLVER = 1,
} reload_style_t;

typedef struct {
    int16_t x, y, z;
} mesh_vec3_i16_t;

typedef struct {
    uint16_t v0, v1, v2;
    int8_t nx, ny, nz;
    uint8_t r, g, b;
    uint8_t metallic;
    uint8_t roughness;
} mesh_tri_t;

typedef struct {
    part_role_t role;
    float home[3];
    float explode[3];
    uint32_t vert_offset;
    uint16_t vert_count;
    uint32_t tri_offset;
    uint16_t tri_count;
} model_part_desc_t;

typedef struct {
    const char *id;
    const char *name;
    const char *label;
    uint8_t capacity;
    reload_style_t style;
    uint32_t accent_rgb;
    float view[2];
    float pos_scale;
    uint8_t part_count;
    model_part_desc_t parts[MAX_MODEL_PARTS];
    float muzzle[3];
    float ejection_port[3];
    float slide_travel;
    float barrel_tilt;
    bool has_reload_vec;
    float reload_vec[3];
    bool ejects_shell;
    float flash_scale;
    float shell_scale;
} model_asset_t;

extern const model_asset_t g_model_assets[MODEL_COUNT];
extern const mesh_vec3_i16_t g_model_verts[];
extern const mesh_tri_t g_model_tris[];
