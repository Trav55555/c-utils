"""Compare two c-utils source trees using the same codec workloads."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
from statistics import median
import subprocess
import tempfile

BENCH = Path(__file__).with_suffix(".c")
MODULES = "arena base64 bytes fmt json str u64 vec zlib".split()


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build(tree, binary, cc):
    sources = [tree / "src" / f"cu_{name}.c" for name in MODULES]
    flags = ["-std=c89", "-pedantic-errors", "-Wall", "-Wextra", "-Werror", "-O2"]
    subprocess.run([cc, *flags, "-I", tree / "include", BENCH, *sources, "-o", binary],
                   check=True)
    files = [tree / "include/cu.h", *sources]
    return {str(p.relative_to(tree)): sha(p) for p in files}


def run(binary):
    output = subprocess.check_output([binary], text=True, timeout=60)
    return {name: float(ns) for name, ns in (row.split() for row in output.splitlines())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        bins = [Path(tmp) / name for name in ("before", "after")]
        hashes = [build(tree, binary, args.cc)
                  for tree, binary in zip([args.before, args.after], bins)]
        checks = [subprocess.check_output([binary, "check"], timeout=10) for binary in bins]
        if checks[0] != checks[1]:
            raise SystemExit("codec outputs differ")
        samples = [[], []]
        for pair in range(7):
            for side in (pair % 2, 1 - pair % 2):
                samples[side].append(run(bins[side]))
        results = {}
        for name in samples[0][0]:
            a, b = [median(row[name] for row in side) for side in samples]
            if min(a, b) <= 0:
                raise SystemExit("insufficient timer resolution")
            results[name] = dict(before=a, after=b, speedup=a / b)
        version = subprocess.check_output([args.cc, "--version"], text=True).splitlines()[0]
        print(json.dumps(dict(compiler=version, machine=platform.machine(),
                              benchmark_sha256=sha(BENCH), source_sha256=hashes,
                              median_cpu_ns_per_byte=results, samples=samples), indent=2))


if __name__ == "__main__":
    main()
