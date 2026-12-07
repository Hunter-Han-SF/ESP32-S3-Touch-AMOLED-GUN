#!/usr/bin/env python3
"""Offline converter: GLB + catalog.json + WAV -> C sources for ESP32-S3 firmware."""

from __future__ import annotations

import io
import json
import math
import struct
import wave
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
FW_MAIN = ROOT / "firmware" / "main"
CATALOG_PATH = ROOT / "shared" / "catalog.json"
MODELS_DIR = ROOT / "assets" / "models"
AUDIO_DIR = ROOT / "assets" / "audio"

BALLISTICS = {
    "glock-17": {
        "muzzle": [-2.24, 0.313, 0.0],
        "ejection_port": [-0.26, 0.44, -0.20],
        "slide_travel": 0.62,
        "barrel_tilt": 0.045,
        "reload_vec": [0.38, -0.94, 0.0],
        "ejects_shell": True,
        "flash_scale": 1.0,
        "shell_scale": 1.0,
    },
    "desert-eagle": {
        "muzzle": [-2.61, 0.332, 0.0],
        "ejection_port": [0.15, 0.42, -0.26],
        "slide_travel": 0.74,
        "barrel_tilt": 0.0,
        "reload_vec": [0.25, -0.97, 0.0],
        "ejects_shell": True,
        "flash_scale": 1.32,
        "shell_scale": 1.18,
    },
    "1911": {
        "muzzle": [-2.19, 0.301, 0.0],
        "ejection_port": [-0.18, 0.42, -0.20],
        "slide_travel": 0.62,
        "barrel_tilt": 0.036,
        "reload_vec": [0.31, -0.95, 0.0],
        "ejects_shell": True,
        "flash_scale": 1.08,
        "shell_scale": 1.08,
    },
    "revolver": {
        "muzzle": [-2.52, 0.39, 0.0],
        "ejection_port": [0.0, 0.39, -0.22],
        "slide_travel": 0.0,
        "barrel_tilt": 0.0,
        "reload_vec": None,
        "ejects_shell": False,
        "flash_scale": 1.24,
        "shell_scale": 1.0,
    },
}

ROLE_MAP = {
    "body": "PART_BODY",
    "upper": "PART_UPPER",
    "barrel": "PART_BARREL",
    "recoil": "PART_RECOIL",
    "striker": "PART_STRIKER",
    "insert": "PART_INSERT",
    "hammer": "PART_HAMMER",
    "dial": "PART_DIAL",
    "crane": "PART_CRANE",
    "panel": "PART_PANEL",
    "panel_left": "PART_PANEL",
    "panel_right": "PART_PANEL",
    "trigger_pivot": "PART_TRIGGER",
}

AUDIO_CLIPS = [
    ("CLIP_SHOT_DEAGLE", "shot-deagle.wav"),
    ("CLIP_SHOT_GLOCK", "shot-glock.wav"),
    ("CLIP_SHOT_1911", "shot-1911.wav"),
    ("CLIP_SHOT_REVOLVER", "shot-revolver.wav"),
    ("CLIP_SLIDE_PULL_STEEL", "slide-pull-steel.wav"),
    ("CLIP_SLIDE_RELEASE_STEEL", "slide-release-steel.wav"),
    ("CLIP_SLIDE_PULL_GLOCK", "slide-pull-glock.wav"),
    ("CLIP_SLIDE_RELEASE_GLOCK", "slide-release-glock.wav"),
    ("CLIP_SLIDE_PULL_DEAGLE", "slide-pull-deagle.wav"),
    ("CLIP_SLIDE_RELEASE_DEAGLE", "slide-release-deagle.wav"),
    ("CLIP_MAG_OUT_STEEL", "mag-out-steel.wav"),
    ("CLIP_MAG_IN_STEEL", "mag-in-steel.wav"),
    ("CLIP_MAG_OUT_POLY", "mag-out-poly.wav"),
    ("CLIP_MAG_IN_POLY", "mag-in-poly.wav"),
    ("CLIP_DRY_1911", "dry-1911.wav"),
    ("CLIP_DRY_POLY", "dry-poly.wav"),
    ("CLIP_DRY_REVOLVER", "dry-revolver.wav"),
    ("CLIP_REV_OPEN", "rev-open.wav"),
    ("CLIP_REV_LOAD", "rev-load.wav"),
    ("CLIP_REV_CLOSE", "rev-close.wav"),
    ("CLIP_REV_STEP", "rev-step.wav"),
]


def read_accessor(gltf: dict, bin_blob: bytes, acc_idx: int) -> np.ndarray:
    acc = gltf["accessors"][acc_idx]
    bv = gltf["bufferViews"][acc["bufferView"]]
    count = acc["count"]
    comp_type = acc["componentType"]
    acc_type = acc["type"]

    dtype_map = {
        5120: np.int8,
        5121: np.uint8,
        5122: np.int16,
        5123: np.uint16,
        5125: np.uint32,
        5126: np.float32,
    }
    ncomp_map = {
        "SCALAR": 1,
        "VEC2": 2,
        "VEC3": 3,
        "VEC4": 4,
    }
    dt = np.dtype(dtype_map[comp_type]).newbyteorder("<")
    ncomp = ncomp_map[acc_type]
    elem_bytes = dt.itemsize * ncomp
    stride = bv.get("byteStride", elem_bytes)
    base_off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)

    if stride == elem_bytes:
        arr = np.frombuffer(bin_blob, dtype=dt, count=count * ncomp, offset=base_off)
        arr = arr.reshape((count, ncomp)) if ncomp > 1 else arr.reshape((count,))
    else:
        arr = np.empty((count, ncomp) if ncomp > 1 else (count,), dtype=dt)
        for i in range(count):
            off = base_off + i * stride
            arr[i] = np.frombuffer(bin_blob, dtype=dt, count=ncomp, offset=off)

    if acc.get("normalized", False):
        if comp_type == 5121:
            arr = arr.astype(np.float32) / 255.0
        elif comp_type == 5123:
            arr = arr.astype(np.float32) / 65535.0
    return np.array(arr, copy=True)


def linear_to_srgb_u8(val: float) -> int:
    val = max(0.0, min(1.0, val))
    if val <= 0.0031308:
        s = val * 12.92
    else:
        s = 1.055 * (val ** (1.0 / 2.4)) - 0.055
    return int(round(max(0.0, min(1.0, s)) * 255.0))


def sample_texture(img_arr: np.ndarray, u: float, v: float) -> np.ndarray:
    h, w, _ = img_arr.shape
    uu = u % 1.0
    vv = v % 1.0
    px = min(w - 1, max(0, int(uu * (w - 1) + 0.5)))
    py = min(h - 1, max(0, int(vv * (h - 1) + 0.5)))
    return img_arr[py, px].astype(np.float32)


def decode_glb_images(gltf: dict, bin_blob: bytes) -> list[np.ndarray]:
    images = []
    for img in gltf.get("images", []):
        bv = gltf["bufferViews"][img["bufferView"]]
        off = bv.get("byteOffset", 0)
        raw = bin_blob[off : off + bv["byteLength"]]
        im = Image.open(io.BytesIO(raw)).convert("RGB")
        images.append(np.array(im, dtype=np.uint8))
    return images


def decimate_primitive(
    pos: np.ndarray,
    tris: np.ndarray,
    tri_rgb: np.ndarray,
    tri_met: np.ndarray,
    tri_rgh: np.ndarray,
    target_tris: int,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Spatial vertex-clustering decimation while keeping per-triangle colors/PBR."""
    if len(tris) <= target_tris:
        return pos, tris, tri_rgb, tri_met, tri_rgh

    bmin = pos.min(axis=0)
    bmax = pos.max(axis=0)
    extent = np.maximum(bmax - bmin, 1e-4)

    # Binary search grid resolution N so decimated tri count <= target_tris * 1.08
    lo, hi = 6, 110
    best = None
    for _ in range(12):
        mid = (lo + hi) // 2
        cell_size = extent.max() / mid
        q = np.floor((pos - bmin) / cell_size).astype(np.int32)
        # Pack cell indices into unique integer keys
        keys = (q[:, 0].astype(np.int64) << 40) | (q[:, 1].astype(np.int64) << 20) | q[:, 2].astype(np.int64)
        uniq, inv = np.unique(keys, return_inverse=True)
        new_pos = np.zeros((len(uniq), 3), dtype=np.float32)
        counts = np.bincount(inv)
        for c in range(3):
            new_pos[:, c] = np.bincount(inv, weights=pos[:, c]) / counts

        new_tris = inv[tris]
        keep = (
            (new_tris[:, 0] != new_tris[:, 1])
            & (new_tris[:, 1] != new_tris[:, 2])
            & (new_tris[:, 2] != new_tris[:, 0])
        )
        kept_tris = new_tris[keep]
        # Remove exact duplicate triangles (same sorted vertex triple)
        if len(kept_tris) > 0:
            sorted_t = np.sort(kept_tris, axis=1)
            _, first_idx = np.unique(sorted_t, axis=0, return_index=True)
            first_idx.sort()
            kept_tris = kept_tris[first_idx]
            keep_indices = np.flatnonzero(keep)[first_idx]
        else:
            keep_indices = np.array([], dtype=np.int64)

        best = (new_pos, kept_tris, tri_rgb[keep_indices], tri_met[keep_indices], tri_rgh[keep_indices])
        if len(kept_tris) > target_tris:
            hi = mid - 1
        else:
            lo = mid + 1
            if len(kept_tris) >= target_tris * 0.78:
                break

    assert best is not None
    return best


def weld_vertices(pos: np.ndarray, tris: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    q = np.round(pos, 5)
    _, uniq_idx, inv = np.unique(q, axis=0, return_index=True, return_inverse=True)
    new_pos = pos[uniq_idx]
    new_tris = inv[tris]
    keep = (
        (new_tris[:, 0] != new_tris[:, 1])
        & (new_tris[:, 1] != new_tris[:, 2])
        & (new_tris[:, 2] != new_tris[:, 0])
    )
    return new_pos, new_tris[keep]


def extract_part_mesh(
    gltf: dict,
    bin_blob: bytes,
    images: list[np.ndarray],
    mesh_idx: int,
    part_name: str,
    target_tris: int | None,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    mesh = gltf["meshes"][mesh_idx]
    all_pos = []
    all_tris = []
    all_rgb = []
    all_met = []
    all_rgh = []
    v_off = 0

    mats = gltf.get("materials", [])
    textures = gltf.get("textures", [])

    for prim in mesh["primitives"]:
        pos = read_accessor(gltf, bin_blob, prim["attributes"]["POSITION"]).astype(np.float32)
        if "TEXCOORD_0" in prim["attributes"]:
            uv = read_accessor(gltf, bin_blob, prim["attributes"]["TEXCOORD_0"]).astype(np.float32)
        else:
            uv = None

        if "indices" in prim:
            idx = read_accessor(gltf, bin_blob, prim["indices"]).astype(np.int32).reshape(-1, 3)
        else:
            idx = np.arange(len(pos), dtype=np.int32).reshape(-1, 3)

        mat_idx = prim.get("material")
        bc_factor = [1.0, 1.0, 1.0]
        met_factor = 0.5
        rgh_factor = 0.5
        bc_img = None
        mr_img = None

        if mat_idx is not None and mat_idx < len(mats):
            pbr = mats[mat_idx].get("pbrMetallicRoughness", {})
            bcf = pbr.get("baseColorFactor", [1.0, 1.0, 1.0, 1.0])
            bc_factor = [float(bcf[0]), float(bcf[1]), float(bcf[2])]
            met_factor = float(pbr.get("metallicFactor", 1.0))
            rgh_factor = float(pbr.get("roughnessFactor", 1.0))
            if "baseColorTexture" in pbr and uv is not None:
                ti = pbr["baseColorTexture"]["index"]
                bc_img = images[textures[ti]["source"]]
            if "metallicRoughnessTexture" in pbr and uv is not None:
                ti = pbr["metallicRoughnessTexture"]["index"]
                mr_img = images[textures[ti]["source"]]

        ntri = len(idx)
        rgb = np.empty((ntri, 3), dtype=np.uint8)
        met = np.empty((ntri,), dtype=np.uint8)
        rgh = np.empty((ntri,), dtype=np.uint8)

        if bc_img is not None and uv is not None:
            tri_uv = (uv[idx[:, 0]] + uv[idx[:, 1]] + uv[idx[:, 2]]) / 3.0
            h, w, _ = bc_img.shape
            px = np.clip(np.rint((tri_uv[:, 0] % 1.0) * (w - 1)).astype(np.int32), 0, w - 1)
            py = np.clip(np.rint((tri_uv[:, 1] % 1.0) * (h - 1)).astype(np.int32), 0, h - 1)
            sampled = bc_img[py, px].astype(np.float32)
            # baseColorTexture is sRGB; multiply by baseColorFactor (typically 1,1,1)
            for c in range(3):
                rgb[:, c] = np.clip(np.rint(sampled[:, c] * bc_factor[c]), 0, 255).astype(np.uint8)
        else:
            srgb = [linear_to_srgb_u8(bc_factor[c]) for c in range(3)]
            rgb[:, 0] = srgb[0]
            rgb[:, 1] = srgb[1]
            rgb[:, 2] = srgb[2]

        if mr_img is not None and uv is not None:
            tri_uv = (uv[idx[:, 0]] + uv[idx[:, 1]] + uv[idx[:, 2]]) / 3.0
            h, w, _ = mr_img.shape
            px = np.clip(np.rint((tri_uv[:, 0] % 1.0) * (w - 1)).astype(np.int32), 0, w - 1)
            py = np.clip(np.rint((tri_uv[:, 1] % 1.0) * (h - 1)).astype(np.int32), 0, h - 1)
            mr_s = mr_img[py, px]
            rgh[:] = np.clip(np.rint(mr_s[:, 1].astype(np.float32) * rgh_factor), 0, 255).astype(np.uint8)
            met[:] = np.clip(np.rint(mr_s[:, 2].astype(np.float32) * met_factor), 0, 255).astype(np.uint8)
        else:
            met[:] = int(round(max(0.0, min(1.0, met_factor)) * 255))
            rgh[:] = int(round(max(0.0, min(1.0, rgh_factor)) * 255))

        all_pos.append(pos)
        all_tris.append(idx + v_off)
        all_rgb.append(rgb)
        all_met.append(met)
        all_rgh.append(rgh)
        v_off += len(pos)

    pos_cat = np.vstack(all_pos)
    tris_cat = np.vstack(all_tris)
    rgb_cat = np.vstack(all_rgb)
    met_cat = np.concatenate(all_met)
    rgh_cat = np.concatenate(all_rgh)

    if target_tris is not None and len(tris_cat) > target_tris:
        pos_cat, tris_cat, rgb_cat, met_cat, rgh_cat = decimate_primitive(
            pos_cat, tris_cat, rgb_cat, met_cat, rgh_cat, target_tris
        )
    else:
        # Weld vertices cleanly per triangle group without losing faces
        q = np.round(pos_cat, 5)
        _, uniq_idx, inv = np.unique(q, axis=0, return_index=True, return_inverse=True)
        pos_cat = pos_cat[uniq_idx]
        tris_cat = inv[tris_cat]
        keep = (
            (tris_cat[:, 0] != tris_cat[:, 1])
            & (tris_cat[:, 1] != tris_cat[:, 2])
            & (tris_cat[:, 2] != tris_cat[:, 0])
        )
        tris_cat = tris_cat[keep]
        rgb_cat = rgb_cat[keep]
        met_cat = met_cat[keep]
        rgh_cat = rgh_cat[keep]

    return pos_cat, tris_cat, rgb_cat, met_cat, rgh_cat


def part_budget(model_id: str, part_name: str, orig_tris: int) -> int | None:
    if part_name in ("recoil", "striker"):
        return 340
    if model_id == "revolver":
        if part_name in ("dial", "crane"):
            return 720
        if part_name in ("panel_left", "panel_right"):
            return 420
    if orig_tris > 1500:
        return 1150
    return None


def convert_models():
    catalog = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    all_verts_i16 = []
    all_tris_rows = []
    model_entries = []

    for item in catalog:
        mid = item["id"]
        glb_path = MODELS_DIR / f"{mid}.glb"
        with glb_path.open("rb") as f:
            magic, ver, _ = struct.unpack("<4sII", f.read(12))
            assert magic == b"glTF" and ver == 2
            clen, ctype = struct.unpack("<II", f.read(8))
            assert ctype == 0x4E4F534A
            gltf = json.loads(f.read(clen).decode("utf-8"))
            blen, btype = struct.unpack("<II", f.read(8))
            assert btype == 0x004E4942
            bin_blob = f.read(blen)

        images = decode_glb_images(gltf, bin_blob)
        nodes = gltf["nodes"]
        root_nodes = {nodes[i]["name"]: i for i in gltf["scenes"][0]["nodes"]}

        # Collect parts in catalog order + trigger_pivot under body
        part_specs = []
        body_node_idx = root_nodes["body"]
        for pname in item["parts"]:
            nidx = root_nodes[pname]
            part_specs.append((pname, nidx))
        for child_idx in nodes[body_node_idx].get("children", []):
            if nodes[child_idx].get("name") == "trigger_pivot":
                part_specs.append(("trigger_pivot", child_idx))

        raw_parts = []
        max_abs = 0.01
        for pname, nidx in part_specs:
            node = nodes[nidx]
            mesh_idx = node["mesh"]
            orig_tris = sum(
                gltf["accessors"][pr["indices"]]["count"] // 3
                for pr in gltf["meshes"][mesh_idx]["primitives"]
            )
            budget = part_budget(mid, pname, orig_tris)
            pos, tris, rgb, met, rgh = extract_part_mesh(gltf, bin_blob, images, mesh_idx, pname, budget)
            if len(pos) > 0:
                max_abs = max(max_abs, float(np.abs(pos).max()))
            home = node.get("translation", [0.0, 0.0, 0.0])
            explode = item["explode"].get(pname, [0.0, 0.0, 0.0])
            raw_parts.append((pname, home, explode, pos, tris, rgb, met, rgh))

        pos_scale = max_abs / 32000.0
        parts_meta = []
        total_v = 0
        total_t = 0
        for pname, home, explode, pos, tris, rgb, met, rgh in raw_parts:
            v_start = len(all_verts_i16)
            t_start = len(all_tris_rows)

            qpos = np.clip(np.rint(pos / pos_scale), -32767, 32767).astype(np.int16)
            for row in qpos:
                all_verts_i16.append((int(row[0]), int(row[1]), int(row[2])))

            # Compute quantized face normals from actual quantized positions
            for ti in range(len(tris)):
                i0, i1, i2 = int(tris[ti, 0]), int(tris[ti, 1]), int(tris[ti, 2])
                p0 = qpos[i0].astype(np.float32)
                p1 = qpos[i1].astype(np.float32)
                p2 = qpos[i2].astype(np.float32)
                e1 = p1 - p0
                e2 = p2 - p0
                n = np.cross(e1, e2)
                nlen = float(np.linalg.norm(n))
                if nlen < 1e-6:
                    continue
                n = n / nlen
                nx = max(-127, min(127, int(round(n[0] * 127.0))))
                ny = max(-127, min(127, int(round(n[1] * 127.0))))
                nz = max(-127, min(127, int(round(n[2] * 127.0))))
                all_tris_rows.append((
                    i0, i1, i2, nx, ny, nz,
                    int(rgb[ti, 0]), int(rgb[ti, 1]), int(rgb[ti, 2]),
                    int(met[ti]), int(rgh[ti]),
                ))

            v_cnt = len(all_verts_i16) - v_start
            t_cnt = len(all_tris_rows) - t_start
            total_v += v_cnt
            total_t += t_cnt
            parts_meta.append({
                "role": ROLE_MAP[pname],
                "home": [float(x) for x in home],
                "explode": [float(x) for x in explode],
                "vert_offset": v_start,
                "vert_count": v_cnt,
                "tri_offset": t_start,
                "tri_count": t_cnt,
            })

        b = BALLISTICS[mid]
        accent_hex = int(item["accent"].lstrip("#"), 16)
        model_entries.append({
            "id": mid,
            "name": item["name"],
            "label": item["label"],
            "capacity": int(item["capacity"]),
            "style": "RELOAD_REVOLVER" if item["style"] == "revolver" else "RELOAD_MAGAZINE",
            "accent_rgb": accent_hex,
            "view": [float(item["view"][0]), float(item["view"][1])],
            "pos_scale": pos_scale,
            "parts": parts_meta,
            "ballistics": b,
        })
        print(f"Model {mid}: {len(parts_meta)} parts, {total_v} verts, {total_t} tris")

    # Emit assets_models.h
    h_text = """#pragma once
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
"""
    (FW_MAIN / "assets_models.h").write_text(h_text, encoding="utf-8", newline="\n")

    # Emit assets_models.c
    c_lines = ['#include "assets_models.h"', ""]
    c_lines.append(f"const mesh_vec3_i16_t g_model_verts[{len(all_verts_i16)}] = {{")
    for x, y, z in all_verts_i16:
        c_lines.append(f"    {{{x}, {y}, {z}}},")
    c_lines.append("};")
    c_lines.append("")
    c_lines.append(f"const mesh_tri_t g_model_tris[{len(all_tris_rows)}] = {{")
    for row in all_tris_rows:
        c_lines.append(
            f"    {{{row[0]}, {row[1]}, {row[2]}, {row[3]}, {row[4]}, {row[5]}, {row[6]}, {row[7]}, {row[8]}, {row[9]}, {row[10]}}},"
        )
    c_lines.append("};")
    c_lines.append("")
    c_lines.append("const model_asset_t g_model_assets[MODEL_COUNT] = {")
    for me in model_entries:
        b = me["ballistics"]
        rv = b["reload_vec"] if b["reload_vec"] is not None else [0.0, 0.0, 0.0]
        c_lines.append("    {")
        c_lines.append(f'        .id = "{me["id"]}",')
        c_lines.append(f'        .name = {json.dumps(me["name"], ensure_ascii=False)},')
        c_lines.append(f'        .label = "{me["label"]}",')
        c_lines.append(f'        .capacity = {me["capacity"]},')
        c_lines.append(f'        .style = {me["style"]},')
        c_lines.append(f'        .accent_rgb = 0x{me["accent_rgb"]:06X},')
        c_lines.append(f'        .view = {{{me["view"][0]:.6f}f, {me["view"][1]:.6f}f}},')
        c_lines.append(f'        .pos_scale = {me["pos_scale"]:.9e}f,')
        c_lines.append(f'        .part_count = {len(me["parts"])},')
        c_lines.append("        .parts = {")
        for p in me["parts"]:
            c_lines.append(
                f'            {{{p["role"]}, {{{p["home"][0]:.6f}f, {p["home"][1]:.6f}f, {p["home"][2]:.6f}f}}, '
                f'{{{p["explode"][0]:.6f}f, {p["explode"][1]:.6f}f, {p["explode"][2]:.6f}f}}, '
                f'{p["vert_offset"]}u, {p["vert_count"]}u, {p["tri_offset"]}u, {p["tri_count"]}u}},'
            )
        c_lines.append("        },")
        c_lines.append(f'        .muzzle = {{{b["muzzle"][0]:.4f}f, {b["muzzle"][1]:.4f}f, {b["muzzle"][2]:.4f}f}},')
        c_lines.append(f'        .ejection_port = {{{b["ejection_port"][0]:.4f}f, {b["ejection_port"][1]:.4f}f, {b["ejection_port"][2]:.4f}f}},')
        c_lines.append(f'        .slide_travel = {b["slide_travel"]:.4f}f,')
        c_lines.append(f'        .barrel_tilt = {b["barrel_tilt"]:.4f}f,')
        c_lines.append(f'        .has_reload_vec = {"true" if b["reload_vec"] is not None else "false"},')
        c_lines.append(f'        .reload_vec = {{{rv[0]:.4f}f, {rv[1]:.4f}f, {rv[2]:.4f}f}},')
        c_lines.append(f'        .ejects_shell = {"true" if b["ejects_shell"] else "false"},')
        c_lines.append(f'        .flash_scale = {b["flash_scale"]:.4f}f,')
        c_lines.append(f'        .shell_scale = {b["shell_scale"]:.4f}f,')
        c_lines.append("    },")
    c_lines.append("};")
    (FW_MAIN / "assets_models.c").write_text("\n".join(c_lines) + "\n", encoding="utf-8", newline="\n")
    verts_kb = len(all_verts_i16) * 6 / 1024
    tris_kb = len(all_tris_rows) * 14 / 1024
    print(f"Total geometry flash footprint: verts={verts_kb:.1f} KiB, tris={tris_kb:.1f} KiB, total={verts_kb + tris_kb:.1f} KiB")


def convert_audio():
    h_lines = [
        "#pragma once",
        "#include <stdint.h>",
        "#include <stddef.h>",
        "",
        "typedef enum {",
    ]
    for enum_name, _ in AUDIO_CLIPS:
        h_lines.append(f"    {enum_name},")
    h_lines.extend([
        "    CLIP_COUNT",
        "} audio_clip_id_t;",
        "",
        "typedef struct {",
        "    const int16_t *samples;",
        "    uint32_t length;",
        "    uint32_t sample_rate;",
        "} audio_clip_t;",
        "",
        "extern const audio_clip_t g_audio_clips[CLIP_COUNT];",
    ])
    (FW_MAIN / "assets_audio.h").write_text("\n".join(h_lines) + "\n", encoding="utf-8", newline="\n")

    c_lines = ['#include "assets_audio.h"', ""]
    clip_metas = []
    total_samples = 0
    for enum_name, fname in AUDIO_CLIPS:
        path = AUDIO_DIR / fname
        with wave.open(str(path), "rb") as w:
            assert w.getnchannels() == 1, f"{fname} must be mono"
            assert w.getsampwidth() == 2, f"{fname} must be 16-bit"
            sr = w.getframerate()
            raw = w.readframes(w.getnframes())
            pcm = np.frombuffer(raw, dtype=np.int16)
        sym = f"pcm_{enum_name.lower()}"
        c_lines.append(f"static const int16_t {sym}[{len(pcm)}] = {{")
        for i in range(0, len(pcm), 16):
            chunk = ", ".join(str(int(v)) for v in pcm[i : i + 16])
            c_lines.append(f"    {chunk},")
        c_lines.append("};")
        c_lines.append("")
        clip_metas.append((sym, len(pcm), sr))
        total_samples += len(pcm)

    c_lines.append("const audio_clip_t g_audio_clips[CLIP_COUNT] = {")
    for sym, length, sr in clip_metas:
        c_lines.append(f"    {{{sym}, {length}u, {sr}u}},")
    c_lines.append("};")
    (FW_MAIN / "assets_audio.c").write_text("\n".join(c_lines) + "\n", encoding="utf-8", newline="\n")
    print(f"Total audio flash footprint: {total_samples * 2 / 1024:.1f} KiB ({len(AUDIO_CLIPS)} clips)")


if __name__ == "__main__":
    convert_models()
    convert_audio()
