"""Procedural CAD & PBR glTF 2.0 (.glb) generator for Glock 17 Gen 4.

Coordinate system (mm before scaling by S = 4.4 / 204.0):
  -X = Muzzle / front, +X = Rear / backstrap
  +Y = Up, -Y = Down
  +Z = Left side of pistol (faces viewer in side view)
  -Z = Right side of pistol (ejection port, extractor, chamber hood)
  Origin: x_mm=0 near breech/trigger center, y_mm=0 at slide-frame rail interface, z_mm=0 symmetry plane.
"""

from __future__ import annotations

import io
import json
import math
import struct
from pathlib import Path
from typing import Callable, Iterable

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

SCALE = 4.4 / 204.0
ROOT_DIR = Path(__file__).resolve().parent.parent
OUT_GLB = ROOT_DIR / "assets" / "models" / "glock-17.glb"


class MeshBuilder:
    """Accumulates triangles with explicit positions, normals, and UVs."""

    def __init__(self, material_name: str):
        self.material_name = material_name
        self.positions: list[tuple[float, float, float]] = []
        self.normals: list[tuple[float, float, float]] = []
        self.uvs: list[tuple[float, float]] = []
        self.indices: list[int] = []

    def add_tri(
        self,
        p0: np.ndarray,
        p1: np.ndarray,
        p2: np.ndarray,
        uv0: tuple[float, float] = (0.0, 0.0),
        uv1: tuple[float, float] = (0.0, 0.0),
        uv2: tuple[float, float] = (0.0, 0.0),
        n0: np.ndarray | None = None,
        n1: np.ndarray | None = None,
        n2: np.ndarray | None = None,
    ) -> None:
        e1 = p1 - p0
        e2 = p2 - p0
        cross = np.cross(e1, e2)
        area2 = float(np.linalg.norm(cross))
        if area2 < 1e-9:
            return
        fn = cross / area2
        base = len(self.positions)
        for p, n, uv in ((p0, n0, uv0), (p1, n1, uv1), (p2, n2, uv2)):
            nn = fn if n is None else n
            nl = float(np.linalg.norm(nn))
            nn = fn if nl < 1e-9 else nn / nl
            self.positions.append((float(p[0]), float(p[1]), float(p[2])))
            self.normals.append((float(nn[0]), float(nn[1]), float(nn[2])))
            self.uvs.append((float(uv[0]), float(uv[1])))
        self.indices.extend((base, base + 1, base + 2))

    def add_quad(
        self,
        p0: np.ndarray,
        p1: np.ndarray,
        p2: np.ndarray,
        p3: np.ndarray,
        uv0: tuple[float, float] = (0.0, 0.0),
        uv1: tuple[float, float] = (1.0, 0.0),
        uv2: tuple[float, float] = (1.0, 1.0),
        uv3: tuple[float, float] = (0.0, 1.0),
        n0: np.ndarray | None = None,
        n1: np.ndarray | None = None,
        n2: np.ndarray | None = None,
        n3: np.ndarray | None = None,
    ) -> None:
        self.add_tri(p0, p1, p2, uv0, uv1, uv2, n0, n1, n2)
        self.add_tri(p0, p2, p3, uv0, uv2, uv3, n0, n2, n3)

    def add_box(
        self,
        xmin: float,
        xmax: float,
        ymin: float,
        ymax: float,
        zmin: float,
        zmax: float,
        uv_fn: Callable[[str, float, float, float], tuple[float, float]] | None = None,
    ) -> None:
        v000 = np.array([xmin, ymin, zmin])
        v100 = np.array([xmax, ymin, zmin])
        v110 = np.array([xmax, ymax, zmin])
        v010 = np.array([xmin, ymax, zmin])
        v001 = np.array([xmin, ymin, zmax])
        v101 = np.array([xmax, ymin, zmax])
        v111 = np.array([xmax, ymax, zmax])
        v011 = np.array([xmin, ymax, zmax])

        def uv(face: str, p: np.ndarray) -> tuple[float, float]:
            if uv_fn is None:
                return (0.0, 0.0)
            return uv_fn(face, float(p[0]), float(p[1]), float(p[2]))

        faces = [
            ("+Z", v001, v101, v111, v011),
            ("-Z", v100, v000, v010, v110),
            ("+Y", v011, v111, v110, v010),
            ("-Y", v000, v100, v101, v001),
            ("+X", v101, v100, v110, v111),
            ("-X", v000, v001, v011, v010),
        ]
        for fname, a, b, c, d in faces:
            self.add_quad(a, b, c, d, uv(fname, a), uv(fname, b), uv(fname, c), uv(fname, d))

    def add_lofted_loop(
        self,
        sections: list[list[np.ndarray]],
        closed_caps: tuple[bool, bool] = (True, True),
        smooth_indices: set[int] | None = None,
        uv_fn: Callable[[float, float, float, int, int], tuple[float, float]] | None = None,
        expect_inward: bool = False,
    ) -> None:
        """Loft a list of ordered profile loops into a manifold solid, auto-orienting winding.

        By default (`expect_inward=False`), checks signed volume (including temporary end caps) and
        reverses loop direction if negative so all outer surfaces are strictly CCW outward-facing.
        """
        n_sec = len(sections)
        n_pts = len(sections[0])
        smooth_indices = set(smooth_indices) if smooth_indices else set()

        # Compute closed signed volume of the lofted solid to verify orientation automatically
        vol = 0.0
        for s in range(n_sec - 1):
            for i in range(n_pts):
                j = (i + 1) % n_pts
                p00, p10, p11, p01 = sections[s][i], sections[s + 1][i], sections[s + 1][j], sections[s][j]
                vol += float(np.dot(p00, np.cross(p10, p11)) + np.dot(p00, np.cross(p11, p01)))
        c0 = np.mean(sections[0], axis=0)
        c1 = np.mean(sections[-1], axis=0)
        for i in range(n_pts):
            j = (i + 1) % n_pts
            vol += float(np.dot(c0, np.cross(sections[0][i], sections[0][j])))
            vol += float(np.dot(c1, np.cross(sections[-1][j], sections[-1][i])))

        if (not expect_inward and vol < 0.0) or (expect_inward and vol > 0.0):
            sections = [list(reversed(sec)) for sec in sections]
            smooth_indices = {n_pts - 1 - idx for idx in smooth_indices}

        # Precompute per-vertex smooth normals for smooth indices
        sec_normals: list[list[np.ndarray | None]] = [[None] * n_pts for _ in range(n_sec)]
        if smooth_indices:
            for s in range(n_sec):
                for i in range(n_pts):
                    if i not in smooth_indices:
                        continue
                    p = sections[s][i]
                    p_prev = sections[s][(i - 1) % n_pts]
                    p_next = sections[s][(i + 1) % n_pts]
                    t_loop = p_next - p_prev
                    s_prev = sections[max(0, s - 1)][i]
                    s_next = sections[min(n_sec - 1, s + 1)][i]
                    t_sec = s_next - s_prev
                    n = np.cross(t_sec, t_loop)
                    nl = float(np.linalg.norm(n))
                    if nl > 1e-8:
                        sec_normals[s][i] = n / nl

        def get_uv(p: np.ndarray, s_idx: int, i_idx: int) -> tuple[float, float]:
            if uv_fn is None:
                return (0.0, 0.0)
            return uv_fn(float(p[0]), float(p[1]), float(p[2]), s_idx, i_idx)

        for s in range(n_sec - 1):
            for i in range(n_pts):
                j = (i + 1) % n_pts
                p00 = sections[s][i]
                p10 = sections[s + 1][i]
                p11 = sections[s + 1][j]
                p01 = sections[s][j]
                n00 = sec_normals[s][i] if (i in smooth_indices and j in smooth_indices) else None
                n10 = sec_normals[s + 1][i] if (i in smooth_indices and j in smooth_indices) else None
                n11 = sec_normals[s + 1][j] if (i in smooth_indices and j in smooth_indices) else None
                n01 = sec_normals[s][j] if (i in smooth_indices and j in smooth_indices) else None
                self.add_quad(
                    p00, p10, p11, p01,
                    get_uv(p00, s, i), get_uv(p10, s + 1, i), get_uv(p11, s + 1, j), get_uv(p01, s, j),
                    n00, n10, n11, n01,
                )

        if closed_caps[0]:
            pts = sections[0]
            center = np.mean(pts, axis=0)
            for i in range(n_pts):
                j = (i + 1) % n_pts
                self.add_tri(center, pts[i], pts[j], get_uv(center, 0, i), get_uv(pts[i], 0, i), get_uv(pts[j], 0, j))
        if closed_caps[1]:
            pts = sections[-1]
            center = np.mean(pts, axis=0)
            for i in range(n_pts):
                j = (i + 1) % n_pts
                self.add_tri(center, pts[j], pts[i], get_uv(center, n_sec - 1, i), get_uv(pts[j], n_sec - 1, j), get_uv(pts[i], n_sec - 1, i))

    def add_extruded_polygon_z(
        self,
        poly_xy: list[tuple[float, float]],
        z0: float,
        z1: float,
        bevel: float = 0.0,
        uv_fn: Callable[[str, float, float, float], tuple[float, float]] | None = None,
    ) -> None:
        """Extrude a CCW 2D polygon in XY from z0 to z1 (z0 < z1), optionally beveling edges."""
        n = len(poly_xy)
        pts2 = [np.array([x, y], dtype=float) for x, y in poly_xy]
        # Verify CCW in XY
        area = sum(pts2[i][0] * pts2[(i + 1) % n][1] - pts2[(i + 1) % n][0] * pts2[i][1] for i in range(n))
        if area < 0:
            pts2.reverse()

        def uv(face: str, p: np.ndarray) -> tuple[float, float]:
            return uv_fn(face, float(p[0]), float(p[1]), float(p[2])) if uv_fn else (0.0, 0.0)

        if bevel > 0.0 and z1 - z0 > 2.2 * bevel:
            # Compute inward offset polygon for bevel
            inward: list[np.ndarray] = []
            for i in range(n):
                p_prev = pts2[(i - 1) % n]
                p_cur = pts2[i]
                p_next = pts2[(i + 1) % n]
                e1 = p_cur - p_prev
                e2 = p_next - p_cur
                e1 /= max(1e-8, float(np.linalg.norm(e1)))
                e2 /= max(1e-8, float(np.linalg.norm(e2)))
                n1 = np.array([-e1[1], e1[0]])  # inward for CCW
                n2 = np.array([-e2[1], e2[0]])
                bis = n1 + n2
                bl = float(np.linalg.norm(bis))
                if bl < 1e-5:
                    inward.append(p_cur + n1 * bevel)
                else:
                    bis /= bl
                    denom = max(0.35, float(np.dot(bis, n1)))
                    inward.append(p_cur + bis * (bevel / denom))

            rings = [
                ([np.array([p[0], p[1], z0]) for p in inward], False),
                ([np.array([p[0], p[1], z0 + bevel]) for p in pts2], True),
                ([np.array([p[0], p[1], z1 - bevel]) for p in pts2], True),
                ([np.array([p[0], p[1], z1]) for p in inward], False),
            ]
            # Connect rings
            for r in range(len(rings) - 1):
                r0 = rings[r][0]
                r1 = rings[r + 1][0]
                for i in range(n):
                    j = (i + 1) % n
                    self.add_quad(
                        r0[i], r0[j], r1[j], r1[i],
                        uv("side", r0[i]), uv("side", r0[j]), uv("side", r1[j]), uv("side", r1[i]),
                    )
            front_poly = rings[3][0]
            back_poly = rings[0][0]
        else:
            front_poly = [np.array([p[0], p[1], z1]) for p in pts2]
            back_poly = [np.array([p[0], p[1], z0]) for p in pts2]
            for i in range(n):
                j = (i + 1) % n
                self.add_quad(
                    back_poly[i], back_poly[j], front_poly[j], front_poly[i],
                    uv("side", back_poly[i]), uv("side", back_poly[j]), uv("side", front_poly[j]), uv("side", front_poly[i]),
                )

        # Triangulate convex/star-like polygon caps using ear-clipping
        for is_front, cap in ((True, front_poly), (False, back_poly)):
            tris = triangulate_polygon_2d([(float(p[0]), float(p[1])) for p in cap])
            fname = "+Z" if is_front else "-Z"
            for a, b, c in tris:
                if is_front:
                    self.add_tri(cap[a], cap[b], cap[c], uv(fname, cap[a]), uv(fname, cap[b]), uv(fname, cap[c]))
                else:
                    self.add_tri(cap[a], cap[c], cap[b], uv(fname, cap[a]), uv(fname, cap[c]), uv(fname, cap[b]))

    def add_cylinder_x(
        self,
        x0: float,
        x1: float,
        yc: float,
        zc: float,
        r0: float,
        r1: float | None = None,
        segs: int = 24,
        cap0: bool = True,
        cap1: bool = True,
        uv_fn: Callable[[float, float, float], tuple[float, float]] | None = None,
    ) -> None:
        if r1 is None:
            r1 = r0
        ring0: list[np.ndarray] = []
        ring1: list[np.ndarray] = []
        n_ring0: list[np.ndarray] = []
        n_ring1: list[np.ndarray] = []
        dx = x1 - x0
        dr = r1 - r0
        slope_len = math.hypot(dx, dr) or 1.0
        nx_slope = -dr / slope_len
        nr_slope = dx / slope_len
        for k in range(segs):
            ang = 2.0 * math.pi * k / segs
            ca = math.cos(ang)
            sa = math.sin(ang)
            # In YZ plane viewed from +X toward -X: (yc + r*cos, zc - r*sin) or (yc + r*cos, zc + r*sin)
            # Let's check winding: if section moves +X (x0 -> x1), cross(+X, d_loop) outward
            # With p = (x, yc + r*cos(a), zc + r*sin(a)): d_loop = (0, -sin, cos).
            # cross((1,0,0), (0,-sin,cos)) = (0, -cos, -sin) -> INWARD!
            # So use p = (x, yc + r*cos(a), zc - r*sin(a)): d_loop = (0, -sin, -cos).
            # cross((1,0,0), (0,-sin,-cos)) = (0, +cos, -sin) -> OUTWARD!
            ring0.append(np.array([x0, yc + r0 * ca, zc - r0 * sa]))
            ring1.append(np.array([x1, yc + r1 * ca, zc - r1 * sa]))
            n_ring0.append(np.array([nx_slope, nr_slope * ca, -nr_slope * sa]))
            n_ring1.append(np.array([nx_slope, nr_slope * ca, -nr_slope * sa]))

        def uv(p: np.ndarray) -> tuple[float, float]:
            return uv_fn(float(p[0]), float(p[1]), float(p[2])) if uv_fn else (0.0, 0.0)

        for k in range(segs):
            kn = (k + 1) % segs
            self.add_quad(
                ring0[k], ring1[k], ring1[kn], ring0[kn],
                uv(ring0[k]), uv(ring1[k]), uv(ring1[kn]), uv(ring0[kn]),
                n_ring0[k], n_ring1[k], n_ring1[kn], n_ring0[kn],
            )
        if cap0 and r0 > 1e-6:
            c0 = np.array([x0, yc, zc])
            for k in range(segs):
                kn = (k + 1) % segs
                self.add_tri(c0, ring0[kn], ring0[k], uv(c0), uv(ring0[kn]), uv(ring0[k]))
        if cap1 and r1 > 1e-6:
            c1 = np.array([x1, yc, zc])
            for k in range(segs):
                kn = (k + 1) % segs
                self.add_tri(c1, ring1[k], ring1[kn], uv(c1), uv(ring1[k]), uv(ring1[kn]))

    def add_tube_x(
        self,
        x0: float,
        x1: float,
        yc: float,
        zc: float,
        r_outer: float,
        r_inner: float,
        segs: int = 28,
        cap0: bool = True,
        cap1: bool = True,
        uv_fn: Callable[[float, float, float], tuple[float, float]] | None = None,
    ) -> None:
        self.add_cylinder_x(x0, x1, yc, zc, r_outer, r_outer, segs, False, False, uv_fn)
        # Inner wall (normals point inward toward axis)
        ring0: list[np.ndarray] = []
        ring1: list[np.ndarray] = []
        n_ring: list[np.ndarray] = []
        for k in range(segs):
            ang = 2.0 * math.pi * k / segs
            ca = math.cos(ang)
            sa = math.sin(ang)
            ring0.append(np.array([x0, yc + r_inner * ca, zc - r_inner * sa]))
            ring1.append(np.array([x1, yc + r_inner * ca, zc - r_inner * sa]))
            n_ring.append(np.array([0.0, -ca, sa]))
        for k in range(segs):
            kn = (k + 1) % segs
            self.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=n_ring[kn], n1=n_ring[kn], n2=n_ring[k], n3=n_ring[k])

        def uv(p: np.ndarray) -> tuple[float, float]:
            return uv_fn(float(p[0]), float(p[1]), float(p[2])) if uv_fn else (0.0, 0.0)

        out0 = [np.array([x0, yc + r_outer * math.cos(2 * math.pi * k / segs), zc - r_outer * math.sin(2 * math.pi * k / segs)]) for k in range(segs)]
        out1 = [np.array([x1, yc + r_outer * math.cos(2 * math.pi * k / segs), zc - r_outer * math.sin(2 * math.pi * k / segs)]) for k in range(segs)]
        if cap0:
            for k in range(segs):
                kn = (k + 1) % segs
                self.add_quad(out0[kn], out0[k], ring0[k], ring0[kn], uv(out0[kn]), uv(out0[k]), uv(ring0[k]), uv(ring0[kn]))
        if cap1:
            for k in range(segs):
                kn = (k + 1) % segs
                self.add_quad(out1[k], out1[kn], ring1[kn], ring1[k], uv(out1[k]), uv(out1[kn]), uv(ring1[kn]), uv(ring1[k]))

    def add_cylinder_z(
        self,
        xc: float,
        yc: float,
        z0: float,
        z1: float,
        r: float,
        segs: int = 16,
    ) -> None:
        ring0: list[np.ndarray] = []
        ring1: list[np.ndarray] = []
        normals: list[np.ndarray] = []
        for k in range(segs):
            ang = 2.0 * math.pi * k / segs
            ca = math.cos(ang)
            sa = math.sin(ang)
            ring0.append(np.array([xc + r * ca, yc + r * sa, z0]))
            ring1.append(np.array([xc + r * ca, yc + r * sa, z1]))
            normals.append(np.array([ca, sa, 0.0]))
        for k in range(segs):
            kn = (k + 1) % segs
            # d_sec = +Z, d_loop = (-sa, ca, 0) -> cross(+Z, d_loop) = (-ca, -sa, 0) -> inward!
            # So reverse loop order for outward winding: ring0[kn], ring1[kn], ring1[k], ring0[k]
            self.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=normals[kn], n1=normals[kn], n2=normals[k], n3=normals[k])
        c0 = np.array([xc, yc, z0])
        c1 = np.array([xc, yc, z1])
        for k in range(segs):
            kn = (k + 1) % segs
            self.add_tri(c0, ring0[k], ring0[kn])
            self.add_tri(c1, ring1[kn], ring1[k])

    def add_helical_spring_x(
        self,
        x0: float,
        x1: float,
        yc: float,
        zc: float,
        coil_r: float,
        wire_r: float,
        turns: float,
        steps_per_turn: int = 16,
        wire_segs: int = 8,
    ) -> None:
        """Sweep a circular wire along a helix along the X axis."""
        total_steps = max(12, int(round(turns * steps_per_turn)))
        rings: list[list[np.ndarray]] = []
        ring_normals: list[list[np.ndarray]] = []
        centers: list[np.ndarray] = []
        for s in range(total_steps + 1):
            t = s / total_steps
            theta = t * turns * 2.0 * math.pi
            x = x0 + (x1 - x0) * t
            ct = math.cos(theta)
            st = math.sin(theta)
            c = np.array([x, yc + coil_r * ct, zc + coil_r * st])
            centers.append(c)
            # Tangent vector
            dx_dt = x1 - x0
            dtheta_dt = turns * 2.0 * math.pi
            tang = np.array([dx_dt, -coil_r * dtheta_dt * st, coil_r * dtheta_dt * ct])
            tang /= float(np.linalg.norm(tang))
            radial = np.array([0.0, ct, st])
            # Orthogonalize radial against tang
            radial = radial - tang * float(np.dot(radial, tang))
            radial /= float(np.linalg.norm(radial))
            binorm = np.cross(tang, radial)

            ring: list[np.ndarray] = []
            rn: list[np.ndarray] = []
            for j in range(wire_segs):
                phi = 2.0 * math.pi * j / wire_segs
                n_vec = math.cos(phi) * radial + math.sin(phi) * binorm
                ring.append(c + wire_r * n_vec)
                rn.append(n_vec)
            rings.append(ring)
            ring_normals.append(rn)

        for s in range(total_steps):
            for j in range(wire_segs):
                jn = (j + 1) % wire_segs
                # Check winding: tang x d_phi = tang x (-sin*radial + cos*binorm)
                # = -sin*(tang x radial) + cos*(tang x binorm) = -sin*binorm - cos*radial -> INWARD!
                # So wind in reverse: rings[s][jn], rings[s+1][jn], rings[s+1][j], rings[s][j]
                self.add_quad(
                    rings[s][jn], rings[s + 1][jn], rings[s + 1][j], rings[s][j],
                    n0=ring_normals[s][jn], n1=ring_normals[s + 1][jn],
                    n2=ring_normals[s + 1][j], n3=ring_normals[s][j],
                )
        # End caps
        for j in range(wire_segs):
            jn = (j + 1) % wire_segs
            self.add_tri(centers[0], rings[0][j], rings[0][jn])
            self.add_tri(centers[-1], rings[-1][jn], rings[-1][j])


def triangulate_polygon_2d(pts: list[tuple[float, float]]) -> list[tuple[int, int, int]]:
    """Ear-clipping triangulation for a simple CCW 2D polygon."""
    n = len(pts)
    if n < 3:
        return []
    if n == 3:
        return [(0, 1, 2)]

    def cross2(a: tuple[float, float], b: tuple[float, float], c: tuple[float, float]) -> float:
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])

    def in_tri(p: tuple[float, float], a: tuple[float, float], b: tuple[float, float], c: tuple[float, float]) -> bool:
        c1 = cross2(a, b, p)
        c2 = cross2(b, c, p)
        c3 = cross2(c, a, p)
        return c1 >= -1e-7 and c2 >= -1e-7 and c3 >= -1e-7

    rem = list(range(n))
    tris: list[tuple[int, int, int]] = []
    guard = 0
    while len(rem) > 3 and guard < n * n:
        guard += 1
        found = False
        m = len(rem)
        for idx in range(m):
            ia = rem[(idx - 1) % m]
            ib = rem[idx]
            ic = rem[(idx + 1) % m]
            if cross2(pts[ia], pts[ib], pts[ic]) <= 1e-7:
                continue
            ok = True
            for other in rem:
                if other in (ia, ib, ic):
                    continue
                if in_tri(pts[other], pts[ia], pts[ib], pts[ic]):
                    ok = False
                    break
            if ok:
                tris.append((ia, ib, ic))
                rem.pop(idx)
                found = True
                break
        if not found:
            break
    if len(rem) == 3:
        tris.append((rem[0], rem[1], rem[2]))
    return tris


def add_rounded_rect_prism_x(
    mb: MeshBuilder,
    x0: float,
    x1: float,
    ymin: float,
    ymax: float,
    zmin: float,
    zmax: float,
    chamfer_top: float = 0.0,
    chamfer_bot: float = 0.0,
    uv_fn: Callable[[float, float, float, int, int], tuple[float, float]] | None = None,
) -> None:
    """Create a solid prism extruded along X from x0 to x1 with optional top/bottom 45-deg chamfers."""
    ct = chamfer_top
    cb = chamfer_bot

    def make_sec(x: float) -> list[np.ndarray]:
        pts: list[tuple[float, float]] = [
            (ymin + cb, zmax),
            (ymin, zmax - cb),
            (ymin, zmin + cb),
            (ymin + cb, zmin),
            (ymax - ct, zmin),
            (ymax, zmin + ct),
            (ymax, zmax - ct),
            (ymax - ct, zmax),
        ]
        # Remove duplicates while preserving order
        clean: list[np.ndarray] = []
        for y, z in pts:
            v = np.array([x, y, z])
            if not clean or float(np.linalg.norm(v - clean[-1])) > 1e-5:
                clean.append(v)
        if len(clean) > 2 and float(np.linalg.norm(clean[0] - clean[-1])) < 1e-5:
            clean.pop()
        return clean

    s0 = make_sec(x0)
    s1 = make_sec(x1)
    mb.add_lofted_loop([s0, s1], (True, True), uv_fn=uv_fn)


# ==============================================================================
# 1. PROCEDURAL PBR TEXTURES
# ==============================================================================

def _load_font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    candidates = (
        ["C:/Windows/Fonts/arialbd.ttf", "C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/calibrib.ttf"]
        if bold
        else ["C:/Windows/Fonts/arial.ttf", "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/calibri.ttf"]
    )
    for path in candidates:
        try:
            return ImageFont.truetype(path, size)
        except OSError:
            pass
    return ImageFont.load_default()


def _height_to_normal(height: np.ndarray, strength: float = 2.0) -> Image.Image:
    """Convert a float32 heightmap [0..1] into a tangent-space normal RGB PNG."""
    gx = np.zeros_like(height)
    gy = np.zeros_like(height)
    gx[:, 1:-1] = (height[:, 2:] - height[:, :-2]) * 0.5 * strength
    gy[1:-1, :] = (height[2:, :] - height[:-2, :]) * 0.5 * strength
    nx = -gx
    ny = -gy
    nz = np.ones_like(height)
    inv = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz)
    rgb = np.stack([(nx * inv * 0.5 + 0.5), (ny * inv * 0.5 + 0.5), (nz * inv * 0.5 + 0.5)], axis=-1)
    return Image.fromarray(np.clip(rgb * 255.0, 0, 255).astype(np.uint8), mode="RGB")


def _encode_png(img: Image.Image) -> bytes:
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def make_slide_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 1024x512 Tenifer/nDLC gunmetal slide albedo, normal, and MR textures.
    UV mapping: u = (x_mm + 102) / 186.0 (0 = muzzle, 1 = rear).
    Left side (+Z, y_mm in [0, 20.5]) uses v in [0.55, 0.95].
    All other faces (top, chamfers, right side, inner cavity) stay in v in [0.05, 0.49] (clean brushed steel),
    so UV interpolation across chamfers never crosses the rollmark band.
    """
    w, h = 1024, 512
    rng = np.random.default_rng(1704)

    # Fine horizontal brushed steel micro-grain
    row_noise = rng.normal(0.0, 1.0, size=(h, 1)).astype(np.float32)
    fine_noise = rng.normal(0.0, 0.5, size=(h, w)).astype(np.float32)
    streak = rng.normal(0.0, 1.0, size=(h, w // 16)).astype(np.float32)
    streak_img = Image.fromarray(np.clip((streak * 0.25 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L")
    streak_up = np.asarray(streak_img.resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0 - 0.5

    grain = 0.45 * row_noise + 0.35 * streak_up + 0.2 * fine_noise

    # Base warm satin Tenifer / nDLC gunmetal finish (#44484d)
    base_r = np.full((h, w), 69.0, dtype=np.float32) + grain * 5.0
    base_g = np.full((h, w), 72.0, dtype=np.float32) + grain * 5.0
    base_b = np.full((h, w), 77.0, dtype=np.float32) + grain * 5.2

    rough = np.full((h, w), 0.36, dtype=np.float32) + grain * 0.04
    metal = np.full((h, w), 0.80, dtype=np.float32)
    height = 0.5 + grain * 0.035

    # Draw engraved rollmarks on Left Side (+Z band: v in [0.55, 0.95] -> y_px in [282, 486])
    engrave_mask = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(engrave_mask)
    f_big = _load_font(34, bold=True)
    f_med = _load_font(26, bold=True)
    f_sm = _load_font(18, bold=True)

    def x_px(xmm: float) -> int:
        return int(((xmm + 102.0) / 186.0) * w)

    def y_px_left(ym: float) -> int:
        v = 0.55 + (1.0 - ym / 20.5) * 0.40
        return int(v * h)

    # Stylized [G]LOCK square box logo at x_mm in [-91, -72], y_mm in [6, 16.5]
    bx0, bx1 = x_px(-90.5), x_px(-72.0)
    by0, by1 = y_px_left(16.0), y_px_left(6.0)
    draw.rectangle([bx0, by0, bx1, by1], outline=235, width=3)
    draw.rectangle([bx0 + 6, by0 + 6, bx0 + 36, by1 - 6], outline=235, width=3)
    draw.line([bx0 + 21, (by0 + by1) // 2, bx0 + 36, (by0 + by1) // 2], fill=235, width=3)
    draw.text((bx0 + 40, by0 + 10), "LOCK", fill=235, font=f_sm)

    # "17 Gen4" at x_mm ~ -64
    draw.text((x_px(-64.0), y_px_left(15.2)), "17", fill=230, font=f_big)
    draw.text((x_px(-49.0), y_px_left(13.8)), "Gen4", fill=220, font=f_sm)

    # "USA" at x_mm ~ -20
    draw.text((x_px(-20.0), y_px_left(14.0)), "USA", fill=220, font=f_med)

    # "9x19" at x_mm ~ +14
    draw.text((x_px(14.0), y_px_left(14.0)), "9×19", fill=225, font=f_med)

    # Subtle frame-matching serial mark
    draw.text((x_px(-38.0), y_px_left(4.8)), "BGHX017", fill=150, font=_load_font(12, False))

    engrave_arr = np.asarray(engrave_mask.filter(ImageFilter.GaussianBlur(0.7)), dtype=np.float32) / 255.0

    # Apply engraving to albedo (darker inside recess), height (recessed), roughness (slightly matte)
    base_r = base_r * (1.0 - 0.42 * engrave_arr)
    base_g = base_g * (1.0 - 0.42 * engrave_arr)
    base_b = base_b * (1.0 - 0.40 * engrave_arr)
    height = height - 0.30 * engrave_arr
    rough = rough + 0.18 * engrave_arr
    metal = metal - 0.15 * engrave_arr

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=2.2)
    # glTF MetallicRoughness: G = roughness, B = metallic
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


def make_grip_textures() -> tuple[bytes, bytes, bytes]:
    """Generate 1024x1024 matte black polymer + Gen 4 RTF stippling + GLOCK grip emblem.
    UV mapping: u = (x_mm + 102) / 196.0, v = (-y_mm) / 106.0 (0 at rail, 1 at magwell bottom).
    """
    w, h = 1024, 1024
    rng = np.random.default_rng(17049)

    micro = rng.normal(0.0, 1.0, size=(h, w)).astype(np.float32)
    micro_smooth = np.asarray(
        Image.fromarray(np.clip((micro * 0.2 + 0.5) * 255, 0, 255).astype(np.uint8), mode="L").filter(ImageFilter.GaussianBlur(0.8)),
        dtype=np.float32,
    ) / 255.0 - 0.5

    # Matte charcoal polymer (#2d3036) so Gen 4 RTF stippling and contours read cleanly
    base_r = np.full((h, w), 45.0, dtype=np.float32) + micro_smooth * 6.0
    base_g = np.full((h, w), 48.0, dtype=np.float32) + micro_smooth * 6.0
    base_b = np.full((h, w), 54.0, dtype=np.float32) + micro_smooth * 6.5

    rough = np.full((h, w), 0.68, dtype=np.float32) + micro_smooth * 0.06
    metal = np.full((h, w), 0.04, dtype=np.float32)
    height = 0.50 + micro_smooth * 0.04

    # Gen 4 RTF pyramid-dot stippling panel in grip region
    # Compute pixel coordinates in mm
    uu = np.linspace(0.0, 1.0, w, dtype=np.float32)[None, :]
    vv = np.linspace(0.0, 1.0, h, dtype=np.float32)[:, None]
    xmm = uu * 196.0 - 102.0
    ymm = -vv * 106.0

    # Grip axis centerline: x_center(y) = 52 + (-y - 13.5) * tan(22 deg)
    grip_center = 52.0 + np.maximum(0.0, -ymm - 13.5) * math.tan(math.radians(22.0))
    in_grip_y = (ymm < -26.0) & (ymm > -95.0)
    in_grip_x = np.abs(xmm - grip_center) < 16.5
    # Exclude lower square emblem box around (grip_center + 2, -77)
    in_emblem_box = (np.abs(xmm - (grip_center + 1.5)) < 8.5) & (np.abs(ymm + 77.0) < 9.5)

    # Pyramid bump grid (spacing ~2.4mm)
    gx = np.abs(((xmm - grip_center) * 0.52) % 1.0 - 0.5) * 2.0
    gy = np.abs((ymm * 0.52) % 1.0 - 0.5) * 2.0
    pyramid = np.maximum(0.0, 1.0 - np.maximum(gx, gy) * 1.45)

    stipple_mask = (in_grip_y & in_grip_x & (~in_emblem_box)).astype(np.float32)
    # Soften mask border
    stipple_img = Image.fromarray((stipple_mask * 255).astype(np.uint8), mode="L").filter(ImageFilter.GaussianBlur(3.0))
    stipple_mask = np.asarray(stipple_img, dtype=np.float32) / 255.0

    height += stipple_mask * pyramid * 0.42
    # Slightly lighter satin catch on pyramid peaks, darker valleys
    shade = (pyramid - 0.35) * 12.0 * stipple_mask
    base_r += shade
    base_g += shade
    base_b += shade
    rough -= stipple_mask * pyramid * 0.14

    # Molded square GLOCK logo emblem on grip
    emblem_img = Image.new("L", (w, h), 0)
    edraw = ImageDraw.Draw(emblem_img)
    ex_mm = 52.0 + (77.0 - 13.5) * math.tan(math.radians(22.0)) + 1.5
    ex_px = int(((ex_mm + 102.0) / 196.0) * w)
    ey_px = int((77.0 / 106.0) * h)
    edraw.rectangle([ex_px - 36, ey_px - 36, ex_px + 36, ey_px + 36], outline=220, width=4)
    edraw.rectangle([ex_px - 26, ey_px - 24, ex_px - 4, ey_px + 6], outline=210, width=3)
    edraw.line([ex_px - 15, ey_px - 9, ex_px - 4, ey_px - 9], fill=210, width=3)
    edraw.text((ex_px - 26, ey_px + 10), "GLOCK", fill=200, font=_load_font(15, True))
    emblem_arr = np.asarray(emblem_img.filter(ImageFilter.GaussianBlur(0.8)), dtype=np.float32) / 255.0

    height -= emblem_arr * 0.22
    base_r -= emblem_arr * 8.0
    base_g -= emblem_arr * 8.0
    base_b -= emblem_arr * 8.0

    albedo = Image.fromarray(np.clip(np.stack([base_r, base_g, base_b], axis=-1), 0, 255).astype(np.uint8), mode="RGB")
    normal = _height_to_normal(height, strength=3.4)
    mr_arr = np.stack([
        np.zeros_like(rough),
        np.clip(rough * 255.0, 0, 255),
        np.clip(metal * 255.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    mr = Image.fromarray(mr_arr, mode="RGB")
    return _encode_png(albedo), _encode_png(normal), _encode_png(mr)


# ==============================================================================
# 2. GLOCK 17 GEN 4 CAD SUB-ASSEMBLIES (in mm)
# ==============================================================================

def build_body_meshes() -> tuple[dict[str, MeshBuilder], dict[str, MeshBuilder]]:
    """Return (body_meshes_by_mat, trigger_pivot_meshes_by_mat)."""
    poly_grip = MeshBuilder("PolymerFrameGrip")
    poly_ctrl = MeshBuilder("PolymerControls")
    steel_dark = MeshBuilder("DarkSteelParts")
    steel_satin = MeshBuilder("SatinSteelParts")

    def grip_uv(x: float, y: float, z: float) -> tuple[float, float]:
        u = (x + 102.0) / 196.0
        v = (-y) / 106.0
        return (min(0.995, max(0.005, u)), min(0.995, max(0.005, v)))

    # --- A. Dust cover & accessory rail (x in [-101.5, -36], y in [-13.5, -0.4]) ---
    # Upper dust cover body (width 25.0mm -> z in [-12.5, +12.5])
    # Slightly narrower lower nose with rail side grooves
    def make_dust_sec(x: float, taper: float = 0.0) -> list[np.ndarray]:
        y_top = -0.05
        y_mid = -7.8
        y_bot = -13.5 + taper * 2.2
        zw = 12.5 - taper * 1.2
        zw_bot = 10.6 - taper * 1.0
        zw_groove = 9.4 - taper * 0.8
        pts = [
            (y_bot, zw_bot - 1.2),
            (y_bot, -(zw_bot - 1.2)),
            (y_bot + 1.2, -zw_bot),
            (y_mid - 1.8, -zw_bot),
            (y_mid - 1.2, -zw_groove),
            (y_mid + 1.0, -zw_groove),
            (y_mid + 1.5, -zw),
            (y_top, -zw),
            (y_top, zw),
            (y_mid + 1.5, zw),
            (y_mid + 1.0, zw_groove),
            (y_mid - 1.2, zw_groove),
            (y_mid - 1.8, zw_bot),
            (y_bot + 1.2, zw_bot),
        ]
        return [np.array([x, y, z]) for y, z in pts]

    # Split dust cover around single cross-slot picatinny notch at x in [-86, -78]
    poly_grip.add_lofted_loop(
        [make_dust_sec(-101.5, 1.0), make_dust_sec(-97.0, 0.0), make_dust_sec(-86.0, 0.0)],
        uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z),
    )
    # Recessed cross-slot bottom section
    def make_slot_sec(x: float) -> list[np.ndarray]:
        pts = [
            (-11.3, 9.6), (-11.3, -9.6), (-7.8, -10.6), (-6.3, -12.5),
            (-0.05, -12.5), (-0.05, 12.5), (-6.3, 12.5), (-7.8, 10.6),
        ]
        return [np.array([x, y, z]) for y, z in pts]

    poly_grip.add_lofted_loop(
        [make_slot_sec(-86.0), make_slot_sec(-78.0)],
        uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z),
    )
    poly_grip.add_lofted_loop(
        [make_dust_sec(-78.0, 0.0), make_dust_sec(-36.0, 0.0)],
        uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z),
    )

    # --- B. Mid-frame bridge + Beavertail tang (x in [-36, +93]) ---
    # Smoothly merges into backstrap and magwell top
    mid_sections: list[list[np.ndarray]] = []
    mid_xs = [-36.0, -10.0, 18.0, 42.0, 68.0, 80.0, 88.0, 93.0]
    for x in mid_xs:
        if x <= 68.0:
            yt, yb, zw = -0.05, -13.5, 12.6
        elif x <= 80.0:
            t = (x - 68.0) / 12.0
            yt = -0.05 - 0.8 * t
            yb = -13.5 - 3.5 * t
            zw = 12.6 - 0.4 * t
        else:
            t = (x - 80.0) / 13.0
            yt = -0.85 - 4.2 * t * t
            yb = -17.0 + 7.5 * t
            zw = 12.2 * (1.0 - 0.55 * t)
        pts = [
            (yb + 1.4, zw - 1.5),
            (yb, zw - 3.2),
            (yb, -(zw - 3.2)),
            (yb + 1.4, -(zw - 1.5)),
            (yb + 5.0, -zw),
            (yt - 1.2, -zw),
            (yt, -(zw - 1.2)),
            (yt, zw - 1.2),
            (yt - 1.2, zw),
            (yb + 5.0, zw),
        ]
        mid_sections.append([np.array([x, y, z]) for y, z in pts])
    poly_grip.add_lofted_loop(mid_sections, uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z))

    # --- C. Squared-off Glock Trigger Guard (x in [-36, +19], y in [-45.5, -13.5]) ---
    # Extruded polygon in XY with bevel
    guard_poly = [
        (-36.0, -13.5),
        (-36.0, -39.5),
        (-37.2, -42.0),  # front finger hook tip
        (-35.6, -45.5),
        (-32.0, -45.8),
        (16.0, -45.2),
        (24.0, -41.5),
        (36.0, -29.0),
        (36.0, -13.5),
        (25.0, -13.5),
        (21.0, -24.0),   # rear trigger guard undercut
        (14.5, -36.5),
        (9.5, -39.6),
        (-25.5, -39.6),
        (-28.8, -36.5),
        (-28.8, -13.5),
    ]
    poly_grip.add_extruded_polygon_z(
        guard_poly, -8.4, 8.4, bevel=1.35,
        uv_fn=lambda f, x, y, z: grip_uv(x, y, z),
    )

    # --- D. Ergonomic Gen 4 Grip with Hollow Magwell & 3 Finger Grooves ---
    # Grip slopes at 22 degrees backward as Y goes down from -13.5 to -101.0
    tan22 = math.tan(math.radians(22.0))  # ~0.404026

    def grip_front_x(y: float) -> float:
        base = 24.5 + (-y - 13.5) * tan22
        # Undercut near top (-25..-38)
        if -40.0 < y < -18.0:
            u = (y + 29.0) / 11.0
            base += 2.2 * math.exp(-u * u * 1.4)
        # 3 sculpted Gen 4 finger grooves across y in [-43, -95]
        for gy in (-51.5, -69.5, -87.5):
            d = (y - gy) / 6.2
            base += 2.3 * math.exp(-d * d)
        return base

    def grip_back_x(y: float) -> float:
        base = 80.5 + (-y - 13.5) * tan22
        # Subtle Gen 4 palm swell around y = -62
        ps = (y + 62.0) / 22.0
        base += 3.2 * math.exp(-ps * ps)
        # Beavertail transition near top
        if y > -28.0:
            t = (y + 28.0) / 14.5
            base += 7.5 * t * t
        return base

    # Build grip as two symmetric side walls + frontstrap + backstrap (leaving hollow magwell inside!)
    # Hollow magwell cavity: width 21.8mm (z in [-10.9, +10.9]), front-to-back length ~34.5mm
    ys_grip = np.linspace(-13.5, -101.0, 26)
    # Construct closed U-tube ring or 2 halves? Even cleaner: sweep outer wall + inner wall separately
    # Wait: if we sweep a single annular cross-section (outer ring + inner hole connected by a thin bridge? No, no bridge needed!)
    # We can build the outer shell (from y=-13.5 to y=-101.0), inner magwell wall (normals inward), and bottom lip rim connecting outer bottom to inner bottom!
    outer_secs: list[list[np.ndarray]] = []
    inner_secs: list[list[np.ndarray]] = []
    for y in ys_grip:
        xf = grip_front_x(float(y))
        xb = grip_back_x(float(y))
        zw = 14.8 if y > -94.0 else 14.8 - ((-y - 94.0) / 7.0) * 0.8
        # Outer 12-point rounded-rectangle loop in XZ (viewed from +Y down toward -Y: d_sec = -Y)
        # With d_sec = -Y, cross((0,-1,0), d_loop) must point outward!
        # Let d_loop go CCW in ZX = (z, x): (xf, 0) -> (xf+2, +zw*0.65) -> (xf+12, +zw) -> (xb-12, +zw) -> (xb-2, +zw*0.65) -> (xb, 0) -> ...
        # Check cross((0,-1,0), (dx, 0, dz)) = (-dz, 0, +dx).
        # At front (x=xf, dx>0, dz>0 for +Z side): (-dz, 0, +dx) -> -X (forward/outward) and +Z (outward)! YES!
        xm1 = xf + 5.5
        xm2 = xb - 6.5
        ring_out = [
            np.array([xf, y, 0.0]),
            np.array([xf + 1.5, y, zw * 0.58]),
            np.array([xm1, y, zw * 0.94]),
            np.array([xm1 + 7.0, y, zw]),
            np.array([xm2 - 7.0, y, zw]),
            np.array([xm2, y, zw * 0.92]),
            np.array([xb - 1.5, y, zw * 0.55]),
            np.array([xb, y, 0.0]),
            np.array([xb - 1.5, y, -zw * 0.55]),
            np.array([xm2, y, -zw * 0.92]),
            np.array([xm2 - 7.0, y, -zw]),
            np.array([xm1 + 7.0, y, -zw]),
            np.array([xm1, y, -zw * 0.94]),
            np.array([xf + 1.5, y, -zw * 0.58]),
        ]
        outer_secs.append(ring_out)

        # Inner hollow magwell centered between xf+12 and xb-10, width 21.8mm
        ixf = 34.5 + (-y - 13.5) * tan22
        ixb = ixf + 34.2
        izw = 10.9
        # Reverse order for inward-facing magwell wall
        ring_in = [
            np.array([ixf, y, 0.0]),
            np.array([ixf + 0.6, y, -izw * 0.8]),
            np.array([ixf + 4.0, y, -izw]),
            np.array([ixb - 4.0, y, -izw]),
            np.array([ixb - 0.6, y, -izw * 0.8]),
            np.array([ixb, y, 0.0]),
            np.array([ixb - 0.6, y, izw * 0.8]),
            np.array([ixb - 4.0, y, izw]),
            np.array([ixf + 4.0, y, izw]),
            np.array([ixf + 0.6, y, izw * 0.8]),
        ]
        inner_secs.append(ring_in)

    poly_grip.add_lofted_loop(
        outer_secs, closed_caps=(True, False),
        smooth_indices=set(range(14)),
        uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z),
    )
    poly_grip.add_lofted_loop(
        inner_secs, closed_caps=(True, False),
        uv_fn=lambda x, y, z, s, i: grip_uv(x, y, z),
        expect_inward=True,
    )

    # Connect bottom rim of outer grip (14 pts) and inner magwell (10 pts) cleanly at y = -101.0
    # Use a 14-point inner bottom loop so quad connection is 1-to-1 watertight!
    y_bot = -101.0
    ixf_b = 34.5 + (-y_bot - 13.5) * tan22
    ixb_b = ixf_b + 34.2
    izw_b = 10.9
    bot_in_14 = [
        np.array([ixf_b, y_bot, 0.0]),
        np.array([ixf_b + 0.8, y_bot, izw_b * 0.6]),
        np.array([ixf_b + 3.5, y_bot, izw_b * 0.95]),
        np.array([ixf_b + 9.0, y_bot, izw_b]),
        np.array([ixb_b - 9.0, y_bot, izw_b]),
        np.array([ixb_b - 3.5, y_bot, izw_b * 0.95]),
        np.array([ixb_b - 0.8, y_bot, izw_b * 0.6]),
        np.array([ixb_b, y_bot, 0.0]),
        np.array([ixb_b - 0.8, y_bot, -izw_b * 0.6]),
        np.array([ixb_b - 3.5, y_bot, -izw_b * 0.95]),
        np.array([ixb_b - 9.0, y_bot, -izw_b]),
        np.array([ixf_b + 9.0, y_bot, -izw_b]),
        np.array([ixf_b + 3.5, y_bot, -izw_b * 0.95]),
        np.array([ixf_b + 0.8, y_bot, -izw_b * 0.6]),
    ]
    bot_out_14 = outer_secs[-1]
    for i in range(14):
        j = (i + 1) % 14
        # Bottom face normal should point -Y: (out[i], out[j], in[j], in[i])
        # Check: (out[j] - out[i]) goes +Z on +Z side? Wait: out goes +Z then +X then -Z.
        # At i=3 (+Z side, dx > 0), out[j]-out[i] = (+dx, 0, 0), in[i]-out[i] = (0, 0, -dz).
        # cross((+dx,0,0), (0,0,-dz)) = (0, +dx*dz, 0) -> +Y! So reverse to (out[i], in[i], in[j], out[j])!
        poly_grip.add_quad(
            bot_out_14[i], bot_in_14[i], bot_in_14[j], bot_out_14[j],
            grip_uv(*bot_out_14[i]), grip_uv(*bot_in_14[i]), grip_uv(*bot_in_14[j]), grip_uv(*bot_out_14[j]),
        )

    # --- E. Internal Steel Locking Block & Rear Rail Tabs (strictly inside slide cavity, visible in exploded view) ---
    for zsign in (-1.0, 1.0):
        # Front locking rail tabs
        steel_satin.add_box(-26.0, -15.0, -0.5, 2.8, zsign * 8.1 - 0.9, zsign * 8.1 + 0.9)
        # Rear housing rail tabs
        steel_satin.add_box(55.0, 67.0, -0.5, 2.8, zsign * 8.1 - 0.9, zsign * 8.1 + 0.9)
    # Center locking block cross bar
    steel_satin.add_box(-25.0, -15.0, -5.0, 1.6, -7.2, 7.2)

    # --- F. External Controls & Cross Pins ---
    # 1. Gen 4 Textured Magazine Release Button (+Z left side)
    mag_catch_poly = [(18.5, -26.5), (27.5, -23.0), (30.5, -31.5), (21.5, -35.0)]
    poly_ctrl.add_extruded_polygon_z(mag_catch_poly, 12.2, 14.4, bevel=0.50)

    # 2. Stamped Steel Slide Stop Lever (+Z left side below slide notch)
    stop_poly = [(7.0, -3.0), (33.5, -3.0), (35.0, -5.8), (29.5, -7.0), (7.0, -5.8)]
    steel_dark.add_extruded_polygon_z(stop_poly, 12.0, 13.5, bevel=0.30)
    # Raised serrated thumb shelf
    steel_dark.add_box(27.5, 34.5, -5.5, -2.8, 13.0, 14.3)

    # 3. Takedown Slide Lock Lever (both sides at x in [-26, -20])
    steel_dark.add_box(-26.0, -20.0, -5.5, -0.8, -13.2, 13.2)

    # 4. Three Steel Cross Pins (Locking block pin, Trigger pin, Rear trigger housing pin)
    steel_dark.add_cylinder_z(-22.5, -4.5, -13.0, 13.0, 1.65, segs=16)
    steel_dark.add_cylinder_z(1.5, -11.5, -13.0, 13.0, 1.95, segs=16)
    steel_dark.add_cylinder_z(72.0, -8.2, -13.0, 13.0, 1.75, segs=16)

    # --- G. Child node: trigger_pivot (relative to pin at [+1.5, -11.5, 0]) ---
    trig_poly = MeshBuilder("PolymerControls")

    # Pivot is at (0, 0, 0) in trigger_pivot local space
    # Trigger shoe sweeps downward & slightly forward from pivot (0,0) to (x=-6, y=-24)
    shoe_poly = [
        (-2.2, 0.0),
        (2.4, 0.0),
        (1.6, -7.5),
        (-0.8, -14.5),
        (-3.6, -21.0),
        (-1.2, -24.5),
        (-5.5, -24.8),
        (-8.6, -19.5),
        (-6.2, -12.0),
        (-3.6, -5.5),
    ]
    trig_poly.add_extruded_polygon_z(shoe_poly, -3.3, 3.3, bevel=0.7)

    # Protruding center trigger safety dingus (扳机保险片)
    safety_poly = [
        (-5.2, -10.5),
        (-2.5, -10.5),
        (-4.5, -17.0),
        (-6.8, -22.5),
        (-9.4, -20.5),
        (-7.4, -15.0),
    ]
    trig_poly.add_extruded_polygon_z(safety_poly, -1.1, 1.1, bevel=0.25)

    body_mats = {
        "PolymerFrameGrip": poly_grip,
        "PolymerControls": poly_ctrl,
        "DarkSteelParts": steel_dark,
        "SatinSteelParts": steel_satin,
    }
    trig_mats = {"PolymerControls": trig_poly}
    return body_mats, trig_mats


def build_upper_meshes() -> dict[str, MeshBuilder]:
    """Hollowed CNC steel slide with true open ejection port, 7 rear serrations, extractor, and Glock sights."""
    slide_steel = MeshBuilder("SlideSteel")
    dark_steel = MeshBuilder("DarkSteelParts")
    sight_white = MeshBuilder("WhiteSightPaint")

    def slide_uv(x: float, y: float, z: float, side_hint: str | None = None) -> tuple[float, float]:
        u = min(0.995, max(0.005, (x + 102.0) / 186.0))
        is_left = z > 11.0 if side_hint is None else (side_hint == "+Z")
        if is_left and y <= 20.6:
            t_y = min(1.0, max(0.0, 1.0 - y / 20.5))
            v = 0.55 + t_y * 0.40
        else:
            v = 0.25
        return (u, v)

    # Outer slide cross-section parameters:
    # x in [-102, +84], z in [-12.75, +12.75], y in [0, +23.5]
    # Top 45-deg chamfers: y = 20.5..23.5, |z| = 12.75..9.75
    # Hollow interior cavity: |z| <= 9.9, y in [0, 19.5]

    # Segment 1: Front bullnose & front block (x in [-102, -32])
    # Solid front face around barrel hole (yc=14.5, r=7.8) and guide rod hole (yc=4.2, r=4.8)
    # Build outer + inner inverted-U cross section from x=-97 to x=-32, plus front bullnose cap [-102, -97]
    def add_inverted_u_section(x0: float, x1: float, left_only: bool = False) -> None:
        """Add clean inverted-U slide wall from x0 to x1 (manifold outer + inner cavity).
        If left_only=True, builds ONLY the left bridge wall + narrow left top strip over the ejection port!
        """
        if not left_only:
            # 12-point hollow inverted-U cross-section (CCW when viewed from +X back toward -X, d_sec = +X)
            # Check: d_sec = +X. cross(+X, d_loop) outward.
            # Bottom-left (+z=12.75, y=0) -> outer left up -> chamfer -> top -> outer right down -> bottom-right -> inner right up -> inner ceiling -> inner left down -> close!
            # Wait: let's check direction on outer top (y=23.5): going +z -> -z gives d_loop = (0, 0, -1).
            # cross((1,0,0), (0,0,-1)) = (0, +1, 0) = +Y (OUTWARD)! Correct!
            # Check bottom left lip (y=0, z from 9.9 to 12.75): d_loop = (0, 0, +1).
            # cross((1,0,0), (0,0,+1)) = (0, -1, 0) = -Y (OUTWARD)! Correct!
            pts_yz = [
                (0.0, 9.9),
                (0.0, 12.75),
                (20.5, 12.75),
                (23.5, 9.75),
                (23.5, -9.75),
                (20.5, -12.75),
                (0.0, -12.75),
                (0.0, -9.9),
                (19.5, -9.9),
                (19.5, 9.9),
            ]
            s0 = [np.array([x0, y, z]) for y, z in pts_yz]
            s1 = [np.array([x1, y, z]) for y, z in pts_yz]
            slide_steel.add_lofted_loop(
                [s0, s1], closed_caps=(True, True),
                uv_fn=lambda x, y, z, s, i: slide_uv(x, y, z),
            )
        else:
            # Left bridge wall over ejection port: z in [5.5, 12.75] (lower wall z in [9.9, 12.75], top strip z in [5.5, 12.75])
            pts_yz = [
                (0.0, 9.9),
                (0.0, 12.75),
                (20.5, 12.75),
                (23.5, 9.75),
                (23.5, 5.5),
                (19.5, 5.5),
                (19.5, 9.9),
            ]
            s0 = [np.array([x0, y, z]) for y, z in pts_yz]
            s1 = [np.array([x1, y, z]) for y, z in pts_yz]
            slide_steel.add_lofted_loop(
                [s0, s1], closed_caps=(True, True),
                uv_fn=lambda x, y, z, s, i: slide_uv(x, y, z),
            )
            # Lower right rail skirt below ejection port (y in [0, 11.5], z in [-12.75, -9.9])
            pts_right = [
                (0.0, -12.75),
                (0.0, -9.9),
                (11.5, -9.9),
                (11.5, -12.75),
            ]
            r0 = [np.array([x0, y, z]) for y, z in pts_right]
            r1 = [np.array([x1, y, z]) for y, z in pts_right]
            slide_steel.add_lofted_loop(
                [r0, r1], closed_caps=(True, True),
                uv_fn=lambda x, y, z, s, i: slide_uv(x, y, z),
            )

    # Front nose bevel & face with barrel + recoil rod bores (x in [-102, -96])
    # Bullnose outer shell [-102, -97]
    nose_outer_0 = [
        (0.8, 11.9), (20.0, 11.9), (22.7, 9.1), (22.7, -9.1), (20.0, -11.9), (0.8, -11.9),
    ]
    nose_outer_1 = [
        (0.0, 12.75), (20.5, 12.75), (23.5, 9.75), (23.5, -9.75), (20.5, -12.75), (0.0, -12.75),
    ]
    # Add outer skin from -102 to -97
    for idx in range(6):
        jn = (idx + 1) % 6
        p00 = np.array([-102.0, nose_outer_0[idx][0], nose_outer_0[idx][1]])
        p10 = np.array([-97.0, nose_outer_1[idx][0], nose_outer_1[idx][1]])
        p11 = np.array([-97.0, nose_outer_1[jn][0], nose_outer_1[jn][1]])
        p01 = np.array([-102.0, nose_outer_0[jn][0], nose_outer_0[jn][1]])
        slide_steel.add_quad(
            p00, p10, p11, p01,
            slide_uv(*p00), slide_uv(*p10), slide_uv(*p11), slide_uv(*p01),
        )
    # Front plate (-X face at x=-102) with circular barrel hole (yc=14.5, r=7.7) and guide rod hole (yc=4.2, r=4.8)
    # Build annular plate around barrel hole & guide rod hole cleanly by dividing Y into upper (barrel) & lower (guide rod)
    def add_annular_front_face(x_front: float, x_back: float, yc: float, r_hole: float, box_ymin: float, box_ymax: float, z_half: float, segs: int = 24) -> None:
        # Outer boundary mapped by angle from (yc, 0) onto rectangle [box_ymin, box_ymax] x [-z_half, +z_half]
        for k in range(segs):
            a0 = 2.0 * math.pi * k / segs
            a1 = 2.0 * math.pi * (k + 1) / segs
            for a_idx, a in enumerate((a0, a1)):
                ca, sa = math.cos(a), math.sin(a)
                # Circle point
                iy = yc + r_hole * ca
                iz = -r_hole * sa
                # Ray cast to rectangle [box_ymin, box_ymax] x [-z_half, +z_half]
                t_y = ((box_ymax - yc) / ca) if ca > 1e-6 else (((box_ymin - yc) / ca) if ca < -1e-6 else 1e9)
                t_z = (z_half / abs(sa)) if abs(sa) > 1e-6 else 1e9
                t = min(t_y, t_z)
                oy = max(box_ymin, min(box_ymax, yc + t * ca))
                oz = max(-z_half, min(z_half, -t * sa))
                if a_idx == 0:
                    in0 = np.array([x_front, iy, iz])
                    out0 = np.array([x_front, oy, oz])
                    bin0 = np.array([x_back, iy, iz])
                else:
                    in1 = np.array([x_front, iy, iz])
                    out1 = np.array([x_front, oy, oz])
                    bin1 = np.array([x_back, iy, iz])
            # Front face normal -X: (out0, out1, in1, in0)
            slide_steel.add_quad(out0, out1, in1, in0, slide_uv(*out0), slide_uv(*out1), slide_uv(*in1), slide_uv(*in0))
            # Inner bore sleeve (normals inward toward bore axis)
            slide_steel.add_quad(in0, in1, bin1, bin0, slide_uv(*in0), slide_uv(*in1), slide_uv(*bin1), slide_uv(*bin0))

    add_annular_front_face(-102.0, -96.5, 14.5, 7.6, 8.8, 22.7, 11.9, segs=24)
    add_annular_front_face(-102.0, -96.5, 4.2, 4.7, 0.8, 8.8, 11.9, segs=20)
    # Bottom front lip closing y in [0, 0.8] at x in [-102, -97]
    slide_steel.add_box(-102.0, -97.0, 0.0, 0.8, -11.9, 11.9, uv_fn=lambda f, x, y, z: slide_uv(x, y, z))

    # Segment 1 main body: x in [-97.0, -32.0]
    add_inverted_u_section(-97.0, -32.0, left_only=False)

    # Segment 2: Open Ejection Port region: x in [-32.0, +6.0]
    add_inverted_u_section(-32.0, 6.0, left_only=True)

    # Segment 3: Rear slide ahead of serrations: x in [+6.0, +48.0]
    add_inverted_u_section(6.0, 48.0, left_only=False)

    # Segment 4: Rear slide with 7 machined vertical cocking serrations (x in [+48.0, +73.0])
    # Build inner cavity + top strip continuously, and build serrated outer walls for x in [48, 73]
    # Core spine (|z| <= 11.6, top & inner cavity) across [48, 73]
    pts_core = [
        (0.0, 9.9),
        (0.0, 11.75),
        (20.5, 11.75),
        (23.5, 9.75),
        (23.5, -9.75),
        (20.5, -11.75),
        (0.0, -11.75),
        (0.0, -9.9),
        (19.5, -9.9),
        (19.5, 9.9),
    ]
    slide_steel.add_lofted_loop(
        [[np.array([48.0, y, z]) for y, z in pts_core], [np.array([73.0, y, z]) for y, z in pts_core]],
        closed_caps=(True, True),
        uv_fn=lambda x, y, z, s, i: slide_uv(x, y, z),
    )
    # 7 machined vertical ridges (x in [48, 73], each pitch = 25 / 7 = 3.571mm; land = 1.9mm, groove = 1.67mm)
    # Also lower/upper border strips (y in [0, 2.2] and y in [20.0, 20.5]) stay full flush 12.75mm
    for zsign in (-1.0, 1.0):
        z_in = zsign * 11.75
        z_out = zsign * 12.75
        z_lo, z_hi = min(z_in, z_out), max(z_in, z_out)
        # Bottom and top border rails framing the serrations
        slide_steel.add_box(48.0, 73.0, 0.0, 2.2, z_lo, z_hi, uv_fn=lambda f, x, y, z: slide_uv(x, y, z))
        slide_steel.add_box(48.0, 73.0, 19.6, 20.5, z_lo, z_hi, uv_fn=lambda f, x, y, z: slide_uv(x, y, z))
        # 7 crisp vertical lands + recessed grooves
        n_serr = 7
        pitch = 25.0 / n_serr
        for k in range(n_serr):
            gx0 = 48.0 + k * pitch
            gx1 = gx0 + 1.55  # groove
            lx0 = gx1
            lx1 = gx0 + pitch  # raised land
            # Groove depth: 0.9mm deep (11.85mm)
            z_g_lo, z_g_hi = min(zsign * 11.7, zsign * 11.95), max(zsign * 11.7, zsign * 11.95)
            slide_steel.add_box(gx0, gx1, 2.2, 19.6, z_g_lo, z_g_hi, uv_fn=lambda f, x, y, z: slide_uv(x, y, z))
            slide_steel.add_box(lx0, lx1, 2.2, 19.6, z_lo, z_hi, uv_fn=lambda f, x, y, z: slide_uv(x, y, z))

    # Segment 5: Rear tail behind serrations (x in [+73.0, +84.0])
    add_inverted_u_section(73.0, 84.0, left_only=False)

    # Slide Backplate (x in [+82.8, +84.2])
    dark_steel.add_box(82.8, 84.3, 1.0, 22.8, -10.5, 10.5)

    # Extractor seated in milled slot on right wall behind ejection port (x in [+6, +27], z ~ -12.8)
    dark_steel.add_box(6.0, 26.5, 13.0, 17.6, -13.1, -11.8)
    # Extractor pin
    dark_steel.add_cylinder_z(24.0, 15.2, -13.15, -12.0, 0.9, segs=12)

    # --- Glock 3D Iron Sights ---
    # Front post sight (x in [-97.5, -88.5], y in [23.5, 27.6], z in [-1.8, +1.8])
    dark_steel.add_box(-97.5, -88.5, 23.4, 27.6, -1.75, 1.75)
    # White contrast dot on rear face of front sight (x = -88.45)
    sight_white.add_box(-88.6, -88.35, 25.0, 26.8, -0.95, 0.95)

    # Rear dovetail U-notch sight (x in [+68.0, +76.5], y in [23.5, 28.4])
    # Dovetail base
    dark_steel.add_box(68.0, 76.5, 23.4, 24.7, -9.2, 9.2)
    # Left and right rear sight towers framing 3.2mm center notch
    dark_steel.add_box(68.5, 76.0, 24.7, 28.4, 1.65, 8.2)
    dark_steel.add_box(68.5, 76.0, 24.7, 28.4, -8.2, -1.65)
    # White U-outline around rear notch on rear face (x = +76.05)
    sight_white.add_box(75.85, 76.15, 24.8, 27.9, 1.65, 2.55)
    sight_white.add_box(75.85, 76.15, 24.8, 27.9, -2.55, -1.65)
    sight_white.add_box(75.85, 76.15, 24.2, 25.1, -2.55, 2.55)

    return {
        "SlideSteel": slide_steel,
        "DarkSteelParts": dark_steel,
        "WhiteSightPaint": sight_white,
    }


def build_barrel_meshes() -> dict[str, MeshBuilder]:
    """Barrel + breech chamber hood + underlug camming block.
    Vertices are expressed RELATIVE to the breech pivot [+4.0, +14.5, 0] in mm!
    """
    px, py = 4.0, 14.5
    barrel_steel = MeshBuilder("BarrelDLC")
    bore_dark = MeshBuilder("BoreDark")

    # Cylindrical barrel tube: muzzle x_mm = -103.2 (rel -107.2) to chamber x_mm = -31.0 (rel -35.0)
    # Outer diameter 14.5mm (r = 7.25mm), inner bore 9.0mm (r = 4.5mm)
    # Add outer tube with slight crown bevel at muzzle
    barrel_steel.add_cylinder_x(-107.2, -106.4, 0.0, 0.0, 6.4, 7.25, segs=32, cap0=False, cap1=False)
    barrel_steel.add_cylinder_x(-106.4, -35.0, 0.0, 0.0, 7.25, 7.25, segs=32, cap0=False, cap1=False)
    # Muzzle face ring (r=4.5 to r=6.4, normal strictly -X outward)
    for k in range(32):
        a0 = 2.0 * math.pi * k / 32
        a1 = 2.0 * math.pi * (k + 1) / 32
        ro0 = np.array([-107.2, 6.4 * math.cos(a0), -6.4 * math.sin(a0)])
        ro1 = np.array([-107.2, 6.4 * math.cos(a1), -6.4 * math.sin(a1)])
        ri0 = np.array([-107.2, 4.5 * math.cos(a0), -4.5 * math.sin(a0)])
        ri1 = np.array([-107.2, 4.5 * math.cos(a1), -4.5 * math.sin(a1)])
        barrel_steel.add_quad(ro0, ro1, ri1, ri0)

    # Dark recessed inner 9mm bore (depth 39mm, single clean inward-facing cylinder + -X back cap)
    ring0, ring1, n_ring = [], [], []
    for k in range(24):
        ang = 2.0 * math.pi * k / 24
        ca, sa = math.cos(ang), math.sin(ang)
        ring0.append(np.array([-107.2, 4.5 * ca, -4.5 * sa]))
        ring1.append(np.array([-68.0, 4.5 * ca, -4.5 * sa]))
        n_ring.append(np.array([0.0, -ca, sa]))
    for k in range(24):
        kn = (k + 1) % 24
        bore_dark.add_quad(ring0[kn], ring1[kn], ring1[k], ring0[k], n0=n_ring[kn], n1=n_ring[kn], n2=n_ring[k], n3=n_ring[k])
    c_back = np.array([-68.0, 0.0, 0.0])
    for k in range(24):
        kn = (k + 1) % 24
        bore_dark.add_tri(c_back, ring1[k], ring1[kn])

    # Rectangular locking chamber / breech hood:
    # world x in [-31.5, +5.8] -> rel [-35.5, +1.8]
    # world y in [8.0, 23.3] -> rel [-6.5, +8.8]
    # world z in [-8.5, +8.5]
    add_rounded_rect_prism_x(
        barrel_steel,
        -35.5, 1.8,
        -6.5, 8.8,
        -8.6, 8.6,
        chamfer_top=1.5, chamfer_bot=0.8,
    )
    # Chamber rear breech face recess & feed ramp underlug (world x in [-29, +4], y in [1.5, 8.2])
    add_rounded_rect_prism_x(
        barrel_steel,
        -33.0, 0.0,
        1.5 - py, 8.2 - py,
        -4.8, 4.8,
        chamfer_top=0.4, chamfer_bot=0.8,
    )

    return {"BarrelDLC": barrel_steel, "BoreDark": bore_dark}


def build_recoil_meshes() -> dict[str, MeshBuilder]:
    """Guide rod + true 3D helical recoil spring along y_mm=4.2, z_mm=0."""
    dark_steel = MeshBuilder("DarkSteelParts")
    spring_steel = MeshBuilder("SatinSteelParts")

    yc, zc = 4.2, 0.0
    # Polymer/dark steel guide rod core (x in [-101.2, -24.5], R=2.3mm)
    dark_steel.add_cylinder_x(-101.2, -24.5, yc, zc, 2.3, segs=18)
    # Front flanged cap (x in [-101.5, -99.2], R=4.4mm)
    dark_steel.add_cylinder_x(-101.5, -99.2, yc, zc, 4.4, segs=22)
    # Rear spring collar & locking tip (x in [-26.5, -23.5], R=4.7mm)
    dark_steel.add_cylinder_x(-26.5, -23.5, yc, zc, 4.7, segs=22)

    # 18-coil 3D helical spring around guide rod
    spring_steel.add_helical_spring_x(
        -98.5, -27.0, yc, zc,
        coil_r=3.85, wire_r=0.88, turns=18.0,
        steps_per_turn=14, wire_segs=8,
    )
    return {"DarkSteelParts": dark_steel, "SatinSteelParts": spring_steel}


def build_striker_meshes() -> dict[str, MeshBuilder]:
    """Internal striker/firing pin assembly inside rear slide & frame (x_mm in [+8, +79])."""
    steel_satin = MeshBuilder("SatinSteelParts")
    poly_ctrl = MeshBuilder("PolymerControls")

    yc, zc = 14.5, 0.0
    # Striker tip + forward shaft (x in [+8.0, +28.0])
    steel_satin.add_cylinder_x(8.0, 12.0, yc, zc, 0.9, 1.8, segs=14)
    steel_satin.add_cylinder_x(12.0, 74.0, yc, zc, 2.0, segs=16)
    # Downward striker sear lug (x in [+22, +32], y in [4.5, 13.0])
    steel_satin.add_box(22.0, 31.5, 4.5, 13.0, -2.0, 2.0)

    # Helical striker spring (x in [+34, +68], 11 coils)
    steel_satin.add_helical_spring_x(
        34.0, 68.0, yc, zc,
        coil_r=2.8, wire_r=0.58, turns=11.0,
        steps_per_turn=12, wire_segs=7,
    )

    # Polymer spacer sleeve & spring cups
    poly_ctrl.add_cylinder_x(27.0, 34.0, yc, zc, 3.6, segs=16)
    poly_ctrl.add_cylinder_x(68.0, 75.5, yc, zc, 3.8, segs=16)

    # Rear trigger mechanism / ejector housing block inside grip top (x in [+54, +77], y in [-9, +3])
    poly_ctrl.add_box(54.0, 77.0, -9.5, 2.8, -5.8, 5.8)
    # Steel ejector spur projecting forward toward port
    steel_satin.add_box(36.0, 56.0, 1.8, 4.5, 3.2, 5.4)

    return {"SatinSteelParts": steel_satin, "PolymerControls": poly_ctrl}


def build_insert_meshes() -> dict[str, MeshBuilder]:
    """Full-length Glock 17 magazine (22 deg grip angle) + baseplate + top 9mm cartridge."""
    mag_poly = MeshBuilder("PolymerControls")
    steel_satin = MeshBuilder("SatinSteelParts")
    brass = MeshBuilder("BrassCasing")
    copper = MeshBuilder("CopperBullet")

    tan22 = math.tan(math.radians(22.0))

    # Magazine body fits cleanly inside magwell (x_f = 35.8 + (-y-13.5)*tan22, length ~31.6mm, width 20.6mm)
    # Spans y in [-101.2, -3.5]
    mag_secs: list[list[np.ndarray]] = []
    for y in np.linspace(-101.2, -4.5, 10):
        xf = 35.8 + (-y - 13.5) * tan22
        xb = xf + 31.6
        zw = 10.3
        # d_sec = +Y (going upward from -101.2 to -4.5)!
        # With d_sec = +Y, cross((0,+1,0), (dx, 0, dz)) = (+dz, 0, -dx).
        # At front (dx>0, dz<0 for -Z->+Z): need (+dz, 0, -dx) outward -> (-X, 0, ...) so dz < 0!
        # Let loop run CW in ZX: (xf, 0) -> (xf+1, -zw) -> (xb-1, -zw) -> (xb, 0) -> (xb-1, +zw) -> (xf+1, +zw)
        pts = [
            np.array([xf, y, -zw * 0.65]),
            np.array([xf + 2.2, y, -zw]),
            np.array([xb - 2.2, y, -zw]),
            np.array([xb, y, -zw * 0.65]),
            np.array([xb, y, zw * 0.65]),
            np.array([xb - 2.2, y, zw]),
            np.array([xf + 2.2, y, zw]),
            np.array([xf, y, zw * 0.65]),
        ]
        mag_secs.append(pts)
    mag_poly.add_lofted_loop(mag_secs, closed_caps=(True, True))

    # Polymer follower inside top of mag (y in [-7.0, -3.0])
    xf_top = 35.8 + (4.5 - 13.5) * tan22
    mag_poly.add_box(xf_top + 2.5, xf_top + 28.5, -7.0, -3.0, -7.8, 7.8)

    # Steel feed lips framing top of magazine (y in [-4.5, +1.5])
    for zsign in (-1.0, 1.0):
        z_lo, z_hi = min(zsign * 7.2, zsign * 10.1), max(zsign * 7.2, zsign * 10.1)
        steel_satin.add_box(xf_top + 6.0, xf_top + 30.5, -4.8, 1.6, z_lo, z_hi)

    # Flared Glock baseplate / floorplate protruding cleanly below magwell (y in [-110.6, -101.0])
    bp_secs: list[list[np.ndarray]] = []
    for y in (-110.6, -109.0, -102.2, -101.0):
        xf = 34.0 + (-y - 13.5) * tan22 - (1.8 if y < -102.0 else 0.4)
        xb = xf + 37.5
        zw = 13.8 if y < -102.0 else 12.6
        pts = [
            np.array([xf, y, -zw * 0.72]),
            np.array([xf + 2.8, y, -zw]),
            np.array([xb - 2.8, y, -zw]),
            np.array([xb, y, -zw * 0.72]),
            np.array([xb, y, zw * 0.72]),
            np.array([xb - 2.8, y, zw]),
            np.array([xf + 2.8, y, zw]),
            np.array([xf, y, zw * 0.72]),
        ]
        bp_secs.append(pts)
    mag_poly.add_lofted_loop(bp_secs, closed_caps=(True, True))

    # --- Top 9x19mm Cartridge nestled in feed lips ---
    # 9mm Parabellum: case length 19.15mm, rim dia 9.96mm, bullet dia 9.02mm, OAL 29.69mm
    # Angled slightly upward (-X, +Y) by ~7 degrees toward chamber
    ang = math.radians(7.0)
    ca, sa = math.cos(ang), math.sin(ang)
    cx0, cy0 = xf_top + 29.5, -0.5  # case base rear

    def rot_cart(dx: float, dy: float, dz: float) -> np.ndarray:
        # Local cartridge axis: dx goes forward (-X), dy up (+Y)
        return np.array([cx0 - dx * ca - dy * sa, cy0 + dx * sa + dy * ca, dz])

    # Build brass casing & copper ogive bullet by revolving profile along cartridge axis
    case_profile = [
        (0.0, 4.95),
        (1.0, 4.95),
        (1.2, 4.15),   # extractor groove
        (2.3, 4.15),
        (2.5, 4.95),
        (19.1, 4.82),
        (19.1, 4.50),
    ]
    segs = 22
    for prof, mb in ((case_profile, brass), ([(19.1, 4.51), (22.0, 4.42), (25.0, 3.85), (27.8, 2.55), (29.4, 0.95), (29.7, 0.0)], copper)):
        rings: list[list[np.ndarray]] = []
        for dx, r in prof:
            ring: list[np.ndarray] = []
            for k in range(segs):
                phi = 2.0 * math.pi * k / segs
                ring.append(rot_cart(dx, r * math.cos(phi), r * math.sin(phi)))
            rings.append(ring)
        # Note dx moves -X; check winding with section advancing -X:
        # d_sec = -X, ring phi: (0, cos, sin) -> d_loop = (0, -sin, cos).
        # cross((-1,0,0), (0,-sin,cos)) = (0, +cos, +sin) -> OUTWARD!
        mb.add_lofted_loop(rings, closed_caps=(True, True), smooth_indices=set(range(segs)))

    return {
        "PolymerControls": mag_poly,
        "SatinSteelParts": steel_satin,
        "BrassCasing": brass,
        "CopperBullet": copper,
    }


# ==============================================================================
# 3. GLTF 2.0 BINARY (.GLB) PACKER
# ==============================================================================

def pack_glb(
    nodes_spec: list[dict],
    materials_spec: list[dict],
    images_png: list[bytes],
    textures_spec: list[dict],
    out_path: Path,
    scale: float = SCALE,
    generator: str = "procedural-cad-glock17-gen4",
) -> None:
    """Pack meshes, nodes, materials, and embedded PNG textures into a strict glTF 2.0 GLB."""
    bin_buf = bytearray()
    buffer_views: list[dict] = []
    accessors: list[dict] = []
    meshes: list[dict] = []
    nodes: list[dict] = []

    def append_bytes(data: bytes, target: int | None = None) -> int:
        while len(bin_buf) % 4 != 0:
            bin_buf.append(0)
        offset = len(bin_buf)
        bin_buf.extend(data)
        bv: dict = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
        if target is not None:
            bv["target"] = target
        idx = len(buffer_views)
        buffer_views.append(bv)
        return idx

    # Pack PNG images first
    images: list[dict] = []
    for png in images_png:
        bv_idx = append_bytes(png)
        images.append({"bufferView": bv_idx, "mimeType": "image/png"})

    mat_name_to_idx = {m["name"]: i for i, m in enumerate(materials_spec)}

    # Build glTF nodes & meshes
    def add_node_recursive(spec: dict) -> int:
        primitives = []
        for mb in spec.get("meshes", []):
            if not mb.indices:
                continue
            pos_arr = np.asarray(mb.positions, dtype=np.float32) * scale
            nrm_arr = np.asarray(mb.normals, dtype=np.float32)
            uv_arr = np.asarray(mb.uvs, dtype=np.float32)
            idx_arr = np.asarray(mb.indices, dtype=np.uint32)

            pos_bv = append_bytes(pos_arr.tobytes(), 34962)
            nrm_bv = append_bytes(nrm_arr.tobytes(), 34962)
            uv_bv = append_bytes(uv_arr.tobytes(), 34962)
            idx_bv = append_bytes(idx_arr.tobytes(), 34963)

            pos_min = [float(v) for v in pos_arr.min(axis=0)]
            pos_max = [float(v) for v in pos_arr.max(axis=0)]

            pos_acc = len(accessors)
            accessors.append({
                "bufferView": pos_bv, "componentType": 5126,
                "count": len(pos_arr), "type": "VEC3",
                "min": pos_min, "max": pos_max,
            })
            nrm_acc = len(accessors)
            accessors.append({
                "bufferView": nrm_bv, "componentType": 5126,
                "count": len(nrm_arr), "type": "VEC3",
            })
            uv_acc = len(accessors)
            accessors.append({
                "bufferView": uv_bv, "componentType": 5126,
                "count": len(uv_arr), "type": "VEC2",
            })
            idx_acc = len(accessors)
            accessors.append({
                "bufferView": idx_bv, "componentType": 5125,
                "count": len(idx_arr), "type": "SCALAR",
            })

            primitives.append({
                "attributes": {"POSITION": pos_acc, "NORMAL": nrm_acc, "TEXCOORD_0": uv_acc},
                "indices": idx_acc,
                "material": mat_name_to_idx[mb.material_name],
                "mode": 4,
            })

        node: dict = {"name": spec["name"]}
        if "translation" in spec:
            node["translation"] = [float(v) * scale for v in spec["translation"]]
        if primitives:
            mesh_idx = len(meshes)
            meshes.append({"name": spec["name"], "primitives": primitives})
            node["mesh"] = mesh_idx

        child_indices = [add_node_recursive(c) for c in spec.get("children", [])]
        if child_indices:
            node["children"] = child_indices

        node_idx = len(nodes)
        nodes.append(node)
        return node_idx

    root_indices = [add_node_recursive(s) for s in nodes_spec]
    unpadded_bin_len = len(bin_buf)
    while len(bin_buf) % 4 != 0:
        bin_buf.append(0)

    gltf = {
        "asset": {"version": "2.0", "generator": generator},
        "scene": 0,
        "scenes": [{"nodes": root_indices}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": materials_spec,
        "textures": textures_spec,
        "images": images,
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 33071, "wrapT": 33071}],
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": unpadded_bin_len}],
    }

    json_bytes = json.dumps(gltf, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_buf)
    header = struct.pack("<III", 0x46546C67, 2, total_len)
    json_hdr = struct.pack("<II", len(json_bytes), 0x4E4F534A)
    bin_hdr = struct.pack("<II", len(bin_buf), 0x004E4942)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(json_hdr)
        f.write(json_bytes)
        f.write(bin_hdr)
        f.write(bin_buf)


def audit_meshes(all_mbs: list[MeshBuilder]) -> int:
    """Verify outward signed volume and vertex/face normal consistency across all builders."""
    for mb in all_mbs:
        pos = np.asarray(mb.positions, dtype=np.float64)
        nrm = np.asarray(mb.normals, dtype=np.float64)
        idx = np.asarray(mb.indices, dtype=np.int64).reshape(-1, 3)
        p0, p1, p2 = pos[idx[:, 0]], pos[idx[:, 1]], pos[idx[:, 2]]
        fn = np.cross(p1 - p0, p2 - p0)
        fn_unit = fn / np.maximum(np.linalg.norm(fn, axis=1, keepdims=True), 1e-12)
        vn_avg = (nrm[idx[:, 0]] + nrm[idx[:, 1]] + nrm[idx[:, 2]]) / 3.0
        mismatches = int(np.sum(np.einsum("ij,ij->i", fn_unit, vn_avg) <= 0.0))
        assert mismatches == 0, f"{mb.material_name} has {mismatches} normal/winding mismatches"
        if mb.material_name != "BoreDark":
            vol = float(np.sum(np.einsum("ij,ij->i", p0, np.cross(p1, p2))) / 6.0)
            assert vol > 0.0, f"{mb.material_name} has inverted signed volume ({vol:.2f})"
    return sum(len(mb.indices) // 3 for mb in all_mbs)


def main() -> None:
    print("Generating procedural PBR textures for Glock 17 Gen 4...")
    slide_alb, slide_nrm, slide_mr = make_slide_textures()
    grip_alb, grip_nrm, grip_mr = make_grip_textures()

    images_png = [slide_alb, slide_nrm, slide_mr, grip_alb, grip_nrm, grip_mr]
    textures_spec = [{"sampler": 0, "source": i} for i in range(6)]

    materials_spec = [
        {
            "name": "SlideSteel",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "metallicRoughnessTexture": {"index": 2},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 1, "scale": 0.9},
        },
        {
            "name": "PolymerFrameGrip",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 3},
                "metallicRoughnessTexture": {"index": 5},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 4, "scale": 1.25},
        },
        {
            "name": "PolymerControls",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.14, 0.15, 0.17, 1.0],
                "metallicFactor": 0.05,
                "roughnessFactor": 0.62,
            },
        },
        {
            "name": "DarkSteelParts",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.095, 0.10, 0.11, 1.0],
                "metallicFactor": 0.58,
                "roughnessFactor": 0.52,
            },
        },
        {
            "name": "SatinSteelParts",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.72, 0.75, 0.78, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.24,
            },
        },
        {
            "name": "BarrelDLC",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.20, 0.22, 0.25, 1.0],
                "metallicFactor": 0.88,
                "roughnessFactor": 0.26,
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

    print("Generating CAD meshes...")
    body_mats, trig_mats = build_body_meshes()
    upper_mats = build_upper_meshes()
    barrel_mats = build_barrel_meshes()
    recoil_mats = build_recoil_meshes()
    striker_mats = build_striker_meshes()
    insert_mats = build_insert_meshes()

    nodes_spec = [
        {
            "name": "body",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(body_mats.values()),
            "children": [
                {
                    "name": "trigger_pivot",
                    "translation": [1.5, -11.5, 0.0],
                    "meshes": list(trig_mats.values()),
                }
            ],
        },
        {
            "name": "upper",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(upper_mats.values()),
        },
        {
            "name": "barrel",
            "translation": [4.0, 14.5, 0.0],
            "meshes": list(barrel_mats.values()),
        },
        {
            "name": "recoil",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(recoil_mats.values()),
        },
        {
            "name": "striker",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(striker_mats.values()),
        },
        {
            "name": "insert",
            "translation": [0.0, 0.0, 0.0],
            "meshes": list(insert_mats.values()),
        },
    ]

    pack_glb(nodes_spec, materials_spec, images_png, textures_spec, OUT_GLB)
    size_kb = OUT_GLB.stat().st_size / 1024.0
    print(f"Wrote {OUT_GLB} ({size_kb:.1f} KB)")

    all_mbs = [
        *body_mats.values(), *trig_mats.values(), *upper_mats.values(),
        *barrel_mats.values(), *recoil_mats.values(), *striker_mats.values(), *insert_mats.values(),
    ]
    total_tris = audit_meshes(all_mbs)
    print(f"Total triangles: {total_tris} (winding audit passed)")


if __name__ == "__main__":
    main()
