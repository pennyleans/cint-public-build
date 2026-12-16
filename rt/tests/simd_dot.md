# Reproducing the signed dot checks

[SIMD-1](https://github.com/pennyleans/cint/pull/907) moves type dispatch out of dense
view loops. The default build keeps the walk. An explicit portable build uses dense
loops. Other bodies specialize signed I8 and I16 dots. A fixed-point dot with signed
byte storage rounds once, after all partials. Strided inputs and sequential reductions
keep their existing semantics.

## Choose a runtime

Use a fresh output directory outside the repository. For example, on x86-64 with AVX2:

```sh
d=$(mktemp -d)
python3 tools/cint_bootstrap.py --leg gcc --simd avx2 --out "$d/boot"
"$d/boot/cint" run --simd avx2 --root examples --receipt "$d/run.json" hello.ci
python3 tools/cint_check.py --leg gcc --opt 0 --helpers portable --quick \
    --compiler b1 --cint "$d/boot/cint" --only dot_byte_filter --simd avx2 --jobs 1
```

The bootstrap selects the body. On the resulting CLI, `--simd` requests a match.
The CLI records `identity.runtime.simd`. Bootstrap and conformance receipts include
`identity.simd`. Explicit `portable` gets its own identity. The [matched filter](../../conformance/fixed/dot_byte_filter.ci)
exercises cancellation and rounding at the last tap.

Use `sse2`, `ssse3` or `avx2` on x86-64 and `neon` on AArch64. Native context creation
refuses an unsupported body. Build with baseline flags so the check runs before any
AVX instruction. SSSE3 and SSE2 share the signed dot implementation.

## Qualify the arithmetic

```sh
for b in PORTABLE SSE2 SSSE3 AVX2; do
    cc -std=c17 -O2 -Wall -Wextra -Werror -Irt -DCINT_SIMD_BODY_$b \
        rt/tests/test_simd_dot.c -o "$d/dot-$b"
    "$d/dot-$b"
    cc -std=c17 -O2 -Irt -DCINT_RT_HELPERS_BUILTIN -DCINT_SIMD_BODY_$b \
        rt/cint_rt.c rt/cint_state.c rt/cint_rec.c rt/tests/test_dense.c -o "$d/views-$b"
    "$d/views-$b"
    "$d/views-$b" --perf
done
```

Omit the body macro to time the walk. On ARM use PORTABLE and NEON.
For WASI, compile the standalone dot test using `zig cc -target wasm32-wasi -msimd128`
and `-DCINT_SIMD_BODY_WASM128`, then run it in a WASI engine.

The driver checks 65,536 signed-byte pairs at 64 positions, 256 signed-word boundary
pairs at 16 positions and 100 million seeded pairs per width (seed 141421). The I8
partial contains at most 65,536 products so its magnitude is at most 2^30. On x86 an
I16 pair sum can equal +2^31 when both products are (-32768)^2. The negative limit
is strictly above -2^31. The unique 0x80000000 result widens as positive.

The view test compares results, fuel and fault bytes against the walk. The default
seed count gave 12,877 cases and 48,006 checks, digest `81a29a0443d32ce2`,
on Linux x86-64 GCC and Clang, Apple Clang ARM64 and Windows x64 MSVC.

## What did the contiguous path buy?

A Debian x86-64 laptop with GCC 14.2 at -O2 summed 2^27 I32 elements.
The three builds ran in alternating order. One warm-up each preceded five samples. Each returned
-67,108,864 and consumed 2,097,152 fuel. The timer excludes allocation and initialization.

| Body | Elapsed nanoseconds, in sample order | Median ms |
|---|---|---:|
| Walk | 1571706540, 1576690361, 1544159518, 1589556599, 1588519353 | 1576.69 |
| Portable | 46909525, 47009528, 47268490, 47677470, 46966892 | 47.01 |
| AVX2 | 47127083, 46962794, 47004076, 47076354, 46958768 | 47.00 |

Both selected builds run the same contiguous sum loop. The difference measures
the cost of type dispatch and index walking in this sum. Training throughput and
the speed of vector dots need their own measurements.
