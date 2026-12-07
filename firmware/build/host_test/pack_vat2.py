#!/usr/bin/env python3
"""Build a small synthetic VAT2 atlas for the renderer host test.
Usage: python -I pack_vat2.py <output.bin>
No third-party modules: the payloads are hand-crafted baseline-JPEG headers
whose only job is to carry SOF dimensions and a distinct seed.

The record plan mirrors the pilot bake: SHOT at the nine full poses with
degenerate 1x1 crops where no casing flies, SHOT_LAST for the pistols at the
row poses, SWAP variant 1 everywhere and variant 0 at the hero pose, SWAY at
the hero pose, one large crop to size the crop buffers."""

import struct
import sys
from pathlib import Path

W, H = 480, 320
MODELS = 4  # 0..2 magazine, 3 revolver
PICKER_PITCH = 126
SHOT_STEPS, SHOT_FULL = 12, 5
LAST_FIRST, LAST_STEPS = 2, 10
SWAP_STEPS, SLOTS_STEPS = 6, 6
SLIDE_LEVELS, SWAY_STEPS, SPREAD_LEVELS = 3, 4, 3
DIAL_STEPS = 8

KIND_VIEW, KIND_PICKER, KIND_SHOT, KIND_LAST = 0, 1, 2, 3
KIND_SWAP, KIND_SLOTS, KIND_SLIDE, KIND_SWAY, KIND_SPREAD, KIND_XVIEW = 4, 5, 6, 7, 8, 9
KIND_DIAL = 10

ROW_POSES = [(0, -12), (0, 0), (0, 12)]
FULL_POSES = [(p, y) for p in (-10, 0, 10) for y in (-12, 0, 12)]
DEGEN = (240, 130, 1, 1)   # x/y stay above 128 like the real bake
DIAL_BOX = (232, 58, 71, 69)   # the real bake's hero box: the turned cylinder


def segment(marker, payload):
    return bytes((0xFF, marker)) + struct.pack('>H', len(payload) + 2) + payload


def fake_jpeg(width, height, tag):
    dqt = segment(0xDB, bytes(1 + 64))
    sof = segment(0xC0, bytes([8]) + struct.pack('>HH', height, width) +
                  bytes([3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1]))
    return b'\xff\xd8' + dqt + sof + tag + b'\xff\xd9'


def plan():
    entries = []  # (model, kind, pitch, yaw, step, variant, crop)

    def add(model, kind, pitch, yaw, step=0, variant=0, crop=None):
        entries.append((model, kind, pitch, yaw, step, variant, crop))

    for m in range(MODELS):
        magazine = m != 3
        add(m, KIND_PICKER, PICKER_PITCH, 0)
        for pitch, yaw in FULL_POSES:
            add(m, KIND_VIEW, pitch, yaw)
            add(m, KIND_XVIEW, pitch, yaw)
        for pitch, yaw in ROW_POSES:
            for step in range(1, SPREAD_LEVELS + 1):
                add(m, KIND_SPREAD, pitch, yaw, step)
        for pitch, yaw in FULL_POSES:
            for step in range(SHOT_FULL):
                add(m, KIND_SHOT, pitch, yaw, step)
            if magazine:
                for step in range(SHOT_FULL, SHOT_STEPS):
                    # Large box for one step, degenerate 1x1 for faded tail steps.
                    if m == 0 and step == SHOT_STEPS - 1:
                        crop = (90, 150, 160, 120)
                    elif m == 1 and step == SHOT_STEPS - 1:
                        crop = DEGEN
                    else:
                        crop = (200, 128, 96, 64)
                    add(m, KIND_SHOT, pitch, yaw, step, crop=crop)
        if magazine:
            for pitch, yaw in ROW_POSES:
                for step in range(LAST_FIRST, LAST_FIRST + 2):
                    add(m, KIND_LAST, pitch, yaw, step)
                for step in range(SHOT_FULL - 1, SHOT_STEPS):   # crops are steps 4..11
                    crop = DEGEN if (m == 2 and step >= SHOT_STEPS - 2) else (200, 128, 96, 64)
                    add(m, KIND_LAST, pitch, yaw, step, crop=crop)
                for step in range(SWAP_STEPS):
                    add(m, KIND_SWAP, pitch, yaw, step, variant=1)
                for step in range(1, SLIDE_LEVELS + 1):
                    add(m, KIND_SLIDE, pitch, yaw, step)
            for step in range(SWAP_STEPS):
                add(m, KIND_SWAP, 0, 0, step, variant=0)
            for step in range(SWAY_STEPS):
                add(m, KIND_SWAY, 0, 0, step)
        else:
            for pitch, yaw in ROW_POSES:
                for step in range(SLOTS_STEPS):
                    add(m, KIND_SLOTS, pitch, yaw, step)
            # The revolver ejects no brass: degenerate 1x1 casing crops.
            for pitch, yaw in FULL_POSES:
                for step in range(SHOT_FULL, SHOT_STEPS):
                    add(m, KIND_SHOT, pitch, yaw, step, crop=DEGEN)
            # One chamber of turned-cylinder crops over every assembled pose.
            for pitch, yaw in FULL_POSES:
                for step in range(1, DIAL_STEPS):
                    add(m, KIND_DIAL, pitch, yaw, step, crop=DIAL_BOX)
    return entries


def build():
    entries = plan()
    header = struct.pack('<4sHHI', b'VAT2', W, H, len(entries))
    offset = len(header) + 20 * len(entries)
    body = bytearray()
    table = bytearray()
    for (model, kind, pitch, yaw, step, variant, crop) in entries:
        cw, ch = (crop[2], crop[3]) if crop else (0, 0)
        cx, cy = (crop[0], crop[1]) if crop else (0, 0)
        tag = 'm{}k{}p{:+04d}y{:+05d}s{:02d}v{}'.format(model, kind, pitch, yaw, step, variant).encode()
        data = fake_jpeg(cw or W, ch or H, tag)
        table += struct.pack('<BbbhBBIIBBBBx',
                             model, kind, pitch, yaw, step, variant,
                             offset, len(data), cx, cy, cw, ch)
        body += data
        offset += len(data)
    return header + bytes(table) + bytes(body)


if __name__ == '__main__':
    out = Path(sys.argv[1] if len(sys.argv) > 1 else 'vat2.bin')
    data = build()
    out.write_bytes(data)
    entries = plan()
    print('wrote {} records, {} bytes -> {}'.format(len(entries), len(data), out))
