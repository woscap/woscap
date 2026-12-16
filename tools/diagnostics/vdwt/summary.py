"""Check the four B5 runs and summarize throughput and encoder latency."""
import math
import re
import statistics
import sys
from pathlib import Path


def summarize(log):
    runs = re.split(r"^RUN ", log, flags=re.M)[1:]
    reference = None
    if len(runs) != 4:
        raise ValueError("expected four runs")
    print("mode  wall fps  mean ms  p95 ms  forward ms  quant ms  inverse ms")
    for expected, run in zip(("cpu", "dqi", "dq", "d"), runs):
        mode = run.splitlines()[0]
        times = re.findall(r"^(\d+\.\d+) \d+\.\d+$", run, re.M)
        latencies = [float(x) for x in re.findall(r"^\d+,\w,.*?,([\d.]+)$", run, re.M)]
        stream = re.search(r"^([0-9a-f]{64})  out.vdwt$", run, re.M)
        if (mode != expected or len(times) != 2 or len(latencies) != 60
                or "repeat frames 0;  skipped 0" not in run or not stream):
            raise ValueError(f"incomplete or unexpected run {mode}")
        reference = reference or stream[1]
        if stream[1] != reference:
            raise ValueError(f"stream mismatch {mode}")
        fps = len(latencies) / (float(times[1]) - float(times[0]))
        p95 = sorted(latencies)[math.ceil(0.95 * len(latencies)) - 1]
        stages = []
        for flag, stage in zip("dqi", ("forward", "quant", "inverse")):
            samples = re.findall(rf"^gpu {stage} ([\d.]+)$", run, re.M)
            if len(samples) != (60 if flag in mode else 0):
                raise ValueError(f"unexpected {stage} count in {mode}")
            stages.append(f"{statistics.mean(map(float, samples)):.2f}" if samples else "-")
        print(f"{mode:4} {fps:9.2f} {statistics.mean(latencies):8.2f} {p95:7.2f}",
              *(s.rjust(10) for s in stages))
    if "decoded 60 frames" not in runs[-1]:
        raise ValueError("missing decode check")
    print("SHA-256", reference)


if __name__ == "__main__":
    summarize(Path(sys.argv[1]).read_text())
