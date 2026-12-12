# QUIC CPU cost on the B5

Measured on the B5 on 2026-12-11 with `tools/diagnostics/cryptobench/`, using
1,100-byte packets over loopback. Each figure counts both the send and the
receive, in one process.

| CPU per packet | B5 (hardware AES) | AES hardware off |
|---|---|---|
| Cipher only | 1.4 µs (AES-128-GCM) | 7.4 µs (ChaCha20-Poly1305) |
| Plain UDP | 19-23 µs | 19-23 µs |
| quic-go datagrams | 62-70 µs | 68-77 µs |

At 40 Mbps, QUIC used 30-33% of one core and plain UDP 10%. At 150 Mbps the
figures were 100-110% and 31%. This loopback test combines sender and receiver costs. It cannot isolate
the TV sender or measure display latency.

Keep QUIC unless profiling a live stream shows the worker limits throughput.
Check batching and datagram sizing first. If necessary, compare standard
SRTP or DTLS implementations while preserving peer authentication and
replay protection. See the [benchmark source](../../tools/diagnostics/cryptobench/main.go).
