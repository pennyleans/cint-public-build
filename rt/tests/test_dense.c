/* test_dense.c: SIMD-1's contiguous path of the view routines against the walk (docs/design/notes/2026-11-13-simd-unit.md,
 * sections 4 and 5).
 *
 * rt/tests/test_rt.py compares the walk, the explicit portable body and that body with CINT_RT_DENSE_FLUSH 7.
 * All builds must print the same digest line.
 *
 * Each case calls cint_rt_reduce or cint_rt_equal on dense views in a fresh context, then makes the same call on a
 * twin: the same elements in the same order, three positions apart in a larger buffer, which only the walk reads. The
 * two calls must agree on the returned flag, the result (a sentinel first, so an unwritten result counts), the fuel
 * consumed and the canonical bytes of a fault record (cint_fault_encode). The dense call must also agree with the
 * value computed here in 64-bit arithmetic, where one fits. A view that is not dense goes through the same check, so
 * a view the path took by mistake would differ from that value. The cases:
 * - the boundary matrix: every operation the path takes (sum, sum_wrap, min and max with and without an initial
 *   value, count, dot, equal) and the ones it leaves to the walk (sum_sat, fold_checked add and mul). They run over
 *   I8, I16, I32, U8, U16 and U32 (and Bool for count), with elements at each type's minimum, maximum, 0, 1 and -1, and
 *   at counts 1, 2, 6, 7, 8, 14, 15, 63, 64, 65 and 200. Results are of the element's type, which overflow, and of 64
 *   bits;
 * - views of rank 1 to 4 with an origin, extents of 1 whose stride is anything, empty views, and views with one
 *   dimension's stride doubled, which are not dense; equal over fixed point of 8, 16 and 32 bits, which the path
 *   leaves to the walk;
 * - `seeds` seeded cases (default 4,000) of random type, operation, rank, extents, origin, padding and values.
 * Prints the helper mode, the flush, a digest of every outcome and the checks; exits 1 on a failed check.
 *
 * Usage: test_dense [seeds] or test_dense --perf for one timed sum of 2^27 I32 values.
 */
#include "cint_rt.h"
#include "cint_rt_host.h"
#include "cint_fixed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const cint_site_info d_sites[] = {{0u, 0u, NULL}, {1u, 1u, "reduce"}};
static const cint_module d_module = {"dense.ci", 3u, 2u, d_sites};
static const cint_module *const d_modules[] = {&d_module};
static const cint_program d_program = {1u, 0u, d_modules, NULL};
static const cint_site D_SITE = {0u, 1u};

#define SENTINEL 0xA5A5A5A5A5A5A5A5u
#define MAXN 400
#define OP_EQUAL 100u

static long g_checks;
static long g_failed;
static uint64_t g_hash = 0xcbf29ce484222325u;
static unsigned long g_cases;
static unsigned long g_dense;
static cint_fault_record g_rec;
static uint64_t g_seed = 0x5eed0001u;

static void check(int ok, const char *what, unsigned long id)
{
    g_checks++;
    if (!ok) {
        g_failed++;
        if (g_failed <= 40) fprintf(stderr, "FAIL case %lu: %s\n", id, what);
    }
}

static void mix(const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) {
        g_hash = (g_hash ^ b[i]) * 0x100000001b3u;
    }
}

static uint64_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return g_seed;
}

static unsigned width(uint32_t tag)
{
    return 8u << ((tag & 0x0fu) - 1u);
}

static bool is_signed(uint32_t tag)
{
    return (tag & 0xf0u) == 0x10u;
}

/* The canonical pattern of v as a value of tag: sign-extended or masked to 64 bits. */
static uint64_t pattern(uint32_t tag, int64_t v)
{
    unsigned w = width(tag);
    uint64_t m = w == 64u ? UINT64_MAX : (UINT64_C(1) << w) - 1u;
    uint64_t b = (uint64_t)v & m;
    if (is_signed(tag) && w < 64u && ((b >> (w - 1u)) & 1u) != 0u) b |= ~m;
    return b;
}

static int64_t lowest(uint32_t tag)
{
    return is_signed(tag) ? -(INT64_C(1) << (width(tag) - 1u)) : 0;
}

static int64_t highest(uint32_t tag)
{
    return is_signed(tag) ? (INT64_C(1) << (width(tag) - 1u)) - 1 : (INT64_C(1) << width(tag)) - 1;
}

static bool fits(uint32_t tag, int64_t v)
{
    if (width(tag) == 64u) return true;
    return v >= lowest(tag) && v <= highest(tag);
}

static void put(unsigned char *buf, size_t size, uint64_t at, int64_t v)
{
    uint64_t b = (uint64_t)v;
    memcpy(buf + at * size, &b, size);
}

static int64_t get(const unsigned char *buf, uint32_t tag, size_t size, uint64_t at)
{
    uint64_t b = 0u;
    memcpy(&b, buf + at * size, size);
    return (int64_t)pattern(tag, (int64_t)b);
}

/* One call on a fresh context: the flag, the result, the fuel and the record's bytes (lr of them). */
typedef struct outcome {
    bool ok;
    uint64_t out;
    int64_t fuel;
    uint8_t rec[512];
    size_t lr;
} outcome;

static cint_ctx *new_context(void)
{
    cint_ctx_config cfg;
    cint_ctx *ctx = NULL;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = &d_program;
    cfg.max_buffers = 1u;
    if (cint_ctx_create(&cfg, &ctx) != CINT_OK) {
        fprintf(stderr, "FAIL creating context\n");
        exit(1);
    }
    return ctx;
}

static void run(uint32_t op, uint32_t elem, uint32_t result, const cint_vdesc *xs, const cint_vdesc *ys,
                bool has, uint64_t init, outcome *o)
{
    cint_ctx *ctx = new_context();
    memset(o, 0, sizeof *o);
    o->out = SENTINEL;
    if (op == OP_EQUAL) {
        bool eq = false;
        o->ok = cint_rt_equal(ctx, D_SITE, elem, xs, ys, &eq);
        o->out = o->ok ? (eq ? 1u : 0u) : SENTINEL;
    } else {
        o->ok = cint_rt_reduce(ctx, D_SITE, op, elem, result, xs, ys, has, init, &o->out);
    }
    (void)cint_fuel_consumed(ctx, &o->fuel);
    if (!o->ok && cint_ctx_fault(ctx, &g_rec) == CINT_OK) {
        o->lr = cint_fault_encode(&g_rec, o->rec, sizeof o->rec);
    }
    cint_ctx_destroy(ctx);
}

static int same(const outcome *a, const outcome *b)
{
    return a->ok == b->ok && a->out == b->out && a->fuel == b->fuel && a->lr == b->lr &&
           a->lr <= sizeof a->rec && memcmp(a->rec, b->rec, a->lr) == 0;
}

/* A layout of n elements: rank, extents, and whether it is dense; strides are made from them. */
typedef struct layout {
    int64_t rank;
    int64_t shape[4];
    int64_t origin;
    int pad;     /* a dimension (0 to rank - 1) whose stride is doubled, or -1: dense */
    int64_t junk; /* the stride of an extent of 1 */
} layout;

static uint64_t count_of(const layout *l)
{
    uint64_t n = 1u;
    int64_t k;
    for (k = 0; k < l->rank; k++) n *= (uint64_t)l->shape[k];
    return n;
}

/* The view over buf with this layout, with every stride times `spread`; returns the position after the last element.
 * With spread 1 and no pad, the view is dense and element j (in walk order) is at origin + j. */
static uint64_t make_view(cint_vdesc *v, void *buf, const layout *l, int64_t origin, int64_t spread, int pad)
{
    int64_t step = 1, k;
    memset(v, 0, sizeof *v);
    v->base = buf;
    v->origin = origin;
    v->rank = l->rank;
    for (k = l->rank - 1; k >= 0; k--) {
        int64_t gap = k == pad ? 2 : 1;  /* a padded dimension holds its elements every other place */
        v->shape[k] = l->shape[k];
        v->stride[k] = l->shape[k] == 1 ? l->junk : step * spread * gap;
        step *= l->shape[k] * gap;
    }
    return (uint64_t)(origin + step * spread);
}

/* The position of element j in walk order of a view made by make_view. */
static uint64_t position(const cint_vdesc *v, uint64_t j)
{
    int64_t at = v->origin, k;
    for (k = v->rank - 1; k >= 0; k--) {
        int64_t e = v->shape[k];
        at += (int64_t)(j % (uint64_t)e) * (e == 1 ? 0 : v->stride[k]);
        j /= (uint64_t)e;
    }
    return (uint64_t)at;
}

static unsigned char g_x[8 * 4 * MAXN], g_y[8 * 4 * MAXN], g_tx[8 * 4 * MAXN], g_ty[8 * 4 * MAXN];

/* One case: values xv (and yv for dot and equal), n of them, laid out as l. */
static void one_case(uint32_t op, uint32_t elem, uint32_t result, const layout *l, const int64_t *xv, const int64_t *yv,
                     bool has, int64_t init)
{
    size_t size = op == CINT_REDUCE_COUNT ? 1u : width(elem) / 8u;
    uint64_t n = count_of(l), j;
    cint_vdesc xs, ys, tx, ty;
    outcome a, b;
    int64_t sum = 0, best = 0, expect = 0;
    bool any = has, two = op == CINT_REDUCE_DOT || op == OP_EQUAL, known = false, eq = true;
    unsigned long id = ++g_cases;
    memset(g_x, 0, sizeof g_x);
    memset(g_y, 0, sizeof g_y);
    memset(g_tx, 0x5A, sizeof g_tx);
    memset(g_ty, 0x5A, sizeof g_ty);
    (void)make_view(&xs, g_x + 1, l, l->origin, 1, l->pad);
    (void)make_view(&ys, g_y + 3, l, 0, 1, l->pad);
    (void)make_view(&tx, g_tx, l, 1, 3, l->pad);
    (void)make_view(&ty, g_ty, l, 2, 3, l->pad);
    if (l->pad < 0 && n > 1u) g_dense++;
    best = has ? (int64_t)pattern(elem, init) : 0;
    for (j = 0; j < n; j++) {
        int64_t x = op == CINT_REDUCE_COUNT ? xv[j] & 3 : xv[j], y = two ? yv[j] : 0;
        put(g_x + 1, size, position(&xs, j), x);
        put(g_tx, size, position(&tx, j), x);
        if (two) {
            put(g_y + 3, size, position(&ys, j), y);
            put(g_ty, size, position(&ty, j), y);
        }
        x = op == CINT_REDUCE_COUNT ? (x != 0 ? 1 : 0) : get(g_x + 1, elem, size, position(&xs, j));
        y = two ? get(g_y + 3, elem, size, position(&ys, j)) : 0;
        if (op != CINT_REDUCE_DOT || width(elem) <= 16u) sum += op == CINT_REDUCE_DOT ? x * y : x;  /* no I64 overflow */
        if (op == OP_EQUAL && x != y) eq = false;
        if (op == CINT_REDUCE_MIN && (!any || x < best)) best = x;
        if (op == CINT_REDUCE_MAX && (!any || x > best)) best = x;
        any = true;
    }
    run(op, elem, result, &xs, two ? &ys : NULL, has, has ? pattern(elem, init) : 0u, &a);
    run(op, elem, result, &tx, two ? &ty : NULL, has, has ? pattern(elem, init) : 0u, &b);
    check(same(&a, &b), "the contiguous path and the walk differ", id);
    check(a.fuel == (int64_t)((n + 63u) / 64u), "fuel by 64-element blocks", id);
    check(a.ok || (a.out == SENTINEL && a.lr > 0u && a.lr <= sizeof a.rec), "canonical fault with no result", id);
    if (op == CINT_REDUCE_SUM || (op == CINT_REDUCE_DOT && width(elem) <= 16u)) {
        known = true;
        if (n > 0u && fits(result, sum)) expect = sum;
        else if (n > 0u) known = false;  /* overflow: the record is checked against the walk */
    } else if (op == CINT_REDUCE_SUM_WRAP || op == CINT_REDUCE_COUNT) {
        known = true;
        expect = op == CINT_REDUCE_COUNT ? sum : (int64_t)pattern(elem, sum);
    } else if ((op == CINT_REDUCE_MIN || op == CINT_REDUCE_MAX) && any) {
        known = true;
        expect = best;
    } else if (op == OP_EQUAL) {
        known = true;
        expect = eq ? 1 : 0;
    }
    if (known) {
        check(a.ok && a.out == (op == OP_EQUAL || op == CINT_REDUCE_COUNT ? (uint64_t)expect : pattern(result, expect)),
              "the contiguous path's value", id);
    }
    mix(&a.ok, sizeof a.ok);
    mix(&a.out, sizeof a.out);
    mix(&a.fuel, sizeof a.fuel);
    if (a.lr <= sizeof a.rec) mix(a.rec, a.lr);
}

static const uint32_t g_tags[6] = {CINT_TAG_I8, CINT_TAG_I16, CINT_TAG_I32, CINT_TAG_U8, CINT_TAG_U16, CINT_TAG_U32};

static void rank1(layout *l, int64_t n, int64_t origin)
{
    memset(l, 0, sizeof *l);
    l->rank = 1;
    l->shape[0] = n;
    l->origin = origin;
    l->pad = -1;
    l->junk = 0;
}

static void matrix(void)
{
    static const int64_t counts[11] = {1, 2, 6, 7, 8, 14, 15, 63, 64, 65, 200};
    static const uint32_t ops[11] = {CINT_REDUCE_SUM, CINT_REDUCE_SUM_WRAP, CINT_REDUCE_SUM_SAT, CINT_REDUCE_FOLD_ADD,
                                     CINT_REDUCE_FOLD_MUL, CINT_REDUCE_MIN, CINT_REDUCE_MAX, CINT_REDUCE_COUNT,
                                     CINT_REDUCE_DOT, OP_EQUAL, CINT_REDUCE_SUM};
    static int64_t xv[MAXN], yv[MAXN];
    layout l;
    unsigned t, o, c, fill;
    for (t = 0; t < 6u; t++) {
        uint32_t e = g_tags[t];
        int64_t vals[5] = {lowest(e), highest(e), 0, 1, is_signed(e) ? -1 : 2};
        for (o = 0; o < 11u; o++) {
            uint32_t op = ops[o];
            uint32_t elem = op == CINT_REDUCE_COUNT ? CINT_TAG_BOOL : e;
            for (c = 0; c < 11u; c++) {
                for (fill = 0; fill < 7u; fill++) {
                    int64_t j;
                    for (j = 0; j < counts[c]; j++) {
                        /* fills 0 to 4: one boundary value throughout; 5: the five in turn; 6: all but the last at
                         * the maximum, the last at the minimum (a difference at the end, for equal) */
                        xv[j] = fill < 5u ? vals[fill] : fill == 5u ? vals[j % 5] : j + 1 < counts[c] ? vals[1] : vals[0];
                        yv[j] = fill == 6u ? vals[1] : xv[j];
                    }
                    rank1(&l, counts[c], (int64_t)(c % 3u));
                    {
                        bool fold = op == CINT_REDUCE_FOLD_ADD || op == CINT_REDUCE_FOLD_MUL;
                        bool wide = o == 10u || (op == CINT_REDUCE_DOT && fill % 2u == 1u);
                        uint32_t result = op == CINT_REDUCE_COUNT ? CINT_TAG_I64
                                          : wide ? (is_signed(e) ? CINT_TAG_I64 : CINT_TAG_U64) : elem;
                        one_case(op, elem, result, &l, xv, yv, fold, fold ? (op == CINT_REDUCE_FOLD_MUL ? 1 : 0) : 0);
                        if (op == CINT_REDUCE_MIN || op == CINT_REDUCE_MAX) {
                            one_case(op, elem, elem, &l, xv, yv, true, vals[(fill + c) % 5u]);
                        }
                    }
                }
            }
        }
    }
}

static void shapes(void)
{
    static int64_t xv[MAXN], yv[MAXN];
    static const int64_t ext[5][4] = {{3, 4, 5, 1}, {1, 1, 7, 2}, {2, 1, 3, 4}, {0, 3, 2, 2}, {1, 1, 1, 1}};
    layout l;
    unsigned s, r, t, o, pad;
    for (s = 0; s < 5u; s++) {
        for (r = 1; r <= 4u; r++) {
            for (pad = 0; pad <= r; pad++) {
                memset(&l, 0, sizeof l);
                l.rank = r;
                memcpy(l.shape, ext[s], sizeof l.shape);
                l.origin = (int64_t)s;
                l.pad = pad == r ? -1 : (int)pad;
                l.junk = (int64_t)s * 5 - 7;
                for (t = 0; t < 6u; t++) {
                    static const uint32_t ops[6] = {CINT_REDUCE_SUM, CINT_REDUCE_MIN, CINT_REDUCE_MAX, CINT_REDUCE_COUNT,
                                                    OP_EQUAL, CINT_REDUCE_SUM_WRAP};
                    uint64_t j, n = count_of(&l);
                    for (j = 0; j < n; j++) {
                        xv[j] = (int64_t)(rnd() >> 1);
                        yv[j] = j % 5u == 4u ? xv[j] ^ 1 : xv[j];
                    }
                    for (o = 0; o < 6u; o++) {
                        uint32_t e = ops[o] == CINT_REDUCE_COUNT ? CINT_TAG_BOOL : g_tags[t];
                        uint32_t res = ops[o] == CINT_REDUCE_COUNT ? CINT_TAG_I64 : ops[o] == CINT_REDUCE_SUM
                                       ? (is_signed(g_tags[t]) ? CINT_TAG_I64 : CINT_TAG_U64) : e;
                        one_case(ops[o], e, res, &l, xv, yv, false, 0);
                    }
                    if (t == 0u) one_case(OP_EQUAL, CINT_TAG_BOOL, CINT_TAG_BOOL, &l, xv, yv, false, 0);
                    if (r == 1u) {
                        one_case(CINT_REDUCE_DOT, g_tags[t], is_signed(g_tags[t]) ? CINT_TAG_I64 : CINT_TAG_U64, &l, xv,
                                 yv, false, 0);
                    }
                    if (t < 3u) {  /* fixed point: equal stays on the walk (spec section 5); its outcome is the same */
                        static const uint32_t qtags[3] = {CINT_QT(CINT_TAG_I8, 3), CINT_QT(CINT_TAG_I16, 4),
                                                          CINT_QT(CINT_TAG_I32, 8)};
                        one_case(OP_EQUAL, qtags[t], qtags[t], &l, xv, yv, false, 0);
                    }
                }
            }
        }
    }
}

static void seeded(unsigned long seeds)
{
    static const uint32_t ops[9] = {CINT_REDUCE_SUM, CINT_REDUCE_SUM_WRAP, CINT_REDUCE_SUM_SAT, CINT_REDUCE_MIN,
                                    CINT_REDUCE_MAX, CINT_REDUCE_COUNT, CINT_REDUCE_DOT, OP_EQUAL, CINT_REDUCE_FOLD_ADD};
    static int64_t xv[MAXN], yv[MAXN];
    unsigned long s;
    for (s = 0; s < seeds; s++) {
        layout l;
        uint32_t op = ops[rnd() % 9u], e = g_tags[rnd() % 6u], elem = op == CINT_REDUCE_COUNT ? CINT_TAG_BOOL : e;
        uint64_t n, j;
        int64_t k;
        memset(&l, 0, sizeof l);
        l.rank = op == CINT_REDUCE_DOT ? 1 : (int64_t)(rnd() % 4u) + 1;
        for (k = 0; k < l.rank; k++) l.shape[k] = (int64_t)(rnd() % 5u) + (op == CINT_REDUCE_DOT ? 1 : 0);
        if (op == CINT_REDUCE_DOT) l.shape[0] = (int64_t)(rnd() % 300u) + 1;
        l.origin = (int64_t)(rnd() % 4u);
        l.pad = rnd() % 4u == 0u ? (int)(rnd() % (uint64_t)l.rank) : -1;
        l.junk = (int64_t)(rnd() % 9u) - 4;
        n = count_of(&l);
        for (j = 0; j < n; j++) {
            uint64_t r = rnd();
            xv[j] = r % 4u == 0u ? (r % 8u == 0u ? highest(e) : lowest(e)) : (int64_t)(r >> 3);
            yv[j] = rnd() % 7u == 0u ? xv[j] ^ 1 : xv[j];
        }
        {
            bool wide = rnd() % 2u == 0u && (op == CINT_REDUCE_SUM || op == CINT_REDUCE_DOT);
            uint32_t result = op == CINT_REDUCE_COUNT ? CINT_TAG_I64
                              : wide ? (is_signed(e) ? CINT_TAG_I64 : CINT_TAG_U64) : elem;
            bool has = op == CINT_REDUCE_FOLD_ADD || ((op == CINT_REDUCE_MIN || op == CINT_REDUCE_MAX) && rnd() % 2u);
            one_case(op, elem, result, &l, xv, yv, has, has && op != CINT_REDUCE_FOLD_ADD ? (int64_t)(rnd() >> 3) : 0);
        }
    }
}

/* At either side of the signed-dot chunk boundary and into a third chunk.
 * Opposite strides force the walk on just one operand. */
static void long_dots(void)
{
    static const int64_t counts[] = {65535, 65536, 65537, 131073};
    static unsigned char x[2 * 131073 + 1], y[2 * 131073 + 3];
    for (unsigned t = 0u; t < 2u; t++) {
        uint32_t tag = g_tags[t];
        size_t size = width(tag) / 8u;
        int64_t v = lowest(tag);
        for (uint64_t i = 0; i < 131073u; i++) {
            put(x + 1, size, i, v);
            put(y + 3, size, i, v);
        }
        for (unsigned c = 0; c < sizeof counts / sizeof counts[0]; c++) {
            int64_t n = counts[c];
            cint_vdesc xs = {x + 1, 0, 1, {n}, {1}}, ys = {y + 3, 0, 1, {n}, {1}};
            outcome a, b;
            unsigned long id = ++g_cases;
            g_dense++;
            put(y + 3, size, (uint64_t)n - 1u, highest(tag));
            run(CINT_REDUCE_DOT, tag, CINT_TAG_I64, &xs, &ys, false, 0u, &a);
            ys.origin = n - 1;
            ys.stride[0] = -1;
            run(CINT_REDUCE_DOT, tag, CINT_TAG_I64, &xs, &ys, false, 0u, &b);
            check(a.ok && a.out == (uint64_t)((n - 1) * v * v + v * highest(tag)) && same(&a, &b),
                  "chunked signed dot", id);
            mix(&a.out, sizeof a.out);
            put(y + 3, size, (uint64_t)n - 1u, v);
        }
    }
    {
        /* Two separate half steps round to 0 each. The exact total rounds to 1. */
        cint_ctx *ctx = new_context();
        cint_vdesc xs = {x, 0, 1, {65537}, {1}}, ys = {y, 0, 1, {65537}, {1}};
        uint32_t q = CINT_QT(CINT_TAG_I8, 7);
        uint64_t out = SENTINEL;
        memset(x, 0, sizeof x);
        x[0] = x[65536] = 1;
        y[0] = y[65536] = 64;
        check(cint_rt_dot_fixed(ctx, D_SITE, q, q, 5u, &xs, &ys, &out) && out == 1u, "round once", ++g_cases);
        g_dense++;
        mix(&out, sizeof out);
        cint_ctx_destroy(ctx);
    }
}

/* Neither input may be touched until the full fuel charge succeeds. */
static void fuel_boundary(void)
{
    cint_ctx *ctx = new_context();
    cint_vdesc xs = {NULL, 0, 1, {65}, {1}};
    uint64_t out = SENTINEL;
    bool eq = true;
    check(cint_rt_entry_begin(ctx, D_SITE, 2, 8) == CINT_OK &&
          !cint_rt_reduce(ctx, D_SITE, CINT_REDUCE_DOT, CINT_TAG_I16, CINT_TAG_I64, &xs, &xs, false, 0u, &out) &&
          cint_rt_entry_end(ctx) == CINT_FAULT && cint_ctx_fault(ctx, &g_rec) == CINT_OK &&
          g_rec.code == CINT_E_FUEL && out == SENTINEL, "dot fuel before read", ++g_cases);
    (void)cint_ctx_clear_fault(ctx);
    check(cint_rt_entry_begin(ctx, D_SITE, 2, 8) == CINT_OK &&
          !cint_rt_equal(ctx, D_SITE, CINT_TAG_U32, &xs, &xs, &eq) && cint_rt_entry_end(ctx) == CINT_FAULT &&
          cint_ctx_fault(ctx, &g_rec) == CINT_OK && g_rec.code == CINT_E_FUEL, "equal fuel before read", ++g_cases);
    cint_ctx_destroy(ctx);
}

/* One sample, with initialization and validation outside the measured interval. */
static int perf_sum(void)
{
    const int64_t n = INT64_C(1) << 27;
    int32_t *data = (int32_t *)malloc((size_t)n * sizeof *data);
    cint_vdesc xs = {data, 0, 1, {n}, {1}};
    struct timespec start = {0}, end = {0};
    int64_t elapsed, fuel = 0;
    uint64_t out = SENTINEL;
    cint_ctx *ctx;
    bool ok;
    if (data == NULL) return 1;
    ctx = new_context();
    for (int64_t i = 0; i < n; i++) data[i] = (i & 1) != 0 ? INT32_MIN : INT32_MAX;
    ok = timespec_get(&start, TIME_UTC) == TIME_UTC &&
         cint_rt_reduce(ctx, D_SITE, CINT_REDUCE_SUM, CINT_TAG_I32, CINT_TAG_I64, &xs, NULL, false, 0u, &out) &&
         timespec_get(&end, TIME_UTC) == TIME_UTC && out == (uint64_t)(-n / 2) &&
         cint_fuel_consumed(ctx, &fuel) == CINT_OK && fuel == n / 64;
    cint_ctx_destroy(ctx);
    free(data);
    if (!ok) return 1;
    elapsed = ((int64_t)end.tv_sec - (int64_t)start.tv_sec) * INT64_C(1000000000) + end.tv_nsec - start.tv_nsec;
    if (elapsed <= 0) return 1;
    printf("sum I32: %lld elements, result %lld, fuel %lld, %lld ns\n", (long long)n,
           (long long)cint_rt_sext(out, 64u), (long long)fuel, (long long)elapsed);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long seeds = argc > 1 ? strtoul(argv[1], NULL, 10) : 4000ul;
    if (argc == 2 && strcmp(argv[1], "--perf") == 0) return perf_sum();
    printf("helper mode: %s\n", CINT_RT_HELPER_MODE);
#if defined(CINT_RT_DENSE_FLUSH)
    printf("flush: %llu\n", (unsigned long long)(CINT_RT_DENSE_FLUSH));
#else
    printf("flush: 2^30\n");
#endif
    matrix();
    shapes();
    seeded(seeds);
    long_dots();
    fuel_boundary();
    printf("digest: %lu cases, %lu dense of more than one element, %016llx\n", g_cases, g_dense,
           (unsigned long long)g_hash);
    printf("checks: %ld passed, %ld failed\n", g_checks - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
