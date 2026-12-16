/* Standalone PT4 differential and optional --bench. Link rt/cint_rt.c as
 * a separate translation unit with the same CINT_SIMD_BODY_* and no LTO. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "cint_ternary.h"
#include "cint_simd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#ifndef CINT_SIMD_DOT
#error Select an explicit SIMD body
#endif

#define REQUIRE(ok) do { if (!(ok)) { fprintf(stderr, "PT4 line %d, case %u\n", __LINE__, cases); exit(1); } } while (0)
#define SEED 141421u
#define MAX_N 131073u
#define TRIALS 7u
#define WORK (1u << 25)

static const cint_site_info sites[] = {{0u, 0u, NULL}, {1u, 1u, "tdot"}};
static const cint_module module = {"tdot.ci", 7u, 2u, sites};
static const cint_module *const modules[] = {&module};
static const cint_program program = {1u, 0u, modules, NULL};
static const cint_site site = {0u, 1u};

static unsigned char packed[(MAX_N + 3u) / 4u];
static int8_t activation[MAX_N], dense[MAX_N];
static uint32_t state = SEED;
static uint64_t digest = UINT64_C(0xcbf29ce484222325);
static unsigned cases;

static unsigned sample(void)
{
    state = state * 1664525u + 1013904223u;
    return state >> 24;
}

static cint_vdesc view(void *base, unsigned origin, unsigned n)
{
    cint_vdesc v = {0};
    v.base = base;
    v.origin = origin;
    v.rank = 1;
    v.shape[0] = n;
    v.stride[0] = 1;
    return v;
}

/* A field contributes its low bit times its sign. Both 00 and 10 give
 * zero. Read exactly n trits, independently of the runtime's decoders. */
static int32_t scalar(const unsigned char *w, const int8_t *x, unsigned n)
{
    int32_t sum = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned field = (unsigned)w[i / 4u] >> (2u * (i % 4u));
        sum += (int)(field & 1u) * (1 - (int)(field & 2u)) * x[i];
    }
    return sum;
}

/* End both arrays at the last byte read. A load into the next byte is
 * visible to ASan even for a partial last group. */
static void check(cint_ctx *ctx, unsigned n)
{
    unsigned offset = (unsigned)sizeof packed - (n + 3u) / 4u;
    cint_vdesc w = view(packed, 4u * offset, n);
    cint_vdesc x = view(activation, MAX_N - n, n);
    int32_t expected = scalar(packed + offset, activation + MAX_N - n, n);
    int32_t got = INT32_MIN;
    REQUIRE(cint_tdot_i32(ctx, site, 4u, &w, &x, &got));
    if (got != expected) {
        fprintf(stderr, "n %u seed state %u expected %ld got %ld\n", n, (unsigned)state, (long)expected, (long)got);
        exit(1);
    }
    for (unsigned j = 0; j < 4u; ++j) {
        digest ^= ((uint32_t)got >> (8u * j)) & 255u;
        digest *= UINT64_C(1099511628211);
    }
    ++cases;
}

static void qualify(cint_ctx *ctx)
{
    static const unsigned sizes[] = {1023, 1024, 1025, 2048, 4095, 4096, 4097, 8192, 16384, 32768,
                                     65519, 65520, 65521, 65535, 65536, 65537, 131039, 131040, 131041, MAX_N};
    unsigned pairs = 0;
    /* Isolate every trit of every raw byte, including invalid fields.
     * Negating -128 must produce +128 in a widened lane. */
    for (unsigned byte = 0; byte < 256u; ++byte) {
        memset(packed + sizeof packed - 64u, (int)byte, 64u);
        for (unsigned k = MAX_N - 256u; k < MAX_N; ++k) {
            activation[k] = -128;
            check(ctx, 256u);
            activation[k] = 0;
        }
    }
    memset(activation, 128, sizeof activation);
    memset(packed, 255, sizeof packed);
    for (unsigned n = 0; n <= 513u; ++n) check(ctx, n);
    for (size_t j = 0; j < sizeof sizes / sizeof sizes[0]; ++j) check(ctx, sizes[j]);
    /* Regenerate both inputs, varying alignment, chunk count and tail. */
    for (unsigned n = 0; pairs < 100000000u;) {
        if (n > 100000000u - pairs) n = 100000000u - pairs;
        for (size_t j = sizeof packed - (n + 3u) / 4u; j < sizeof packed; ++j) packed[j] = (unsigned char)sample();
        for (unsigned j = MAX_N - n; j < MAX_N; ++j) activation[j] = (int8_t)((int)sample() - 128);
        check(ctx, n);
        pairs += n;
        if (n < 513u) ++n;
        else {
            n = sample() << 9;
            n += sample() << 1;
            n += 1u + (sample() & 1u);
        }
    }
    printf("PT4 %s seed %u pairs %u cases %u digest %016llx\n", CINT_SIMD_FEATURE, SEED, pairs, cases,
           (unsigned long long)digest);
}

static uint64_t now_ns(void)
{
#ifdef _WIN32
    LARGE_INTEGER counter, frequency;
    REQUIRE(QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&counter));
    uint64_t ticks = (uint64_t)counter.QuadPart, hz = (uint64_t)frequency.QuadPart;
    return (ticks / hz) * 1000000000u + (ticks % hz) * 1000000000u / hz;
#else
    struct timespec t;
    REQUIRE(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
#endif
}

static uint64_t elapsed(cint_ctx *ctx, unsigned n, bool use_pt4, int32_t expected)
{
    cint_vdesc w = view(packed, 0, n), d = view(dense, 0, n), x = view(activation, 0, n);
    unsigned calls = WORK / n;
    int32_t out = INT32_MIN;
    uint64_t start = now_ns();
    if (use_pt4) {
        for (unsigned i = 0; i < calls; ++i)
            REQUIRE(cint_tdot_i32(ctx, site, 4u, &w, &x, &out));
    } else {
        for (unsigned i = 0; i < calls; ++i)
            REQUIRE(cint_reduce_i32(ctx, site, CINT_REDUCE_DOT, CINT_TAG_I8, &d, &x, false, 0, &out));
    }
    uint64_t end = now_ns();
    REQUIRE(end > start && out == expected);
    return end - start;
}

static uint64_t median(uint64_t *v)
{
    for (unsigned i = 1; i < TRIALS; ++i) {
        uint64_t a = v[i];
        unsigned j = i;
        while (j && v[j - 1] > a) {
            v[j] = v[j - 1];
            --j;
        }
        v[j] = a;
    }
    return v[TRIALS / 2u];
}

static void rate(const char *name, uint64_t num, uint64_t den)
{
    unsigned long long scaled = (num * 1000u + den / 2u) / den;
    printf(" %s=%llu.%03llu", name, scaled / 1000u, scaled % 1000u);
}

/* Reuse one warm row in each format. Effective GB/s counts logical input
 * bytes (one packed byte per four trits plus one I8 per activation). */
static void bench(cint_ctx *ctx, unsigned n)
{
    uint64_t pt[TRIALS], i8[TRIALS];
    state = SEED;
    memset(packed, 0, sizeof packed);
    for (unsigned i = 0; i < n; ++i) {
        dense[i] = (int8_t)((int)(sample() % 3u) - 1);
        packed[i / 4u] |= (unsigned char)(((unsigned)dense[i] & 3u) << (2u * (i % 4u)));
        activation[i] = (int8_t)((int)sample() - 128);
    }
    int32_t expected = scalar(packed, activation, n);
    /* Discard one warmup pair, then alternate order in the measured pairs. */
    (void)elapsed(ctx, n, false, expected);
    (void)elapsed(ctx, n, true, expected);
    for (unsigned j = 0; j < TRIALS; ++j) {
        if (j % 2u) i8[j] = elapsed(ctx, n, false, expected);
        pt[j] = elapsed(ctx, n, true, expected);
        if (!(j % 2u)) i8[j] = elapsed(ctx, n, false, expected);
    }
    uint64_t p = median(pt), d = median(i8);
    printf("n=%u calls=%u trials=%u pt4_ns=%llu dense_ns=%llu", n, WORK / n, TRIALS,
           (unsigned long long)p, (unsigned long long)d);
    rate("pt4_GMAC/s", WORK, p);
    rate("effective_GB/s", WORK + WORK / 4u, p);
    rate("dense_GMAC/s", WORK, d);
    rate("pt4/dense", d, p);
    putchar('\n');
}

int main(int argc, char **argv)
{
    cint_ctx_config config = {0};
    cint_ctx *ctx = NULL;
    REQUIRE(argc == 1 || (argc == 2 && strcmp(argv[1], "--bench") == 0));
    config.size = (uint32_t)sizeof config;
    config.program = &program;
    REQUIRE(cint_ctx_create(&config, &ctx) == CINT_OK);
    REQUIRE(cint_rt_entry_begin(ctx, site, CINT_FUEL_UNBOUNDED, 8) == CINT_OK);
    qualify(ctx);
    if (argc == 2) {
        bench(ctx, 256u);
        bench(ctx, 4096u);
        bench(ctx, 65536u);
    }
    REQUIRE(cint_rt_entry_end(ctx) == CINT_OK);
    cint_ctx_destroy(ctx);
    return 0;
}
