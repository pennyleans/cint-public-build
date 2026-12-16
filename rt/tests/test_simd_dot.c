/* Standalone lane qualification. Build with -Irt and one CINT_SIMD_BODY_*.
 * Report a failing line and generator state for deterministic replay. */
#include "cint_simd.h"
#include <stdio.h>
#include <stdlib.h>

#if !defined(CINT_SIMD_DOT)
#error Select one SIMD body to qualify
#endif

#define REQUIRE(ok) do { if (!(ok)) { fprintf(stderr, "line %d, state %u\n", __LINE__, (unsigned)state); exit(1); } } while (0)

static unsigned char a[131073], b[131075];
static uint32_t state = 141421u;

static unsigned char sample(void)
{
    state = state * 1664525u + 1013904223u;
    return (unsigned char)(state >> 24);
}

#if defined(CINT_SIMD_BODY_SSSE3) || defined(CINT_SIMD_BODY_AVX2)
static unsigned leaf1, leaf7, calls;
static unsigned cpuid(unsigned leaf)
{
    calls = 10u * calls + leaf;
    return leaf == 1u ? leaf1 : leaf7;
}

#if defined(CINT_SIMD_BODY_AVX2)
static unsigned xcr;
static unsigned xgetbv(void)
{
    calls = 10u * calls + 2u;
    return xcr;
}
#endif

static void features(void)
{
#if defined(CINT_SIMD_BODY_AVX2)
    unsigned i;
    for (i = 0; i < 32u; i++) {
        leaf1 = (i & 3u) << 27;
        xcr = (i >> 1) & 6u;
        leaf7 = (i & 16u) << 1;
        calls = 0u;
        REQUIRE(cint_simd_probe(cpuid, xgetbv) == (i == 31u));
        REQUIRE(calls == ((i & 3u) != 3u ? 1u : xcr != 6u ? 12u : 127u));
    }
#else
    leaf1 = ~(1u << 9);
    REQUIRE(!cint_simd_probe(cpuid) && calls == 1u);
    leaf1 = 1u << 9;
    REQUIRE(cint_simd_probe(cpuid) && calls == 11u);
#endif
}
#endif

static int byte_value(unsigned char v)
{
    return v < 128u ? v : (int)v - 256;
}

/* Independent little-endian decoding for the scalar oracle. */
static int word_value(const unsigned char *p)
{
    return byte_value(p[1]) * 256 + p[0];
}

static void check(size_t n)
{
    const unsigned char *x = a + sizeof a - 2u * n, *y = b + sizeof b - 2u * n;
    int64_t sum8 = 0, sum16 = 0;
    size_t i;
    for (i = 0u; i < n; i++) {
        sum8 += byte_value(x[n + i]) * byte_value(y[n + i]);
        sum16 += (int64_t)word_value(x + 2u * i) * word_value(y + 2u * i);
    }
    REQUIRE(cint_simd_portable_i8(x + n, y + n, n) == sum8);
    REQUIRE(cint_simd_dot_i8(x + n, y + n, n) == sum8);
    REQUIRE(cint_simd_portable_i16(x, y, n) == sum16);
    REQUIRE(cint_simd_dot_i16(x, y, n) == sum16);
}

static void boundaries(void)
{
    static const int16_t values[] = {-32768, -32767, -256, -128, -2, -1, 0, 1,
                                     2, 127, 128, 256, 181, 182, 32766, 32767};
    size_t lane, x, y;
    /* Isolate each pair in each position, including all four SDOT chains. */
    for (lane = 0; lane < 64u; lane++) {
        for (x = 0; x < 256u; x++) {
            a[lane] = (unsigned char)x;
            for (y = 0; y < 256u; y++) {
                int expected;
                b[lane] = (unsigned char)y;
                expected = byte_value(a[lane]) * byte_value(b[lane]);
                REQUIRE(cint_simd_portable_i8(a, b, 64u) == expected);
                REQUIRE(cint_simd_dot_i8(a, b, 64u) == expected);
            }
        }
        a[lane] = b[lane] = 0u;
    }
    for (lane = 0; lane < 16u; lane++) {
        for (x = 0; x < 16u; x++) {
            memcpy(a + 2u * lane, &values[x], 2u);
            for (y = 0; y < 16u; y++) {
                int64_t expected = (int64_t)values[x] * values[y];
                memcpy(b + 2u * lane, &values[y], 2u);
                REQUIRE(cint_simd_portable_i16(a, b, 16u) == expected);
                REQUIRE(cint_simd_dot_i16(a, b, 16u) == expected);
            }
        }
        memset(a + 2u * lane, 0, 2u);
        memset(b + 2u * lane, 0, 2u);
    }
    memset(a, 128, sizeof a);
    memset(b, 128, sizeof b);
    check(65536u);
    /* Two MIN * MIN terms in a PMADDWD pair reach +2^31. */
    for (x = 0; x < 65536u; x++) {
        a[sizeof a - 2u * (x + 1u)] = b[sizeof b - 2u * (x + 1u)] = 0u;
    }
    check(65536u);
    check(65535u);
    for (x = 0; x < 65536u; x++) {
        memcpy(b + sizeof b - 2u * (x + 1u), &values[15], 2u);
    }
    check(65536u);
    check(65535u);
}

/* Balanced division by three, independent of the biased table. */
static int digit(unsigned char byte, unsigned group, size_t k)
{
    int v = byte_value(byte), d;
    if (group == 4u) {
        unsigned field = ((unsigned)byte >> (2u * k)) & 3u;
        return field == 3u ? -1 : (field == 1u ? 1 : 0);
    }
    if (v < -121 || v > 121) return 0;
    do {
        d = v % 3;
        if (d == 2) d = -1;
        if (d == -2) d = 1;
        v = (v - d) / 3;
    } while (k-- != 0u);
    return d;
}

static void packed(void)
{
    unsigned group, v, k;
    for (group = 4; group <= 5; group++) {
        for (v = 0; v < 256; v++) {
            a[0] = (unsigned char)v;
            for (k = 0; k < group; k++) {
                memset(b, 0, group);
                b[k] = 128u;
                REQUIRE(cint_simd_tdot_i8(a, group, b, group) == -128 * digit(a[0], group, k));
            }
        }
    }
}

int main(void)
{
    size_t i, n;
    unsigned count = 0;
#if defined(CINT_SIMD_BODY_SSSE3) || defined(CINT_SIMD_BODY_AVX2)
    features();
#endif
    if (!cint_simd_supported()) {
        fprintf(stderr, "E_UNSUPPORTED %s\n", CINT_SIMD_FEATURE);
        return 1;
    }
    boundaries();
    packed();
    /* Seeded inputs end at the array limits, exposing overreads under ASan. */
    for (n = 0u; count < 100000000u; n = n < 511u ? n + 1u : 65536u - sample()) {
        if (n > 100000000u - count) n = 100000000u - count;
        for (i = 0u; i < 2u * n; i++) {
            a[sizeof a - 1u - i] = sample();
            b[sizeof b - 1u - i] = sample();
        }
        check(n);
        count += (unsigned)n;
    }
    printf("%s: I8 65536 pairs x 64 lanes, I16 256 pairs x 16 lanes, seed 141421, %u pairs each\n",
           CINT_SIMD_FEATURE, count);
    return 0;
}
