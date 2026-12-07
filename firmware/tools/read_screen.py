"""Capture the CO5300's outgoing RGB565 pixels over USB. Requires pyserial."""
import argparse
from pathlib import Path
import re
import struct
import sys
import time
import zlib

import serial


def lines(port, deadline):
    pending = bytearray()
    while time.monotonic() < deadline:
        pending.extend(port.read(max(1, port.in_waiting)))
        while (newline := pending.find(b"\n")) >= 0:
            yield bytes(pending[:newline]).rstrip(b"\r")
            del pending[:newline + 1]
    raise TimeoutError("USB screen capture timed out")


def receive_parts(port, deadline):
    header = None
    parts = {}
    for line in lines(port, deadline):
        if line.startswith(b"SNAP ERROR"):
            raise RuntimeError(line.decode("ascii"))
        if match := re.fullmatch(rb"ZFRAME (\d+) (\d+) (\d+) ([0-9a-f]{8})", line):
            w, h, count, crc = match.groups()
            header = int(w), int(h), int(count), int(crc, 16)
            if header[:2] != (480, 480) or not 0 < header[2] <= 512 * 1024:
                raise ValueError(f"Invalid screen header {header}")
            parts.clear()
        elif header and (match := re.fullmatch(rb"PART (\d+) ([0-9a-f]{2,512})", line)):
            position, text = match.groups()
            offset = int(position)
            length = min(256, header[2] - offset)
            if offset % 256 == 0 and length > 0 and len(text) == 2 * length:
                parts[offset] = bytes.fromhex(text.decode("ascii"))
        elif header and line == b"END FRAME":
            return header, parts


def capture(port_name, preset=None, frame=None, fire=None, dial=None):
    with serial.Serial(None, baudrate=115200, timeout=0.25, write_timeout=3) as port:
        port.port = port_name
        port.dtr = port.rts = False
        port.open()
        if sys.platform == "win32":
            port.set_buffer_size(rx_size=256 * 1024)
        port.reset_input_buffer()
        if dial is not None:
            command = "DIAL " + " ".join(str(value) for value in dial)
        elif fire is not None:
            command = "FIRE " + " ".join(str(value) for value in fire)
        elif frame is not None:
            command = "SNAPF " + " ".join(str(value) for value in frame)
        else:
            command = "SNAP" if preset is None else "SNAP " + " ".join(str(value) for value in preset)
        deadline = time.monotonic() + 45
        previous = None
        parts = {}
        for _ in range(4):
            port.write((command + "\n").encode("ascii"))
            header, received = receive_parts(port, deadline)
            width, height, count, crc = header
            # Reuse ranges from an interrupted transfer only for an identical frame.
            if header != previous:
                parts.clear()
                previous = header
            parts.update(received)
            if len(parts) != (count + 255) // 256:
                continue
            packed = b"".join(parts[offset] for offset in range(0, count, 256))
            try:
                wire = zlib.decompress(packed)
            except zlib.error:
                parts.clear()
                continue
            if len(wire) == width * height * 2 and zlib.crc32(wire) == crc:
                return width, height, wire
            parts.clear()
        raise ValueError("USB transfer did not yield a complete CRC-verified screen")


def write_png(path, width, height, wire):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rgb5 = [(v << 3) | (v >> 2) for v in range(32)]
    rgb6 = [(v << 2) | (v >> 4) for v in range(64)]
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # PNG scanline filter: None
        start = y * width * 2
        for (v,) in struct.iter_unpack(">H", wire[start:start + width * 2]):
            rows.extend((rgb5[v >> 11], rgb6[(v >> 5) & 63], rgb5[v & 31]))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="Serial port, for example COM4")
    parser.add_argument("output", type=Path)
    parser.add_argument("--view", type=int, nargs=4, metavar=("MODEL", "PITCH", "YAW", "SURFACE"),
                        help="Temporarily show a catalog model (0–3) at the requested angles in degrees. SURFACE is "
                             "0 interactive, 1 selector (angles must be 0) or 2 exploded orbit.")
    parser.add_argument("--frame", type=int, nargs=6, metavar=("MODEL", "KIND", "PITCH", "YAW", "STEP", "VARIANT"),
                        help="Hold one baked atlas frame, for example 0 2 0 0 0 0 for the Glock's first shot frame.")
    parser.add_argument("--fire", type=int, nargs=3, metavar=("MODEL", "ROUNDS", "AGE_MS"),
                        help="Fire through the real tap path with ROUNDS rounds left and hold the shot at AGE_MS, "
                             "for example 0 1 80 for the locked-slide frame 80 ms after the last round.")
    parser.add_argument("--dial", type=int, nargs=3, metavar=("MODEL", "STEPS", "DRAG_Q8"),
                        help="Hold the revolver with its cylinder STEPS chambers round plus a detent drag of "
                             "DRAG_Q8 / 256 (-256..256), for example 3 0 64 for an eighth of a chamber.")
    args = parser.parse_args()
    width, height, pixels = capture(args.port, args.view, args.frame, args.fire, args.dial)
    write_png(args.output, width, height, pixels)
    print(f"{args.output}  {width} x {height}  panel CRC32 {zlib.crc32(pixels):08x}")


if __name__ == "__main__":
    main()
