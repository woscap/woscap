#!/usr/bin/env python3
"""Records the tile sender's framed UDP as complete pictures for tiles-test.mjs.

Each record is [u32 picture number][u32 size] (little-endian) and the bytes.
Build the sender's PC replay and record a clip, from the repository root:

    gcc -O2 -Itools/diagnostics/jpeg-tiles tools/diagnostics/jpeg-tiles/tile-replay.c \\
        tools/diagnostics/jpeg-tiles/tile-sender.c -ljpeg -lpthread -lm -o build/webtest/tile-replay
    python3 apps/paired/webtest/capture-tiles.py 47001 9 build/webtest/game1.tiles &
    build/webtest/tile-replay build/gpu-mpeg2/game1.nv12 6 90 60 47001   # adaptive, Q90, 60 Mb/s
    wait

tile-replay's arguments are clip, seconds, quality, target Mb/s (0 for fixed
quality) and port. JPEG_TILE_MOTION=1 adds shifted copies (TVM1).

Usage: capture-tiles.py PORT SECONDS OUT
"""
import socket
import struct
import sys
import time

CHUNK = 1200  # picture payload per datagram after the 12-byte header

port, seconds, out = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16 << 20)
sock.bind(("127.0.0.1", port))
sock.settimeout(0.5)
pictures, written, end = {}, 0, time.time() + seconds
with open(out, "wb") as f:
    while time.time() < end:
        try:
            datagram = sock.recv(65536)
        except socket.timeout:
            continue
        number, size, offset = struct.unpack(">III", datagram[:12])
        if size & 0x80000000:  # GPU H.264 slices, not JPEG
            continue
        buffer, seen = pictures.setdefault(number, (bytearray(size), set()))
        buffer[offset:offset + len(datagram) - 12] = datagram[12:]
        seen.add(offset)
        if len(seen) == (size + CHUNK - 1) // CHUNK:
            f.write(struct.pack("<II", number, size) + bytes(buffer))
            written += 1
            del pictures[number]
print(f"{written} pictures, {len(pictures)} incomplete")
