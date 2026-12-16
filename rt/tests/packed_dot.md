# How much does it cost to unpack four weights per byte?

On a Ryzen 9 5900X with Linux Clang, the AVX2 path at 65,536 trits reached
32.10 GMAC/s. The old AVX2 lookup and tile copy measured 5.91 GMAC/s
with the same driver. On Apple M4, NEON rose from 14.48 to 48.91 GMAC/s.
These single-thread measurements use repeated rows in cache. Training
also needs to move data, update weights and schedule work.

## What changed?

SSSE3 and AVX2 unpack nibbles with byte shuffles. A bias of one per trit means signed activations, including -128, can use an unsigned by signed
product. Subtracting the activation sums removes the bias. SSE2 expands
the nonzero and sign planes. NEON deinterleaves activations and looks up
four weight vectors. WebAssembly uses two swizzles and interleaves the
results. The SIMD PT4 block loop uses no decoded row buffer.

Each 64-trit group contains 16 weight bytes. A scalar tail reads only the
remaining inputs. The portable and PT5 paths keep the table loop.
An early scalar rewrite reduced Linux portable throughput at 65,536
from 2.66 to 1.44 GMAC/s, so the final build retains the table loop. An eight-byte
copy into a zeroed vector generated overlapping stack accesses on MSVC.
Loading a 64-bit integer first raised SSSE3 from 3.10 to 14.54 GMAC/s.

## What did the test measure?

16 December 2026 UTC. Single thread, one warm-up pair, then seven pairs
in alternating order. The driver reports each median over 33,554,432
logical positions per trial, including zero weights. It calls
`cint_tdot_i32` and the signed I8 dot reduction through separate compilation
units. Both paths include runtime checks. Each uses the same logical weights
and activations. A GMAC/s is a billion logical positions per second.
Effective GB/s counts the logical input bytes, 1.25 per position at these
widths. It does not measure DRAM traffic.

Linux is Clang on WSL x86-64, pinned to logical CPU 10. MSVC is native
Windows on the same computer. M4 is Apple Clang on ARM64. Debian is
Debian GCC on x86-64. The hosts were available for development and other
builds ran on the Ryzen. Treat these as engineering samples. For example,
Windows SSSE3 beat AVX2 here. Check the compiler and machine you deploy on.

| Host | Body | 256 | 4,096 | 65,536 | vs portable at 65,536 |
|---|---|---:|---:|---:|---:|
| Linux | portable | 2.23 | 2.90 | 2.79 | 1.00× |
| Linux | sse2 | 5.39 | 9.01 | 10.34 | 3.70× |
| Linux | ssse3 | 7.11 | 16.00 | 17.12 | 6.12× |
| Linux | avx2 | 8.47 | 28.61 | 32.10 | 11.48× |
| MSVC | portable | 2.18 | 2.73 | 2.81 | 1.00× |
| MSVC | sse2 | 3.51 | 7.40 | 8.65 | 3.08× |
| MSVC | ssse3 | 4.29 | 12.53 | 14.54 | 5.17× |
| MSVC | avx2 | 3.44 | 7.11 | 7.70 | 2.74× |
| M4 | portable | 8.72 | 10.56 | 10.88 | 1.00× |
| M4 | neon | 25.36 | 49.34 | 48.91 | 4.50× |
| Debian | portable | 0.45 | 0.46 | 0.45 | 1.00× |
| Debian | sse2 | 1.43 | 2.60 | 2.62 | 5.79× |
| Debian | ssse3 | 2.79 | 6.47 | 6.86 | 15.18× |
| Debian | avx2 | 3.19 | 12.34 | 14.26 | 31.57× |

At either large width the target was 1.5 GMAC/s for SSE2. Each shuffle
path needed 3 GMAC/s and 2.5 times the same host's portable rate. All
listed implementations met their targets. The 256 row shows call overhead.

## How can I replay it?

Build from the repository root. Use `PORTABLE` for the baseline on each
host. Select SSE2, SSSE3, AVX2 or NEON only on hardware that supports it.

```sh
cc -O2 -std=c17 -Irt -pthread -DCINT_SIMD_BODY_AVX2 rt/cint_rt.c rt/tests/test_pt4.c -o /tmp/test_pt4
/tmp/test_pt4 --bench
```

In a Visual Studio x64 developer shell use

```bat
cl /O2 /std:c17 /Irt /DCINT_SIMD_BODY_AVX2 rt\cint_rt.c rt\tests\test_pt4.c /Fe:test_pt4.exe
test_pt4.exe --bench
```

Omit `--bench` to run only the differential. All 14 native builds returned
`5b44708cac9e9501` on 68,647 cases with seed 141421 and 100 million
generated pairs. The digest is a test checksum. The SHA-256 of the
reference manifest is `4bf0516b9dd866b50396b82f3ceead6943da14a73742de263cafd25157493c94`.
The manifest describes the development checkout before publication edits.
All 2,308 files matched on Linux, macOS and Windows. On those hosts
the six packed cases agreed with the independent expectations and had
the same suite hash `2492f37fcb47dd21173712a12fbbc2a51348f61af7511c1c6bd4afa56026dc43`.
The standalone WASM SIMD128 helper passed 2,561 checks in Node.
That check exercises the helper independently of the native runtime.

## Timings and dense comparison

| Host | Body | N | Packed ns | Dense ns | GMAC/s | GB/s | Dense GMAC/s | Packed / dense | vs portable |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Linux | portable | 256 | 15015583 | 13134060 | 2.235 | 2.793 | 2.555 | 0.875 | 1.00× |
| Linux | portable | 4096 | 11570319 | 7131820 | 2.900 | 3.625 | 4.705 | 0.616 | 1.00× |
| Linux | portable | 65536 | 12003713 | 6586144 | 2.795 | 3.494 | 5.095 | 0.549 | 1.00× |
| Linux | sse2 | 256 | 6219094 | 11235049 | 5.395 | 6.744 | 2.987 | 1.807 | 2.41× |
| Linux | sse2 | 4096 | 3725297 | 4032634 | 9.007 | 11.259 | 8.321 | 1.082 | 3.11× |
| Linux | sse2 | 65536 | 3245515 | 3673369 | 10.339 | 12.923 | 9.135 | 1.132 | 3.70× |
| Linux | ssse3 | 256 | 4721202 | 10504247 | 7.107 | 8.884 | 3.194 | 2.225 | 3.18× |
| Linux | ssse3 | 4096 | 2097111 | 3696746 | 16.000 | 20.000 | 9.077 | 1.763 | 5.52× |
| Linux | ssse3 | 65536 | 1960435 | 3402511 | 17.116 | 21.395 | 9.862 | 1.736 | 6.12× |
| Linux | avx2 | 256 | 3960429 | 8575664 | 8.472 | 10.591 | 3.913 | 2.165 | 3.79× |
| Linux | avx2 | 4096 | 1172776 | 1628886 | 28.611 | 35.764 | 20.600 | 1.389 | 9.87× |
| Linux | avx2 | 65536 | 1045430 | 1261372 | 32.096 | 40.120 | 26.602 | 1.207 | 11.48× |
| MSVC | portable | 256 | 15419000 | 17794700 | 2.176 | 2.720 | 1.886 | 1.154 | 1.00× |
| MSVC | portable | 4096 | 12271100 | 7744100 | 2.734 | 3.418 | 4.333 | 0.631 | 1.00× |
| MSVC | portable | 65536 | 11930400 | 6695800 | 2.813 | 3.516 | 5.011 | 0.561 | 1.00× |
| MSVC | sse2 | 256 | 9569100 | 15112800 | 3.507 | 4.383 | 2.220 | 1.579 | 1.61× |
| MSVC | sse2 | 4096 | 4533500 | 4031700 | 7.401 | 9.252 | 8.323 | 0.889 | 2.71× |
| MSVC | sse2 | 65536 | 3879800 | 3196300 | 8.648 | 10.811 | 10.498 | 0.824 | 3.08× |
| MSVC | ssse3 | 256 | 7814900 | 14633400 | 4.294 | 5.367 | 2.293 | 1.872 | 1.97× |
| MSVC | ssse3 | 4096 | 2677800 | 3632000 | 12.531 | 15.663 | 9.239 | 1.356 | 4.58× |
| MSVC | ssse3 | 65536 | 2307400 | 2557300 | 14.542 | 18.178 | 13.121 | 1.108 | 5.17× |
| MSVC | avx2 | 256 | 9748500 | 13343900 | 3.442 | 4.303 | 2.515 | 1.369 | 1.58× |
| MSVC | avx2 | 4096 | 4717800 | 2342400 | 7.112 | 8.890 | 14.325 | 0.497 | 2.60× |
| MSVC | avx2 | 65536 | 4360100 | 1464600 | 7.696 | 9.620 | 22.910 | 0.336 | 2.74× |
| M4 | portable | 256 | 3849000 | 2555000 | 8.718 | 10.897 | 13.133 | 0.664 | 1.00× |
| M4 | portable | 4096 | 3176000 | 570000 | 10.565 | 13.206 | 58.867 | 0.179 | 1.00× |
| M4 | portable | 65536 | 3084000 | 706000 | 10.880 | 13.600 | 47.528 | 0.229 | 1.00× |
| M4 | neon | 256 | 1323000 | 2507000 | 25.362 | 31.703 | 13.384 | 1.895 | 2.91× |
| M4 | neon | 4096 | 680000 | 438000 | 49.345 | 61.681 | 76.608 | 0.644 | 4.67× |
| M4 | neon | 65536 | 686000 | 395000 | 48.913 | 61.141 | 84.948 | 0.576 | 4.50× |
| Debian | portable | 256 | 74210063 | 69238839 | 0.452 | 0.565 | 0.485 | 0.933 | 1.00× |
| Debian | portable | 4096 | 72884058 | 64174860 | 0.460 | 0.575 | 0.523 | 0.881 | 1.00× |
| Debian | portable | 65536 | 74281268 | 64753830 | 0.452 | 0.565 | 0.518 | 0.872 | 1.00× |
| Debian | sse2 | 256 | 23528424 | 25617528 | 1.426 | 1.783 | 1.310 | 1.089 | 3.15× |
| Debian | sse2 | 4096 | 12927345 | 9799532 | 2.596 | 3.245 | 3.424 | 0.758 | 5.64× |
| Debian | sse2 | 65536 | 12828319 | 8900209 | 2.616 | 3.270 | 3.770 | 0.694 | 5.79× |
| Debian | ssse3 | 256 | 12031894 | 18183222 | 2.789 | 3.486 | 1.845 | 1.511 | 6.17× |
| Debian | ssse3 | 4096 | 5182011 | 5369180 | 6.475 | 8.094 | 6.249 | 1.036 | 14.06× |
| Debian | ssse3 | 65536 | 4894633 | 5488047 | 6.855 | 8.569 | 6.114 | 1.121 | 15.18× |
| Debian | avx2 | 256 | 10514035 | 14638882 | 3.191 | 3.989 | 2.292 | 1.392 | 7.06× |
| Debian | avx2 | 4096 | 2719196 | 3204394 | 12.340 | 15.425 | 10.471 | 1.178 | 26.80× |
| Debian | avx2 | 65536 | 2352975 | 2713086 | 14.260 | 17.826 | 12.368 | 1.153 | 31.57× |
