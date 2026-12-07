"""Procedural CAD & PBR glTF 2.0 (.glb) generator for Colt M1911A1 (.45 ACP).

Coordinate system (mm before scaling by S = 4.48 / 216.0):
  -X = Muzzle / front, +X = Rear / backstrap
  +Y = Up, -Y = Down
  +Z = Left side of pistol (faces viewer in side view)
  -Z = Right side of pistol (ejection port side)
Origin: y_mm=0 at slide-to-frame rail interface, z_mm=0 symmetry plane, muzzle at x_mm=-104, slide rear at x_mm=+83.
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

SCALE = 4.48 / 216.0
ROOT_DIR = Path(__file__).resolve().parent.parent
OUT_GLB = ROOT_DIR / "assets" / "models" / "1911.glb"


# ==============================================================================
# 1. PROCEDURAL PBR TEXTURES
# ==============================================================================

def make_parkerized_slide_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 1024x512 Parkerized charcoal steel albedo, normal, and MR textures.
    Left side (+Z) rollmarks live in v in [0.55, 0.95]; all other faces stay in v in [0.05, 0.49].
    """
    w, h = 1024, 512
    rng = np.random.default_rng(1911)

    row_noise = rng.normal(0.0, 1.0, size=(h, 1)).astype(np.float32)
    fine_noise = rng.normal(0.0, 0.45, size=(h, w)).astype(np.float32)
    streak = rng.normal(0.0, 1.0, size=(h, w // 20)).astype(np.float32)
    streak_img = Image.fromarray(np.clip((streak * 0.25 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L")
    streak_up = np.asarray(streak_img.resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0 - 0.5
    grain = 0.40 * row_noise + 0.35 * streak_up + 0.25 * fine_noise

    # Matte charcoal-grey Parkerized GI steel (#42464d)
    base_r = np.full((h, w), 66.0, dtype=np.float32) + grain * 4.5
    base_g = np.full((h, w), 70.0, dtype=np.float32) + grain * 4.5
    base_b = np.full((h, w), 77.0, dtype=np.float32) + grain * 4.8

    rough = np.full((h, w), 0.40, dtype=np.float32) + grain * 0.04
    metal = np.full((h, w), 0.78, dtype=np.float32)
    height = 0.50 + grain * 0.04

    engrave = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(engrave)
    f_mark = _load_font(13, bold=True)

    def x_px(xmm: float) -> int:
        return int(((xmm + 104.0) / 187.0) * w)

    def y_px_left(ym: float) -> int:
        v = 0.55 + (1.0 - min(1.0, max(0.0, ym / 16.0))) * 0.40
        return int(v * h)

    # Classic Colt M1911A1 left-side rollmarks
    draw.text((x_px(-82.0), y_px_left(12.2)), "PATENTED APR.20.1897. SEPT.9.1902", fill=220, font=f_mark)
    draw.text((x_px(-82.0), y_px_left(7.6)), "DEC.19.1905. FEB.14.1917. AUG.19.1913.", fill=220, font=f_mark)
    # Rampant Colt emblem silhouette between patent and Hartford lines
    cx, cy = x_px(-30.0), y_px_left(10.0)
    draw.ellipse([cx - 6, cy - 8, cx + 6, cy + 8], outline=210, width=2)
    draw.text((x_px(-19.0), y_px_left(12.2)), "COLT'S PT.F.A.MFG.CO.", fill=220, font=f_mark)
    draw.text((x_px(-19.0), y_px_left(7.6)), "HARTFORD, CT. U.S.A.", fill=220, font=f_mark)

    eng_arr = np.asarray(engrave.filter(ImageFilter.GaussianBlur(0.65)), dtype=np.float32) / 255.0
    base_r -= eng_arr * 28.0
    base_g -= eng_arr * 28.0
    base_b -= eng_arr * 28.0
    height -= eng_arr * 0.25
    rough += eng_arr * 0.14
    metal -= eng_arr * 0.14

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=2.0)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


def make_walnut_grip_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 512x512 oiled walnut double-diamond checkering grip textures.
    u in [0, 1] across grip width (front-to-back), v in [0, 1] along grip height.
    """
    w, h = 512, 512
    rng = np.random.default_rng(191145)

    # Vertical wood grain streaks along v
    grain_x = rng.normal(0.0, 1.0, size=(1, w)).astype(np.float32)
    grain_2d = rng.normal(0.0, 0.5, size=(h // 8, w)).astype(np.float32)
    grain_up = np.asarray(
        Image.fromarray(np.clip((grain_2d * 0.25 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L").resize((w, h), Image.Resampling.BILINEAR),
        dtype=np.float32,
    ) / 255.0 - 0.5
    wood_wave = np.sin(np.linspace(0, 18 * math.pi, w, dtype=np.float32)[None, :] + grain_up * 3.2) * 0.5 + grain_x * 0.35

    # Oiled dark walnut base (#5a3522)
    base_r = np.full((h, w), 92.0, dtype=np.float32) + wood_wave * 11.0
    base_g = np.full((h, w), 54.0, dtype=np.float32) + wood_wave * 7.0
    base_b = np.full((h, w), 35.0, dtype=np.float32) + wood_wave * 5.0

    uu = np.linspace(0.0, 1.0, w, dtype=np.float32)[None, :]
    vv = np.linspace(0.0, 1.0, h, dtype=np.float32)[:, None]

    # Raised diamond checkering pattern
    d1 = np.abs(((uu * 0.9 + vv * 1.45) * 22.0) % 1.0 - 0.5) * 2.0
    d2 = np.abs(((uu * 0.9 - vv * 1.45) * 22.0) % 1.0 - 0.5) * 2.0
    diamond = np.maximum(0.0, 1.0 - np.maximum(d1, d2) * 1.35)

    # Smooth border margin + double-diamond escutcheons around top/bottom screw holes
    in_inner = (uu > 0.09) & (uu < 0.91) & (vv > 0.06) & (vv < 0.94)
    # Top screw at (0.50, 0.20), Bottom screw at (0.50, 0.80)
    esc_top = (np.abs(uu - 0.50) * 1.6 + np.abs(vv - 0.20) * 1.2) < 0.14
    esc_bot = (np.abs(uu - 0.50) * 1.6 + np.abs(vv - 0.80) * 1.2) < 0.14
    check_mask = (in_inner & (~esc_top) & (~esc_bot)).astype(np.float32)
    check_mask = np.asarray(Image.fromarray((check_mask * 255).astype(np.uint8), mode="L").filter(ImageFilter.GaussianBlur(1.5)), dtype=np.float32) / 255.0

    height = 0.50 + wood_wave * 0.04 + check_mask * diamond * 0.45
    shade = check_mask * (diamond - 0.4) * 16.0
    base_r += shade
    base_g += shade * 0.65
    base_b += shade * 0.45

    rough = np.full((h, w), 0.54, dtype=np.float32) + check_mask * (0.14 - diamond * 0.08)
    metal = np.full((h, w), 0.02, dtype=np.float32)

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=3.2)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


# ==============================================================================
# 2. COLT M1911A1 CAD SUB-ASSEMBLIES (in mm)
# ==============================================================================

def _steel_uv(x: float, y: float, z: float) -> tuple[float, float]:
    u = min(0.995, max(0.005, (x + 104.0) / 187.0))
    if z > 10.0 and 0.0 <= y <= 16.0:
        v = 0.55 + (1.0 - min(1.0, max(0.0, y / 16.0))) * 0.40
    else:
        v = 0.25
    return (u, v)


def build_body_meshes() -> tuple[dict[str, MeshBuilder], dict[str, MeshBuilder]]:
    """Steel frame, short dust cover, oval GI trigger guard, hollow magwell, grip safety, controls + trigger_pivot."""
    frame = MeshBuilder("Slide1911")
    dark = MeshBuilder("DarkSteelParts")

    # --- A. Short GI Dust Cover (x in [-58, -10], y in [-9.5, 0.0], rounded underside) ---
    dust_secs: list[list[np.ndarray]] = []
    for x in (-58.0, -52.0, -10.0):
        zw = 10.6 if x == -58.0 else 11.4
        pts = [
            (-9.5, 4.2), (-9.5, -4.2), (-7.2, -9.2), (-3.0, -zw),
            (0.0, -zw), (0.0, zw), (-3.0, zw), (-7.2, 9.2),
        ]
        dust_secs.append([np.array([x, y, z]) for y, z in pts])
    frame.add_lofted_loop(
        dust_secs, closed_caps=(True, True),
        smooth_indices={0, 1, 2, 7},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- B. Mid-frame rails & beavertail tang (x in [-10, +104], y in [-10.0, 0.0]) ---
    mid_secs: list[list[np.ndarray]] = []
    for x in (-10.0, 40.0, 74.0, 88.0, 98.0, 104.0):
        if x <= 74.0:
            yt, yb, zw = 0.0, -10.0, 11.5
        else:
            t = (x - 74.0) / 30.0
            yt = -0.2 + 1.8 * (t ** 1.3) - 2.4 * (t ** 3)
            yb = -10.0 + 7.2 * t
            zw = 11.5 * (1.0 - 0.65 * (t ** 1.6))
        pts = [
            (yb, zw - 1.2), (yb, -(zw - 1.2)), (yb + 1.2, -zw),
            (yt - 1.0, -zw), (yt, -(zw - 1.0)), (yt, zw - 1.0), (yt - 1.0, zw), (yb + 1.2, zw),
        ]
        mid_secs.append([np.array([x, y, z]) for y, z in pts])
    frame.add_lofted_loop(mid_secs, closed_caps=(True, True), uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z))

    # Internal frame slide-guide rail tabs (visible in exploded view)
    frame.add_box(-52.0, -14.0, -0.5, 2.8, -8.5, -6.2, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    frame.add_box(-52.0, -14.0, -0.5, 2.8, 6.2, 8.5, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    frame.add_box(54.0, 76.0, -0.5, 3.0, -8.8, -6.5, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    frame.add_box(54.0, 76.0, -0.5, 3.0, 6.5, 8.8, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # --- C. Rounded Oval GI Trigger Guard ---
    # The narrow front rim continues past the beveled underside of the body.
    guard_poly = [
        (-13.5, -7.0),
        (-17.8, -16.5),
        (-18.8, -24.5),
        (-16.2, -33.0),
        (-9.0, -37.2),
        (11.0, -37.2),
        (19.0, -33.5),
        (26.0, -24.0),
        (26.0, -10.0),
        (16.0, -10.0),
        (14.5, -22.0),
        (10.0, -30.0),
        (4.0, -31.8),
        (-7.5, -31.8),
        (-11.8, -28.0),
        (-12.8, -21.0),
        (-10.5, -7.0),
    ]
    frame.add_extruded_polygon_z(guard_poly, -6.8, 6.8, bevel=1.1, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # --- D. Slim Steel Grip Frame with Hollow Magwell + Arched Mainspring Housing (18 deg slant) ---
    tan18 = math.tan(math.radians(18.0))  # 0.32492
    ys = np.linspace(-10.0, -108.0, 16)
    outer_secs: list[list[np.ndarray]] = []
    inner_secs: list[list[np.ndarray]] = []

    for y in ys:
        shift = (-y - 10.0) * tan18
        xf = 20.0 + shift
        # M1911A1 arched rear mainspring housing swell around y = -80
        arch = 3.2 * math.sin(math.pi * min(1.0, max(0.0, (-y - 36.0) / 72.0)))
        xb = 72.5 + shift + arch
        zw = 11.2
        ring_out = [
            np.array([xf, y, 0.0]),
            np.array([xf + 1.8, y, zw * 0.65]),
            np.array([xf + 7.5, y, zw]),
            np.array([xb - 8.5, y, zw]),
            np.array([xb - 2.0, y, zw * 0.62]),
            np.array([xb, y, 0.0]),
            np.array([xb - 2.0, y, -zw * 0.62]),
            np.array([xb - 8.5, y, -zw]),
            np.array([xf + 7.5, y, -zw]),
            np.array([xf + 1.8, y, -zw * 0.65]),
        ]
        outer_secs.append(ring_out)

        ixf = 28.5 + shift
        ixb = ixf + 33.5
        izw = 7.4
        ring_in = [
            np.array([ixf, y, 0.0]),
            np.array([ixf + 1.2, y, izw * 0.68]),
            np.array([ixf + 4.5, y, izw]),
            np.array([ixb - 4.5, y, izw]),
            np.array([ixb - 1.2, y, izw * 0.68]),
            np.array([ixb, y, 0.0]),
            np.array([ixb - 1.2, y, -izw * 0.68]),
            np.array([ixb - 4.5, y, -izw]),
            np.array([ixf + 4.5, y, -izw]),
            np.array([ixf + 1.2, y, -izw * 0.68]),
        ]
        inner_secs.append(ring_in)

    frame.add_lofted_loop(outer_secs, closed_caps=(True, False), uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z))
    frame.add_lofted_loop(inner_secs, closed_caps=(True, False), uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z), expect_inward=True)

    bo = outer_secs[-1]
    bi = inner_secs[-1]
    for i in range(10):
        j = (i + 1) % 10
        frame.add_quad(bo[i], bi[i], bi[j], bo[j], _steel_uv(*bo[i]), _steel_uv(*bi[i]), _steel_uv(*bi[j]), _steel_uv(*bo[j]))

    # Classic GI Grip Safety protruding from rear backstrap below beavertail
    gs_poly = [(74.0, -8.0), (88.0, -8.0), (93.5, -24.0), (89.5, -39.0), (80.0, -36.0), (74.0, -18.0)]
    dark.add_extruded_polygon_z(gs_poly, -5.8, 5.8, bevel=0.7)

    # --- E. Classic 1911 Left-Side Controls & Pins ---
    # 1. Long contoured Slide Stop Lever (+Z side)
    stop_poly = [(-12.0, -4.0), (24.0, -4.0), (25.0, -8.5), (12.0, -10.5), (-12.0, -9.2)]
    dark.add_extruded_polygon_z(stop_poly, 11.2, 13.4, bevel=0.35)
    dark.add_box(12.0, 23.5, -7.2, -3.6, 12.8, 14.4)

    # 2. Frame-mounted Thumb Safety Lever (+Z side at rear)
    tsafe_poly = [(56.0, -3.5), (72.0, -2.5), (73.5, -7.5), (55.5, -8.5)]
    dark.add_extruded_polygon_z(tsafe_poly, 11.2, 14.6, bevel=0.45)
    dark.add_cylinder_z(70.0, -7.5, -12.6, 12.6, 2.4, segs=14)

    # 3. Circular Checkered Magazine Release Button (+Z behind trigger guard)
    dark.add_cylinder_z(24.5, -24.5, -12.0, 13.2, 3.6, segs=18)

    # 4. Hammer pin
    dark.add_cylinder_z(79.0, -3.5, -12.0, 12.0, 1.9, segs=14)

    # --- F. Display silhouette in trigger_pivot local space ---
    # The top and rear edges tuck behind the body. The concave front edge
    # and rounded lower tip leave a single readable opening inside the rim.
    trig = MeshBuilder("DarkSteelParts")
    trig_poly = [
        (-5.2, 8.5), (15.8, 8.5), (15.8, -4.5), (12.4, -9.0),
        (7.5, -10.6), (2.0, -11.4), (-2.6, -11.7), (-4.0, -11.1),
        (-4.1, -10.0), (-2.4, -7.7), (-1.2, -5.2), (-0.5, -2.5),
        (-0.4, 0.0), (-0.9, 2.6), (-2.2, 5.1),
    ]
    trig.add_extruded_polygon_z(trig_poly, -3.2, 3.2, bevel=0.85)

    return {"Slide1911": frame, "DarkSteelParts": dark}, {"DarkSteelParts": trig}


def build_upper_meshes() -> dict[str, MeshBuilder]:
    """Arched-top GI 1911 slide with scalloped front plug tunnel, open ejection port, 20 vertical serrations, and GI sights."""
    slide = MeshBuilder("Slide1911")
    dark = MeshBuilder("DarkSteelParts")

    def build_arched_section(x: float, z_half: float = 11.6) -> list[np.ndarray]:
        # Inverted-U with arched cylindrical top crown (y=14.0..24.5) and hollow interior cavity (|z|<=8.6, y<=19.5)
        pts = [
            (0.0, 8.6),
            (0.0, z_half),
            (14.0, z_half),
            (19.5, z_half * 0.85),
            (23.2, z_half * 0.45),
            (24.6, 0.0),
            (23.2, -z_half * 0.45),
            (19.5, -z_half * 0.85),
            (14.0, -z_half),
            (0.0, -z_half),
            (0.0, -8.6),
            (19.5, -8.6),
            (19.5, 8.6),
        ]
        return [np.array([x, y, z]) for y, z in pts]

    def build_ejection_left(x: float) -> list[np.ndarray]:
        pts = [
            (0.0, 8.6), (0.0, 11.6), (14.0, 11.6), (19.5, 9.9),
            (23.2, 5.2), (24.6, 0.0), (19.5, 0.0), (19.5, 8.6),
        ]
        return [np.array([x, y, z]) for y, z in pts]

    # Segment 1: Front slide ahead of ejection port (x in [-104, -28])
    slide.add_lofted_loop(
        [build_arched_section(-104.0), build_arched_section(-28.0)],
        closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5, 6, 7, 8},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Signature 1911 front lower tubular recoil-spring-plug tunnel (x in [-104, -54], y in [-9.2, 0.0])
    tunnel_secs: list[list[np.ndarray]] = []
    for x in (-104.0, -60.0, -54.0, -49.0):
        # Smooth upward scallop behind x = -60!
        y_bot = -9.2 if x <= -60.0 else (-9.2 + ((-(-54.0) + x) / 11.0 if False else (x + 60.0) / 11.0) * 9.0)
        zw = 8.4 if x <= -60.0 else 8.4 * (1.0 - 0.35 * ((x + 60.0) / 11.0))
        pts = [
            (y_bot, zw * 0.48), (y_bot, -zw * 0.48), (y_bot + (0.0 - y_bot) * 0.35, -zw),
            (0.2, -zw), (0.2, zw), (y_bot + (0.0 - y_bot) * 0.35, zw),
        ]
        tunnel_secs.append([np.array([x, y, z]) for y, z in pts])
    slide.add_lofted_loop(
        tunnel_secs, closed_caps=(True, True),
        smooth_indices={0, 1, 2, 5},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Segment 2: Open Ejection Port (x in [-28, +10])
    slide.add_lofted_loop(
        [build_ejection_left(-28.0), build_ejection_left(10.0)],
        closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # Lower right skirt under ejection port
    slide.add_box(-28.0, 10.0, 0.0, 9.5, -11.6, -8.6, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # Segment 3: Mid-rear ahead of serrations (x in [+10, +28])
    slide.add_lofted_loop(
        [build_arched_section(10.0), build_arched_section(28.0)],
        closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5, 6, 7, 8},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Segment 4: 20 fine GI vertical cocking serrations (x in [+28, +62])
    slide.add_lofted_loop(
        [build_arched_section(28.0, z_half=10.7), build_arched_section(62.0, z_half=10.7)],
        closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5, 6, 7, 8},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    for zsign in (-1.0, 1.0):
        z_lo, z_hi = min(zsign * 10.6, zsign * 11.6), max(zsign * 10.6, zsign * 11.6)
        zg_lo, zg_hi = min(zsign * 10.5, zsign * 10.85), max(zsign * 10.5, zsign * 10.85)
        slide.add_box(28.0, 62.0, 0.0, 1.8, z_lo, z_hi, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
        slide.add_box(28.0, 62.0, 13.8, 14.5, z_lo, z_hi, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
        n_serr = 20
        pitch = 34.0 / n_serr
        for k in range(n_serr):
            gx0 = 28.0 + k * pitch
            gx1 = gx0 + pitch * 0.45
            lx0 = gx1
            lx1 = 28.0 + (k + 1) * pitch
            dark.add_box(gx0, gx1, 1.8, 13.8, zg_lo, zg_hi)
            slide.add_box(lx0, lx1, 1.8, 13.8, z_lo, z_hi, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # Segment 5: Rear tail behind serrations (x in [+62, +83])
    slide.add_lofted_loop(
        [build_arched_section(62.0), build_arched_section(83.0)],
        closed_caps=(True, True),
        smooth_indices={2, 3, 4, 5, 6, 7, 8},
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Classic GI Iron Sights
    # Curved low front blade sight (x in [-100, -90], y in [23.8, 28.2])
    front_poly = [(-100.0, 23.6), (-90.0, 23.6), (-91.5, 28.2), (-95.0, 27.6)]
    dark.add_extruded_polygon_z(front_poly, -1.35, 1.35, bevel=0.25)
    # Low triangular GI dovetail rear sight (x in [68, 76], y in [23.8, 29.0])
    dark.add_box(68.0, 76.0, 23.6, 25.0, -7.8, 7.8)
    dark.add_box(69.0, 75.0, 25.0, 29.0, 1.5, 6.8)
    dark.add_box(69.0, 75.0, 25.0, 29.0, -6.8, -1.5)

    return {"Slide1911": slide, "DarkSteelParts": dark}


def build_panel_mesh(zsign: float) -> dict[str, MeshBuilder]:
    """Single oiled walnut double-diamond wood grip slab + 2 slotted dark steel grip screws on side zsign."""
    walnut = MeshBuilder("WalnutGrip")
    screws = MeshBuilder("DarkSteelParts")

    tan18 = math.tan(math.radians(18.0))
    y_top, y_bot = -15.0, -101.0
    xft = 24.5 + (-y_top - 10.0) * tan18
    xbt = 68.0 + (-y_top - 10.0) * tan18
    xfb = 24.5 + (-y_bot - 10.0) * tan18
    xbb = 68.0 + (-y_bot - 10.0) * tan18

    # Extrude diamond-checkered slab on the requested side (+Z left or -Z right) of the grip frame
    slab_poly = [(xft, y_top), (xbt, y_top), (xbb, y_bot), (xfb, y_bot)]

    def grip_uv(face: str, x: float, y: float, z: float) -> tuple[float, float]:
        shift = (-y - 10.0) * tan18
        u = min(0.99, max(0.01, (x - (24.5 + shift)) / 43.5))
        v = min(0.99, max(0.01, (y_top - y) / (y_top - y_bot)))
        return (u, v)

    z_lo, z_hi = min(zsign * 10.8, zsign * 16.0), max(zsign * 10.8, zsign * 16.0)
    walnut.add_extruded_polygon_z(slab_poly, z_lo, z_hi, bevel=1.8, uv_fn=grip_uv)
    # 2 slotted grip screws on this panel
    for v_frac in (0.20, 0.80):
        sy = y_top - v_frac * (y_top - y_bot)
        sx = 24.5 + (-sy - 10.0) * tan18 + 21.75
        sz0, sz1 = min(zsign * 15.2, zsign * 16.5), max(zsign * 15.2, zsign * 16.5)
        screws.add_cylinder_z(sx, sy, sz0, sz1, 3.3, segs=16)

    return {"WalnutGrip": walnut, "DarkSteelParts": screws}


def build_barrel_meshes() -> dict[str, MeshBuilder]:
    """5-inch blued barrel + bright satin stainless chamber hood + bushing collar + under-lug link (relative to [+8.0, +14.5, 0])."""
    px, py = 8.0, 14.5
    barrel_dark = MeshBuilder("DarkSteelParts")
    chamber_satin = MeshBuilder("SatinSteelParts")
    bore = MeshBuilder("BoreDark")

    # Cylindrical barrel tube: muzzle x_mm = -105.2 (rel -113.2) to chamber x_mm = -26.0 (rel -34.0)
    # Outer dia 14.8mm (R=7.4mm), .45 ACP bore R=5.7mm (11.4mm)
    barrel_dark.add_cylinder_x(-113.2, -112.2, 0.0, 0.0, 6.6, 7.4, segs=32, cap0=False, cap1=False)
    barrel_dark.add_cylinder_x(-112.2, -34.0, 0.0, 0.0, 7.4, 7.4, segs=32, cap0=False, cap1=False)
    # Barrel bushing collar at front (x_mm in [-104, -93], R=9.8mm)
    barrel_dark.add_tube_x(-112.0, -101.0, 0.0, 0.0, 9.6, 7.45, segs=26)

    # Muzzle face crown ring (-X outward)
    for k in range(32):
        a0 = 2.0 * math.pi * k / 32
        a1 = 2.0 * math.pi * (k + 1) / 32
        ro0 = np.array([-113.2, 6.6 * math.cos(a0), -6.6 * math.sin(a0)])
        ro1 = np.array([-113.2, 6.6 * math.cos(a1), -6.6 * math.sin(a1)])
        ri0 = np.array([-113.2, 5.7 * math.cos(a0), -5.7 * math.sin(a0)])
        ri1 = np.array([-113.2, 5.7 * math.cos(a1), -5.7 * math.sin(a1)])
        barrel_dark.add_quad(ro0, ro1, ri1, ri0)

    # Recessed dark .45 ACP bore (42mm deep)
    ring0, ring1, n_ring = [], [], []
    for k in range(24):
        ang = 2.0 * math.pi * k / 24
        ca, sa = math.cos(ang), math.sin(ang)
        ring0.append(np.array([-113.2, 5.7 * ca, -5.7 * sa]))
        ring1.append(np.array([-71.0, 5.7 * ca, -5.7 * sa]))
        n_ring.append(np.array([0.0, -ca, sa]))
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=n_ring[kn], n1=n_ring[kn], n2=n_ring[k], n3=n_ring[k])
    c_back = np.array([-71.0, 0.0, 0.0])
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_tri(c_back, ring1[k], ring1[kn])

    # Bright satin stainless chamber hood (rel x in [-34.0, +2.0], y in [-6.5, +8.4], arched top)
    add_rounded_rect_prism_x(chamber_satin, -34.0, 2.0, -6.5, 8.4, -8.2, 8.2, chamfer_top=2.2, chamfer_bot=0.8)
    # Swinging under-barrel locking lug & link (rel x in [-32.0, -14.0], y in [-13.5, -6.5])
    add_rounded_rect_prism_x(barrel_dark, -32.0, -16.0, -13.5, -6.5, -3.5, 3.5, chamfer_top=0.3, chamfer_bot=0.8)

    return {"DarkSteelParts": barrel_dark, "SatinSteelParts": chamber_satin, "BoreDark": bore}


def build_recoil_meshes() -> dict[str, MeshBuilder]:
    """GI short guide rod + 22-coil 3D helical recoil spring + checkered front spring plug."""
    dark = MeshBuilder("DarkSteelParts")
    spring = MeshBuilder("SatinSteelParts")

    yc, zc = -2.2, 0.0
    # Short rear guide rod (x in [-56, -24]) + rear flange plate
    dark.add_cylinder_x(-56.0, -24.0, yc, zc, 2.2, segs=16)
    dark.add_cylinder_x(-26.5, -24.0, yc, zc, 5.2, segs=20)
    # Cylindrical front recoil spring plug (x in [-103.5, -78])
    dark.add_cylinder_x(-103.5, -78.0, yc, zc, 4.6, segs=22)

    # 22-coil 3D helical steel spring
    spring.add_helical_spring_x(-100.5, -26.5, yc, zc, coil_r=3.45, wire_r=0.66, turns=22.0, steps_per_turn=12, wire_segs=7)
    return {"DarkSteelParts": dark, "SatinSteelParts": spring}


def build_hammer_meshes() -> dict[str, MeshBuilder]:
    """Slender curved GI spurred hammer relative to pivot [+79.0, -3.5, 0] in cocked-ready pose."""
    satin = MeshBuilder("SatinSteelParts")
    hammer_poly = [
        (-2.5, -2.2), (4.5, -2.2), (10.5, 5.5), (20.5, 13.5), (23.0, 17.5),
        (17.5, 19.2), (11.5, 13.5), (6.5, 15.5), (0.5, 8.5), (-2.6, 2.0),
    ]
    satin.add_extruded_polygon_z(hammer_poly, -2.6, 2.6, bevel=0.45)
    satin.add_cylinder_z(0.0, 0.0, -3.4, 3.4, 2.0, segs=14)
    return {"SatinSteelParts": satin}


def build_insert_meshes() -> dict[str, MeshBuilder]:
    """7-round single-stack blued steel .45 ACP magazine (18 deg) + flush floorplate + .45 ACP round."""
    mag = MeshBuilder("DarkSteelParts")
    brass = MeshBuilder("BrassCasing")
    copper = MeshBuilder("CopperBullet")

    tan18 = math.tan(math.radians(18.0))
    mag_secs: list[list[np.ndarray]] = []
    for y in np.linspace(-108.2, -4.0, 10):
        shift = (-y - 10.0) * tan18
        xf = 29.8 + shift
        xb = xf + 31.0
        zw = 6.8
        pts = [
            np.array([xf, y, -zw * 0.68]), np.array([xf + 2.2, y, -zw]),
            np.array([xb - 2.2, y, -zw]), np.array([xb, y, -zw * 0.68]),
            np.array([xb, y, zw * 0.68]), np.array([xb - 2.2, y, zw]),
            np.array([xf + 2.2, y, zw]), np.array([xf, y, zw * 0.68]),
        ]
        mag_secs.append(pts)
    mag.add_lofted_loop(mag_secs, closed_caps=(True, True))

    # Classic 1911 flush welded bottom floorplate with slight front toe lip (y in [-111.5, -108.0])
    xf_b = 29.8 + (108.2 - 10.0) * tan18 - 1.4
    mag.add_box(xf_b, xf_b + 33.8, -111.5, -108.0, -7.8, 7.8)

    # 5 staggered witness holes on +Z side
    for idx in range(5):
        wy = -24.0 - idx * 16.0
        wx = 44.0 + (-wy - 10.0) * tan18 + (2.5 if idx % 2 else -2.5)
        mag.add_cylinder_z(wx, wy, 6.4, 7.1, 1.5, segs=12)

    # .45 ACP Cartridge nestled in feed lips (11.43mm bullet, 32.4mm OAL)
    xf_top = 29.8 + (4.0 - 10.0) * tan18
    ang = math.radians(7.0)
    ca, sa = math.cos(ang), math.sin(ang)
    cx0, cy0 = xf_top + 29.5, -0.4

    def rot_cart(dx: float, dy: float, dz: float) -> np.ndarray:
        return np.array([cx0 - dx * ca - dy * sa, cy0 + dx * sa + dy * ca, dz])

    case_prof = [(0.0, 6.05), (1.1, 6.05), (1.4, 5.1), (2.7, 5.1), (3.0, 6.05), (22.8, 5.98), (22.8, 5.72)]
    bullet_prof = [(22.8, 5.72), (26.5, 5.55), (29.8, 4.45), (31.9, 2.35), (32.4, 0.0)]
    segs = 22
    for prof, mb in ((case_prof, brass), (bullet_prof, copper)):
        rings = [
            [rot_cart(dx, r * math.cos(2.0 * math.pi * k / segs), r * math.sin(2.0 * math.pi * k / segs)) for k in range(segs)]
            for dx, r in prof
        ]
        mb.add_lofted_loop(rings, closed_caps=(True, True), smooth_indices=set(range(segs)))

    return {"DarkSteelParts": mag, "BrassCasing": brass, "CopperBullet": copper}


def main() -> None:
    print("Generating procedural PBR textures for Colt M1911A1 (.45 ACP)...")
    slide_alb, slide_nrm, slide_mr = make_parkerized_slide_textures()
    grip_alb, grip_nrm, grip_mr = make_walnut_grip_textures()

    images_png = [slide_alb, slide_nrm, slide_mr, grip_alb, grip_nrm, grip_mr]
    textures_spec = [{"sampler": 0, "source": i} for i in range(6)]

    materials_spec = [
        {
            "name": "Slide1911",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "metallicRoughnessTexture": {"index": 2},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 1, "scale": 0.9},
        },
        {
            "name": "WalnutGrip",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 3},
                "metallicRoughnessTexture": {"index": 5},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 4, "scale": 1.35},
        },
        {
            "name": "DarkSteelParts",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.12, 0.13, 0.145, 1.0],
                "metallicFactor": 0.72,
                "roughnessFactor": 0.44,
            },
        },
        {
            "name": "SatinSteelParts",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.76, 0.78, 0.81, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.22,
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

    print("Generating Colt M1911A1 CAD meshes...")
    body_mats, trig_mats = build_body_meshes()
    upper_mats = build_upper_meshes()
    panel_left_mats = build_panel_mesh(1.0)
    panel_right_mats = build_panel_mesh(-1.0)
    barrel_mats = build_barrel_meshes()
    recoil_mats = build_recoil_meshes()
    hammer_mats = build_hammer_meshes()
    insert_mats = build_insert_meshes()

    all_mbs = [
        *body_mats.values(), *trig_mats.values(), *upper_mats.values(),
        *panel_left_mats.values(), *panel_right_mats.values(),
        *barrel_mats.values(), *recoil_mats.values(),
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
                    "translation": [4.0, -16.0, 0.0],
                    "meshes": list(trig_mats.values()),
                }
            ],
        },
        {"name": "upper", "translation": [0.0, 0.0, 0.0], "meshes": list(upper_mats.values())},
        {"name": "panel_left", "translation": [0.0, 0.0, 0.0], "meshes": list(panel_left_mats.values())},
        {"name": "panel_right", "translation": [0.0, 0.0, 0.0], "meshes": list(panel_right_mats.values())},
        {"name": "barrel", "translation": [8.0, 14.5, 0.0], "meshes": list(barrel_mats.values())},
        {"name": "recoil", "translation": [0.0, 0.0, 0.0], "meshes": list(recoil_mats.values())},
        {"name": "hammer", "translation": [79.0, -3.5, 0.0], "meshes": list(hammer_mats.values())},
        {"name": "insert", "translation": [0.0, 0.0, 0.0], "meshes": list(insert_mats.values())},
    ]

    pack_glb(
        nodes_spec, materials_spec, images_png, textures_spec, OUT_GLB,
        scale=SCALE, generator="procedural-cad-colt-m1911a1",
    )
    size_kb = OUT_GLB.stat().st_size / 1024.0
    print(f"Wrote {OUT_GLB} ({size_kb:.1f} KB)")
    print(f"Total triangles: {total_tris} (winding audit passed)")


if __name__ == "__main__":
    main()
