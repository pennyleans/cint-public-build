/* Dense and packed signed dots, private to the runtime. Select one body at build
 * time and check its prerequisites before creating a context. */
#ifndef CINT_SIMD_H
#define CINT_SIMD_H

#if defined(CINT_SIMD_BODY_PORTABLE) + defined(CINT_SIMD_BODY_NEON) + defined(CINT_SIMD_BODY_SSE2) + \
    defined(CINT_SIMD_BODY_SSSE3) + defined(CINT_SIMD_BODY_AVX2) + defined(CINT_SIMD_BODY_WASM128) > 1
#error Select one SIMD body
#endif

#if defined(CINT_SIMD_BODY_PORTABLE) || defined(CINT_SIMD_BODY_NEON) || defined(CINT_SIMD_BODY_SSE2) || \
    defined(CINT_SIMD_BODY_SSSE3) || defined(CINT_SIMD_BODY_AVX2) || defined(CINT_SIMD_BODY_WASM128)
#define CINT_SIMD_DOT 1
#include <stdint.h>
#include <string.h>

#if defined(CINT_SIMD_BODY_NEON)
#if !defined(__aarch64__) && !defined(_M_ARM64)
#error The NEON dot body needs AArch64
#endif
#include <arm_neon.h>
#define CINT_SIMD_FEATURE "neon"
#elif defined(CINT_SIMD_BODY_WASM128)
#if !defined(__wasm_simd128__)
#error The WASM128 dot body needs wasm SIMD128
#endif
#include <wasm_simd128.h>
#define CINT_SIMD_FEATURE "wasm128"
#elif defined(CINT_SIMD_BODY_PORTABLE)
#define CINT_SIMD_FEATURE "portable"
#else
#if !defined(__x86_64__) && !defined(_M_X64)
#error The x86 dot bodies need x86-64
#endif
#if defined(CINT_SIMD_BODY_SSE2)
#include <emmintrin.h>
#define CINT_SIMD_FEATURE "sse2"
#else
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

/* Leaf 1 ECX or leaf 7 subleaf 0 EBX. An absent leaf has no features. */
static inline unsigned cint_simd_cpuid(unsigned leaf)
{
#if defined(_MSC_VER)
    int regs[4];
    __cpuid(regs, 0);
    if ((unsigned)regs[0] < leaf) return 0;
    __cpuidex(regs, (int)leaf, 0);
    return (unsigned)regs[leaf == 1u ? 2 : 1];
#else
    unsigned a, b, c, d;
    if (!__get_cpuid_count(leaf, 0, &a, &b, &c, &d)) return 0;
    return leaf == 1u ? c : b;
#endif
}

#if defined(CINT_SIMD_BODY_AVX2)
#define CINT_SIMD_FEATURE "avx2"
#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("xsave")))
#endif
static inline unsigned cint_simd_xcr0(void)
{
    return (unsigned)_xgetbv(0);
}

/* Never execute XGETBV without OSXSAVE. Query AVX2 only after
 * the system confirms that it saves both the XMM and YMM state. */
static inline int cint_simd_probe(unsigned (*cpuid)(unsigned), unsigned (*xcr0)(void))
{
    unsigned required = (1u << 27) | (1u << 28);
    return (cpuid(1u) & required) == required && (xcr0() & 6u) == 6u && (cpuid(7u) & (1u << 5)) != 0u;
}
#else
#define CINT_SIMD_FEATURE "ssse3"
static inline int cint_simd_probe(unsigned (*cpuid)(unsigned))
{
    return (cpuid(1u) & (1u << 9)) != 0u;
}
#endif
#endif
#endif

static inline int cint_simd_supported(void)
{
#if defined(CINT_SIMD_BODY_AVX2)
    return cint_simd_probe(cint_simd_cpuid, cint_simd_xcr0);
#elif defined(CINT_SIMD_BODY_SSSE3)
    return cint_simd_probe(cint_simd_cpuid);
#else
    return 1;
#endif
}

/* Keep the probe and its callers at the baseline ISA. */
#if (defined(CINT_SIMD_BODY_AVX2) || defined(CINT_SIMD_BODY_SSSE3)) && (defined(__GNUC__) || defined(__clang__))
#define CINT_SIMD_TARGET __attribute__((target(CINT_SIMD_FEATURE)))
#elif (defined(CINT_SIMD_BODY_AVX2) || defined(CINT_SIMD_BODY_SSSE3)) && defined(_MSC_VER)
#define CINT_SIMD_TARGET __declspec(noinline)
#else
#define CINT_SIMD_TARGET
#endif

static inline int32_t cint_simd_portable_i8(const unsigned char *a, const unsigned char *b, size_t n)
{
    size_t i;
    int32_t sum = 0;
    for (i = 0u; i < n; i++) sum += ((int32_t)(a[i] ^ 128u) - 128) * ((int32_t)(b[i] ^ 128u) - 128);
    return sum;
}

static inline int64_t cint_simd_portable_i16(const unsigned char *a, const unsigned char *b, size_t n)
{
    size_t i;
    int64_t sum = 0;
    for (i = 0u; i < n; i++) {
        int16_t x, y;
        memcpy(&x, a + 2u * i, sizeof x);
        memcpy(&y, b + 2u * i, sizeof y);
        sum += (int32_t)x * y;
    }
    return sum;
}

/* For n <= 65536 the sum of absolute products is at most 2^30. Every
 * subset, including every lane and each step of its reduction, fits I32.
 * The caller adds the partial to the exact accumulator before rounding. */
CINT_SIMD_TARGET static inline int32_t cint_simd_dot_i8(const unsigned char *a, const unsigned char *b, size_t n)
{
    int32_t sum = 0;
    size_t i = 0u;
#if defined(CINT_SIMD_BODY_NEON)
    int32x4_t acc = vdupq_n_s32(0);
#if defined(__ARM_FEATURE_DOTPROD)
    /* Four independent chains for long rows. */
    if (n >= 64u) {
        int32x4_t t = acc, u = acc, v = acc;
        for (; i + 64u <= n; i += 64u) {
#define CINT_DOT16(z, off) vdotq_s32(z, vreinterpretq_s8_u8(vld1q_u8(a + i + off)), vreinterpretq_s8_u8(vld1q_u8(b + i + off)))
            acc = CINT_DOT16(acc, 0u);
            t = CINT_DOT16(t, 16u);
            u = CINT_DOT16(u, 32u);
            v = CINT_DOT16(v, 48u);
#undef CINT_DOT16
        }
        acc = vaddq_s32(vaddq_s32(acc, t), vaddq_s32(u, v));
    }
#endif
    for (; i + 16u <= n; i += 16u) {
        int8x16_t x = vreinterpretq_s8_u8(vld1q_u8(a + i));
        int8x16_t y = vreinterpretq_s8_u8(vld1q_u8(b + i));
#if defined(__ARM_FEATURE_DOTPROD)
        acc = vdotq_s32(acc, x, y);
#else
        acc = vpadalq_s16(acc, vmull_s8(vget_low_s8(x), vget_low_s8(y)));
        acc = vpadalq_s16(acc, vmull_high_s8(x, y));
#endif
    }
    sum = vaddvq_s32(acc);
#elif defined(CINT_SIMD_BODY_WASM128)
    v128_t acc = wasm_i32x4_splat(0);
    for (; i + 16u <= n; i += 16u) {
        v128_t x = wasm_v128_load(a + i), y = wasm_v128_load(b + i);
        acc = wasm_i32x4_add(acc, wasm_i32x4_extadd_pairwise_i16x8(wasm_i16x8_extmul_low_i8x16(x, y)));
        acc = wasm_i32x4_add(acc, wasm_i32x4_extadd_pairwise_i16x8(wasm_i16x8_extmul_high_i8x16(x, y)));
    }
    sum = wasm_i32x4_extract_lane(acc, 0) + wasm_i32x4_extract_lane(acc, 1)
        + wasm_i32x4_extract_lane(acc, 2) + wasm_i32x4_extract_lane(acc, 3);
#elif defined(CINT_SIMD_BODY_AVX2)
    __m256i wide = _mm256_setzero_si256();
    __m128i acc;
    for (; i + 16u <= n; i += 16u) {
        __m128i x, y;
        memcpy(&x, a + i, 16u);
        memcpy(&y, b + i, 16u);
        wide = _mm256_add_epi32(wide, _mm256_madd_epi16(_mm256_cvtepi8_epi16(x), _mm256_cvtepi8_epi16(y)));
    }
    acc = _mm_add_epi32(_mm256_castsi256_si128(wide), _mm256_extracti128_si256(wide, 1));
    acc = _mm_add_epi32(acc, _mm_srli_si128(acc, 8));
    sum = _mm_cvtsi128_si32(_mm_add_epi32(acc, _mm_srli_si128(acc, 4)));
#elif defined(CINT_SIMD_BODY_SSE2) || defined(CINT_SIMD_BODY_SSSE3)
    __m128i acc = _mm_setzero_si128();
    for (; i + 16u <= n; i += 16u) {
        __m128i x, y, sx, sy;
        memcpy(&x, a + i, 16u);
        memcpy(&y, b + i, 16u);
        sx = _mm_cmpgt_epi8(_mm_setzero_si128(), x);
        sy = _mm_cmpgt_epi8(_mm_setzero_si128(), y);
        acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_unpacklo_epi8(x, sx), _mm_unpacklo_epi8(y, sy)));
        acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_unpackhi_epi8(x, sx), _mm_unpackhi_epi8(y, sy)));
    }
#if defined(CINT_SIMD_BODY_SSSE3)
    acc = _mm_hadd_epi32(acc, acc);
    sum = _mm_cvtsi128_si32(_mm_hadd_epi32(acc, acc));
#else
    acc = _mm_add_epi32(acc, _mm_srli_si128(acc, 8));
    sum = _mm_cvtsi128_si32(_mm_add_epi32(acc, _mm_srli_si128(acc, 4)));
#endif
#endif
    if (i < n) sum += cint_simd_portable_i8(a + i, b + i, n - i);
    return sum;
}

/* With n <= 65536 the sum of absolute I16 products is at most 2^46.
 * On x86 a PMADDWD pair lies in [-2^31 + 65536, 2^31]. The only
 * wrapped result, INT32_MIN, means +2^31 (two MIN * MIN products).
 * Clear its sign extension when widening the pairs into I64. */
CINT_SIMD_TARGET static inline int64_t cint_simd_dot_i16(const unsigned char *a, const unsigned char *b, size_t n)
{
    int64_t sum = 0;
    size_t i = 0u;
#if defined(CINT_SIMD_BODY_NEON)
    int64x2_t acc = vdupq_n_s64(0);
    for (; i + 8u <= n; i += 8u) {
        int16x8_t x = vreinterpretq_s16_u8(vld1q_u8(a + 2u * i));
        int16x8_t y = vreinterpretq_s16_u8(vld1q_u8(b + 2u * i));
        acc = vpadalq_s32(acc, vmull_s16(vget_low_s16(x), vget_low_s16(y)));
        acc = vpadalq_s32(acc, vmull_high_s16(x, y));
    }
    sum = vaddvq_s64(acc);
#elif defined(CINT_SIMD_BODY_WASM128)
    v128_t acc = wasm_i64x2_splat(0);
    for (; i + 8u <= n; i += 8u) {
        v128_t x = wasm_v128_load(a + 2u * i), y = wasm_v128_load(b + 2u * i);
        v128_t lo = wasm_i32x4_extmul_low_i16x8(x, y), hi = wasm_i32x4_extmul_high_i16x8(x, y);
        acc = wasm_i64x2_add(acc, wasm_i64x2_extend_low_i32x4(lo));
        acc = wasm_i64x2_add(acc, wasm_i64x2_extend_high_i32x4(lo));
        acc = wasm_i64x2_add(acc, wasm_i64x2_extend_low_i32x4(hi));
        acc = wasm_i64x2_add(acc, wasm_i64x2_extend_high_i32x4(hi));
    }
    sum = wasm_i64x2_extract_lane(acc, 0) + wasm_i64x2_extract_lane(acc, 1);
#elif defined(CINT_SIMD_BODY_AVX2)
    __m256i wide = _mm256_setzero_si256();
    __m128i acc;
    for (; i + 16u <= n; i += 16u) {
        __m256i x, y, pairs, sign;
        memcpy(&x, a + 2u * i, 32u);
        memcpy(&y, b + 2u * i, 32u);
        pairs = _mm256_madd_epi16(x, y);
        sign = _mm256_xor_si256(_mm256_srai_epi32(pairs, 31), _mm256_cmpeq_epi32(pairs, _mm256_set1_epi32(INT32_MIN)));
        wide = _mm256_add_epi64(wide, _mm256_unpacklo_epi32(pairs, sign));
        wide = _mm256_add_epi64(wide, _mm256_unpackhi_epi32(pairs, sign));
    }
    acc = _mm_add_epi64(_mm256_castsi256_si128(wide), _mm256_extracti128_si256(wide, 1));
    sum = _mm_cvtsi128_si64(_mm_add_epi64(acc, _mm_srli_si128(acc, 8)));
#elif defined(CINT_SIMD_BODY_SSE2) || defined(CINT_SIMD_BODY_SSSE3)
    __m128i acc = _mm_setzero_si128();
    for (; i + 8u <= n; i += 8u) {
        __m128i x, y, pairs, sign;
        memcpy(&x, a + 2u * i, 16u);
        memcpy(&y, b + 2u * i, 16u);
        pairs = _mm_madd_epi16(x, y);
        sign = _mm_xor_si128(_mm_srai_epi32(pairs, 31), _mm_cmpeq_epi32(pairs, _mm_set1_epi32(INT32_MIN)));
        acc = _mm_add_epi64(acc, _mm_unpacklo_epi32(pairs, sign));
        acc = _mm_add_epi64(acc, _mm_unpackhi_epi32(pairs, sign));
    }
    sum = _mm_cvtsi128_si64(_mm_add_epi64(acc, _mm_srli_si128(acc, 8)));
#endif
    if (i < n) sum += cint_simd_portable_i16(a + 2u * i, b + 2u * i, n - i);
    return sum;
}

/* Total decode (TR-VAL-4). A PT4 field 10 maps to zero. Adding 121
 * to a valid signed PT5 byte biases each balanced digit by one.
 * Invalid PT5 bytes map to a row of zeros. No validation is elided. */
#define CINT_TRIT4(v) (((v) & 1) ? 1 - ((v) & 2) : 0)
#define CINT_ROW4(v) { CINT_TRIT4(v), CINT_TRIT4((v) >> 2), CINT_TRIT4((v) >> 4), CINT_TRIT4((v) >> 6) }
#define CINT_BIAS5(v) (((v) + 121) % 256)
#define CINT_TRIT5(v, d) (CINT_BIAS5(v) < 243 ? (CINT_BIAS5(v) / (d)) % 3 - 1 : 0)
#define CINT_ROW5(v) { CINT_TRIT5(v, 1), CINT_TRIT5(v, 3), CINT_TRIT5(v, 9), CINT_TRIT5(v, 27), CINT_TRIT5(v, 81) }
#define CINT_FOUR(F, v) F(v), F((v) + 1), F((v) + 2), F((v) + 3)
#define CINT_ROWS(F, v) CINT_FOUR(F, v), CINT_FOUR(F, (v) + 4), CINT_FOUR(F, (v) + 8), CINT_FOUR(F, (v) + 12)
#define CINT_TABLE(F) { CINT_ROWS(F, 0), CINT_ROWS(F, 16), CINT_ROWS(F, 32), CINT_ROWS(F, 48), \
                        CINT_ROWS(F, 64), CINT_ROWS(F, 80), CINT_ROWS(F, 96), CINT_ROWS(F, 112), \
                        CINT_ROWS(F, 128), CINT_ROWS(F, 144), CINT_ROWS(F, 160), CINT_ROWS(F, 176), \
                        CINT_ROWS(F, 192), CINT_ROWS(F, 208), CINT_ROWS(F, 224), CINT_ROWS(F, 240) }
static const int8_t cint_trits4[256][4] = CINT_TABLE(CINT_ROW4);
static const int8_t cint_trits5[256][5] = CINT_TABLE(CINT_ROW5);
#undef CINT_TABLE
#undef CINT_ROWS
#undef CINT_FOUR
#undef CINT_ROW5
#undef CINT_TRIT5
#undef CINT_BIAS5
#undef CINT_ROW4
#undef CINT_TRIT4

#if !defined(CINT_SIMD_BODY_PORTABLE)
/* Full 64-trit blocks only. The sum of magnitudes fits in 24 signed
 * bits through 65520 trits, and in I32 at the helper limit of 65536. */
CINT_SIMD_TARGET static inline int32_t cint_simd_pt4_blocks(const unsigned char *packed,
                                                         const unsigned char *x, size_t n)
{
#if defined(CINT_SIMD_BODY_AVX2) || defined(CINT_SIMD_BODY_SSSE3) || defined(CINT_SIMD_BODY_SSE2)
    __m128i acc;
    size_t i;
#if defined(CINT_SIMD_BODY_AVX2) || defined(CINT_SIMD_BODY_SSSE3)
    /* Each nibble selects two trits biased by one. PMADDUBSW on these
     * weights and signed x stays in [-512,508], even at x = -128.
     * Subtract the pair sums of x to remove the bias before widening. */
    const __m128i first = _mm_setr_epi8(1,2,1,0, 1,2,1,0, 1,2,1,0, 1,2,1,0);
    const __m128i second = _mm_setr_epi8(1,1,1,1, 2,2,2,2, 1,1,1,1, 0,0,0,0);
#if defined(CINT_SIMD_BODY_AVX2)
    __m256i wide = _mm256_setzero_si256();
    for (i = 0; i < n; i += 64u) {
        __m128i p;
        __m256i v, a, b, lo, hi, x0, x1, w0, w1, t;
        memcpy(&p, packed + i / 4u, 16u);
        v = _mm256_cvtepu8_epi16(p);
        v = _mm256_and_si256(_mm256_or_si256(v, _mm256_slli_epi16(v, 4)), _mm256_set1_epi8(15));
        a = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(first), v);
        b = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(second), v);
        lo = _mm256_unpacklo_epi8(a, b);
        hi = _mm256_unpackhi_epi8(a, b);
        w0 = _mm256_permute2x128_si256(lo, hi, 0x20);
        w1 = _mm256_permute2x128_si256(lo, hi, 0x31);
        memcpy(&x0, x + i, 32u);
        memcpy(&x1, x + i + 32u, 32u);
        t = _mm256_add_epi16(_mm256_maddubs_epi16(w0, x0), _mm256_maddubs_epi16(w1, x1));
        t = _mm256_sub_epi16(t, _mm256_maddubs_epi16(_mm256_set1_epi8(1), x0));
        t = _mm256_sub_epi16(t, _mm256_maddubs_epi16(_mm256_set1_epi8(1), x1));
        wide = _mm256_add_epi32(wide, _mm256_madd_epi16(t, _mm256_set1_epi16(1)));
    }
    acc = _mm_add_epi32(_mm256_castsi256_si128(wide), _mm256_extracti128_si256(wide, 1));
#else
    acc = _mm_setzero_si128();
    for (i = 0; i < n; i += 32u) {
        int64_t raw;
        __m128i p, v, a, b, x0, x1, t;
        memcpy(&raw, packed + i / 4u, sizeof raw);
        p = _mm_cvtsi64_si128(raw);
        v = _mm_and_si128(_mm_unpacklo_epi8(p, _mm_srli_epi16(p, 4)), _mm_set1_epi8(15));
        a = _mm_shuffle_epi8(first, v);
        b = _mm_shuffle_epi8(second, v);
        memcpy(&x0, x + i, 16u);
        memcpy(&x1, x + i + 16u, 16u);
        t = _mm_add_epi16(_mm_maddubs_epi16(_mm_unpacklo_epi8(a, b), x0),
                          _mm_maddubs_epi16(_mm_unpackhi_epi8(a, b), x1));
        t = _mm_sub_epi16(t, _mm_maddubs_epi16(_mm_set1_epi8(1), x0));
        t = _mm_sub_epi16(t, _mm_maddubs_epi16(_mm_set1_epi8(1), x1));
        acc = _mm_add_epi32(acc, _mm_madd_epi16(t, _mm_set1_epi16(1)));
    }
#endif
#else
    /* Replicate each byte four times. The low plane marks nonzero
     * fields and the high plane gives their sign. Both 00 and 10 are zero. */
    const __m128i one = _mm_set1_epi32(0x40100401);
    const __m128i mask = _mm_or_si128(one, _mm_slli_epi16(one, 1));
    acc = _mm_setzero_si128();
    for (i = 0; i < n; i += 16u) {
        int32_t raw;
        __m128i p, v, neg, w, a, sign;
        memcpy(&raw, packed + i / 4u, 4u);
        p = _mm_cvtsi32_si128(raw);
        p = _mm_unpacklo_epi8(p, p);
        v = _mm_and_si128(_mm_unpacklo_epi16(p, p), mask);
        neg = _mm_cmpeq_epi8(v, mask);
        w = _mm_sub_epi8(neg, _mm_cmpeq_epi8(v, one));
        memcpy(&a, x + i, 16u);
        sign = _mm_cmpgt_epi8(_mm_setzero_si128(), a);
        acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_unpacklo_epi8(w, neg), _mm_unpacklo_epi8(a, sign)));
        acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_unpackhi_epi8(w, neg), _mm_unpackhi_epi8(a, sign)));
    }
#endif
    acc = _mm_add_epi32(acc, _mm_srli_si128(acc, 8));
    return _mm_cvtsi128_si32(_mm_add_epi32(acc, _mm_srli_si128(acc, 4)));
#elif defined(CINT_SIMD_BODY_NEON)
    /* Deinterleave activations by trit position. Each lookup selects the signed
     * weight (00,01,10,11 -> 0,+1,0,-1); even -128 stays in the wide product. */
    static const int8_t decode[16] = {0, 1, 0, -1};
    int8x16_t lut = vld1q_s8(decode);
    uint8x16_t mask = vdupq_n_u8(3);
    int32x4_t acc[4] = {vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0)};
    for (size_t i = 0u; i < n; i += 64u) {
        uint8x16_t b = vld1q_u8(packed + i / 4u);
        uint8x16x4_t a = vld4q_u8(x + i);
        uint8x16_t code[4] = {vandq_u8(b, mask), vandq_u8(vshrq_n_u8(b, 2), mask),
                              vandq_u8(vshrq_n_u8(b, 4), mask), vshrq_n_u8(b, 6)};
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0u; j < 4u; j++) {
            int8x16_t w = vqtbl1q_s8(lut, code[j]), y = vreinterpretq_s8_u8(a.val[j]);
#if defined(__ARM_FEATURE_DOTPROD)
            acc[j] = vdotq_s32(acc[j], w, y);
#else
            int16x8_t p = vmull_s8(vget_low_s8(w), vget_low_s8(y));
            acc[j] = vpadalq_s16(acc[j], vmlal_high_s8(p, w, y));
#endif
        }
    }
    return vaddvq_s32(vaddq_s32(vaddq_s32(acc[0], acc[1]), vaddq_s32(acc[2], acc[3])));
#elif defined(CINT_SIMD_BODY_WASM128)
    /* Each nibble indexes two trits. Zip the first and second trits, then
     * the low and high pairs, so activations can be loaded in row order. */
    v128_t first = wasm_i8x16_make(0, 1, 0, -1, 0, 1, 0, -1, 0, 1, 0, -1, 0, 1, 0, -1);
    v128_t second = wasm_i8x16_make(0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, -1, -1, -1, -1);
    v128_t acc = wasm_i32x4_splat(0);
    for (size_t i = 0u; i < n; i += 64u) {
        v128_t b = wasm_v128_load(packed + i / 4u);
        v128_t nibble[2] = {wasm_v128_and(b, wasm_i8x16_splat(15)), wasm_u8x16_shr(b, 4)};
        v128_t pair[2][2];
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0u; j < 2u; j++) {
            v128_t a = wasm_i8x16_swizzle(first, nibble[j]), c = wasm_i8x16_swizzle(second, nibble[j]);
            pair[0][j] = wasm_i8x16_shuffle(a, c, 0,16,1,17,2,18,3,19,4,20,5,21,6,22,7,23);
            pair[1][j] = wasm_i8x16_shuffle(a, c, 8,24,9,25,10,26,11,27,12,28,13,29,14,30,15,31);
        }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0u; j < 2u; j++) {
            v128_t w[2] = {wasm_i16x8_shuffle(pair[j][0], pair[j][1], 0,8,1,9,2,10,3,11),
                           wasm_i16x8_shuffle(pair[j][0], pair[j][1], 4,12,5,13,6,14,7,15)};
            for (unsigned k = 0u; k < 2u; k++) {
                v128_t y = wasm_v128_load(x + i + j * 32u + k * 16u);
                v128_t p = wasm_i16x8_add(wasm_i16x8_extmul_low_i8x16(w[k], y), wasm_i16x8_extmul_high_i8x16(w[k], y));
                acc = wasm_i32x4_add(acc, wasm_i32x4_extadd_pairwise_i16x8(p));
            }
        }
    }
    return wasm_i32x4_extract_lane(acc, 0) + wasm_i32x4_extract_lane(acc, 1)
         + wasm_i32x4_extract_lane(acc, 2) + wasm_i32x4_extract_lane(acc, 3);
#endif
}
#endif
#undef CINT_SIMD_TARGET

/* Preserve the portable table walk and the radix-3 PT5 path. */
static inline int64_t cint_simd_table_dot(const unsigned char *packed, unsigned group, const unsigned char *x, size_t n)
{
    unsigned char tile[240];
    int32_t sum = 0;
    while (n != 0u) {
        size_t m = n < sizeof tile ? n : sizeof tile;
        size_t i;
        if (group == 4u) {
            for (i = 0u; i < m; i += 4u) memcpy(tile + i, cint_trits4[*packed++], 4u);
        } else {
            for (i = 0u; i < m; i += 5u) memcpy(tile + i, cint_trits5[*packed++], 5u);
        }
        sum += cint_simd_dot_i8(tile, x, m);
        x += m;
        n -= m;
    }
    return sum;
}

/* The final byte can contain live trits outside the slice. Read only
 * the selected lanes, including at a 65520-trit accumulator boundary. */
static inline int64_t cint_simd_tdot_i8(const unsigned char *packed, unsigned group, const unsigned char *x, size_t n)
{
#if !defined(CINT_SIMD_BODY_PORTABLE)
    if (group == 4u) {
        size_t i = n - n % 64u;
        int32_t sum = i == 0u ? 0 : cint_simd_pt4_blocks(packed, x, i);
        for (; i + 4u <= n; i += 4u)
            sum += cint_simd_portable_i8((const unsigned char *)cint_trits4[packed[i / 4u]], x + i, 4u);
        if (i < n) sum += cint_simd_portable_i8((const unsigned char *)cint_trits4[packed[i / 4u]], x + i, n - i);
        return sum;
    }
#endif
    return cint_simd_table_dot(packed, group, x, n);
}
#endif
#endif
