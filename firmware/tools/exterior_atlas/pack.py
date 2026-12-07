#!/usr/bin/env python3
"""Repack a completed bake into the VAT2 exterior atlas.

    python -I firmware/tools/exterior_atlas/pack.py <PNG directory> [--pilot]
    python -I firmware/tools/exterior_atlas/pack.py --plan [--pilot]
    python -I firmware/tools/exterior_atlas/pack.py --verify <bin file> [--pilot]

The plan printed by --plan is the single contract between the browser capture
(firmware/tools/exterior_atlas/render.ts + serve.mjs) and this packer: frame
sets, stable PNG paths, age tables and the record layout documented in
firmware/main/exhibit_atlas.h. A pilot run (--pilot) packs a trimmed frame set
into <PNG directory>/atlas-pilot.bin and never touches the firmware outputs.

VAT2 layout: header <4sHHI> = b"VAT2", width, height, record count, then that
many 20-byte records <BBbhBBIIBBBBx> (model, kind, pitch, yaw, step, variant,
absolute offset, length, crop x, y, w, h) followed by baseline JPEG payloads
(quality 93, 4:2:0, optimize=True). A record with crop w = h = 0 stores a full
480x320 frame; otherwise its JPEG is crop_w x crop_h pixels taken from the
full frame at (crop_x, crop_y).
"""

import argparse
import hashlib
import io
import json
import os
import struct
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter

ROOT = Path(__file__).resolve().parents[3]
OUTPUT = ROOT / 'firmware/main/exterior_views.bin'
MANIFEST = ROOT / 'firmware/main/exterior_atlas_manifest.h'
MODELS = ('glock-17', 'desert-eagle', '1911', 'revolver')
PISTOLS = (0, 1, 2)
REVOLVER = 3
WIDTH, HEIGHT = 480, 320
SELECTOR_PITCH = 126
# The 0xFE0000 factory partition (16,646,144 bytes) less the roughly 1.24 MB of
# code, audio and tables that ship with the atlas, and at least 100 KB spare.
BYTE_BUDGET = 15_300_000
QUALITIES = (93, 92, 91, 90)
FIXED_QUALITY = 93  # VIEW and PICKER never step down.
HEADER = struct.Struct('<4sHHI')
ENTRY = struct.Struct('<BBbhBBIIBBBBx')
if ENTRY.size != 20:
    raise RuntimeError('The VAT2 record struct must be 20 bytes')

KIND_IDS = {'view': 0, 'picker': 1, 'shot': 2, 'last': 3, 'swap': 4,
            'slots': 5, 'slide': 6, 'sway': 7, 'spread': 8, 'xview': 9, 'dial': 10}

# Timing tables mirrored from firmware/main/exhibit_atlas.h. The generated
# manifest pins every scalar the firmware keeps as a #define.
SHOT_AGES = (0, 40, 80, 120, 160, 240, 320, 400, 500, 620, 760, 840)
SHOT_TICK_MS = 20  # every ATLAS_SHOT_AGE_MS age is a multiple of 20 ms; the bake simulates each tick
SHOT_END_MS = 880  # one tick past the last stored age
SHOT_FULL_STEPS = 5  # steps >= this become casing crops
SHOT_LAST_FIRST = 2
SWAP_AGES = (60, 120, 280, 560, 640, 760)
SLOTS_PHASES = (120, 260, 380, 500, 1740, 1820)
SLIDE_LEVELS = 3
SLIDE_LOCK_Q8 = 225
SWAY_Q8 = (-256, -128, 128, 256)
SPREAD_LEVELS = 3
# The revolver cylinder is six-fold symmetric (the probe frames of one and two
# chambers advanced differ from the hero by noise only), so one chamber of dial
# angles repeats around the drum: step k is k / DIAL_SUBSTEPS of a chamber.
DIAL_SUBSTEPS = 8
DIAL_QUALITIES = (93, 92, 91, 90, 88, 85)

ROW_POSES = ((0, -12), (0, 0), (0, 12))
FULL_POSES = tuple(sorted((p, y) for p in (-10, 0, 10) for y in (-12, 0, 12)))
VIEW_POSES = tuple((p, y) for p in (-10, -5, 0, 5, 10) for y in (-18, -12, -6, 0, 6, 12, 18))
XVIEW_POSES = tuple((p, y) for p in (-60, -30, 0, 30, 60) for y in range(-180, 180, 15 if p == 0 else 20)) \
    + ((90, 0), (-90, 0))

# Casing crop extraction for SHOT/SHOT_LAST steps >= SHOT_FULL_STEPS.
DIFF_THRESHOLD = 40  # |tail - base| > 40 on any 8-bit channel marks a casing pixel
CROP_MARGIN = 4
CROP_MAX = (200, 240)
# A solid blob survives a 5x5 open; scattered single pixels (recoil edges,
# faint smoke) do not. cx/cy are u8 in the record, so a box pushed past
# x=255 is shifted left to cx=255.
OPEN_KERNEL = 5
CROP_X_MAX = 255
SLIDE_REGION = (170, 40, 470, 280)  # in-browser and on-disk slide-region checks
# Dial crops cover every pixel a turned cylinder changes. The change is a moving
# highlight, well below DIFF_THRESHOLD, so the box uses its own threshold and
# the on-disk check bounds what may remain outside it.
DIAL_DIFF_THRESHOLD = 10
DIAL_OUTSIDE_MAX = 18
DIFF_MIN = 8  # same floor as render.ts: two frames differing less count as identical


def entry(kind, model, pitch, yaw, step=0, variant=0, probe=False):
    name = MODELS[model]
    if kind in ('view', 'picker'):
        path = f'{name}/p{pitch:+d}_y{yaw:+d}.png'
    elif kind == 'xview':
        path = f'{name}/x_p{pitch:+d}_y{yaw:+d}.png'
    elif kind == 'probe':
        path = f'{name}/probe_cyl{step}.png'
    else:
        path = f'{name}/{kind}_p{pitch:+d}_y{yaw:+d}_s{step}_v{variant}.png'
    reference = ((kind in ('view', 'picker') and (pitch, yaw) in ((0, 0), (SELECTOR_PITCH, 0)))
                 or (kind == 'xview' and (pitch, yaw) == (0, 0))
                 or (kind == 'shot' and step == 0 and (pitch, yaw) == (0, 0)))
    return {'model': model, 'modelId': name, 'kind': kind, 'kindId': KIND_IDS.get(kind),
            'pitch': pitch, 'yaw': yaw, 'step': step, 'variant': variant,
            'path': path, 'probe': probe, 'reference': reference}


def plan(pilot=False):
    catalog = json.loads((ROOT / 'shared/catalog.json').read_text(encoding='utf-8'))
    if tuple(model['id'] for model in catalog) != MODELS:
        raise ValueError('The catalog order differs from the atlas model index contract')
    entries = []

    def add(kind, models, poses, steps, variants=(0,)):
        for model in models:
            for pitch, yaw in poses:
                for step in steps:
                    for variant in variants:
                        entries.append(entry(kind, model, pitch, yaw, step, variant))

    if pilot:
        hero = ((0, 0),)
        # VIEW (0,0) doubles as the SHOT base frame and the probe hero.
        add('view', (0, REVOLVER), hero, (0,))
        add('xview', (0, REVOLVER), ((0, 0), (0, 30), (-30, 60), (90, 0)), (0,))
        add('spread', (0, REVOLVER), hero, range(1, SPREAD_LEVELS + 1))
        add('shot', (0, REVOLVER), hero, (0, 2, 5, 8, 10))
        add('last', (0,), hero, (2, 3, 6))
        add('swap', (0,), hero, (0, 2, 3), (0, 1))
        add('slots', (REVOLVER,), hero, (0, 1, 2, 4, 5))
        add('slide', (0,), hero, (1, 3))
        add('sway', (0,), hero, (0, 3))
        add('dial', (REVOLVER,), hero, range(1, DIAL_SUBSTEPS))
    else:
        add('view', range(len(MODELS)), VIEW_POSES, (0,))
        add('picker', range(len(MODELS)), ((SELECTOR_PITCH, 0),), (0,))
        add('shot', range(len(MODELS)), FULL_POSES, range(len(SHOT_AGES)))
        add('last', PISTOLS, ROW_POSES, range(SHOT_LAST_FIRST, len(SHOT_AGES)))
        # Variant 1 (slide locked back) covers the row poses; variant 0 needs
        # only the hero pose.
        add('swap', PISTOLS, ROW_POSES, range(len(SWAP_AGES)), (1,))
        add('swap', PISTOLS, ((0, 0),), range(len(SWAP_AGES)), (0,))
        add('slots', (REVOLVER,), ROW_POSES, range(len(SLOTS_PHASES)))
        add('slide', PISTOLS, ROW_POSES, range(1, SLIDE_LEVELS + 1))
        add('sway', PISTOLS, ((0, 0),), range(len(SWAY_Q8)))
        # Every interactive pose of the revolver, so a dial drag turns the
        # cylinder however the device is held.
        add('dial', (REVOLVER,), VIEW_POSES, range(1, DIAL_SUBSTEPS))
        add('spread', range(len(MODELS)), ROW_POSES, range(1, SPREAD_LEVELS + 1))
        add('xview', range(len(MODELS)), XVIEW_POSES, (0,))
    # Diagnostic frames; never packed. Cylinder advanced 1..3 steps from the
    # hero pose tells us whether the revolver cylinder is 6-fold symmetric.
    for n in (1, 2, 3):
        entries.append(entry('probe', REVOLVER, 0, 0, n, probe=True))
    entries.sort(key=lambda e: (99 if e['probe'] else e['kindId'], e['model'], e['pitch'],
                                e['yaw'], e['step'], e['variant']))
    return {
        'width': WIDTH, 'height': HEIGHT, 'models': MODELS,
        'selectorPitch': SELECTOR_PITCH, 'pilot': pilot, 'budget': BYTE_BUDGET,
        'tables': {
            'shotAges': list(SHOT_AGES), 'shotTickMs': SHOT_TICK_MS,
            'shotFullSteps': SHOT_FULL_STEPS, 'shotLastFirst': SHOT_LAST_FIRST,
            'swapAges': list(SWAP_AGES), 'slotsPhases': list(SLOTS_PHASES),
            'slideLevels': SLIDE_LEVELS, 'slideLockQ8': SLIDE_LOCK_Q8,
            'swayQ8': list(SWAY_Q8), 'spreadLevels': SPREAD_LEVELS,
            'dialSubsteps': DIAL_SUBSTEPS,
        },
        'entries': entries,
    }


def load(path):
    with Image.open(path, formats=['PNG']) as source:
        if source.size != (WIDTH, HEIGHT) or source.mode not in ('RGB', 'RGBA'):
            raise ValueError(f'Expected an RGB {WIDTH}x{HEIGHT} source at {path}')
        if source.mode == 'RGBA' and source.getchannel('A').getextrema() != (255, 255):
            raise ValueError(f'Incomplete stage background at {path}')
        return source.convert('RGB')


def jpeg_image(image, quality):
    frame = io.BytesIO()
    image.save(frame, 'JPEG', quality=quality, subsampling=2, progressive=False, optimize=True)
    return frame.getvalue()


def diff_mask(base, tail, threshold=DIFF_THRESHOLD):
    mask = None
    for band in ImageChops.difference(base, tail).split():
        thresholded = band.point(lambda v: 255 if v > threshold else 0)
        mask = thresholded if mask is None else ImageChops.lighter(mask, thresholded)
    return mask


def base_entry(entries, kind, model, pitch, yaw):
    want_step = SLIDE_LEVELS if kind == 'last' else 0
    want_kind = 'slide' if kind == 'last' else 'view'
    for candidate in entries:
        if (candidate['kind'], candidate['model'], candidate['pitch'], candidate['yaw'], candidate['step']) \
                == (want_kind, model, pitch, yaw, want_step):
            return candidate
    raise ValueError(f'Missing {want_kind} base frame for {kind} of {MODELS[model]} '
                     f'at p{pitch:+d} y{yaw:+d}')


def compute_crops(directory, entries):
    """Union casing box per (kind, model, pose) over steps >= SHOT_FULL_STEPS.

    The bbox comes from a morphologically opened union mask so only a solid
    blob (the casing) drives the box; scattered single pixels are ignored but
    still counted in outsidePixels against the raw union."""
    groups = {}
    for e in entries:
        if e['kind'] in ('shot', 'last') and e['step'] >= SHOT_FULL_STEPS:
            groups.setdefault((e['kind'], e['model'], e['pitch'], e['yaw']), []).append(e)
    crops, report = {}, []
    for (kind, model, pitch, yaw), tails in sorted(groups.items()):
        base = load(directory / base_entry(entries, kind, model, pitch, yaw)['path'])
        union = None
        for tail in sorted(tails, key=lambda t: t['step']):
            mask = diff_mask(base, load(directory / tail['path']))
            union = mask if union is None else ImageChops.lighter(union, mask)
        label = f'{kind} {MODELS[model]} p{pitch:+d} y{yaw:+d}'
        if union is None or union.getbbox() is None:
            # No pixel crosses the threshold: a 1x1 corner crop keeps the
            # record payload trivial.
            box = (0, 0, 1, 1)
            report.append({'kind': kind, 'model': MODELS[model], 'pitch': pitch, 'yaw': yaw,
                           'box': [0, 0, 1, 1], 'outsidePixels': 0, 'rawPixels': 0,
                           'solidOutside': 0, 'degenerate': True, 'cxShifted': False})
            print(f'{label}: no casing pixels over threshold, using a 1x1 crop',
                  file=sys.stderr, flush=True)
        else:
            opened = union.filter(ImageFilter.MinFilter(OPEN_KERNEL)) \
                          .filter(ImageFilter.MaxFilter(OPEN_KERNEL))
            raw_pixels = union.histogram()[255]
            bbox = opened.getbbox()
            if bbox is None:
                box = (0, 0, 1, 1)
                report.append({'kind': kind, 'model': MODELS[model], 'pitch': pitch, 'yaw': yaw,
                               'box': [0, 0, 1, 1], 'outsidePixels': raw_pixels,
                               'rawPixels': raw_pixels, 'solidOutside': 0,
                               'degenerate': 'scattered', 'cxShifted': False})
                print(f'{label}: {raw_pixels} scattered pixels, no solid blob, using a 1x1 crop',
                      file=sys.stderr, flush=True)
            else:
                x0, y0, x1, y1 = bbox
                box = None
                for margin in range(CROP_MARGIN, -1, -1):
                    candidate = (max(0, x0 - margin), max(0, y0 - margin),
                                 min(WIDTH, x1 + margin), min(HEIGHT, y1 + margin))
                    if candidate[2] - candidate[0] <= CROP_MAX[0] and candidate[3] - candidate[1] <= CROP_MAX[1]:
                        box = candidate
                        break
                if box is None:  # cap to CROP_MAX centred on the casing, never larger than the content
                    w = min(CROP_MAX[0], x1 - x0, WIDTH)
                    h = min(CROP_MAX[1], y1 - y0, HEIGHT)
                    bx0 = max(0, min((x0 + x1) // 2 - w // 2, WIDTH - w))
                    by0 = max(0, min((y0 + y1) // 2 - h // 2, HEIGHT - h))
                    box = (bx0, by0, bx0 + w, by0 + h)
                cx_shifted = False
                if box[0] > CROP_X_MAX:  # cx is a u8: pin the left edge at 255, keep the right edge
                    box = (CROP_X_MAX, box[1], box[2], box[3])
                    cx_shifted = True
                counted = union.copy()
                counted.paste(0, box)
                outside = counted.histogram()[255]
                solid_counted = opened.copy()
                solid_counted.paste(0, box)
                solid_outside = solid_counted.histogram()[255]
                report.append({'kind': kind, 'model': MODELS[model], 'pitch': pitch, 'yaw': yaw,
                               'box': [box[0], box[1], box[2] - box[0], box[3] - box[1]],
                               'outsidePixels': outside, 'rawPixels': raw_pixels,
                               'solidOutside': solid_outside,
                               'degenerate': False, 'cxShifted': cx_shifted})
                print(f'{label}: crop {box} raw={raw_pixels} outside={outside} '
                      f'solidOutside={solid_outside}' + (' cx-shifted' if cx_shifted else ''),
                      file=sys.stderr, flush=True)
        crops[(kind, model, pitch, yaw)] = box
    return crops, report


def compute_dial_crops(directory, entries):
    """Union box per dial pose over its angles, against the VIEW base.

    A turned cylinder only moves its highlights, well below DIFF_THRESHOLD, so
    the mask uses DIAL_DIFF_THRESHOLD and the box is taken as it is. Each
    angle must change the box visibly and leave no larger change outside it."""
    groups = {}
    for e in entries:
        if e['kind'] == 'dial':
            groups.setdefault((e['model'], e['pitch'], e['yaw']), []).append(e)
    crops, report = {}, []
    for (model, pitch, yaw), tails in sorted(groups.items()):
        base = load(directory / base_entry(entries, 'dial', model, pitch, yaw)['path'])
        union = None
        differences = []
        for tail in sorted(tails, key=lambda t: t['step']):
            image = load(directory / tail['path'])
            mask = diff_mask(base, image, DIAL_DIFF_THRESHOLD)
            union = mask if union is None else ImageChops.lighter(union, mask)
            differences.append((tail, max_diff(base, image)))
        label = f'dial {MODELS[model]} p{pitch:+d} y{yaw:+d}'
        bbox = union.getbbox() if union is not None else None
        if bbox is None:
            raise ValueError(f'{label}: no pixel of the turned cylinder differs from the view base')
        x0, y0, x1, y1 = bbox
        box = (max(0, x0 - CROP_MARGIN), max(0, y0 - CROP_MARGIN),
               min(WIDTH, x1 + CROP_MARGIN), min(HEIGHT, y1 + CROP_MARGIN))
        if box[2] - box[0] > CROP_MAX[0] or box[3] - box[1] > CROP_MAX[1]:
            raise ValueError(f'{label}: the dial box {box} is larger than {CROP_MAX}')
        cx_shifted = False
        if box[0] > CROP_X_MAX:  # cx is a u8: pin the left edge at 255, keep the right edge
            box = (CROP_X_MAX, box[1], box[2], box[3])
            cx_shifted = True
        counted = union.copy()
        counted.paste(0, box)
        outside_max = 0
        inside_max = 0
        for tail, _ in differences:
            bands = ImageChops.difference(base, load(directory / tail['path'])).split()
            inside = max(band.crop(box).getextrema()[1] for band in bands)
            outside = 0
            for band in bands:
                rest = band.copy()
                rest.paste(0, box)
                outside = max(outside, rest.getextrema()[1])
            if inside <= DIFF_MIN:
                raise ValueError(f'{tail["path"]} does not visibly differ from the view base ({inside})')
            inside_max = max(inside_max, inside)
            outside_max = max(outside_max, outside)
        report.append({'kind': 'dial', 'model': MODELS[model], 'pitch': pitch, 'yaw': yaw,
                       'box': [box[0], box[1], box[2] - box[0], box[3] - box[1]],
                       'rawPixels': union.histogram()[255], 'outsidePixels': counted.histogram()[255],
                       'insideMax': inside_max, 'outsideMax': outside_max,
                       'cxShifted': cx_shifted})
        print(f'{label}: crop {box} raw={union.histogram()[255]} outside={counted.histogram()[255]} '
              f'insideMax={inside_max} outsideMax={outside_max}' + (' cx-shifted' if cx_shifted else ''),
              file=sys.stderr, flush=True)
        crops[('dial', model, pitch, yaw)] = box
    return crops, report


def encode_once(directory, entries, crops, fixed, quality_map, default_quality, candidate, cache=None):
    """quality_map overrides the default per kind; VIEW/PICKER stay at FIXED_QUALITY."""
    with candidate.open('w+b') as pack:
        pack.write(HEADER.pack(b'VAT2', WIDTH, HEIGHT, len(entries)))
        pack.seek(HEADER.size + len(entries) * ENTRY.size)
        table = bytearray()
        sizes = {}
        for e in entries:
            crop = None
            if e['kind'] == 'dial' or (e['kind'] in ('shot', 'last') and e['step'] >= SHOT_FULL_STEPS):
                crop = crops[(e['kind'], e['model'], e['pitch'], e['yaw'])]
            quality = FIXED_QUALITY if e['kind'] in ('view', 'picker') \
                else quality_map.get(e['kind'], default_quality)
            data = None
            if e['path'] in fixed:
                data = fixed[e['path']]
            elif cache is not None:
                data = cache.get((e['path'], crop, quality))
            if data is None:
                image = load(directory / e['path'])
                data = jpeg_image(image.crop(crop) if crop else image, quality)
                if cache is not None:
                    cache[(e['path'], crop, quality)] = data
            if crop:
                cx, cy, cw, ch = crop[0], crop[1], crop[2] - crop[0], crop[3] - crop[1]
            else:
                cx = cy = cw = ch = 0
            table.extend(ENTRY.pack(e['model'], e['kindId'], e['pitch'], e['yaw'], e['step'],
                                    e['variant'], pack.tell(), len(data), cx, cy, cw, ch))
            pack.write(data)
            sizes.setdefault(e['kind'], []).append(len(data))
        size = pack.tell()
        pack.seek(HEADER.size)
        pack.write(table)
    return size, sizes


def is_baseline_jpeg(payload):
    i = 2
    while i + 4 <= len(payload):
        if payload[i] != 0xFF:
            return False
        marker = payload[i + 1]
        if marker in (0x01, 0xD8) or 0xD0 <= marker <= 0xD7:
            i += 2
            continue
        if marker == 0xD9:
            return True
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
            return marker == 0xC0  # SOF0 = baseline sequential
        length = int.from_bytes(payload[i + 2:i + 4], 'big')
        if length < 2:
            return False
        i += 2 + length
    return False


def verify_bin(path, planned):
    data = path.read_bytes()
    magic, width, height, count = HEADER.unpack_from(data)
    if magic != b'VAT2' or width != WIDTH or height != HEIGHT:
        raise ValueError(f'Unexpected VAT2 header in {path}')
    expected = [e for e in planned['entries'] if not e['probe']]
    if count != len(expected):
        raise ValueError(f'Header count {count} != planned {len(expected)}')
    table_end = HEADER.size + count * ENTRY.size
    seen, offsets = set(), []
    per_kind, per_model = {}, {}
    crop_records = 0
    for i in range(count):
        model, kind, pitch, yaw, step, variant, offset, length, cx, cy, cw, ch = \
            ENTRY.unpack_from(data, HEADER.size + i * ENTRY.size)
        e = expected[i]
        if (model, kind, pitch, yaw, step, variant) != \
                (e['model'], e['kindId'], e['pitch'], e['yaw'], e['step'], e['variant']):
            raise ValueError(f'Record {i} does not match the plan: '
                             f'{(model, kind, pitch, yaw, step, variant)} vs '
                             f'{(e["model"], e["kindId"], e["pitch"], e["yaw"], e["step"], e["variant"])}')
        key = (model, kind, pitch, yaw, step, variant)
        if key in seen:
            raise ValueError(f'Duplicate record {key}')
        seen.add(key)
        if offset < table_end or offset + length > len(data) or length <= 0:
            raise ValueError(f'Record {i} payload is outside the file')
        payload = data[offset:offset + length]
        if not is_baseline_jpeg(payload):
            raise ValueError(f'Record {i} payload is not baseline JPEG')
        full = cw == 0 and ch == 0
        is_tail = e['kind'] in ('shot', 'last') and e['step'] >= SHOT_FULL_STEPS
        if full == (is_tail or e['kind'] == 'dial'):
            raise ValueError(f'Record {i} crop flag does not match its kind and step')
        if not full:
            if not (0 <= cx <= 255 and 0 <= cy <= 255):
                raise ValueError(f'Record {i} crop origin {cx},{cy} exceeds the u8 record fields')
            if not (cw > 0 and ch > 0 and cx + cw <= WIDTH and cy + ch <= HEIGHT):
                raise ValueError(f'Record {i} crop box is out of bounds')
            crop_records += 1
        with Image.open(io.BytesIO(payload)) as image:
            image.load()
            if image.size != ((cw, ch) if not full else (WIDTH, HEIGHT)):
                raise ValueError(f'Record {i} payload is {image.size}, expected '
                                 f'{(cw, ch) if not full else (WIDTH, HEIGHT)}')
        per_kind[e['kind']] = per_kind.get(e['kind'], 0) + 1
        per_model[e['modelId']] = per_model.get(e['modelId'], 0) + 1
        offsets.append((offset, length))
    position = table_end
    for offset, length in sorted(offsets):
        if offset != position:
            raise ValueError('Payloads are not contiguous')
        position += length
    if position != len(data):
        raise ValueError('Trailing bytes after the last payload')
    return {'records': count, 'bytes': len(data), 'payloadsDecoded': count,
            'baseline': True, 'cropRecords': crop_records, 'fullRecords': count - crop_records,
            'perKind': per_kind, 'perModel': per_model}


def max_diff(a, b):
    return max(band.getextrema()[1] for band in ImageChops.difference(a, b).split())


def sanity_checks(directory, entries):
    """The first SHOT frame must differ from its base; the last SPREAD step must
    not be a fully exploded XVIEW frame; SWAP v1 must start with the slide
    locked back and SLIDE level 3 must show the drawn slide."""
    by_key = {(e['kind'], e['model'], e['pitch'], e['yaw'], e['step'], e['variant']): e for e in entries}
    checks = []

    def region_diff(entry, base, what):
        a = load(directory / entry['path'])
        b = load(directory / base['path'])
        x0, y0, x1, y1 = SLIDE_REGION
        bands = ImageChops.difference(a.crop((x0, y0, x1, y1)), b.crop((x0, y0, x1, y1))).split()
        diff = max(band.getextrema()[1] for band in bands)
        checks.append({'check': what, 'model': entry['modelId'], 'pitch': entry['pitch'],
                       'yaw': entry['yaw'], 'maxDiff': diff, 'ok': diff > 8})

    for e in entries:
        if e['kind'] == 'shot' and e['step'] == 0:
            base = by_key.get(('view', e['model'], e['pitch'], e['yaw'], 0, 0))
            if base:
                diff = max_diff(load(directory / e['path']), load(directory / base['path']))
                checks.append({'check': 'shot-step0-vs-view', 'model': e['modelId'],
                               'pitch': e['pitch'], 'yaw': e['yaw'], 'maxDiff': diff, 'ok': diff > 8})
        if e['kind'] == 'spread' and e['step'] == SPREAD_LEVELS and (e['pitch'], e['yaw']) == (0, 0):
            base = by_key.get(('xview', e['model'], 0, 0, 0, 0))
            if base:
                diff = max_diff(load(directory / e['path']), load(directory / base['path']))
                checks.append({'check': 'spread-last-vs-xview', 'model': e['modelId'],
                               'pitch': e['pitch'], 'yaw': e['yaw'], 'maxDiff': diff, 'ok': diff > 8})
        if e['kind'] == 'swap' and e['variant'] == 1 and e['step'] == 0:
            base = by_key.get(('view', e['model'], e['pitch'], e['yaw'], 0, 0))
            if base:
                region_diff(e, base, 'swap-v1-step0-slide-region')
        if e['kind'] == 'slide' and e['step'] == SLIDE_LEVELS:
            base = by_key.get(('view', e['model'], e['pitch'], e['yaw'], 0, 0))
            if base:
                region_diff(e, base, 'slide-level3-slide-region')
    failed = [c for c in checks if not c['ok']]
    if failed:
        raise ValueError(f'Sanity checks failed: {failed}')
    return checks


def probe_report(directory, planned):
    hero_path = directory / f'{MODELS[REVOLVER]}/p+0_y+0.png'
    if not hero_path.is_file():
        return {'error': 'the revolver hero frame is not part of this run'}
    hero = load(hero_path)
    probes = []
    for n in (1, 2, 3):
        path = directory / f'{MODELS[REVOLVER]}/probe_cyl{n}.png'
        if not path.is_file():
            probes.append({'cylinderSteps': n, 'error': 'missing'})
            continue
        diff = max_diff(hero, load(path))
        mask = diff_mask(hero, load(path))
        probes.append({'cylinderSteps': n, 'maxDiff': diff,
                       'pixelsOverThreshold': mask.histogram()[255]})
    return {'base': f'{MODELS[REVOLVER]}/p+0_y+0.png', 'probes': probes}


def publish(directory, pilot=False):
    planned = plan(pilot)
    entries = [e for e in planned['entries'] if not e['probe']]
    missing = [e['path'] for e in entries if not (directory / e['path']).is_file()]
    if missing:
        raise ValueError(f'{len(missing)} frame(s) missing from {directory}, e.g. {missing[0]}')
    crops, crop_report = compute_crops(directory, entries)
    spilled = [c for c in crop_report if c.get('solidOutside', 0) > 0]
    if spilled:
        raise ValueError(f'Solid casing pixels fall outside the crop box: {spilled}')
    dial_crops, dial_report = compute_dial_crops(directory, entries)
    crops.update(dial_crops)
    leaked = [c for c in dial_report if c['outsideMax'] > DIAL_OUTSIDE_MAX]
    if leaked:
        raise ValueError(f'Turned-cylinder pixels change outside the dial box: {leaked}')
    fixed = {}
    for e in entries:
        if e['kind'] in ('view', 'picker') and e['path'] not in fixed:
            fixed[e['path']] = jpeg_image(load(directory / e['path']), FIXED_QUALITY)
    trials = []
    sizes = None
    selected = None
    xview_selected = None
    dial_selected = None
    with tempfile.TemporaryDirectory(dir=OUTPUT.parent, prefix='.exterior-atlas-') as temporary:
        candidate = Path(temporary) / 'candidate.bin'
        best = Path(temporary) / 'best.bin'
        cache = {}
        # Quality chains: only the exploded orbit and the dial crops step down,
        # everything else stays at 93. A dial frame is a small crop, so its
        # quality gives way before the orbit's.
        for xview_quality in QUALITIES:
            for dial_quality in DIAL_QUALITIES:
                size, sizes = encode_once(directory, entries, crops, fixed,
                                          {'xview': xview_quality, 'dial': dial_quality},
                                          FIXED_QUALITY, candidate, cache)
                trials.append({'chain': 'xview', 'quality': FIXED_QUALITY,
                               'xviewQuality': xview_quality, 'dialQuality': dial_quality, 'bytes': size})
                print(f'JPEG quality 93 with xview {xview_quality} and dial {dial_quality}: {size:,} bytes',
                      file=sys.stderr, flush=True)
                if size <= BYTE_BUDGET:
                    os.replace(candidate, best)
                    selected = FIXED_QUALITY
                    xview_selected = xview_quality
                    dial_selected = dial_quality
                    break
            if selected is not None:
                break
        if selected is None:
            # Global chain as a last resort: every non-fixed kind steps down together.
            cache = {}
            for quality in QUALITIES:
                size, sizes = encode_once(directory, entries, crops, fixed, {}, quality,
                                          candidate, cache)
                trials.append({'chain': 'global', 'quality': quality,
                               'xviewQuality': quality, 'dialQuality': quality, 'bytes': size})
                print(f'JPEG quality {quality} (all non-fixed kinds): {size:,} bytes',
                      file=sys.stderr, flush=True)
                if size <= BYTE_BUDGET:
                    os.replace(candidate, best)
                    selected = quality
                    xview_selected = quality
                    dial_selected = quality
                    break
        if selected is None:
            raise ValueError(f'The atlas exceeds the {BYTE_BUDGET:,}-byte budget even at '
                             f'quality {QUALITIES[-1]}')
        with best.open('rb') as stream:
            digest = hashlib.file_digest(stream, 'sha256').hexdigest()
        output = directory / 'atlas-pilot.bin' if pilot else OUTPUT
        os.replace(best, output)
    per_kind = {}
    for kind, values in sizes.items():
        per_kind[kind] = {'count': len(values), 'total': sum(values),
                          'average': round(sum(values) / len(values), 1),
                          'min': min(values), 'max': max(values)}
    kind_counts = {kind: sum(1 for e in entries if e['kind'] == kind) for kind in KIND_IDS}
    result = {
        'count': len(entries),
        'bytes': next(t['bytes'] for t in trials
                      if t['quality'] == selected and t['xviewQuality'] == xview_selected
                      and t['dialQuality'] == dial_selected),
        'quality': selected, 'xviewQuality': xview_selected, 'dialQuality': dial_selected,
        'trials': trials,
        'subsampling': '4:2:0', 'baseline': True,
        'sha256': digest, 'output': str(output), 'pngDirectory': str(directory), 'pilot': pilot,
        'perKind': per_kind, 'kindCounts': kind_counts, 'crops': crop_report, 'dialCrops': dial_report,
        'probes': probe_report(directory, planned), 'checks': sanity_checks(directory, entries),
    }
    result['verification'] = verify_bin(output, planned)
    if not pilot:
        write_manifest(result, kind_counts)
        result['manifest'] = str(MANIFEST)
    return result


def write_manifest(result, kind_counts):
    names = {kind: kind.upper().replace('LAST', 'SHOT_LAST') if kind == 'last' else kind.upper()
             for kind in KIND_IDS}
    lines = [
        '// Generated by firmware/tools/exterior_atlas/pack.py; do not edit.',
        f'// Atlas: {result["count"]} records, {result["bytes"]:,} bytes at JPEG quality '
        f'{result["quality"]} (xview {result["xviewQuality"]}, dial {result["dialQuality"]}), '
        f'4:2:0, baseline. Source run: {result["pngDirectory"]}.',
        '#pragma once',
        '',
        '#include "exhibit_atlas.h"',
        '',
        f'#define ATLAS_PACK_RECORDS {result["count"]}',
        f'#define ATLAS_PACK_BYTES {result["bytes"]}',
        f'#define ATLAS_PACK_QUALITY {result["quality"]}',
        f'#define ATLAS_XVIEW_QUALITY {result["xviewQuality"]}',
        f'#define ATLAS_DIAL_QUALITY {result["dialQuality"]}',
        f'#define ATLAS_CROP_RECORDS {result["verification"]["cropRecords"]}',
    ]
    for kind in KIND_IDS:
        lines.append(f'#define ATLAS_{names[kind]}_RECORDS {kind_counts[kind]}')
    lines += [
        '',
        '/* Compile-time checks that the tables this bake used still match exhibit_atlas.h. */',
        f'_Static_assert(ATLAS_PACK_RECORDS == {" + ".join("ATLAS_" + names[k] + "_RECORDS" for k in KIND_IDS)},',
        '               "per-kind record counts must sum to the record count");',
        f'_Static_assert(ATLAS_KIND_COUNT == {len(KIND_IDS)}, "the bake plans exactly {len(KIND_IDS)} kinds");',
        '_Static_assert(ATLAS_VIEW == 0 && ATLAS_PICKER == 1 && ATLAS_SHOT == 2 && ATLAS_SHOT_LAST == 3',
        '               && ATLAS_SWAP == 4 && ATLAS_SLOTS == 5 && ATLAS_SLIDE == 6 && ATLAS_SWAY == 7',
        '               && ATLAS_SPREAD == 8 && ATLAS_XVIEW == 9 && ATLAS_DIAL == 10,',
        '               "kind ids must match the bake order");',
        '_Static_assert(ATLAS_RECORD_BYTES == 20, "the bake emits 20-byte VAT2 records");',
        f'_Static_assert(ATLAS_PICKER_PITCH == {SELECTOR_PITCH}, "picker pitch must match the bake");',
        f'_Static_assert(ATLAS_SHOT_STEPS == {len(SHOT_AGES)} && ATLAS_SHOT_FULL_STEPS == {SHOT_FULL_STEPS}',
        f'               && ATLAS_SHOT_END_MS == {SHOT_END_MS}, "shot table must match the bake");',
        f'_Static_assert(ATLAS_SHOT_LAST_STEPS == {len(SHOT_AGES) - SHOT_LAST_FIRST}'
        f' && ATLAS_SHOT_LAST_FIRST == {SHOT_LAST_FIRST}, "shot-last table must match the bake");',
        f'_Static_assert(ATLAS_SWAP_STEPS == {len(SWAP_AGES)}, "swap table must match the bake");',
        f'_Static_assert(ATLAS_SLOTS_STEPS == {len(SLOTS_PHASES)}, "slots table must match the bake");',
        f'_Static_assert(ATLAS_SLIDE_LEVELS == {SLIDE_LEVELS} && ATLAS_SLIDE_LOCK_Q8 == {SLIDE_LOCK_Q8},',
        '               "slide table must match the bake");',
        f'_Static_assert(ATLAS_SWAY_STEPS == {len(SWAY_Q8)}, "sway table must match the bake");',
        f'_Static_assert(ATLAS_SPREAD_LEVELS == {SPREAD_LEVELS}, "spread table must match the bake");',
        f'_Static_assert(ATLAS_DIAL_STEPS == {DIAL_SUBSTEPS}, "dial table must match the bake");',
        '',
    ]
    MANIFEST.write_text('\n'.join(lines), encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--plan', action='store_true', help='print the canonical browser capture list')
    parser.add_argument('--pilot', action='store_true', help='use the trimmed pilot plan; pack to '
                        '<directory>/atlas-pilot.bin without touching the firmware outputs')
    parser.add_argument('--verify', type=Path, help='decode and check an existing VAT2 file')
    parser.add_argument('directory', nargs='?', type=Path, help='directory containing the model PNG folders')
    args = parser.parse_args()
    if args.plan:
        print(json.dumps(plan(args.pilot), separators=(',', ':')))
    elif args.verify:
        print(json.dumps(verify_bin(args.verify.resolve(), plan(args.pilot)), separators=(',', ':')))
    elif args.directory:
        print(json.dumps(publish(args.directory.resolve(), args.pilot), separators=(',', ':')))
    else:
        parser.error('provide a PNG directory, --plan, or --verify')


if __name__ == '__main__':
    main()
