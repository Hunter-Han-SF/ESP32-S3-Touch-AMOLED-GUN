"""Procedural CAD & PBR glTF 2.0 (.glb) generator for Desert Eagle Mark XIX (.50 AE).

Coordinate system (mm before scaling by S = 4.65 / 273.0):
  -X = Muzzle / front, +X = Rear / backstrap
  +Y = Up, -Y = Down
  +Z = Left side of pistol (faces viewer in side view)
  -Z = Right side of pistol (ejection side)
Origin: y_mm=0 at frame-to-slide rail seam, z_mm=0 symmetry plane, muzzle at x_mm=-152, rear slide at x_mm=+100.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_glock17 import (  # noqa: E402
    MeshBuilder,
    _encode_png,
    _height_to_normal,
    _load_font,
    add_rounded_rect_prism_x,
    audit_meshes,
    pack_glb,
)

SCALE = 4.65 / 273.0
ROOT_DIR = Path(__file__).resolve().parent.parent
OUT_GLB = ROOT_DIR / "assets" / "models" / "desert-eagle.glb"


# ==============================================================================
# 1. PROCEDURAL PBR TEXTURES
# ==============================================================================

def make_stainless_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 1024x512 brushed satin stainless steel albedo, normal, and MR maps.
    u = (x_mm + 152) / 273.0 (0 = muzzle, 1 = beavertail rear).
    Left side (+Z) rollmark band: v in [0.55, 0.95].
    Clean brushed steel band (top, chamfers, right side, internals): v in [0.05, 0.49].
    """
    w, h = 1024, 512
    rng = np.random.default_rng(5044)

    row_noise = rng.normal(0.0, 1.0, size=(h, 1)).astype(np.float32)
    fine_noise = rng.normal(0.0, 0.35, size=(h, w)).astype(np.float32)
    streak = rng.normal(0.0, 1.0, size=(h, w // 24)).astype(np.float32)
    streak_img = Image.fromarray(np.clip((streak * 0.28 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L")
    streak_up = np.asarray(streak_img.resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0 - 0.5
    grain = 0.45 * row_noise + 0.40 * streak_up + 0.15 * fine_noise

    # Satin stainless steel (#c4c8cc)
    base_r = np.full((h, w), 196.0, dtype=np.float32) + grain * 6.5
    base_g = np.full((h, w), 200.0, dtype=np.float32) + grain * 6.5
    base_b = np.full((h, w), 205.0, dtype=np.float32) + grain * 6.8

    rough = np.full((h, w), 0.28, dtype=np.float32) + grain * 0.035
    metal = np.full((h, w), 0.88, dtype=np.float32)
    height = 0.5 + grain * 0.03

    # Subtle laser-etched rollmarks on Left Side (+Z) barrel/frame area (v in [0.55, 0.95])
    engrave = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(engrave)
    f_title = _load_font(17, bold=True)
    f_sub = _load_font(12, bold=True)

    def x_px(xmm: float) -> int:
        return int(((xmm + 152.0) / 273.0) * w)

    # Frame/slide left-side band: y_mm in [-14, +24] -> v in [0.55, 0.95]
    def y_px_left(ym: float) -> int:
        t = (24.0 - ym) / 38.0
        v = 0.55 + min(1.0, max(0.0, t)) * 0.40
        return int(v * h)

    draw.text((x_px(-104.0), y_px_left(-2.5)), "DESERT EAGLE PISTOL", fill=165, font=f_title)
    draw.text((x_px(-104.0), y_px_left(-6.8)), "MAGNUM RESEARCH INC.  MINNEAPOLIS, MN", fill=135, font=f_sub)
    draw.text((x_px(-138.0), y_px_left(-8.5)), ".50 AE", fill=155, font=f_sub)

    eng_arr = np.asarray(engrave.filter(ImageFilter.GaussianBlur(0.6)), dtype=np.float32) / 255.0
    base_r -= eng_arr * 58.0
    base_g -= eng_arr * 58.0
    base_b -= eng_arr * 56.0
    height -= eng_arr * 0.22
    rough += eng_arr * 0.16
    metal -= eng_arr * 0.14

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=1.9)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


def make_rubber_grip_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 512x512 diamond-checkered black rubber wrap-around grip textures.
    u in [0, 1] wraps across grip height (y_mm in [-122, -18]), v in [0, 1] across front-to-back.
    """
    w, h = 512, 512
    rng = np.random.default_rng(5050)
    micro = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
    micro_s = np.asarray(
        Image.fromarray(np.clip((micro * 0.18 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L").filter(ImageFilter.GaussianBlur(0.7)),
        dtype=np.float32,
    ) / 255.0 - 0.5

    uu = np.linspace(0.0, 1.0, w, dtype=np.float32)[None, :]
    vv = np.linspace(0.0, 1.0, h, dtype=np.float32)[:, None]

    # Diamond checkering inside central panel border (u in [0.12, 0.88], v in [0.14, 0.86])
    in_u = (uu > 0.12) & (uu < 0.88)
    in_v = (vv > 0.14) & (vv < 0.86)
    d1 = np.abs(((uu + vv) * 26.0) % 1.0 - 0.5) * 2.0
    d2 = np.abs(((uu - vv) * 26.0) % 1.0 - 0.5) * 2.0
    diamond = np.maximum(0.0, 1.0 - np.maximum(d1, d2) * 1.35)

    mask = (in_u & in_v).astype(np.float32)
    mask = np.asarray(Image.fromarray((mask * 255).astype(np.uint8), mode="L").filter(ImageFilter.GaussianBlur(2.5)), dtype=np.float32) / 255.0

    base_r = np.full((h, w), 31.0, dtype=np.float32) + micro_s * 5.0 + mask * (diamond - 0.3) * 9.0
    base_g = np.full((h, w), 33.0, dtype=np.float32) + micro_s * 5.0 + mask * (diamond - 0.3) * 9.0
    base_b = np.full((h, w), 36.0, dtype=np.float32) + micro_s * 5.5 + mask * (diamond - 0.3) * 9.5

    height = 0.50 + micro_s * 0.05 + mask * diamond * 0.45
    rough = np.full((h, w), 0.84, dtype=np.float32) - mask * diamond * 0.10 + micro_s * 0.04
    metal = np.full((h, w), 0.02, dtype=np.float32)

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=3.0)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


# ==============================================================================
# 2. DESERT EAGLE MARK XIX CAD SUB-ASSEMBLIES (in mm)
# ==============================================================================

def _steel_uv(x: float, y: float, z: float) -> tuple[float, float]:
    u = min(0.995, max(0.005, (x + 152.0) / 273.0))
    if z > 13.5 and -14.0 <= y <= 24.0:
        t = (24.0 - y) / 38.0
        v = 0.55 + min(1.0, max(0.0, t)) * 0.40
    else:
        v = 0.25
    return (u, v)


def build_body_meshes() -> tuple[dict[str, MeshBuilder], dict[str, MeshBuilder]]:
    """Stainless steel frame, dust cover, beavertail, trigger guard, hollow magwell, controls + trigger_pivot."""
    steel = MeshBuilder("StainlessSteel")
    blued = MeshBuilder("BluedSteelControls")

    # --- A. Dust cover & main frame rails (x in [-112, +100], y in [-14.0, 0.0]) ---
    # Front nose at x=-112 mates cleanly behind barrel's gas-block chin.
    # Side flats zw=15.0 with slight recessed upper rail shelf at x in [-112, +14] so slide arms sit flush.
    frame_secs: list[list[np.ndarray]] = []
    for x in (-112.0, -40.0, 14.0, 86.0, 100.0):
        zw = 14.6 if x <= 14.0 else 15.0
        pts = [
            (-14.0, zw - 1.5),
            (-14.0, -(zw - 1.5)),
            (-12.2, -zw),
            (0.0, -zw),
            (0.0, zw),
            (-12.2, zw),
        ]
        frame_secs.append([np.array([x, y, z]) for y, z in pts])
    steel.add_lofted_loop(
        frame_secs, closed_caps=(True, True),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Raised frame rail guide blocks inside cavity (visible in exploded view)
    steel.add_box(-98.0, 12.0, -1.0, 3.2, -10.2, -7.2, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    steel.add_box(-98.0, 12.0, -1.0, 3.2, 7.2, 10.2, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    steel.add_box(66.0, 96.0, -1.0, 4.0, -10.8, -8.0, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    steel.add_box(66.0, 96.0, -1.0, 4.0, 8.0, 10.8, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # --- B. Swept-back Desert Eagle Beavertail Tang (x in [+88, +121]) ---
    tail_secs: list[list[np.ndarray]] = []
    for x in (88.0, 98.0, 108.0, 116.0, 121.0):
        t = (x - 88.0) / 33.0
        yt = 0.0 + 1.8 * (t ** 1.3) - 2.2 * (t ** 3)
        yb = -14.0 + 10.5 * t
        zw = 15.0 * (1.0 - 0.68 * (t ** 1.6))
        pts = [
            (yb, zw * 0.7), (yb, -zw * 0.7), (yb + 1.5, -zw),
            (yt - 1.2, -zw), (yt, -zw * 0.7), (yt, zw * 0.7), (yt - 1.2, zw), (yb + 1.5, zw),
        ]
        tail_secs.append([np.array([x, y, z]) for y, z in pts])
    steel.add_lofted_loop(tail_secs, closed_caps=(True, True), uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z))

    # --- C. Squared-off Combat Trigger Guard (x in [-18, +32], y in [-47, -14]) ---
    guard_poly = [
        (-18.0, -14.0),
        (-18.0, -40.5),
        (-19.5, -43.5),  # subtle lower finger-hook
        (-16.5, -47.2),
        (29.0, -47.0),
        (36.0, -42.5),
        (45.0, -31.0),
        (45.0, -14.0),
        (34.0, -14.0),
        (31.0, -25.0),
        (25.0, -37.5),
        (21.0, -40.5),
        (-7.5, -40.5),
        (-10.5, -37.5),
        (-10.5, -14.0),
    ]
    steel.add_extruded_polygon_z(
        guard_poly, -9.2, 9.2, bevel=1.35,
        uv_fn=lambda f, x, y, z: _steel_uv(x, y, z),
    )

    # --- D. Heavy Steel Grip Frame with Hollow Magwell (14 deg slant, y in [-14, -124]) ---
    tan14 = math.tan(math.radians(14.0))  # 0.249328
    ys = np.linspace(-14.0, -124.0, 16)
    outer_secs: list[list[np.ndarray]] = []
    inner_secs: list[list[np.ndarray]] = []

    for y in ys:
        shift = (-y - 14.0) * tan14
        xf = 32.5 + shift
        xb = 92.5 + shift
        # Slight flared magwell lip at bottom (y < -114)
        flare = max(0.0, (-y - 114.0) / 10.0) * 1.6
        zw = 14.6 + flare
        ring_out = [
            np.array([xf - flare * 0.8, y, 0.0]),
            np.array([xf + 2.0, y, zw * 0.65]),
            np.array([xf + 9.0, y, zw]),
            np.array([xb - 9.0, y, zw]),
            np.array([xb - 2.0, y, zw * 0.65]),
            np.array([xb + flare * 0.8, y, 0.0]),
            np.array([xb - 2.0, y, -zw * 0.65]),
            np.array([xb - 9.0, y, -zw]),
            np.array([xf + 9.0, y, -zw]),
            np.array([xf + 2.0, y, -zw * 0.65]),
        ]
        outer_secs.append(ring_out)

        ixf = 41.5 + shift
        ixb = ixf + 41.5
        izw = 10.8
        ring_in = [
            np.array([ixf, y, 0.0]),
            np.array([ixf + 1.5, y, izw * 0.68]),
            np.array([ixf + 6.0, y, izw]),
            np.array([ixb - 6.0, y, izw]),
            np.array([ixb - 1.5, y, izw * 0.68]),
            np.array([ixb, y, 0.0]),
            np.array([ixb - 1.5, y, -izw * 0.68]),
            np.array([ixb - 6.0, y, -izw]),
            np.array([ixf + 6.0, y, -izw]),
            np.array([ixf + 1.5, y, -izw * 0.68]),
        ]
        inner_secs.append(ring_in)

    steel.add_lofted_loop(
        outer_secs, closed_caps=(True, False),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    steel.add_lofted_loop(
        inner_secs, closed_caps=(True, False),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
        expect_inward=True,
    )

    # Bottom magwell rim connecting outer_secs[-1] and inner_secs[-1] (facing -Y)
    bo = outer_secs[-1]
    bi = inner_secs[-1]
    for i in range(10):
        j = (i + 1) % 10
        # Verify -Y normal: cross(bi[i]-bo[i], bo[j]-bo[i]) -> -Y
        steel.add_quad(
            bo[i], bi[i], bi[j], bo[j],
            _steel_uv(*bo[i]), _steel_uv(*bi[i]), _steel_uv(*bi[j]), _steel_uv(*bo[j]),
        )

    # --- E. External Matte Black Controls ---
    # 1. Stepped horizontal Slide Stop Lever on +Z left side
    stop_poly = [(34.0, -7.2), (80.0, -7.2), (81.0, -10.5), (74.0, -13.0), (34.0, -11.5)]
    blued.add_extruded_polygon_z(stop_poly, 14.5, 16.5, bevel=0.45)
    blued.add_box(40.0, 74.0, -9.8, -6.8, 15.8, 17.8)

    # 2. Circular Takedown Pivot Button (+Z) & Right Disassembly Latch (-Z)
    blued.add_cylinder_z(-10.0, -8.8, 14.0, 16.3, 4.4, segs=20)
    blued.add_cylinder_z(-10.0, -8.8, -16.5, -14.0, 3.8, segs=18)
    # Trigger pin & grip frame pins
    blued.add_cylinder_z(13.0, -14.0, -15.4, 15.4, 2.1, segs=16)

    # 3. Circular Magazine Release Button (+Z behind trigger guard)
    blued.add_cylinder_z(34.5, -39.5, 13.5, 16.8, 4.3, segs=20)

    # --- F. Child node: trigger_pivot (pin at [+13.0, -14.0, 0]) ---
    trig_blued = MeshBuilder("BluedSteelControls")
    trig_poly = [
        (-2.5, 0.0),
        (2.8, 0.0),
        (1.5, -9.0),
        (-2.0, -17.5),
        (-5.2, -24.5),
        (-1.8, -28.0),
        (-6.2, -28.5),
        (-10.0, -22.5),
        (-7.2, -14.0),
        (-4.0, -6.5),
    ]
    trig_blued.add_extruded_polygon_z(trig_poly, -3.5, 3.5, bevel=0.8)

    return {"StainlessSteel": steel, "BluedSteelControls": blued}, {"BluedSteelControls": trig_blued}


def build_upper_meshes() -> dict[str, MeshBuilder]:
    """Authentic open-front reciprocating slide + stepped rear housing + 12 slanted serrations + ambidextrous safety + rotating bolt."""
    steel = MeshBuilder("StainlessSteel")
    blued = MeshBuilder("BluedSteelControls")
    red = MeshBuilder("SafetyRedDot")
    white = MeshBuilder("WhiteSightPaint")

    # --- A. Open-Front U-Yoke Slide Arms (x in [-112, +14], y in [0.0, 14.0]) ---
    # Completely OPEN top and bottom so fixed sculpted barrel sits cleanly through the middle!
    for zsign in (-1.0, 1.0):
        z_in = zsign * 11.4
        z_out = zsign * 15.6
        z_lo, z_hi = min(z_in, z_out), max(z_in, z_out)
        add_rounded_rect_prism_x(
            steel, -112.0, 14.0, 0.0, 14.0, z_lo, z_hi,
            chamfer_top=1.6, chamfer_bot=0.8,
            uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
        )
    # Low front U-yoke nose bridge beneath the barrel chin interface (x in [-112, -102], y in [0.2, 6.2])
    add_rounded_rect_prism_x(
        steel, -112.0, -102.0, 0.2, 6.2, -12.0, 12.0,
        chamfer_top=0.8, chamfer_bot=0.8,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- B. Stepped-Up Rear Slide Housing (x in [+14, +100], y in [0.0, 33.0]) ---
    # Hollowed inverted-U profile with top 45-deg chamfers
    pts_rear_u = [
        (0.0, 11.4),
        (0.0, 15.6),
        (28.0, 15.6),
        (33.0, 10.8),
        (33.0, -10.8),
        (28.0, -15.6),
        (0.0, -15.6),
        (0.0, -11.4),
        (26.5, -11.4),
        (26.5, 11.4),
    ]
    # Segment ahead of serrations: x in [14, 34]
    steel.add_lofted_loop(
        [[np.array([14.0, y, z]) for y, z in pts_rear_u], [np.array([34.0, y, z]) for y, z in pts_rear_u]],
        closed_caps=(True, True),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Segment across serrations (x in [34, 88]): recessed core side walls (|z| <= 14.6) + 12 slanted ridges!
    pts_core = [
        (0.0, 11.4),
        (0.0, 14.6),
        (28.0, 14.6),
        (33.0, 10.8),
        (33.0, -10.8),
        (28.0, -14.6),
        (0.0, -14.6),
        (0.0, -11.4),
        (26.5, -11.4),
        (26.5, 11.4),
    ]
    steel.add_lofted_loop(
        [[np.array([34.0, y, z]) for y, z in pts_core], [np.array([88.0, y, z]) for y, z in pts_core]],
        closed_caps=(True, True),
        uv_fn=lambda x, y, z, s, i: (0.05, 0.25),
    )
    # Darkened recessed groove floor strips so serrations stay crisp in flat 0-deg side view
    tan16 = math.tan(math.radians(16.0))
    y_bot_s, y_top_s = 3.6, 25.0
    dx_slope = (y_top_s - y_bot_s) * tan16
    for zsign in (-1.0, 1.0):
        z_lo, z_hi = min(zsign * 14.5, zsign * 15.65), max(zsign * 14.5, zsign * 15.65)
        zg_lo, zg_hi = min(zsign * 14.4, zsign * 14.75), max(zsign * 14.4, zsign * 14.75)
        steel.add_box(34.0, 88.0, 0.0, y_bot_s, z_lo, z_hi, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
        steel.add_box(34.0, 88.0, y_top_s, 28.0, z_lo, z_hi, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
        n_serr = 12
        pitch = 48.0 / n_serr  # 4.0mm pitch across 48mm
        for k in range(n_serr):
            gx0 = 34.0 + k * pitch
            gx1 = gx0 + 1.6
            rx0 = gx1
            rx1 = 34.0 + (k + 1) * pitch
            poly_groove = [
                (gx0, y_bot_s),
                (gx1, y_bot_s),
                (gx1 + dx_slope, y_top_s),
                (gx0 + dx_slope, y_top_s),
            ]
            blued.add_extruded_polygon_z(poly_groove, zg_lo, zg_hi, bevel=0.0)
            poly_land = [
                (rx0, y_bot_s),
                (rx1, y_bot_s),
                (rx1 + dx_slope, y_top_s),
                (rx0 + dx_slope, y_top_s),
            ]
            steel.add_extruded_polygon_z(
                poly_land, z_lo, z_hi, bevel=0.0,
                uv_fn=lambda f, x, y, z: _steel_uv(x, y, z),
            )

    # Rear tail behind serrations (x in [88, 100])
    # Slanted rear face slightly swept forward at bottom
    s_88 = [np.array([88.0, y, z]) for y, z in pts_rear_u]
    s_100 = [np.array([100.0 - (1.8 if y < 8.0 else 0.0), y, z]) for y, z in pts_rear_u]
    steel.add_lofted_loop(
        [s_88, s_100], closed_caps=(True, True),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- C. Ambidextrous Wing Thumb Safety Levers + Red Dot (both +Z and -Z) ---
    for zsign in (-1.0, 1.0):
        z_in = zsign * 15.0
        z_out = zsign * 18.2
        z_lo, z_hi = min(z_in, z_out), max(z_in, z_out)
        # Safety drum hub
        blued.add_cylinder_z(74.0, 22.8, z_lo, z_hi, 5.1, segs=22)
        # Forward-pointing sculpted thumb wing
        wing_poly = [
            (74.0, 20.5),
            (76.5, 25.2),
            (58.5, 27.8),
            (57.2, 24.5),
            (65.0, 21.8),
        ]
        blued.add_extruded_polygon_z(wing_poly, min(zsign * 15.2, zsign * 19.8), max(zsign * 15.2, zsign * 19.8), bevel=0.55)
        # Red fire-indicator dot below safety drum
        rz_lo, rz_hi = min(zsign * 15.3, zsign * 16.0), max(zsign * 15.3, zsign * 16.0)
        red.add_cylinder_z(64.5, 16.5, rz_lo, rz_hi, 1.35, segs=14)

    # --- D. Tall Combat Dovetail Rear Sight (x in [80, 95], y in [33.0, 40.5]) ---
    blued.add_box(80.0, 95.0, 32.8, 34.8, -10.2, 10.2)
    blued.add_box(81.0, 94.0, 34.8, 40.5, 2.2, 9.5)
    blued.add_box(81.0, 94.0, 34.8, 40.5, -9.5, -2.2)
    # White contrast dots on rear sight face
    white.add_box(93.8, 94.2, 36.8, 38.8, 3.2, 5.2)
    white.add_box(93.8, 94.2, 36.8, 38.8, -5.2, -3.2)

    # --- E. Rotating Multi-Lug Bolt Head projecting inside rear slide (x in [+4, +24], y=19.5) ---
    blued.add_cylinder_x(6.0, 25.0, 19.5, 0.0, 7.6, segs=24)
    # 6 AR-style locking lugs at front face (x in [4.5, 10.5])
    for k in range(6):
        ang = 2.0 * math.pi * k / 6.0
        yc = 19.5 + 8.0 * math.cos(ang)
        zc = 8.0 * math.sin(ang)
        blued.add_box(4.5, 10.5, yc - 1.6, yc + 1.6, zc - 1.6, zc + 1.6)

    return {
        "StainlessSteel": steel,
        "BluedSteelControls": blued,
        "SafetyRedDot": red,
        "WhiteSightPaint": white,
    }


def build_panel_meshes() -> dict[str, MeshBuilder]:
    """One-piece wrap-around black diamond-checkered rubber grip covering +Z, backstrap +X, and -Z."""
    rubber = MeshBuilder("RubberGrip")

    tan14 = math.tan(math.radians(14.0))
    ys = np.linspace(-18.0, -121.0, 14)

    def grip_uv(y: float, z: float, x: float) -> tuple[float, float]:
        u = min(0.98, max(0.02, (-y - 18.0) / 103.0))
        v = min(0.98, max(0.02, (x - (44.0 + (-y - 14.0) * tan14)) / 50.0))
        return (u, v)

    # U-shaped wrap-around profile leaving the frontstrap exposed (starts behind xf+11 on both sides)
    secs: list[list[np.ndarray]] = []
    for y in ys:
        shift = (-y - 14.0) * tan14
        xf_wrap = 44.0 + shift
        xb_out = 96.2 + shift
        xb_in = 91.5 + shift
        zw_out = 17.0
        zw_in = 14.4
        # Smooth palm swell around y = -68
        swell = 2.5 * math.exp(-(((y + 68.0) / 26.0) ** 2))
        xb_out += swell

        pts = [
            np.array([xf_wrap, y, zw_in]),
            np.array([xf_wrap, y, zw_out]),
            np.array([xb_out - 12.0, y, zw_out]),
            np.array([xb_out - 2.5, y, zw_out * 0.65]),
            np.array([xb_out, y, 0.0]),
            np.array([xb_out - 2.5, y, -zw_out * 0.65]),
            np.array([xb_out - 12.0, y, -zw_out]),
            np.array([xf_wrap, y, -zw_out]),
            np.array([xf_wrap, y, -zw_in]),
            np.array([xb_in - 9.0, y, -zw_in]),
            np.array([xb_in - 2.0, y, -zw_in * 0.62]),
            np.array([xb_in, y, 0.0]),
            np.array([xb_in - 2.0, y, zw_in * 0.62]),
            np.array([xb_in - 9.0, y, zw_in]),
        ]
        secs.append(pts)

    rubber.add_lofted_loop(
        secs, closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5, 6},
        uv_fn=lambda x, y, z, s, i: grip_uv(y, z, x),
    )
    return {"RubberGrip": rubber}


def build_barrel_meshes() -> dict[str, MeshBuilder]:
    """Heavy fixed 6-inch Desert Eagle barrel: Weaver scope rib, fluted sides, cylindrical breech, muzzle chin, .50 AE bore."""
    steel = MeshBuilder("StainlessSteel")
    blued = MeshBuilder("BluedSteelControls")
    bore = MeshBuilder("BoreDark")

    # --- A. Top Full-Length Weaver Scope Rib with 2 Cross-Slots (x in [-152, +13], y in [27.5, 32.0]) ---
    # Split around slots at x in [-112, -104] and [-52, -44]
    for x0, x1 in ((-152.0, -112.0), (-104.0, -52.0), (-44.0, 13.0)):
        add_rounded_rect_prism_x(
            steel, x0, x1, 27.2, 32.0, -10.2, 10.2,
            chamfer_top=1.2, chamfer_bot=0.0,
            uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
        )
    # Recessed cross-slot bridges
    steel.add_box(-112.0, -104.0, 27.2, 29.4, -10.0, 10.0, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    steel.add_box(-52.0, -44.0, 27.2, 29.4, -10.0, 10.0, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # Tall ramped black steel Front Blade Sight (x in [-149, -133], y in [32.0, 38.6])
    front_sight_poly = [(-149.0, 31.8), (-133.0, 31.8), (-133.5, 38.6), (-136.5, 38.6)]
    blued.add_extruded_polygon_z(front_sight_poly, -2.1, 2.1, bevel=0.35)

    # --- B. Sculpted Polygonal + Concave-Fluted Front Shroud (x in [-152, -30]) & Cylindrical Breech ([-30, +13]) ---
    # Loft cross sections from muzzle (-152) to rear of breech (+13)
    # Around yc = +19.5, tapering nicely into cylindrical breech at x >= -28!
    barrel_secs: list[list[np.ndarray]] = []
    xs_barrel = [-152.0, -148.0, -112.0, -70.0, -34.0, -24.0, 13.0]
    for x in xs_barrel:
        if x <= -34.0:
            # Sculpted polygonal profile with recessed concave side flute (y in [13..25])
            pts = [
                (6.0, 8.2),
                (11.0, 14.8),
                (14.0, 15.2),
                (19.5, 11.6),   # concave upper side flute trough!
                (25.5, 13.6),
                (27.6, 10.0),
                (27.6, -10.0),
                (25.5, -13.6),
                (19.5, -11.6),  # concave side flute trough!
                (14.0, -15.2),
                (11.0, -14.8),
                (6.0, -8.2),
            ]
        elif x == -24.0:
            # Smooth transition shoulder into cylindrical breech
            pts = [
                (5.6, 5.2),
                (10.0, 11.8),
                (14.5, 14.2),
                (19.5, 14.2),
                (25.0, 12.6),
                (28.2, 8.8),
                (28.2, -8.8),
                (25.0, -12.6),
                (19.5, -14.2),
                (14.5, -14.2),
                (10.0, -11.8),
                (5.6, -5.2),
            ]
        else:
            # Cylindrical heavy breech (yc=19.5, R=14.4 -> matches Image 1 & 2!)
            yc_b, rb = 19.5, 14.3
            angles = [
                math.radians(-160), math.radians(-130), math.radians(-105),
                math.radians(-85), math.radians(-55), math.radians(-25),
                math.radians(25), math.radians(55), math.radians(85),
                math.radians(105), math.radians(130), math.radians(160),
            ]
            pts = [(yc_b + rb * math.cos(a), rb * math.sin(a)) for a in angles]
            # Wait: check loop direction vs front section!
            # Front section goes: (y=6,+z) -> (y=19.5,+z) -> (y=27.6,+z) -> (y=27.6,-z) -> (y=19.5,-z) -> (y=6,-z)
            # That goes +Y -> -Z -> -Y -> +Z (CW in YZ!).
            # With cos(a), sin(a): a=-180 is (-r, 0) bottom; a=-90 is (0, -r) -Z; a=0 is (+r, 0) top; a=+90 is (0, +r) +Z!
            # So going a from +160 -> +130 -> ... -> -160 goes (+z bottom) -> (+z top) -> (-z top) -> (-z bottom)!
            pts = [(yc_b + rb * math.cos(a), rb * math.sin(a)) for a in reversed(angles)]
        barrel_secs.append([np.array([x, y, z]) for y, z in pts])

    steel.add_lofted_loop(
        barrel_secs, closed_caps=(True, True),
        smooth_indices={2, 3, 4, 8, 9, 10},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- C. Forward Angled Trapezoidal Gas-Block Muzzle Chin (x in [-152, -112], y in [-14.0, +11.5]) ---
    chin_poly = [
        (-146.5, -13.8),
        (-112.0, -13.8),
        (-112.0, 11.5),
        (-152.0, 11.5),
        (-152.0, 3.0),
    ]
    steel.add_extruded_polygon_z(
        chin_poly, -14.8, 14.8, bevel=1.5,
        uv_fn=lambda f, x, y, z: _steel_uv(x, y, z),
    )
    # Recessed gas-piston port circle at front of chin (yc = +3.5)
    bore.add_cylinder_x(-152.2, -144.0, 3.5, 0.0, 3.6, segs=18)

    # Rear under-barrel locking lug (x in [-28, -8], y in [-6.5, +6.5], visible in exploded view)
    add_rounded_rect_prism_x(
        steel, -28.0, -8.0, -6.5, 6.5, -6.2, 6.2,
        chamfer_top=0.4, chamfer_bot=0.8,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- D. .50 AE Muzzle Crown & Recessed Dark Bore (yc = 19.5, r_bore = 6.35mm) ---
    # Muzzle crown collar slightly protruding at x=-153.2..-151.5
    yc_m, r_out, r_in = 19.5, 9.2, 6.35
    segs = 28
    steel.add_cylinder_x(-153.2, -151.5, yc_m, 0.0, 8.2, r_out, segs=segs, cap0=False, cap1=False)
    for k in range(segs):
        a0 = 2.0 * math.pi * k / segs
        a1 = 2.0 * math.pi * (k + 1) / segs
        ro0 = np.array([-153.2, yc_m + 8.2 * math.cos(a0), -8.2 * math.sin(a0)])
        ro1 = np.array([-153.2, yc_m + 8.2 * math.cos(a1), -8.2 * math.sin(a1)])
        ri0 = np.array([-153.2, yc_m + r_in * math.cos(a0), -r_in * math.sin(a0)])
        ri1 = np.array([-153.2, yc_m + r_in * math.cos(a1), -r_in * math.sin(a1)])
        steel.add_quad(ro0, ro1, ri1, ri0, _steel_uv(*ro0), _steel_uv(*ro1), _steel_uv(*ri1), _steel_uv(*ri0))

    # Recessed dark .50 AE bore cylinder (48mm deep)
    ring0, ring1, n_ring = [], [], []
    for k in range(24):
        ang = 2.0 * math.pi * k / 24
        ca, sa = math.cos(ang), math.sin(ang)
        ring0.append(np.array([-153.2, yc_m + r_in * ca, -r_in * sa]))
        ring1.append(np.array([-105.0, yc_m + r_in * ca, -r_in * sa]))
        n_ring.append(np.array([0.0, -ca, sa]))
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=n_ring[kn], n1=n_ring[kn], n2=n_ring[k], n3=n_ring[k])
    c_back = np.array([-105.0, yc_m, 0.0])
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_tri(c_back, ring1[k], ring1[kn])

    return {"StainlessSteel": steel, "BluedSteelControls": blued, "BoreDark": bore}


def build_recoil_meshes() -> dict[str, MeshBuilder]:
    """Twin parallel 3D helical recoil springs + dual guide rods (exact match to Image 1)."""
    blued = MeshBuilder("BluedSteelControls")
    spring = MeshBuilder("SpringSteel")

    yc = 3.5
    # Front retaining block & rear mounting plate joining the twin guide rods
    blued.add_box(-109.5, -104.5, yc - 3.6, yc + 3.6, -8.8, 8.8)
    blued.add_box(5.0, 9.0, yc - 4.0, yc + 4.0, -9.0, 9.0)

    for zc in (-4.8, 4.8):
        blued.add_cylinder_x(-105.0, 5.5, yc, zc, 1.8, segs=14)
        spring.add_helical_spring_x(
            -104.0, 4.5, yc, zc,
            coil_r=3.15, wire_r=0.72, turns=18.0,
            steps_per_turn=13, wire_segs=8,
        )

    return {"BluedSteelControls": blued, "SpringSteel": spring}


def build_hammer_meshes() -> dict[str, MeshBuilder]:
    """External Desert Eagle spurred hammer relative to pivot [+94.0, -4.5, 0] in cocked-ready pose."""
    blued = MeshBuilder("BluedSteelControls")

    # Cocked-ready pose: body sits cleanly behind slide rear face (x_rel ~ +4..+26, y_rel ~ 0..+24)
    hammer_poly = [
        (-3.0, -2.5),
        (5.5, -2.5),
        (11.5, 6.5),
        (22.5, 16.0),
        (24.5, 20.5),
        (18.5, 22.8),   # serrated spur tip
        (12.5, 17.5),
        (6.5, 19.5),    # forward hammer face (clears slide when cocked)
        (0.5, 10.0),
        (-3.2, 2.5),
    ]
    blued.add_extruded_polygon_z(hammer_poly, -3.4, 3.4, bevel=0.55)
    # Hammer pivot pin & strut stub
    blued.add_cylinder_z(0.0, 0.0, -4.2, 4.2, 2.4, segs=14)
    return {"BluedSteelControls": blued}


def build_insert_meshes() -> dict[str, MeshBuilder]:
    """Full-length blued steel .50 AE magazine (14 deg angle) + flared floorplate + massive .50 AE cartridge."""
    mag_blued = MeshBuilder("BluedSteelControls")
    steel = MeshBuilder("StainlessSteel")
    brass = MeshBuilder("BrassCasing")
    copper = MeshBuilder("CopperBullet")

    tan14 = math.tan(math.radians(14.0))
    mag_secs: list[list[np.ndarray]] = []
    for y in np.linspace(-124.2, -5.0, 10):
        shift = (-y - 14.0) * tan14
        xf = 43.0 + shift
        xb = xf + 38.8
        zw = 10.1
        pts = [
            np.array([xf, y, -zw * 0.68]),
            np.array([xf + 3.0, y, -zw]),
            np.array([xb - 3.0, y, -zw]),
            np.array([xb, y, -zw * 0.68]),
            np.array([xb, y, zw * 0.68]),
            np.array([xb - 3.0, y, zw]),
            np.array([xf + 3.0, y, zw]),
            np.array([xf, y, zw * 0.68]),
        ]
        mag_secs.append(pts)
    mag_blued.add_lofted_loop(mag_secs, closed_caps=(True, True))

    # 5 witness hole recesses on +Z left side (matching Image 3)
    for idx in range(5):
        wy = -28.0 - idx * 16.5
        wx = 62.0 + (-wy - 14.0) * tan14
        mag_blued.add_cylinder_z(wx, wy, 9.6, 10.3, 1.8, segs=12)

    # Steel feed lips at top (y in [-5.0, +2.0])
    xf_top = 43.0 + (5.0 - 14.0) * tan14
    for zsign in (-1.0, 1.0):
        z_lo, z_hi = min(zsign * 7.2, zsign * 10.0), max(zsign * 7.2, zsign * 10.0)
        steel.add_box(xf_top + 6.0, xf_top + 37.0, -5.2, 2.2, z_lo, z_hi)

    # Flared bottom floorplate (y in [-131.8, -124.0])
    bp_secs: list[list[np.ndarray]] = []
    for y in (-131.8, -130.0, -125.0, -124.0):
        shift = (-y - 14.0) * tan14
        xf = 41.0 + shift - (2.2 if y < -125.5 else 0.5)
        xb = xf + 44.5
        zw = 13.6 if y < -125.5 else 12.2
        pts = [
            np.array([xf, y, -zw * 0.72]),
            np.array([xf + 3.0, y, -zw]),
            np.array([xb - 3.0, y, -zw]),
            np.array([xb, y, -zw * 0.72]),
            np.array([xb, y, zw * 0.72]),
            np.array([xb - 3.0, y, zw]),
            np.array([xf + 3.0, y, zw]),
            np.array([xf, y, zw * 0.72]),
        ]
        bp_secs.append(pts)
    mag_blued.add_lofted_loop(bp_secs, closed_caps=(True, True))

    # --- Massive .50 AE Cartridge in feed lips (12.7mm bullet, ~40mm OAL) ---
    ang = math.radians(6.5)
    ca, sa = math.cos(ang), math.sin(ang)
    cx0, cy0 = xf_top + 37.5, -0.5

    def rot_cart(dx: float, dy: float, dz: float) -> np.ndarray:
        return np.array([cx0 - dx * ca - dy * sa, cy0 + dx * sa + dy * ca, dz])

    case_prof = [
        (0.0, 6.8), (1.3, 6.8), (1.6, 5.7), (3.1, 5.7), (3.4, 6.95), (31.5, 6.85), (31.5, 6.35),
    ]
    bullet_prof = [
        (31.5, 6.35), (35.5, 6.2), (38.5, 5.1), (40.5, 3.2), (40.7, 0.0),
    ]
    segs = 24
    for prof, mb in ((case_prof, brass), (bullet_prof, copper)):
        rings: list[list[np.ndarray]] = []
        for dx, r in prof:
            rings.append([
                rot_cart(dx, r * math.cos(2.0 * math.pi * k / segs), r * math.sin(2.0 * math.pi * k / segs))
                for k in range(segs)
            ])
        mb.add_lofted_loop(rings, closed_caps=(True, True), smooth_indices=set(range(segs)))

    return {
        "BluedSteelControls": mag_blued,
        "StainlessSteel": steel,
        "BrassCasing": brass,
        "CopperBullet": copper,
    }


def main() -> None:
    print("Generating procedural PBR textures for Desert Eagle Mark XIX (.50 AE)...")
    steel_alb, steel_nrm, steel_mr = make_stainless_textures()
    grip_alb, grip_nrm, grip_mr = make_rubber_grip_textures()

    images_png = [steel_alb, steel_nrm, steel_mr, grip_alb, grip_nrm, grip_mr]
    textures_spec = [{"sampler": 0, "source": i} for i in range(6)]

    materials_spec = [
        {
            "name": "StainlessSteel",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "metallicRoughnessTexture": {"index": 2},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 1, "scale": 0.85},
        },
        {
            "name": "RubberGrip",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 3},
                "metallicRoughnessTexture": {"index": 5},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 4, "scale": 1.25},
        },
        {
            "name": "BluedSteelControls",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.11, 0.12, 0.135, 1.0],
                "metallicFactor": 0.72,
                "roughnessFactor": 0.42,
            },
        },
        {
            "name": "SpringSteel",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.76, 0.79, 0.82, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.22,
            },
        },
        {
            "name": "SafetyRedDot",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.82, 0.12, 0.10, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.35,
            },
        },
        {
            "name": "BoreDark",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.035, 0.038, 0.042, 1.0],
                "metallicFactor": 0.15,
                "roughnessFactor": 0.90,
            },
        },
        {
            "name": "WhiteSightPaint",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.95, 0.96, 0.97, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.35,
            },
        },
        {
            "name": "BrassCasing",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.86, 0.70, 0.33, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.22,
            },
        },
        {
            "name": "CopperBullet",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.78, 0.47, 0.27, 1.0],
                "metallicFactor": 0.88,
                "roughnessFactor": 0.26,
            },
        },
    ]

    print("Generating Desert Eagle Mark XIX CAD meshes...")
    body_mats, trig_mats = build_body_meshes()
    upper_mats = build_upper_meshes()
    panel_mats = build_panel_meshes()
    barrel_mats = build_barrel_meshes()
    recoil_mats = build_recoil_meshes()
    hammer_mats = build_hammer_meshes()
    insert_mats = build_insert_meshes()

    all_mbs = [
        *body_mats.values(), *trig_mats.values(), *upper_mats.values(),
        *panel_mats.values(), *barrel_mats.values(), *recoil_mats.values(),
        *hammer_mats.values(), *insert_mats.values(),
    ]
    total_tris = audit_meshes(all_mbs)

    nodes_spec = [
        {
            "name": "body",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(body_mats.values()),
            "children": [
                {
                    "name": "trigger_pivot",
                    "translation": [13.0, -14.0, 0.0],
                    "meshes": list(trig_mats.values()),
                }
            ],
        },
        {"name": "upper", "translation": [0.0, 0.0, 0.0], "meshes": list(upper_mats.values())},
        {"name": "panel", "translation": [0.0, 0.0, 0.0], "meshes": list(panel_mats.values())},
        {"name": "barrel", "translation": [0.0, 0.0, 0.0], "meshes": list(barrel_mats.values())},
        {"name": "recoil", "translation": [0.0, 0.0, 0.0], "meshes": list(recoil_mats.values())},
        {"name": "hammer", "translation": [94.0, -4.5, 0.0], "meshes": list(hammer_mats.values())},
        {"name": "insert", "translation": [0.0, 0.0, 0.0], "meshes": list(insert_mats.values())},
    ]

    pack_glb(
        nodes_spec, materials_spec, images_png, textures_spec, OUT_GLB,
        scale=SCALE, generator="procedural-cad-desert-eagle-mkxix",
    )
    size_kb = OUT_GLB.stat().st_size / 1024.0
    print(f"Wrote {OUT_GLB} ({size_kb:.1f} KB)")
    print(f"Total triangles: {total_tris} (winding audit passed)")


if __name__ == "__main__":
    main()
