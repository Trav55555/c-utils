#!/usr/bin/env python3
"""Time two mark_render binaries, checking every HTML byte against the first.

Build each with make BUILD=build build/mark_render against the same c-utils. Run
python3 -I tools/bench_render.py path/to/before path/to/after > timings.jsonl
from the candidate checkout on Unix. Both wall and child CPU times include
process startup, stdin and stdout. Each workload has 12 paired samples.
"""
import argparse
import hashlib
import json
from pathlib import Path
import resource
import statistics
import subprocess
import time


def workloads():
    readme = Path("README.md").read_bytes()
    yield "readme", (readme + b"\n") * 96
    yield "prose", b"Most of the words on this line contain no special markup.\n\n" * 4096
    yield "inline", b'*A* ~~B~~ [x](y) _z_ `c` www.example.org "hi" ...\n\n' * 2048
    yield "fenced", b"```c\n" + b"if (i < n) return a[i];\n" * 16384 + b"```\n"


def child_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime


def run(binary, flags, src):
    cpu = child_seconds()
    start = time.perf_counter_ns()
    html = subprocess.check_output([binary, *flags], input=src)
    wall = time.perf_counter_ns() - start
    return wall, round((child_seconds() - cpu) * 1e9), html


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before")
    parser.add_argument("after")
    args = parser.parse_args()
    for name, src in workloads():
        for flags in ([], ["-hugo"]):
            binaries = (args.before, args.after)
            wall = ([], [])
            cpu = ([], [])
            _, _, expected = run(args.before, flags, src)
            if run(args.after, flags, src)[2] != expected:
                raise SystemExit(f"{name} {flags} warmup mismatch")
            for i in range(12):
                for k in ((0, 1) if i % 2 == 0 else (1, 0)):
                    elapsed, used, actual = run(binaries[k], flags, src)
                    if actual != expected:
                        raise SystemExit(f"{name} {flags} mismatch in run {i} for {binaries[k]}")
                    wall[k].append(elapsed)
                    cpu[k].append(used)
            print(json.dumps(dict(workload=name, flags=flags, size=len(src),
                                  sha256=hashlib.sha256(src).hexdigest(),
                                  before_ns=wall[0], after_ns=wall[1],
                                  before_cpu_ns=cpu[0], after_cpu_ns=cpu[1],
                                  speedup=statistics.median(wall[0]) / statistics.median(wall[1]),
                                  cpu_speedup=statistics.median(cpu[0]) / statistics.median(cpu[1]))))


if __name__ == "__main__":
    main()
