"""Procedural CAD & PBR glTF 2.0 (.glb) generator for Colt Python (.357 Magnum).

Coordinate system (mm before scaling by SCALE = 4.65 / 262.0):
  -X = Muzzle / front, +X = Rear / grip backstrap
  +Y = Up, -Y = Down
  +Z = Left side of revolver (cylinder swing-out side, faces viewer in side view)
  -Z = Right side of revolver (sideplate / recoil shield side)
Origin: y_mm=22.0 at barrel bore centerline, cylinder axis at (x=4.0, y=8.5, z=0.0).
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

SCALE = 4.65 / 262.0
ROOT_DIR = Path(__file__).resolve().parent.parent
OUT_GLB = ROOT_DIR / "assets" / "models" / "revolver.glb"

Y_BORE = 22.0
X_CYL = 4.0
Y_CYL = 8.5
R_CYL = 19.6
R_PITCH = 13.5  # 8.5 + 13.5 = 22.0 == Y_BORE (exact top chamber coaxial alignment)
R_CHAMBER = 4.75
R_ARBOR = 3.85


# ==============================================================================
# 1. PROCEDURAL PBR TEXTURES
# ==============================================================================

def make_stainless_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 1024x512 brushed stainless steel albedo, normal, and MR textures.
    Left barrel (+Z) rollmarks live in v in [0.55, 0.95]; all other faces stay in v in [0.05, 0.49].
    """
    w, h = 1024, 512
    rng = np.random.default_rng(357)

    row_noise = rng.normal(0.0, 1.0, size=(h, 1)).astype(np.float32)
    fine_noise = rng.normal(0.0, 0.35, size=(h, w)).astype(np.float32)
    streak = rng.normal(0.0, 1.0, size=(h, w // 24)).astype(np.float32)
    streak_img = Image.fromarray(np.clip((streak * 0.25 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L")
    streak_up = np.asarray(streak_img.resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0 - 0.5
    grain = 0.45 * row_noise + 0.35 * streak_up + 0.20 * fine_noise

    # Bright Colt mirror-brushed stainless steel (#cfd4da)
    base_r = np.full((h, w), 208.0, dtype=np.float32) + grain * 5.0
    base_g = np.full((h, w), 213.0, dtype=np.float32) + grain * 5.0
    base_b = np.full((h, w), 220.0, dtype=np.float32) + grain * 5.2

    rough = np.full((h, w), 0.20, dtype=np.float32) + grain * 0.03
    metal = np.full((h, w), 0.94, dtype=np.float32)
    height = 0.50 + grain * 0.035

    engrave = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(engrave)
    f_big = _load_font(16, bold=True)
    f_sub = _load_font(12, bold=True)

    # Left barrel rollmarks mapped into u in [0.10..0.48], v in [0.64..0.86]
    draw.text((int(0.16 * w), int(0.67 * h)), "PYTHON .357", fill=225, font=f_big)
    draw.text((int(0.15 * w), int(0.75 * h)), "*.357 MAGNUM CTG.*", fill=200, font=f_sub)

    eng_arr = np.asarray(engrave.filter(ImageFilter.GaussianBlur(0.6)), dtype=np.float32) / 255.0
    base_r -= eng_arr * 62.0
    base_g -= eng_arr * 62.0
    base_b -= eng_arr * 64.0
    height -= eng_arr * 0.22
    rough += eng_arr * 0.25
    metal -= eng_arr * 0.22

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=1.8)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


# Both sides share this side-view artwork and the exhibit's original material slot.
PANEL_MATERIAL = "RosewoodGrip"
PANEL_UV_ORIGIN = np.array([18.0, 14.0])
PANEL_UV_SPAN = np.array([100.0, -144.0])
BADGE_CENTER = np.array([46.5, -12.0])


def _panel_curve(spans, spacing: float) -> np.ndarray:
    """Sample a closed cubic path. Each span supplies two handles and its endpoint."""
    start = np.asarray(spans[-1][-1], dtype=float)
    points = []
    for handles in spans:
        a, b, end = np.asarray(handles, dtype=float)
        length = sum(np.linalg.norm(q - p) for p, q in ((start, a), (a, b), (b, end)))
        t = np.linspace(0.0, 1.0, max(4, math.ceil(length / spacing)), endpoint=False)[:, None]
        s = 1.0 - t
        points.append(s**3 * start + 3 * s**2 * t * a + 3 * s * t**2 * b + t**3 * end)
        start = end
    return np.concatenate(points)


def make_graphite_grip_textures() -> tuple[bytes, bytes, bytes]:
    """Paint a satin graphite surround, a cut border and a field of faceted black diamonds."""
    w, h = 512, 768
    x = PANEL_UV_ORIGIN[0] + (np.arange(w, dtype=np.float32)[None, :] + 0.5) * (PANEL_UV_SPAN[0] / w)
    y = PANEL_UV_ORIGIN[1] + (np.arange(h, dtype=np.float32)[:, None] + 0.5) * (PANEL_UV_SPAN[1] / h)

    # A small scallop leads into the sloping crown. The bottom border follows the heel.
    inset = _panel_curve([
        ((49.7, -27.2), (51.1, -25.0), (50.3, -23.7)),
        ((53.5, -21.0), (59.7, -17.5), (62.2, -17.0)),
        ((69.2, -19.7), (82.4, -39.6), (89.1, -54.0)),
        ((97.2, -71.4), (103.4, -92.0), (104.9, -110.3)),
        ((105.0, -112.0), (104.6, -112.4), (102.9, -112.7)),
        ((89.2, -114.5), (73.8, -116.0), (62.5, -116.4)),
        ((61.4, -116.4), (61.0, -116.1), (61.0, -114.8)),
        ((60.3, -91.1), (56.6, -60.5), (48.6, -43.1)),
        ((46.7, -39.0), (44.8, -36.3), (43.7, -34.4)),
        ((43.0, -33.1), (46.0, -31.0), (47.5, -29.4)),
    ], spacing=0.55)
    pixels = np.rint((inset - PANEL_UV_ORIGIN) / PANEL_UV_SPAN * [w, h]).astype(int)
    path = [tuple(point) for point in pixels.tolist()]
    loop = path + path[:1]
    field_image = Image.new("L", (w, h))
    draw = ImageDraw.Draw(field_image)
    draw.polygon(path, fill=255)
    draw.line(loop, fill=0, width=12, joint="curve")
    edge_image = Image.new("L", (w, h))
    ImageDraw.Draw(edge_image).line(loop, fill=255, width=4, joint="curve")
    field = np.asarray(field_image.filter(ImageFilter.GaussianBlur(0.7)), dtype=np.float32) / 255.0
    groove = np.asarray(edge_image.filter(ImageFilter.GaussianBlur(1.0)), dtype=np.float32) / 255.0
    lip = np.asarray(edge_image.filter(ImageFilter.GaussianBlur(3.6)), dtype=np.float32) / 255.0
    badge_dist = np.hypot(x - BADGE_CENTER[0], y - BADGE_CENTER[1])
    groove += 0.8 * np.exp(-((badge_dist - 5.95) / 0.43) ** 2)

    # A little shear lets the rows follow the sweep while keeping the diamonds regular.
    u, v = (x + 0.16 * y) / 3.05, -y / 3.85
    along = (u + v) % 1.0 - 0.5
    across = (u - v) % 1.0 - 0.5
    peaks = 1.0 - 2.0 * np.maximum(np.abs(along), np.abs(across))
    rng = np.random.default_rng(357001)
    grain = rng.normal(0.0, 0.7, size=(h, w)).astype(np.float32)
    tone = 37.0 + grain + field * (24.0 + 45.0 * peaks - 37.0) + 13.0 * lip - 17.0 * groove
    albedo = Image.fromarray(np.clip(np.stack([tone, tone + 1.5, tone + 2.8], axis=-1), 0, 255).astype(np.uint8))
    height = 0.5 + 0.003 * grain + field * (0.53 * peaks - 0.20) + 0.18 * lip - 0.23 * groove
    normal = _height_to_normal(height, strength=4.2)
    rough = 0.40 + 0.006 * grain + field * (0.30 - 0.11 * peaks) + 0.08 * groove
    mr = np.zeros((h, w, 3), dtype=np.uint8)
    mr[:, :, 1] = np.clip(rough * 255.0, 0, 255).astype(np.uint8)
    return _encode_png(albedo), _encode_png(normal), _encode_png(Image.fromarray(mr))


def _steel_uv(x: float, y: float, z: float, barrel_rollmark: bool = False) -> tuple[float, float]:
    u = min(0.995, max(0.005, (x + 144.0) / 230.0))
    if barrel_rollmark and z > 7.5 and 16.0 <= y <= 28.0:
        v = 0.58 + (1.0 - min(1.0, max(0.0, (y - 16.0) / 12.0))) * 0.34
    else:
        v = 0.25
    return (u, v)


def _grip_center_x(y: float) -> float:
    """Ergonomic rearward sweep curve for Colt Python grip frame (y in [-118, -16])."""
    t = min(1.0, max(0.0, (-y - 16.0) / 102.0))
    # Starts near x=46 at top web, sweeps cleanly down-and-back with curved palm contour
    return 46.0 + 36.0 * (t ** 1.15) + 5.5 * math.sin(math.pi * t)


# ==============================================================================
# 2. COLT PYTHON SUB-ASSEMBLIES (in mm)
# ==============================================================================

def build_body_meshes() -> tuple[dict[str, MeshBuilder], dict[str, MeshBuilder]]:
    """Stainless revolver frame (top strap, rear target sight, cylinder window, trigger guard, grip frame, thumb latch) + trigger_pivot."""
    frame = MeshBuilder("StainlessRevolver")
    blued = MeshBuilder("BluedSight")

    # --- A. Top Strap (above cylinder window, x in [-26, +52], y in [29.4, 35.0]) ---
    add_rounded_rect_prism_x(
        frame, -26.0, 52.0, 29.4, 35.0, -7.8, 7.8, chamfer_top=1.0, chamfer_bot=0.4,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # Matte black adjustable Colt target rear sight on rear top strap (x in [27, 50], y in [34.8, 39.2])
    blued.add_box(27.0, 49.0, 34.8, 36.4, -7.6, 7.6)
    blued.add_box(42.0, 48.0, 36.4, 39.4, 1.4, 7.4)
    blued.add_box(42.0, 48.0, 36.4, 39.4, -7.4, -1.4)
    blued.add_box(42.0, 48.0, 36.4, 37.2, -1.4, 1.4)

    # --- B. Front Receiver Bulkhead & Crane Pivot Lug (x in [-28, -16.2], y in [-16, 30.2]) ---
    # Upper receiver ring surrounding forcing cone / barrel collar
    frame.add_cylinder_x(-28.0, -16.2, Y_BORE, 0.0, 12.2, 11.4, segs=24, uv_fn=lambda x, y, z: _steel_uv(x, y, z))
    # Lower crane cradle bulkhead below barrel (leaves cylinder window open at x > -16.2)
    add_rounded_rect_prism_x(
        frame, -28.0, -16.2, -15.0, 20.0, -10.8, 10.8, chamfer_top=1.0, chamfer_bot=2.5,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # Lower cylinder window frame bridge (x in [-20, +42], y in [-17.5, -11.6])
    add_rounded_rect_prism_x(
        frame, -20.0, 42.0, -17.5, -11.6, -10.2, 10.2, chamfer_top=0.5, chamfer_bot=1.8,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # --- C. Rear Recoil Shield & Hammer Shroud (x in [+24.6, +47], y in [-11.8, 31.0]) ---
    # Split left & right shield shoulders around hammer slot |z| in [3.2, 19.2] below y=29.5
    shield_secs: list[list[np.ndarray]] = []
    for x, zw in ((24.6, 19.2), (33.0, 18.0), (42.0, 13.5), (49.0, 8.8)):
        pts = [
            (-11.8, 4.5), (-11.8, -4.5), (-6.5, -zw * 0.72), (6.5, -zw),
            (18.5, -zw * 0.88), (27.5, -zw * 0.48), (30.5, 0.0),
            (27.5, zw * 0.48), (18.5, zw * 0.88), (6.5, zw), (-6.5, zw * 0.72),
        ]
        shield_secs.append([np.array([x, y, z]) for y, z in pts])
    # Solid lower recoil shield & sideplate receiver (below hammer tang y <= 14)
    add_rounded_rect_prism_x(
        frame, 24.6, 48.0, -12.0, 14.0, -11.5, 11.5, chamfer_top=1.2, chamfer_bot=1.2,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # Cylindrical broad recoil shield ring behind rear of cylinder (x in [24.6, 33.5], centered on cylinder axis)
    frame.add_cylinder_x(24.6, 33.5, Y_CYL, 0.0, 19.0, 15.8, segs=28, uv_fn=lambda x, y, z: _steel_uv(x, y, z))
    # Upper twin hammer guard wings flanking hammer slot |z| in [3.4, 8.4], x in [33, 52], y in [14, 30.5]
    for zsign in (-1.0, 1.0):
        z0, z1 = min(zsign * 3.4, zsign * 8.4), max(zsign * 3.4, zsign * 8.4)
        frame.add_box(32.0, 52.0, 14.0, 30.5, z0, z1, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # Left-side (+Z) scalloped Colt thumb cylinder release latch (x in [33, 50], y in [11, 19], z in [11, 16])
    latch_poly = [(33.0, 11.5), (49.5, 11.0), (50.5, 17.5), (42.0, 19.2), (34.5, 18.0)]
    frame.add_extruded_polygon_z(latch_poly, 10.5, 15.5, bevel=1.2, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    # Matte black grip tang & sideplate screws on -Z side
    for sx, sy in ((35.0, 3.0), (41.0, -11.0), (52.0, -28.0)):
        blued.add_cylinder_z(sx, sy, -11.8, -10.8, 2.0, segs=12)

    # --- D. Smooth Oval Stainless Trigger Guard (x in [-4, +36], y in [-42, -16]) ---
    guard_poly = [
        (-2.0, -16.0), (-5.5, -24.5), (-3.8, -34.5), (4.0, -40.8), (19.0, -41.5),
        (29.5, -36.0), (35.5, -25.0), (35.5, -14.0), (26.5, -14.0), (25.5, -24.5),
        (21.0, -32.8), (15.0, -35.8), (6.5, -35.8), (1.8, -30.5), (1.2, -23.0), (4.5, -16.0),
    ]
    frame.add_extruded_polygon_z(guard_poly, -6.0, 6.0, bevel=1.1, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # --- E. Curved Steel Grip Frame & Beavertail Web (y in [-117, -14]) ---
    grip_secs: list[list[np.ndarray]] = []
    for y in np.linspace(-117.0, -14.0, 16):
        cx = _grip_center_x(float(y))
        t = min(1.0, max(0.0, (-y - 16.0) / 101.0))
        xf = cx - 16.5 - 2.0 * t
        xb = cx + 17.5 + 3.5 * t
        if y > -26.0:
            # Blend forward to connect smoothly behind trigger guard (x=26..64)
            blend = (y + 26.0) / 12.0
            xf = xf * (1.0 - blend) + 26.0 * blend
            xb = xb * (1.0 - blend) + 64.0 * blend
        zw = 8.4
        pts = [
            np.array([xf, y, -zw * 0.72]), np.array([xf + 2.0, y, -zw]),
            np.array([xb - 2.5, y, -zw]), np.array([xb, y, -zw * 0.72]),
            np.array([xb, y, zw * 0.72]), np.array([xb - 2.5, y, zw]),
            np.array([xf + 2.0, y, zw]), np.array([xf, y, zw * 0.72]),
        ]
        grip_secs.append(pts)
    frame.add_lofted_loop(grip_secs, closed_caps=(True, True), uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z))

    # --- F. Child Node: Curved Double-Action Trigger Pivot (pin at [17.0, -16.0, 0]) ---
    trig = MeshBuilder("StainlessRevolver")
    trig_poly = [
        (-1.8, 0.0), (2.2, 0.0), (1.0, -9.5), (-2.2, -16.5),
        (-5.8, -19.2), (-8.5, -16.2), (-5.8, -9.5), (-3.8, -2.5),
    ]
    trig.add_extruded_polygon_z(trig_poly, -2.8, 2.8, bevel=0.65, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    return {"StainlessRevolver": frame, "BluedSight": blued}, {"StainlessRevolver": trig}


def build_barrel_meshes() -> dict[str, MeshBuilder]:
    """Colt Python 6-inch ventilated-rib barrel, full underlug (with ejector slot), red-ramp front sight, forcing cone."""
    barrel = MeshBuilder("StainlessRevolver")
    blued = MeshBuilder("BluedSight")
    red = MeshBuilder("RedSightInsert")
    bore = MeshBuilder("BoreDark")

    # 1. Heavy round barrel tube (x in [-142, -26], y = Y_BORE = 22.0, R = 9.4 mm) + forcing cone ([-26, -16.5])
    barrel.add_cylinder_x(-142.0, -141.0, Y_BORE, 0.0, 8.6, 9.4, segs=32, cap0=False, cap1=False,
                          uv_fn=lambda x, y, z: _steel_uv(x, y, z, barrel_rollmark=True))
    barrel.add_cylinder_x(-141.0, -26.0, Y_BORE, 0.0, 9.4, 9.4, segs=32, cap0=False, cap1=True,
                          uv_fn=lambda x, y, z: _steel_uv(x, y, z, barrel_rollmark=True))
    barrel.add_cylinder_x(-26.0, -16.5, Y_BORE, 0.0, 8.4, 7.6, segs=28, cap0=True, cap1=True,
                          uv_fn=lambda x, y, z: _steel_uv(x, y, z))

    # 2. Recessed dark .357 bore + muzzle crown (x in [-142, -88])
    for k in range(32):
        a0 = 2.0 * math.pi * k / 32
        a1 = 2.0 * math.pi * (k + 1) / 32
        ro0 = np.array([-142.0, Y_BORE + 8.6 * math.cos(a0), -8.6 * math.sin(a0)])
        ro1 = np.array([-142.0, Y_BORE + 8.6 * math.cos(a1), -8.6 * math.sin(a1)])
        ri0 = np.array([-142.0, Y_BORE + 4.65 * math.cos(a0), -4.65 * math.sin(a0)])
        ri1 = np.array([-142.0, Y_BORE + 4.65 * math.cos(a1), -4.65 * math.sin(a1)])
        barrel.add_quad(ro0, ro1, ri1, ri0)
    ring0, ring1, n_ring = [], [], []
    for k in range(24):
        ang = 2.0 * math.pi * k / 24
        ca, sa = math.cos(ang), math.sin(ang)
        ring0.append(np.array([-142.0, Y_BORE + 4.65 * ca, -4.65 * sa]))
        ring1.append(np.array([-88.0, Y_BORE + 4.65 * ca, -4.65 * sa]))
        n_ring.append(np.array([0.0, -ca, sa]))
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=n_ring[kn], n1=n_ring[kn], n2=n_ring[k], n3=n_ring[k])
    c_back = np.array([-88.0, Y_BORE, 0.0])
    for k in range(24):
        kn = (k + 1) % 24
        bore.add_tri(c_back, ring1[k], ring1[kn])

    # 3. Signature Colt Python Ventilated Top Rib (x in [-140, -24], y in [30.0, 36.2]) with 3 open vent slots
    add_rounded_rect_prism_x(
        barrel, -140.0, -24.0, 33.4, 36.2, -6.5, 6.5, chamfer_top=0.8, chamfer_bot=0.2,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # 4 rib support pillars separating 3 clean open rectangular vent slots: [-128..-102], [-91..-65], [-54..-29]
    for px0, px1 in ((-140.0, -128.0), (-102.0, -91.0), (-65.0, -54.0), (-29.0, -24.0)):
        barrel.add_box(px0, px1, 29.5, 33.6, -5.8, 5.8, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    # 4. Ramped Matte-Black Target Front Sight + Vivid Orange-Red Insert (x in [-138, -118], y in [36.2, 42.6])
    front_poly = [(-138.0, 36.0), (-120.5, 36.0), (-118.5, 42.4), (-122.0, 42.6)]
    blued.add_extruded_polygon_z(front_poly, -2.0, 2.0, bevel=0.3)
    # Orange-red polymer sight insert along the rear face facing shooter
    red_poly = [(-120.6, 36.3), (-118.4, 36.3), (-117.4, 42.2), (-119.5, 42.3)]
    red.add_extruded_polygon_z(red_poly, -1.65, 1.65, bevel=0.15)

    # 5. Full-Length Rounded Python Underlug Shroud (x in [-142, -26])
    # Solid front chin nose (-142 to -102) enclosing front of ejector rod channel
    add_rounded_rect_prism_x(
        barrel, -142.0, -102.0, 2.2, 16.5, -8.8, 8.8, chamfer_top=0.6, chamfer_bot=3.6,
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )
    # Rear underlug section (-102 to -27): Twin side walls + upper web leaving bottom ejector-rod slot open at |z|<4.5, y<12.6
    for zsign in (-1.0, 1.0):
        z0, z1 = min(zsign * 4.5, zsign * 8.8), max(zsign * 4.5, zsign * 8.8)
        barrel.add_box(-102.0, -27.0, 3.2, 16.5, z0, z1, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    barrel.add_box(-102.0, -27.0, 12.6, 17.0, -6.5, 6.5, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))

    return {"StainlessRevolver": barrel, "BluedSight": blued, "RedSightInsert": red, "BoreDark": bore}


def _build_chambered_face_cap(mb: MeshBuilder, x_face: float, is_front: bool) -> None:
    """Construct exact watertight 6-hole annular cylinder end cap at x_face bridging arbor R_ARBOR to outer R_CYL."""
    # Divide cylinder annulus into 6 identical 60-degree wedges centered on each chamber (u = radius, v = tangent)
    u_ch = R_PITCH
    n_arc = 10
    for k in range(6):
        theta_c = k * (math.pi / 3.0)
        ca, sa = math.cos(theta_c), math.sin(theta_c)

        # Build ordered CCW 2D perimeter in sector local (u, v) around chamber (u_ch, 0)
        b_pts: list[tuple[float, float]] = []
        # 1. Inner arbor arc at R_ARBOR from +30 deg down to -30 deg
        for i in range(6):
            a = math.radians(30.0 - 60.0 * i / 5.0)
            b_pts.append((R_ARBOR * math.cos(a), R_ARBOR * math.sin(a)))
        # 2. Outer scalloped rim at R_CYL from -30 deg up to +30 deg
        for i in range(n_arc + 1):
            a = math.radians(-30.0 + 60.0 * i / n_arc)
            b_pts.append((R_CYL * math.cos(a), R_CYL * math.sin(a)))

        # Map each boundary point radially onto the chamber hole circle (u_ch + R_CHAMBER*cos phi, R_CHAMBER*sin phi)
        def to_world(u: float, v: float) -> np.ndarray:
            y = u * ca - v * sa
            z = -(u * sa + v * ca)
            return np.array([x_face, y, z])

        m = len(b_pts)
        for i in range(m):
            u0, v0 = b_pts[i]
            u1, v1 = b_pts[(i + 1) % m]
            phi0 = math.atan2(v0, u0 - u_ch)
            phi1 = math.atan2(v1, u1 - u_ch)
            cu0, cv0 = u_ch + R_CHAMBER * math.cos(phi0), R_CHAMBER * math.sin(phi0)
            cu1, cv1 = u_ch + R_CHAMBER * math.cos(phi1), R_CHAMBER * math.sin(phi1)

            p0, p1, p2, p3 = to_world(u0, v0), to_world(u1, v1), to_world(cu1, cv1), to_world(cu0, cv0)
            # Check triangle winding against desired X outward normal (-1 for front, +1 for rear)
            fn_x = float(np.cross(p1 - p0, p2 - p0)[0])
            want_neg = is_front
            if (want_neg and fn_x > 0) or (not want_neg and fn_x < 0):
                mb.add_quad(p0, p3, p2, p1)
            else:
                mb.add_quad(p0, p1, p2, p3)


def build_dial_meshes() -> dict[str, MeshBuilder]:
    """Fluted 6-shot stainless cylinder + drilled dark chambers + copper JHP tips + brass rims & silver primers (rel to [4.0, 8.5, 0])."""
    steel = MeshBuilder("StainlessRevolver")
    bore = MeshBuilder("BoreDark")
    brass = MeshBuilder("BrassCase")
    primer = MeshBuilder("SilverPrimer")
    copper = MeshBuilder("CopperBullet")

    n_ang = 72
    flute_secs: list[list[np.ndarray]] = []
    # Axial profile: solid front collar -> tapered flute lead-in -> deep 6 flutes -> rear collar
    for x, flute_depth in ((-20.0, 0.0), (-15.0, 0.0), (-12.5, 3.8), (13.0, 3.8), (15.5, 0.0), (20.0, 0.0)):
        ring: list[np.ndarray] = []
        for idx in range(n_ang):
            ang = 2.0 * math.pi * idx / n_ang
            # Distance to nearest flute center at (k + 0.5) * 60 deg
            phase = ((math.degrees(ang) - 30.0) % 60.0) - 30.0
            if flute_depth > 0.0 and abs(phase) < 15.5:
                scoop = (math.cos(phase / 15.5 * (math.pi * 0.5)) ** 1.7) * flute_depth
            else:
                scoop = 0.0
            r = R_CYL - scoop
            ring.append(np.array([x, r * math.cos(ang), -r * math.sin(ang)]))
        flute_secs.append(ring)

    steel.add_lofted_loop(
        flute_secs, closed_caps=(False, False), smooth_indices=set(range(n_ang)),
        uv_fn=lambda x, y, z, s, i: _steel_uv(x, y, z),
    )

    # Central arbor bore inner tube (R = R_ARBOR, x in [-20, +20], inward normals)
    ring_f, ring_r, n_in = [], [], []
    for k in range(20):
        a = 2.0 * math.pi * k / 20
        ca, sa = math.cos(a), math.sin(a)
        ring_f.append(np.array([-20.0, R_ARBOR * ca, -R_ARBOR * sa]))
        ring_r.append(np.array([20.0, R_ARBOR * ca, -R_ARBOR * sa]))
        n_in.append(np.array([0.0, -ca, sa]))
    for k in range(20):
        kn = (k + 1) % 20
        steel.add_quad(ring_f[kn], ring_r[kn], ring_r[k], ring_f[k], n0=n_in[kn], n1=n_in[kn], n2=n_in[k], n3=n_in[k])

    # True perforated 6-hole front & rear faces!
    _build_chambered_face_cap(steel, -20.0, is_front=True)
    _build_chambered_face_cap(steel, 20.0, is_front=False)

    # 6 drilled chambers + .357 Magnum rounds (copper JHP nose recessed inside front, gleaming brass rim & silver primer at rear)
    segs_ch = 20
    for k in range(6):
        ang = k * (math.pi / 3.0)
        yc = R_PITCH * math.cos(ang)
        zc = -R_PITCH * math.sin(ang)

        # Dark cylindrical chamber throat liner (x in [-20.0, +19.5], inward normals)
        r0, r1, nin = [], [], []
        for s in range(segs_ch):
            a = 2.0 * math.pi * s / segs_ch
            ca, sa = math.cos(a), math.sin(a)
            r0.append(np.array([-20.0, yc + R_CHAMBER * ca, zc - R_CHAMBER * sa]))
            r1.append(np.array([19.5, yc + R_CHAMBER * ca, zc - R_CHAMBER * sa]))
            nin.append(np.array([0.0, -ca, sa]))
        for s in range(segs_ch):
            sn = (s + 1) % segs_ch
            bore.add_quad(r0[sn], r1[sn], r1[s], r0[s], n0=nin[sn], n1=nin[sn], n2=nin[s], n3=nin[s])

        # Copper JHP bullet seated deep inside chamber front throat (peeking forward at x = -17.0..-10.5)
        bullet_prof = [(-17.0, 0.0), (-16.6, 2.2), (-14.8, 4.1), (-11.0, 4.45), (-9.0, 4.45)]
        b_rings = [
            [np.array([bx, yc + br * math.cos(2.0 * math.pi * s / 16), zc - br * math.sin(2.0 * math.pi * s / 16)]) for s in range(16)]
            for bx, br in bullet_prof
        ]
        copper.add_lofted_loop(b_rings, closed_caps=(True, True), smooth_indices=set(range(16)))

        # Gleaming brass .357 Magnum cartridge head & rim on rear face (x in [18.2, 21.0], R = 5.3 mm -> slightly overlaps rear collar recess nicely)
        brass.add_cylinder_x(18.2, 20.9, yc, zc, 5.25, segs=20)
        # Bright nickel-silver center primer (x in [20.7, 21.25], R = 2.15 mm)
        primer.add_cylinder_x(20.6, 21.25, yc, zc, 2.15, segs=16)

    return {
        "StainlessRevolver": steel,
        "BoreDark": bore,
        "BrassCase": brass,
        "SilverPrimer": primer,
        "CopperBullet": copper,
    }


def build_crane_meshes() -> dict[str, MeshBuilder]:
    """Swing-out yoke/crane arm + central cylinder arbor + knurled ejector rod + 18-coil helical spring + 6-star extractor (rel to [4.0, 8.5, 0])."""
    steel = MeshBuilder("StainlessRevolver")
    spring = MeshBuilder("SpringSteel")
    extractor = MeshBuilder("SilverPrimer")

    # 1. Central cylinder arbor tube (rel_x in [-23, +19], R = 3.55 mm)
    steel.add_cylinder_x(-23.0, 19.0, 0.0, 0.0, 3.55, segs=18)

    # 2. Knurled stainless Ejector Rod protruding forward under barrel lug (rel_x in [-102, -23], R = 3.05 mm + knurled tip at [-104, -95])
    steel.add_cylinder_x(-96.0, -23.0, 0.0, 0.0, 3.05, segs=18)
    steel.add_cylinder_x(-104.5, -95.0, 0.0, 0.0, 4.15, 3.8, segs=20)

    # 3. Swing-out Yoke / Crane arm: barrel pivot stud at (-36..-20, y=0, z=0) & hinge knuckle swinging downward
    steel.add_cylinder_x(-34.0, -20.0, 0.0, 0.0, 5.4, segs=18)
    # Crane hinge bar descending from front cylinder arbor down to frame crane pocket
    crane_arm = [
        (-29.0, 1.5), (-19.5, 1.5), (-18.5, -18.0), (-26.5, -20.0), (-31.0, -14.0),
    ]
    steel.add_extruded_polygon_z(crane_arm, -4.6, 4.6, bevel=0.9, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    # Crane forward pivot pin sliding into receiver lug (rel_x in [-44, -29], rel_y = -15.5)
    steel.add_cylinder_x(-44.0, -26.0, -15.5, 0.0, 3.9, segs=16)

    # 4. 18-coil 3D helical stainless Ejector Rod Return Spring wrapped inside cylinder/rod (rel_x in [-72, -24])
    spring.add_helical_spring_x(-72.0, -24.0, 0.0, 0.0, coil_r=4.25, wire_r=0.58, turns=18.0, steps_per_turn=12, wire_segs=7)

    # 5. Six-pointed Star Extractor at rear cylinder center (rel_x in [18.8, 21.1], radius 3.8..8.6 mm between brass rims)
    star_pts: list[tuple[float, float]] = []
    for k in range(6):
        a_tip = math.radians(k * 60.0 + 30.0)
        a_l = math.radians(k * 60.0 + 18.0)
        a_r = math.radians(k * 60.0 + 42.0)
        star_pts.append((4.2 * math.cos(a_l), -4.2 * math.sin(a_l)))
        star_pts.append((8.5 * math.cos(a_tip), -8.5 * math.sin(a_tip)))
        star_pts.append((4.2 * math.cos(a_r), -4.2 * math.sin(a_r)))
    # Extrude star polygon along X (YZ polygon -> rotate axes)
    star_front = [np.array([18.8, y, z]) for y, z in star_pts]
    star_back = [np.array([21.15, y, z]) for y, z in star_pts]
    n_sp = len(star_pts)
    for i in range(n_sp):
        j = (i + 1) % n_sp
        extractor.add_quad(star_front[j], star_front[i], star_back[i], star_back[j])
    c_f = np.array([18.8, 0.0, 0.0])
    c_b = np.array([21.15, 0.0, 0.0])
    for i in range(n_sp):
        j = (i + 1) % n_sp
        extractor.add_tri(c_f, star_front[i], star_front[j])
        extractor.add_tri(c_b, star_back[j], star_back[i])

    return {"StainlessRevolver": steel, "SpringSteel": spring, "SilverPrimer": extractor}


def build_hammer_meshes() -> dict[str, MeshBuilder]:
    """Colt Python stainless target spurred hammer + internal mainspring strut arm (relative to [42.0, 12.0, 0])."""
    steel = MeshBuilder("StainlessRevolver")
    # Exposed upper hammer body + sweeping checkered thumb spur + forward firing nose
    hammer_poly = [
        (-4.5, -2.5), (5.5, -2.5), (12.0, 6.0), (21.0, 14.5), (27.5, 19.5),
        (23.5, 22.8), (15.5, 20.5), (7.0, 21.2), (-2.0, 18.0), (-8.5, 13.5), (-4.0, 9.5), (-4.5, 2.0),
    ]
    steel.add_extruded_polygon_z(hammer_poly, -3.0, 3.0, bevel=0.55, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    # Internal mainspring strut (visible when hammer explodes backward)
    strut_poly = [(-2.0, -2.5), (4.0, -2.5), (8.0, -34.0), (3.0, -34.0)]
    steel.add_extruded_polygon_z(strut_poly, -2.0, 2.0, bevel=0.3, uv_fn=lambda f, x, y, z: _steel_uv(x, y, z))
    return {"StainlessRevolver": steel}


def _panel_surface(xy: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Depth and slope of the gently crowned area carrying the painted inset and badge."""
    x, y = xy[..., 0], xy[..., 1]
    center = 51.5 - 0.36 * y - 0.00075 * y**2
    offset = x - center
    dx = -0.007 * offset
    return 17.0 - 0.0035 * offset**2, np.stack([dx, dx * (0.36 + 0.0015 * y)], axis=-1)


def build_panel_mesh(zsign: float) -> dict[str, MeshBuilder]:
    """One side of the exhibit's rounded graphite exterior and its shallow silver relief."""
    shell = MeshBuilder(PANEL_MATERIAL)
    med = MeshBuilder("SilverPrimer")
    # The shoulder, front hollow, heel and back sweep form one continuous side-view path.
    contour = _panel_curve([
        ((30.1, -27.6), (30.4, -28.4), (32.7, -29.0)),
        ((41.8, -31.4), (46.1, -48.5), (51.6, -75.0)),
        ((55.3, -92.8), (57.1, -107.9), (57.7, -117.3)),
        ((57.9, -120.5), (58.5, -121.6), (62.4, -121.5)),
        ((75.6, -121.2), (92.3, -119.1), (104.0, -117.6)),
        ((107.6, -117.1), (108.7, -115.7), (108.4, -111.8)),
        ((105.9, -76.0), (83.4, -21.5), (59.4, 2.7)),
        ((57.1, 5.0), (56.0, 5.6), (53.4, 4.5)),
        ((43.8, 0.9), (32.4, -11.3), (30.4, -25.3)),
    ], spacing=4.0)
    edges = np.roll(contour, -1, axis=0) - contour
    edges /= np.linalg.norm(edges, axis=1, keepdims=True)
    tangent = edges + np.roll(edges, 1, axis=0)
    outward = np.column_stack([tangent[:, 1], -tangent[:, 0]])
    outward /= np.linalg.norm(outward, axis=1, keepdims=True)

    center = np.array([63.0, -24.0])  # Visible from every point on the concave outline.
    rings = []

    def ring(xy, z, normals, inside=False):
        uv = (xy - PANEL_UV_ORIGIN) / PANEL_UV_SPAN
        if inside:
            uv = 0.02 + 0.06 * uv  # Blank satin corner of the same atlas in the exploded view.
        rings.append((np.column_stack([xy, z]), normals, uv))

    unit = np.ones(len(contour))
    for radius in (0.0, 0.33, 0.67, 1.0):
        xy = center + (contour - center) * radius
        depth, gradient = _panel_surface(xy)
        ring(xy, depth, np.column_stack([-gradient, unit]))

    # Roll all four edges into the center seam. The two halves share the same rim normal.
    width = 4.6
    for angle in np.linspace(0.0, math.pi / 2, 7)[1:]:
        c, s = math.cos(angle), math.sin(angle)
        xy = contour + outward * (width * s)
        depth, gradient = _panel_surface(xy)
        normals_xy = outward * (depth * s / width)[:, None] - gradient * c**2
        ring(xy, depth * c, np.column_stack([normals_xy, unit * c]))

    inner_normal = np.tile([0.0, 0.0, -1.0], (len(contour), 1))
    ring(contour + outward * width, 0.0 * unit, inner_normal, inside=True)
    ring(contour, 1.6 * unit, inner_normal, inside=True)
    ring(np.broadcast_to(center, contour.shape), 1.6 * unit, inner_normal, inside=True)

    for (p, n, uv), (q, m, st) in zip(rings, rings[1:]):
        for i in range(len(contour)):
            j = (i + 1) % len(contour)
            shell.add_quad(p[i], q[i], q[j], p[j], uv[i], st[i], st[j], uv[j], n[i], m[i], m[j], n[j])

    # One rolled lip and a four-point glint in a shallow silver field, tangent to the panel.
    depth, gradient = _panel_surface(BADGE_CENTER)
    normal = np.r_[-gradient, 1.0]
    normal /= np.linalg.norm(normal)
    right = np.array([1.0, 0.0, gradient[0]])
    right /= np.linalg.norm(right)
    up = np.cross(normal, right)
    origin = np.r_[BADGE_CENTER, depth]
    angles = np.linspace(0.0, 2.0 * math.pi, 40, endpoint=False)
    directions = np.cos(angles)[:, None] * right + np.sin(angles)[:, None] * up
    points = (0.5 + 0.5 * np.cos(4.0 * (angles - 0.16))) ** 4
    relief = [(5.45, -0.42), (5.65, -0.03), (5.55, 0.22), (5.28, 0.40), (4.93, 0.14),
              (4.65, 0.13), (1.33 + 2.03 * points, 0.13), (0.85 + 1.70 * points, 0.49), (0.45, 0.60)]
    sections = [origin + np.asarray(radius)[..., None] * directions + level * normal for radius, level in relief]
    med.add_lofted_loop(sections, closed_caps=(True, True), smooth_indices=set(range(len(angles))))

    if zsign < 0:
        for mesh in (shell, med):
            mesh.positions = [(x, y, -z) for x, y, z in mesh.positions]
            mesh.normals = [(x, y, -z) for x, y, z in mesh.normals]
            triangles = np.asarray(mesh.indices).reshape(-1, 3)
            mesh.indices = triangles[:, [0, 2, 1]].ravel().tolist()
    return {PANEL_MATERIAL: shell, "SilverPrimer": med}


def main() -> None:
    print("Generating procedural PBR textures for Colt Python (.357 Magnum)...")
    steel_alb, steel_nrm, steel_mr = make_stainless_textures()
    grip_alb, grip_nrm, grip_mr = make_graphite_grip_textures()

    images_png = [steel_alb, steel_nrm, steel_mr, grip_alb, grip_nrm, grip_mr]
    textures_spec = [{"sampler": 0, "source": i} for i in range(6)]

    materials_spec = [
        {
            "name": "StainlessRevolver",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "metallicRoughnessTexture": {"index": 2},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 1, "scale": 0.75},
        },
        {
            "name": PANEL_MATERIAL,
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 3},
                "metallicRoughnessTexture": {"index": 5},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 4, "scale": 1.25},
        },
        {
            "name": "BluedSight",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.11, 0.12, 0.135, 1.0],
                "metallicFactor": 0.65,
                "roughnessFactor": 0.48,
            },
        },
        {
            "name": "RedSightInsert",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.92, 0.24, 0.08, 1.0],
                "metallicFactor": 0.05,
                "roughnessFactor": 0.36,
            },
        },
        {
            "name": "BoreDark",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.032, 0.035, 0.04, 1.0],
                "metallicFactor": 0.12,
                "roughnessFactor": 0.92,
            },
        },
        {
            "name": "BrassCase",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.88, 0.72, 0.34, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.22,
            },
        },
        {
            "name": "SilverPrimer",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.84, 0.86, 0.89, 1.0],
                "metallicFactor": 0.95,
                "roughnessFactor": 0.18,
            },
        },
        {
            "name": "CopperBullet",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.78, 0.46, 0.26, 1.0],
                "metallicFactor": 0.88,
                "roughnessFactor": 0.25,
            },
        },
        {
            "name": "SpringSteel",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.70, 0.73, 0.76, 1.0],
                "metallicFactor": 0.90,
                "roughnessFactor": 0.26,
            },
        },
    ]

    print("Generating Colt Python CAD meshes...")
    body_mats, trig_mats = build_body_meshes()
    barrel_mats = build_barrel_meshes()
    dial_mats = build_dial_meshes()
    crane_mats = build_crane_meshes()
    hammer_mats = build_hammer_meshes()
    panel_left_mats = build_panel_mesh(1.0)
    panel_right_mats = build_panel_mesh(-1.0)

    all_mbs = [
        *body_mats.values(), *trig_mats.values(), *barrel_mats.values(),
        *dial_mats.values(), *crane_mats.values(), *hammer_mats.values(),
        *panel_left_mats.values(), *panel_right_mats.values(),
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
                    "translation": [17.0, -16.0, 0.0],
                    "meshes": list(trig_mats.values()),
                }
            ],
        },
        {"name": "barrel", "translation": [0.0, 0.0, 0.0], "meshes": list(barrel_mats.values())},
        {"name": "dial", "translation": [X_CYL, Y_CYL, 0.0], "meshes": list(dial_mats.values())},
        {"name": "crane", "translation": [X_CYL, Y_CYL, 0.0], "meshes": list(crane_mats.values())},
        {"name": "hammer", "translation": [42.0, 12.0, 0.0], "meshes": list(hammer_mats.values())},
        {"name": "panel_left", "translation": [0.0, 0.0, 0.0], "meshes": list(panel_left_mats.values())},
        {"name": "panel_right", "translation": [0.0, 0.0, 0.0], "meshes": list(panel_right_mats.values())},
    ]

    pack_glb(
        nodes_spec, materials_spec, images_png, textures_spec, OUT_GLB,
        scale=SCALE, generator="procedural-cad-colt-python-357",
    )
    size_kb = OUT_GLB.stat().st_size / 1024.0
    print(f"Wrote {OUT_GLB} ({size_kb:.1f} KB)")
    print(f"Total triangles: {total_tris} (winding audit passed)")


if __name__ == "__main__":
    main()
