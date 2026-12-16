/* SPEC-05 TR-PT4, TR-PT5, TR-VAL-4 and TR-DOT-5. Build with rt/cint_rt.c. */
#include "cint_ternary.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(ok) do { if (!(ok)) { fprintf(stderr, "packed test failed at line %d\n", __LINE__); exit(1); } } while (0)

static const cint_site_info sites[] = {{0u, 0u, NULL}, {1u, 1u, "tdot"}};
static const cint_module module = {"tdot.ci", 7u, 2u, sites};
static const cint_module *const modules[] = {&module};
static const cint_program program = {1u, 0u, modules, NULL};
static const cint_site site = {0u, 1u};

static cint_vdesc view(void *base, int64_t n)
{
    cint_vdesc v = {0};
    v.base = base;
    v.rank = 1;
    v.shape[0] = n;
    v.stride[0] = 1;
    return v;
}

static void dot(cint_ctx *ctx, unsigned group, const cint_vdesc *w, const cint_vdesc *x, int64_t expected)
{
    int32_t out = 12345;
    bool ok = cint_tdot_i32(ctx, site, group, w, x, &out);
    if (expected >= INT32_MIN && expected <= INT32_MAX) {
        REQUIRE(ok && out == expected);
    } else {
        /* The overflow fixtures need exactly five two's-complement bytes.
         * Check their canonical Z encoding, the operand, limit and operation. */
        const char *op = group == 4u ? "tdot.checked.pt4.i8" : "tdot.checked.pt5.i8";
        uint32_t limit = expected < 0 ? (uint32_t)INT32_MIN : (uint32_t)INT32_MAX;
        static const uint8_t prefix[] = {CINT_TAG_Z, 5, 0, 0, 0};
        cint_fault_record rec;
        REQUIRE(!ok && out == 12345 && cint_ctx_fault(ctx, &rec) == CINT_OK);
        REQUIRE(rec.code == CINT_E_OVERFLOW && rec.operation_len == strlen(op) && !memcmp(rec.operation, op, strlen(op)));
        REQUIRE(rec.operand_count == 1 && rec.operands[0].len == 9 && rec.operands[0].bytes[0] == CINT_TAG_I64);
        REQUIRE(rec.has_exact && rec.exact.len == 10 && !memcmp(rec.exact.bytes, prefix, sizeof prefix));
        REQUIRE(rec.has_limit && rec.limit.len == 5 && rec.limit.bytes[0] == CINT_TAG_I32);
        for (unsigned i = 0; i < 8; ++i) {
            REQUIRE(rec.operands[0].bytes[i + 1] == (uint8_t)((uint64_t)x->shape[0] >> (8u * i)));
            if (i < 5u) REQUIRE(rec.exact.bytes[i + 5] == (uint8_t)((uint64_t)expected >> (8u * i)));
            if (i < 4u) REQUIRE(rec.limit.bytes[i + 1] == (uint8_t)(limit >> (8u * i)));
        }
        REQUIRE(cint_ctx_clear_fault(ctx) == CINT_OK);
    }
}

static void encodings(cint_ctx *ctx, unsigned group)
{
    int8_t digits[256][5] = {{0}};
    unsigned count = group == 4u ? 81u : 243u;
    for (unsigned k = 0; k < count; ++k) {
        unsigned char data[3] = {0x12u, 0u, 0x34u};
        int8_t trits[5];
        int want = 0, power = 1;
        unsigned code = k;
        for (unsigned j = 0; j < group; ++j) {
            int t = (int)(code % 3u) - 1;
            trits[j] = (int8_t)t;
            want += (group == 4u && t < 0 ? 3 : t) * power;
            power *= group == 4u ? 4 : 3;
            code /= 3u;
            cint_pt_set(data, group, group + j, trits[j]);
        }
        REQUIRE(data[0] == 0x12u && data[1] == (unsigned char)want && data[2] == 0x34u);
        memcpy(digits[(unsigned char)want], trits, group);
        for (unsigned j = 0; j < group; ++j) {
            REQUIRE(cint_pt_get(data, group, group + j) == trits[j]);
            for (int replacement = -1; replacement <= 1; ++replacement) {
                cint_pt_set(data, group, group + j, (int8_t)replacement);
                for (unsigned q = 0; q < group; ++q)
                    REQUIRE(cint_pt_get(data, group, group + q) == (q == j ? replacement : trits[q]));
            }
            cint_pt_set(data, group, group + j, trits[j]);
        }
    }
    /* The 13 unused PT5 bytes retain zero rows. For PT4 we expect field
     * 10 to map to zero without changing its neighbors, even on invalid bytes. */
    for (unsigned k = 0; k < 256u; ++k) {
        static const int fields[] = {0, 1, 0, -1};
        unsigned char byte = (unsigned char)k;
        int8_t basis[5] = {0};
        cint_vdesc w = view(&byte, group), x = view(basis, group);
        for (unsigned j = 0; j < group; ++j) {
            int t = group == 4u ? fields[(k >> (2u * j)) & 3u] : digits[k][j];
            REQUIRE(cint_pt_get(&byte, group, j) == t);
            basis[j] = -128;
            dot(ctx, group, &w, &x, -128 * t);
            basis[j] = 0;
        }
    }
    REQUIRE(cint_pt_bytes(0, group) == 0 && cint_pt_bytes(group, group) == 1 && cint_pt_bytes(group + 1u, group) == 2);
}

/* Allocate exact extents so ASan detects any load past either end. Live
 * trits in the last byte all have value +1, including those outside w. */
static void tails(cint_ctx *ctx, unsigned group)
{
    cint_vdesc empty = view(NULL, 0);
    dot(ctx, group, &empty, &empty, 0);
    for (unsigned n = 1; n <= 63u; ++n) {
        size_t bytes = (n + group - 1u) / group;
        unsigned char *packed = malloc(bytes);
        int8_t *data = malloc(n);
        cint_vdesc w = view(packed, n), x = view(data, n);
        REQUIRE(packed && data);
        memset(packed, group == 4u ? 0x55 : 121, bytes);
        memset(data, 128, n);
        dot(ctx, group, &w, &x, -128 * (int64_t)n);
        x.origin = n - 1u;
        x.stride[0] = -1;
        dot(ctx, group, &w, &x, -128 * (int64_t)n);
        free(packed);
        free(data);
    }
}

/* TDOT-07 through TDOT-10 and cancellation after a prefix of +2^31. */
static void extremes(cint_ctx *ctx, unsigned group)
{
    const unsigned n = 16777216u, m = 16909320u;
    size_t bytes = (m + group) / group;
    unsigned char *packed = malloc(bytes);
    int8_t *data = malloc(m + 1u);
    cint_vdesc w = view(packed, n - 1u), x = view(data, n - 1u);
    REQUIRE(packed && data);
    memset(packed, group == 4u ? 0xff : 135, bytes);
    memset(data, 128, m + 1u);
    dot(ctx, group, &w, &x, 2147483520);
    w.shape[0] = x.shape[0] = n;
    dot(ctx, group, &w, &x, INT64_C(2147483648));
    w.shape[0] = x.shape[0] = n + 1u;
    data[n] = 1;
    dot(ctx, group, &w, &x, INT32_MAX);
    memset(packed, group == 4u ? 0x55 : 121, bytes);
    data[n] = -1;
    dot(ctx, group, &w, &x, -INT64_C(2147483649));
    w.shape[0] = x.shape[0] = n;
    dot(ctx, group, &w, &x, INT32_MIN);
    memset(data, 127, m + 1u);
    w.shape[0] = x.shape[0] = m;
    dot(ctx, group, &w, &x, 2147483640);
    w.shape[0] = x.shape[0] = m + 1u;
    dot(ctx, group, &w, &x, INT64_C(2147483767));
    free(packed);
    free(data);
}

int main(void)
{
    cint_ctx_config config = {0};
    cint_ctx *ctx = NULL;
    config.size = (uint32_t)sizeof config;
    config.program = &program;
    REQUIRE(cint_ctx_create(&config, &ctx) == CINT_OK);
    for (unsigned group = 4u; group <= 5u; ++group) {
        encodings(ctx, group);
        tails(ctx, group);
        extremes(ctx, group);
    }
    cint_ctx_destroy(ctx);
    puts("PASS PT4 and PT5 encodings, replacements, raw bytes, tails, exact dots and overflow records");
    return 0;
}
