/* packed_rows_host.c: PT4 and PT5 rows that a host registers and binds to the exported kernels of
 * packed_rows.ci (SPEC-05 5.7, TR-HOST-1, TR-VIEW-1 to TR-VIEW-4, TR-VAL-2, TR-VAL-3;
 * rt/cint_packed.c, rt/OPEN.md RT-OQ-93): the registration's checks, a view's slot units, a
 * view inside one row, the bytes read again at each entry, and the overlap of a packed `in`
 * view with an `out` view over the same bytes. */
#include <stdio.h>
#include <string.h>
#include "cint_rt.h"
#include "cint_ternary.h"  /* CINT_TAG_PT5 and CINT_TAG_PT4 */

#define CX(name) cx_14_packed_x5Frows_##name
extern const cint_module_info cm_14_packed_x5Frows;
cint_status CX(5_rows4)(cint_ctx *, int64_t, cint_view, cint_view, cint_view);
cint_status CX(6_trits5)(cint_ctx *, int64_t, cint_view, cint_view);

static int passed, total;
static void check(const char *name, int ok)
{
    total++;
    passed += ok != 0;
    if (!ok) { fprintf(stderr, "FAILED %s\n", name); }
}

/* A host registration of extent elements (slots for PT5 and PT4, whose row length is trits). */
static cint_status reg(cint_ctx *ctx, void *base, uint16_t code, uint32_t trits, int64_t extent, cint_buffer_id *id)
{
    cint_buffer_desc d;
    uint64_t gen = 0;
    memset(&d, 0, sizeof d);
    d.size = (uint32_t)sizeof d;
    d.writable = 1u;
    d.type.code = code;
    d.type.trits = trits;
    d.mem.kind = CINT_MEM_HOST;
    d.mem.u.host.ptr = base;
    d.extent = extent;
    d.publish = trits == 0u ? CINT_PUBLISH_COPY : CINT_PUBLISH_NONE;
    return cint_buffer_register(ctx, &d, id, &gen);
}

static cint_view view(cint_buffer_id id, uint16_t code, uint32_t trits, int64_t origin, int64_t rows, int64_t cols,
                      int64_t stride)
{
    cint_view v;
    memset(&v, 0, sizeof v);
    v.buffer = id;
    v.generation = CINT_BUFFER_GENERATION_FIRST;
    v.type.code = code;
    v.type.trits = trits;
    v.rank = rows < 0 ? 1u : 2u;
    v.perm = CINT_VIEW_WRITE;
    v.origin = origin;
    v.shape[0] = rows < 0 ? cols : rows;
    v.stride[0] = rows < 0 ? 1 : stride;
    v.shape[1] = rows < 0 ? 0 : cols;
    v.stride[1] = rows < 0 ? 0 : 1;
    return v;
}

static int refused(cint_ctx *ctx, cint_status status, uint32_t expected)
{
    uint32_t reason = 0;
    return status == CINT_REFUSED && cint_ctx_refusal(ctx, &reason) == CINT_OK && reason == expected;
}

static int fault(cint_ctx *ctx, cint_status status, uint16_t code, const char *op)
{
    static cint_fault_record r;
    int ok = status == CINT_FAULT && cint_ctx_fault(ctx, &r) == CINT_OK && r.code == code &&
             r.operation_len == strlen(op) && memcmp(r.operation, op, r.operation_len) == 0;
    return ok && cint_ctx_clear_fault(ctx) == CINT_OK;
}

/* Trit t of row r of the PT4 rows, and the PT5 byte of n trits (TR-PT4-2, TR-PT5-1). */
static int trit4(int r, int t) { return (r * 7 + t * 5) % 3 - 1; }

static uint8_t pt5(const int *t, int n)
{
    int v = 0, p = 1, i;
    for (i = 0; i < n; i++, p *= 3) { v += t[i] * p; }
    return (uint8_t)(int8_t)v;
}

/* y[i, j] = the trits of row i, from slot lo to slot lo + k, against x[j, lo .. lo + k]. */
static int rows_match(const int32_t *y, int m, int n, int first, int lo, int k, const int8_t *x)
{
    int i, j, q, ok = 1;
    for (i = 0; i < m; i++) {
        for (j = 0; j < n; j++) {
            int32_t want = 0;
            for (q = lo; q < lo + k; q++) { want += trit4(first + i, q) * x[j * 7 + q]; }
            ok = ok && y[i * n + j] == want;
        }
    }
    return ok;
}

static void pt4_checks(cint_ctx *ctx)
{
    uint8_t a[6] = {0}, bad[6];
    int8_t x[14];
    int32_t y[6];
    int r, t;
    cint_buffer_id ai = 0, xi = 0, yi = 0, id = 0;
    cint_view av, xv, yv, v;
    for (r = 0; r < 3; r++) {
        for (t = 0; t < 7; t++) {
            unsigned field = trit4(r, t) == 1 ? 1u : trit4(r, t) == -1 ? 3u : 0u;
            a[r * 2 + t / 4] |= (uint8_t)(field << (2 * (t % 4)));
        }
    }
    for (t = 0; t < 14; t++) { x[t] = (int8_t)(t * 9 - 60); }
    check("pt4 register", reg(ctx, a, CINT_TAG_PT4, 7u, 24, &ai) == CINT_OK &&
          reg(ctx, x, CINT_TAG_I8, 0u, 14, &xi) == CINT_OK && reg(ctx, y, CINT_TAG_I32, 0u, 6, &yi) == CINT_OK);
    av = view(ai, CINT_TAG_PT4, 7u, 0, 3, 7, 8);
    xv = view(xi, CINT_TAG_I8, 0u, 0, 2, 7, 7);
    yv = view(yi, CINT_TAG_I32, 0u, 0, 3, 2, 2);
    check("pt4 rows", CX(5_rows4)(ctx, -1, av, xv, yv) == CINT_OK && rows_match(y, 3, 2, 0, 0, 7, x));
    v = av; v.origin = 8; v.shape[0] = 2;
    yv.shape[0] = 2;
    check("pt4 later rows", CX(5_rows4)(ctx, -1, v, xv, yv) == CINT_OK && rows_match(y, 2, 2, 1, 0, 7, x));
    /* Slots 4 to 6 of each row: an origin inside the row, on a byte. */
    v = av; v.origin = 4; v.shape[1] = 3;
    xv.origin = 4; xv.shape[1] = 3;
    yv.shape[0] = 3;
    check("pt4 part of a row", CX(5_rows4)(ctx, -1, v, xv, yv) == CINT_OK && rows_match(y, 3, 2, 0, 4, 3, x));
    xv.origin = 0; xv.shape[1] = 7;
#define BAD(label, reason, change) do { v = av; change; \
    check(label, refused(ctx, CX(5_rows4)(ctx, -1, v, xv, yv), reason)); } while (0)
    BAD("pt4 origin off a byte", CINT_REFUSAL_STRIDE, v.origin = 2; v.shape[1] = 5);
    BAD("pt4 outer stride off a byte", CINT_REFUSAL_STRIDE, v.stride[0] = 7);
    BAD("pt4 packed stride", CINT_REFUSAL_STRIDE, v.stride[1] = 2; v.shape[1] = 3);
    BAD("pt4 into the padding", CINT_REFUSAL_EXTENT, v.origin = 4; v.shape[1] = 4);
    BAD("pt4 past the registration", CINT_REFUSAL_EXTENT, v.shape[0] = 4);
    BAD("pt4 other row length", CINT_REFUSAL_TYPE, v.type.trits = 8u);
    BAD("pt4 no row length", CINT_REFUSAL_TYPE, v.type.trits = 0u);
    BAD("pt4 other code", CINT_REFUSAL_TYPE, v.type.code = CINT_TAG_PT5);
    a[3] = (uint8_t)(a[3] | 0x40u);  /* row 1, slot 7: padding */
    BAD("pt4 padding at entry", CINT_REFUSAL_NARROW, (void)0);
    BAD("pt4 padding, one row met thrice", CINT_REFUSAL_NARROW, v.origin = 8; v.stride[0] = 0);
    v = av; v.shape[0] = 1; yv.shape[0] = 1;  /* TR-VAL-3: an entry reads again only the rows of its view */
    check("pt4 bad row outside the view", CX(5_rows4)(ctx, -1, v, xv, yv) == CINT_OK && rows_match(y, 1, 2, 0, 0, 7, x));
    yv.shape[0] = 3;
    a[3] = (uint8_t)(a[3] & 0x3fu);
    a[4] = (uint8_t)((a[4] & 0xfcu) | 2u);  /* row 2, slot 0: field 10 */
    BAD("pt4 field 10 at entry", CINT_REFUSAL_NARROW, (void)0);
#undef BAD
    a[4] = (uint8_t)((a[4] & 0xfcu) | (trit4(2, 0) == 1 ? 1u : trit4(2, 0) == -1 ? 3u : 0u));
    check("pt4 restored", CX(5_rows4)(ctx, -1, av, xv, yv) == CINT_OK && rows_match(y, 3, 2, 0, 0, 7, x));
    v = av; v.origin = 8; v.stride[0] = 0;  /* a stride-0 outer axis: row 1 three times, read once */
    check("pt4 one row met thrice", CX(5_rows4)(ctx, -1, v, xv, yv) == CINT_OK && rows_match(y, 1, 2, 1, 0, 7, x) &&
          rows_match(y + 2, 1, 2, 1, 0, 7, x) && rows_match(y + 4, 1, 2, 1, 0, 7, x));
    /* F-5 check 3: an I8 view where PT4 is declared. */
    v = view(xi, CINT_TAG_I8, 0u, 0, 2, 7, 7);
    yv.shape[0] = 2;
    check("pt4 element type", fault(ctx, CX(5_rows4)(ctx, -1, v, xv, yv), CINT_E_UNSUPPORTED, "bind.type"));
    memcpy(bad, a, sizeof bad);
    bad[5] = 2u;
    check("pt4 register field 10", refused(ctx, reg(ctx, bad, CINT_TAG_PT4, 7u, 24, &id), CINT_REFUSAL_NARROW));
    bad[5] = 0x40u;
    check("pt4 register padding", refused(ctx, reg(ctx, bad, CINT_TAG_PT4, 7u, 24, &id), CINT_REFUSAL_NARROW));
    check("pt4 register part of a row", refused(ctx, reg(ctx, a, CINT_TAG_PT4, 7u, 20, &id), CINT_REFUSAL_EXTENT));
    check("pt4 register no row length", refused(ctx, reg(ctx, a, CINT_TAG_PT4, 0u, 24, &id), CINT_REFUSAL_TYPE));
    check("pt4 read", refused(ctx, cint_buffer_read(ctx, av, bad, sizeof bad), CINT_REFUSAL_TYPE));
    check("pt4 release", cint_buffer_release(ctx, ai) == CINT_OK && cint_buffer_release(ctx, xi) == CINT_OK &&
          cint_buffer_release(ctx, yi) == CINT_OK);
}

static void pt5_checks(cint_ctx *ctx)
{
    static const int row0[12] = {1, -1, 0, 1, 1, -1, -1, 1, 0, 0, 1, -1};
    static const int row1[12] = {1, 1, 1, 1, 1, -1, 0, 0, 0, 0, 1, 0};
    uint8_t mem[24] = {0};
    int8_t *out = (int8_t *)mem + 8;
    cint_buffer_id bi = 0, ti = 0, wi = 0, id = 0;
    cint_view bv, tv, v;
    int i, ok;
    for (i = 0; i < 3; i++) {
        mem[i] = pt5(row0 + 5 * i, i < 2 ? 5 : 2);
        mem[3 + i] = pt5(row1 + 5 * i, i < 2 ? 5 : 2);
    }
    check("pt5 register", reg(ctx, mem, CINT_TAG_PT5, 12u, 30, &bi) == CINT_OK &&
          reg(ctx, mem + 8, CINT_TAG_T1, 0u, 12, &ti) == CINT_OK &&
          reg(ctx, mem + 4, CINT_TAG_T1, 0u, 12, &wi) == CINT_OK);
    bv = view(bi, CINT_TAG_PT5, 12u, 0, -1, 12, 1);
    tv = view(ti, CINT_TAG_T1, 0u, 0, -1, 12, 1);
    ok = CX(6_trits5)(ctx, -1, bv, tv) == CINT_OK;
    for (i = 0; i < 12; i++) { ok = ok && out[i] == row0[i]; }
    check("pt5 row 0", ok);
    v = bv; v.origin = 20; v.shape[0] = 7; tv.shape[0] = 7;
    ok = CX(6_trits5)(ctx, -1, v, tv) == CINT_OK;
    for (i = 0; i < 7; i++) { ok = ok && out[i] == row1[5 + i]; }
    check("pt5 part of row 1", ok);
    v.shape[0] = 8; tv.shape[0] = 8;
    check("pt5 into the padding", refused(ctx, CX(6_trits5)(ctx, -1, v, tv), CINT_REFUSAL_EXTENT));
    v.origin = 18; v.shape[0] = 5; tv.shape[0] = 5;
    check("pt5 origin off a byte", refused(ctx, CX(6_trits5)(ctx, -1, v, tv), CINT_REFUSAL_STRIDE));
    /* The `out` view over bytes 4 to 15 meets row 1's bytes 4 and 5, not row 0's (A-5 T1). */
    v = bv; v.origin = 15;
    tv = view(wi, CINT_TAG_T1, 0u, 0, -1, 12, 1);
    check("pt5 overlap", fault(ctx, CX(6_trits5)(ctx, -1, v, tv), CINT_E_ALIAS, "bind.alias"));
    check("pt5 disjoint", CX(6_trits5)(ctx, -1, bv, tv) == CINT_OK && (int8_t)mem[4] == row0[0]);
    mem[2] = 5u;  /* trits 10 and 11 reach 4 */
    check("pt5 register bound", refused(ctx, reg(ctx, mem, CINT_TAG_PT5, 12u, 30, &id), CINT_REFUSAL_NARROW));
    {
        /* The C forms of SPEC-05 section 11's HOST-01, HOST-02, VIEW-02 and VIEW-03. */
        uint8_t one[1] = {0x7au}, two[2] = {0x79u, 0x02u}, ten[2] = {0x79u, 0x79u};
        cint_buffer_id ti7 = 0;
        check("HOST-01", refused(ctx, reg(ctx, one, CINT_TAG_PT5, 5u, 5, &id), CINT_REFUSAL_NARROW));
        check("VIEW-03", refused(ctx, reg(ctx, ten, CINT_TAG_PT5, 7u, 10, &id), CINT_REFUSAL_NARROW));
        tv = view(ti, CINT_TAG_T1, 0u, 0, -1, 7, 1);
        ok = reg(ctx, two, CINT_TAG_PT5, 7u, 10, &ti7) == CINT_OK &&
             CX(6_trits5)(ctx, -1, view(ti7, CINT_TAG_PT5, 7u, 0, -1, 7, 1), tv) == CINT_OK;
        for (i = 0; i < 7; i++) { ok = ok && out[i] == (i == 5 ? -1 : 1); }
        check("HOST-02", ok);
        ok = reg(ctx, ten, CINT_TAG_PT5, 10u, 10, &ti7) == CINT_OK &&
             CX(6_trits5)(ctx, -1, view(ti7, CINT_TAG_PT5, 10u, 0, -1, 7, 1), tv) == CINT_OK;
        for (i = 0; i < 7; i++) { ok = ok && out[i] == 1; }
        check("VIEW-02", ok);
    }
    mem[2] = 122u;  /* invalid in every position (TR-PT5-2) */
    check("pt5 byte at entry", refused(ctx, CX(6_trits5)(ctx, -1, bv, view(ti, CINT_TAG_T1, 0u, 0, -1, 12, 1)),
                                       CINT_REFUSAL_NARROW));
}

int main(void)
{
    cint_ctx_config config;
    cint_ctx *ctx = NULL;
    memset(&config, 0, sizeof config);
    config.size = (uint32_t)sizeof config;
    config.program = cm_14_packed_x5Frows.program;
    if (cint_ctx_create(&config, &ctx) != CINT_OK) { return 1; }
    pt4_checks(ctx);
    pt5_checks(ctx);
    cint_ctx_destroy(ctx);
    printf("%d/%d\n", passed, total);
    return passed == total ? 0 : 1;
}
