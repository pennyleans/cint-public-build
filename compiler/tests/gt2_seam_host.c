/* gt2_seam_host.c: the four exported kernels of examples/gt2/seam.ci called from C the way Datum-GT
 * calls them (examples/gt2/README.md). Datum's DF_GT1_XS (64 B) and DF_GT2_XS (116 B) blocks are
 * split at load into contiguous planes, d, ls, then lo and hi as PT5 rows of 256 trits (52 bytes
 * each); the planes are registered (SPEC-05 5.7, rt/cint_packed.c) and each result is held to a
 * plain loop over the raw blocks. A raw block cannot be registered as packed rows: its d and ls
 * bytes need not be PT5 bytes. */
#include <stdio.h>
#include <string.h>
#include "cint_rt.h"
#include "cint_ternary.h"  /* CINT_TAG_PT5 */

#define CX(name) cx_4_seam_##name
extern const cint_module_info cm_4_seam;
cint_status CX(19_gt1_x5Fxs_x5Fgroups)(cint_ctx *, int64_t, cint_view, cint_view, cint_view, cint_view);
cint_status CX(19_gt2_x5Fxs_x5Fgroups)(cint_ctx *, int64_t, cint_view, cint_view, cint_view, cint_view, cint_view);
cint_status CX(20_moe_x5Fgt1_x5Fgroups)(cint_ctx *, int64_t, cint_view, cint_view, cint_view, cint_view, cint_view);
cint_status CX(20_moe_x5Fgt2_x5Fgroups)(cint_ctx *, int64_t, cint_view, cint_view, cint_view, cint_view, cint_view,
                                        cint_view);

enum { NB = 4, T = 2, KB = 2, M = 2, E = 2, N = 2, QS = 52, GT1 = 64, GT2 = 116 };

static int passed, total;
static void check(const char *name, int ok)
{
    total++;
    passed += ok != 0;
    if (!ok) { fprintf(stderr, "FAILED %s\n", name); }
}

static uint32_t seed = 12345u;
static uint32_t next(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

/* PT5 bytes of 256 random trits (TR-PT5-1): 51 bytes of 5 trits, then one of 1. */
static void trits(uint8_t *qs)
{
    int i, j, v, p;
    for (i = 0; i < QS; i++) {
        for (j = 0, v = 0, p = 1; j < (i < QS - 1 ? 5 : 1); j++, p *= 3) { v += ((int)(next() % 3u) - 1) * p; }
        qs[i] = (uint8_t)(int8_t)v;
    }
}

/* Trit q of a PT5 row (TR-PT5-1). */
static int trit(const uint8_t *qs, int q)
{
    int v = (int8_t)qs[q / 5], i, d = 0;
    for (i = 0; i <= q % 5; i++) {
        d = ((v % 3) + 3) % 3;
        d = d == 2 ? -1 : d;
        v = (v - d) / 3;
    }
    return d;
}

/* nb raw blocks of size bytes: d at 0, ls[8] at 4, the planes from 12. */
static void blocks(uint8_t *raw, int nb, int size)
{
    int b, s;
    for (b = 0; b < nb; b++) {
        uint8_t *k = raw + b * size;
        k[0] = (uint8_t)next(); k[1] = 0x3c; k[2] = 0; k[3] = 0;
        for (s = 0; s < 8; s++) { k[4 + s] = (uint8_t)next(); }
        trits(k + 12);
        if (size == GT2) { trits(k + 64); }
    }
}

/* Datum's load-time split: plane at offset `at` of each block, contiguous, and ls likewise. */
static void split(const uint8_t *raw, int nb, int size, int at, int bytes, uint8_t *plane)
{
    int b;
    for (b = 0; b < nb; b++) { memcpy(plane + b * bytes, raw + b * size + at, (size_t)bytes); }
}

static cint_status reg(cint_ctx *ctx, void *base, uint16_t code, uint32_t k, int64_t extent, cint_buffer_id *id)
{
    cint_buffer_desc d;
    uint64_t gen = 0;
    memset(&d, 0, sizeof d);
    d.size = (uint32_t)sizeof d;
    d.writable = code == CINT_TAG_I32 ? 1u : 0u;
    d.type.code = code;
    d.type.trits = k;
    d.mem.kind = CINT_MEM_HOST;
    d.mem.u.host.ptr = base;
    d.extent = extent;
    d.publish = d.writable != 0u ? CINT_PUBLISH_COPY : CINT_PUBLISH_NONE;
    return cint_buffer_register(ctx, &d, id, &gen);
}

/* A dense row-major view of rank n; PT5 rows of 256 trits sit 260 slots apart. */
static cint_view view(cint_buffer_id id, uint16_t code, uint32_t k, uint32_t n, const int64_t *shape)
{
    cint_view v;
    int64_t step = 1;
    int d;
    memset(&v, 0, sizeof v);
    v.buffer = id;
    v.generation = CINT_BUFFER_GENERATION_FIRST;
    v.type.code = code;
    v.type.trits = k;
    v.rank = (uint8_t)n;
    v.perm = code == CINT_TAG_I32 ? CINT_VIEW_WRITE : CINT_VIEW_READ;  /* as registered */
    for (d = (int)n - 1; d >= 0; d--) {
        v.shape[d] = shape[d];
        v.stride[d] = step;
        step *= d == (int)n - 1 && k != 0u ? 260 : shape[d];
    }
    return v;
}

/* Group s of block blk of the raw blocks against row x (256 activations): 3 * hi + lo, or w. */
static int32_t group(const uint8_t *raw, int size, int blk, int s, const int8_t *x)
{
    const uint8_t *k = raw + blk * size;
    int32_t sum = 0;
    int q;
    for (q = 32 * s; q < 32 * s + 32; q++) {
        int w = trit(k + 12, q) + (size == GT2 ? 3 * trit(k + 64, q) : 0);
        sum += w * x[q];
    }
    return sum * (int8_t)k[4 + s];
}

/* y[i, r, b, s] of the dense entries against the raw blocks: row r, block b is block r * kb + b. */
static int dense_ok(const int32_t *y, const uint8_t *raw, int size, const int8_t *x)
{
    int i, r, b, s, ok = 1;
    for (i = 0; i < T; i++)
        for (r = 0; r < M; r++)
            for (b = 0; b < KB; b++)
                for (s = 0; s < 8; s++)
                    ok = ok && y[((i * M + r) * KB + b) * 8 + s] ==
                                   group(raw, size, r * KB + b, s, x + (i * KB + b) * 256);
    return ok;
}

/* y[i, h, 0, j] of the MoE entries: two experts of one row, expert ex holds blocks ex * kb on. */
static int moe_ok(const int32_t *y, const uint8_t *raw, int size, const int32_t *ids, const int8_t *x)
{
    int i, h, j, ok = 1;
    for (i = 0; i < T; i++)
        for (h = 0; h < N; h++)
            for (j = 0; j < KB * 8; j++)
                ok = ok && y[(i * N + h) * KB * 8 + j] ==
                               group(raw, size, ids[i * N + h] * KB + j / 8, j % 8, x + (i * KB + j / 8) * 256);
    return ok;
}

int main(void)
{
    static uint8_t raw1[NB * GT1], raw2[NB * GT2], w[NB * QS], lo[NB * QS], hi[NB * QS];
    static int8_t ls1[NB * 8], ls2[NB * 8], x[T * KB * 256];
    static int32_t y[T * M * KB * 8], ym[T * N * M * KB * 8], ids[T * N] = {1, 0, 0, 1};
    static const int64_t sw[2] = {NB, 256}, sls[3] = {M, KB, 8}, sx[3] = {T, KB, 256}, sy[4] = {T, M, KB, 8},
                         sle[4] = {E, M / 2, KB, 8}, sid[2] = {T, N}, sym[4] = {T, N, M / 2, KB * 8};
    cint_ctx_config config;
    cint_ctx *ctx = NULL;
    cint_buffer_id wi = 0, loi = 0, hii = 0, l1 = 0, l2 = 0, xi = 0, yi = 0, ymi = 0, idi = 0, rawi = 0;
    cint_view vw, vlo, vhi, vx, vy, vym, vid;
    uint32_t reason = 0;
    int i;
    blocks(raw1, NB, GT1);
    blocks(raw2, NB, GT2);
    for (i = 0; i < T * KB * 256; i++) { x[i] = (int8_t)next(); }
    split(raw1, NB, GT1, 12, QS, w);
    split(raw1, NB, GT1, 4, 8, (uint8_t *)ls1);
    split(raw2, NB, GT2, 12, QS, lo);
    split(raw2, NB, GT2, 64, QS, hi);
    split(raw2, NB, GT2, 4, 8, (uint8_t *)ls2);
    memset(&config, 0, sizeof config);
    config.size = (uint32_t)sizeof config;
    config.program = cm_4_seam.program;
    if (cint_ctx_create(&config, &ctx) != CINT_OK) { return 1; }
    check("register planes", reg(ctx, w, CINT_TAG_PT5, 256u, NB * 260, &wi) == CINT_OK &&
          reg(ctx, lo, CINT_TAG_PT5, 256u, NB * 260, &loi) == CINT_OK &&
          reg(ctx, hi, CINT_TAG_PT5, 256u, NB * 260, &hii) == CINT_OK &&
          reg(ctx, ls1, CINT_TAG_I8, 0u, NB * 8, &l1) == CINT_OK &&
          reg(ctx, ls2, CINT_TAG_I8, 0u, NB * 8, &l2) == CINT_OK &&
          reg(ctx, x, CINT_TAG_I8, 0u, T * KB * 256, &xi) == CINT_OK &&
          reg(ctx, y, CINT_TAG_I32, 0u, T * M * KB * 8, &yi) == CINT_OK &&
          reg(ctx, ym, CINT_TAG_I32, 0u, T * N * M * KB * 8, &ymi) == CINT_OK &&
          reg(ctx, ids, CINT_TAG_I32, 0u, T * N, &idi) == CINT_OK);
    vw = view(wi, CINT_TAG_PT5, 256u, 2u, sw);
    vlo = view(loi, CINT_TAG_PT5, 256u, 2u, sw);
    vhi = view(hii, CINT_TAG_PT5, 256u, 2u, sw);
    vx = view(xi, CINT_TAG_I8, 0u, 3u, sx);
    vy = view(yi, CINT_TAG_I32, 0u, 4u, sy);
    vym = view(ymi, CINT_TAG_I32, 0u, 4u, sym);
    vid = view(idi, CINT_TAG_I32, 0u, 2u, sid);
    check("gt1_xs_groups", CX(19_gt1_x5Fxs_x5Fgroups)(ctx, -1, vw, view(l1, CINT_TAG_I8, 0u, 3u, sls), vx, vy) ==
                               CINT_OK && dense_ok(y, raw1, GT1, x));
    check("gt2_xs_groups", CX(19_gt2_x5Fxs_x5Fgroups)(ctx, -1, vlo, vhi, view(l2, CINT_TAG_I8, 0u, 3u, sls), vx, vy) ==
                               CINT_OK && dense_ok(y, raw2, GT2, x));
    check("moe_gt2_groups", CX(20_moe_x5Fgt2_x5Fgroups)(ctx, -1, vlo, vhi, view(l2, CINT_TAG_I8, 0u, 4u, sle), vid, vx,
                                                         vym) == CINT_OK && moe_ok(ym, raw2, GT2, ids, x));
    check("moe_gt1_groups", CX(20_moe_x5Fgt1_x5Fgroups)(ctx, -1, vw, view(l1, CINT_TAG_I8, 0u, 4u, sle), vid, vx,
                                                         vym) == CINT_OK && moe_ok(ym, raw1, GT1, ids, x));
    /* A raw block as one PT5 row of 580 trits: its ls byte -128 is a valid I8 scale and no PT5 byte. */
    raw2[4] = 0x80u;
    check("raw blocks refused", reg(ctx, raw2, CINT_TAG_PT5, GT2 * 5u, NB * GT2 * 5, &rawi) == CINT_REFUSED &&
          cint_ctx_refusal(ctx, &reason) == CINT_OK && reason == CINT_REFUSAL_NARROW);
    cint_ctx_destroy(ctx);
    printf("%d/%d\n", passed, total);
    return passed == total ? 0 : 1;
}
