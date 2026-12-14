# JSON, Base64 and CRC-32 measurements

The JSON writer used to validate and append one code point at a time.
It now appends a whole run after checking multibyte sequences and stopping
before escapes. Fixed escape lengths are known at compile time. A first
ASCII-only trial left multibyte text unchanged, and an intermediate version
lost 7% on the Clang newline workload. Both are included in the final test
matrix.

Base64 encoding buffers 64 groups in 256 bytes of stack space, replacing
four calls per group with a block append. Decoding uses a 128-byte inverse
table and rejects high bytes before indexing. Padding and unused-bit
checks are unchanged. CRC-32 still uses two lookups per byte. The new
low-nibble table costs 16 unsigned longs and makes the second index
independent of the first lookup.

## Repeat the comparison

From this revision at the repository root, with a clean tree and a
Linux CPU available for the benchmark, run

```sh
before=$(mktemp -d)
git archive 9e8fc89 include src | tar -xC "$before"
taskset -c 3 python3 tools/bench_codecs.py "$before" . --cc gcc > gcc.json
taskset -c 3 python3 tools/bench_codecs.py "$before" . --cc clang > clang.json
```

Each JSON file includes the input source hashes, compiler, raw samples
and medians. Both builds use the same harness and separate C89 translation
units at `-O2` without LTO. The runner checks the complete outputs before
timing seven alternating pairs. Each row processes about 2 MiB per sample.
The writer and decoder get a fresh temp scope per operation. CRC runs
directly on the input. These are median CPU nanoseconds per input byte,
including the encoded bytes for decoding, on a Ryzen 5 7600 under load
on 2026-12-13. Lower is better.

| Input | GCC 15.2 before | After | Clang 23.1 before | After |
|---|---:|---:|---:|---:|
| JSON ASCII 8 B | 16.043 | 7.530 | 17.522 | 7.254 |
| JSON ASCII 64 B | 12.095 | 1.755 | 13.756 | 1.601 |
| JSON ASCII 4 KiB | 11.529 | 0.845 | 12.833 | 0.772 |
| JSON log with quotes, UTF-8 and LF | 10.742 | 2.308 | 12.723 | 2.400 |
| JSON LF every 32 bytes | 11.529 | 2.289 | 13.242 | 2.211 |
| JSON two-byte UTF-8 | 6.100 | 1.189 | 7.289 | 1.008 |
| JSON all LF | 13.299 | 11.555 | 13.492 | 12.981 |
| Base64 encode 8 B | 6.707 | 4.883 | 8.124 | 5.023 |
| Base64 encode 4096 B | 3.430 | 1.628 | 4.755 | 1.729 |
| Base64 decode 12 B | 3.477 | 2.813 | 3.333 | 2.900 |
| Base64 decode 5464 B | 1.670 | 1.230 | 1.726 | 1.079 |
| CRC-32 8 B | 1.963 | 1.282 | 2.140 | 1.323 |
| CRC-32 4096 B | 3.206 | 1.929 | 3.195 | 1.962 |

## Consumer check

In cuweb `0030867`, the pinned `ccd8e38` JSON source was byte-identical
to this baseline. In a scratch build, only that file was substituted.
The workload was `tests/test_web_docs.c` with 200 extra calls to
`web_openapi(&app, opts, &a, &text)` just before the first sample render.
Each call ran in a fresh temp scope and had to succeed. The ordinary
golden, determinism and allocation-failure checks ran in the same process.
Across 11 alternating pairs with GCC at `-O2`, median child CPU time went
from 221.2 to 147.3 ms. Wall times from a separate busy-host trial were
noisy (303 to 310 ms). This measures the documentation workload only.
The consumer pin is unchanged.
