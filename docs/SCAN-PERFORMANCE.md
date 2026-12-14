# Parsing, search and checksum measurements

These comparisons start at `30ee0cb`, after integration of the earlier
[writer and codec changes](CODEC-PERFORMANCE.md). The two rounds use
different baselines. Do not multiply their speedups.

## Before and after

Each cell gives median child CPU milliseconds per benchmark process on a
Ryzen 5 7600, Linux x86-64, with `-O2`. The driver runs a fixed batch,
including setup, and prints a result. Eleven alternating pairs followed a
warmup on one logical CPU. Other builds ran concurrently. The ratio measures
CPU consumption on this workload. It does not predict application latency.

| Batch | GCC 15.2 before → after | Clang 23.1 before → after |
|---|---:|---:|
| 2,048 unescaped JSON strings, 4,096 bytes each | 40.93 → 14.83 | 45.54 → 15.33 |
| 200,000 JSON keys | 16.04 → 10.39 | 18.37 → 11.29 |
| 200,000 mixed UTF-8 and escaped strings | 47.78 → 37.22 | 54.94 → 55.39 |
| 200,000 empty strings | 8.08 → 7.52 | 8.64 → 7.90 |
| 2,000,000 one-byte hits | 15.85 → 12.99 | 17.14 → 12.31 |
| 30,000 two-byte searches with false candidates | 26.42 → 24.15 | 28.31 → 24.13 |
| 30,000 five-byte searches with false candidates | 26.75 → 23.84 | 28.92 → 24.14 |
| 30,000 searches with absent first byte | 1.90 → 1.84 | 1.81 → 1.83 |
| SHA-1, 8 MiB | 46.29 → 40.00 | 31.52 → 25.09 |
| SHA-256, 8 MiB | 48.29 → 35.90 | 48.82 → 36.70 |
| Continued CRC-32, 16 MiB | 35.40 → 30.83 | 34.98 → 30.77 |

The Clang mixed-string case and the absent-first-byte control showed no
consistent benefit. All eleven pairs favored the change for each hash,
CRC, unescaped key, long unescaped string and search with candidates.
The CRC table grows from 32 to 256 unsigned longs, trading 1,792 bytes on
LP64 for one lookup per byte. The benchmark executable's text including
read-only data grew by 1,608 bytes with GCC and 1,224 bytes with Clang.

## Why these changes work

* The parser validates UTF-8 and measures decoded length before allocating.
  Every valid escape shortens the input. Equal lengths permit a single copy
  into the arena. Escaped text still goes through the decoder.
* `memchr` verifies the first byte. A one-byte needle is already matched.
  For longer needles the loop bounds permit rejecting the last byte before
  calling `memcmp`. The candidate budget and Two-Way fallback stay intact.
* Where `unsigned int` has 32 value bits, using it for the private SHA
  schedule and working state let both compilers emit rotate instructions.
  Other widths use the previous masked `unsigned long` arithmetic. The
  public state and streaming interface are unchanged.
* CRC uses the reflected polynomial one byte at a time. The bitwise test in
  `tests/test_gzip.c` checks every entry independently.

## Replay

Run from the candidate checkout with an unused output directory. Use the
same driver on both builds. The example uses the optional Unix timing
helper from the C development skill. Each binary also runs directly with
one case name. Set `helper` to the local script path.

```sh
set -eu
out=$(mktemp -d)
mkdir "$out/old"
git archive 30ee0cb include src | tar -x -C "$out/old"
for cc in gcc clang; do
  for side in old new; do
    tree=.
    if [ "$side" = old ]; then tree="$out/old"; fi
    set --
    for src in arena bytes fmt json str u64 vec zlib sha1 sha256; do
      set -- "$@" "$tree/src/cu_$src.c"
    done
    "$cc" -O2 -std=c89 -pedantic-errors -Wall -Wextra -Werror -I"$tree/include" \
      tools/bench_scan.c "$@" -o "$out/$side-$cc"
  done
  for mode in json json-key json-mixed json-empty find-byte find-pair find find-miss sha1 sha256 crc; do
    python3 -I "$helper" --pairs 11 --input tools/bench_scan.c \
      "$out/old-$cc" "$out/new-$cc" "$mode" > "$out/$cc-$mode.json"
  done
done
```

Use `make test` for independent expected values, invalid strings, padding
boundaries, incremental hashes and adversarial searches. Agreement between
benchmark binaries alone cannot establish correctness.
