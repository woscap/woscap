"""Measure complete MJPEG frames and UDP payload size without displaying video."""
import argparse
import json
import socket
import struct
import time

HEADER = struct.Struct("!III")
CHUNK = 1200


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int)
    parser.add_argument("--seconds", type=float, default=40)
    args = parser.parse_args()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1048576)
        sock.bind(("", args.port))
        sock.settimeout(0.25)
        deadline = time.monotonic() + args.seconds
        previous = None
        expected_size = 0
        pending = set()
        skipped = incomplete = packets = payload = 0
        spans = []
        sizes = []
        start = end = first_packet = None
        while time.monotonic() < deadline:
            try:
                data = sock.recv(65536)
            except TimeoutError:
                if end is not None and time.monotonic() - end > 2:
                    break
                continue
            now = time.monotonic()
            if len(data) <= HEADER.size:
                continue
            frame, size, offset = HEADER.unpack_from(data)
            length = len(data) - HEADER.size
            if not (0 < size <= 3110400 and offset < size and offset % CHUNK == 0
                    and length == min(CHUNK, size - offset)):
                continue
            packets += 1
            payload += len(data)
            if previous is None or 0 < (frame - previous) % (1 << 32) < (1 << 31):
                if previous is not None:
                    skipped += (frame - previous) % (1 << 32) - 1
                    incomplete += bool(pending)
                previous = frame
                expected_size = size
                pending = set(range(0, size, CHUNK))
                first_packet = now
            if frame != previous or size != expected_size or offset not in pending:
                continue
            pending.remove(offset)
            if not pending:
                if start is None:
                    start = now
                end = now
                sizes.append(size)
                spans.append((now - first_packet) * 1000)
        elapsed = end - start if start is not None else 0
        print(json.dumps({
            "complete": len(sizes), "incomplete": incomplete + bool(pending),
            "skipped_sequences": skipped, "packets": packets,
            "payload_including_app_headers": payload,
            "receiver_fps": round((len(sizes) - 1) / elapsed, 2) if elapsed else None,
            "udp_payload_mbps": round(payload * 8 / elapsed / 1e6, 2) if elapsed else None,
            "mean_jpeg_bytes": round(sum(sizes) / len(sizes)) if sizes else None,
            "peak_jpeg_bytes": max(sizes, default=0),
            "p95_jpeg_bytes": sorted(sizes)[(95 * len(sizes) + 99) // 100 - 1] if sizes else None,
            "mean_fragment_span_ms": round(sum(spans) / len(spans), 2) if spans else None,
            "p95_fragment_span_ms": round(sorted(spans)[(95 * len(spans) + 99) // 100 - 1], 2) if spans else None,
        }), flush=True)


if __name__ == "__main__":
    main()
