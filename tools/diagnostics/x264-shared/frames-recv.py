"""Reassemble framed UDP access units into an Annex B file; report sizes and timing."""
import signal, socket, struct, sys, time
port, out, secs = int(sys.argv[1]), sys.argv[2], float(sys.argv[3])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
s.bind(("", port)); s.settimeout(0.5)
pending = {}; done = 0; incomplete = 0; sizes = []; spans = []; last_seq = None
running = True
def stop(_signum, _frame):
    global running
    running = False

signal.signal(signal.SIGTERM, stop)
with open(out, "wb", buffering=0) as f:
    end = time.time() + secs
    while running and time.time() < end:
        try: d = s.recv(65536)
        except TimeoutError: continue
        seq, size, off = struct.unpack_from("!III", d)
        e = pending.setdefault(seq, [bytearray(size), 0, time.monotonic()])
        e[0][off:off + len(d) - 12] = d[12:]; e[1] += len(d) - 12
        if e[1] == size:
            f.write(e[0]); done += 1; sizes.append(size); spans.append((time.monotonic() - e[2]) * 1000)
            for k in [k for k in pending if k < seq]: incomplete += 1; pending.pop(k)
            pending.pop(seq)
sizes.sort(); spans.sort()
n = len(sizes)
print(f"frames={done} incomplete={incomplete} mean={sum(sizes)/max(n,1):.0f}B p95={sizes[int(n*.95)] if n else 0}B max={sizes[-1] if n else 0}B "
      f"first-to-last-fragment p50={spans[n//2] if n else 0:.1f}ms p95={spans[int(n*.95)] if n else 0:.1f}ms max={spans[-1] if n else 0:.1f}ms")
