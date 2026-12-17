/* cint_gt2.c: the group-scaled ternary dots and the exact Walsh-Hadamard
 * transforms of unit GT2 (rt/cint_gt2.h; SPEC-05 TR-GT2-1 to TR-GT2-5).
 * rt/cint_rt.c includes this file after
 * rt/cint_ternary.c, whose packed view check it uses; it is counted in its
 * own SPEC-09 4.2 row. */
#include "cint_gt2.h"

/* The group argument of the static helpers below for a PT5x2 row (two PT5
 * planes, TR-P52-3); 4 and 5 are PT4 and PT5. */
#define GT2_PAIR 10u

static bool scratch_take(cint_ctx *ctx, cint_site site, int64_t count, size_t size, void **out, bool charged,
                         int64_t units);

/* `<pre>.checked.<w>.i8` for the packed row type of group. */
static const char *gt2_op(const char *const pre[3], unsigned group)
{
    return group == 4u ? pre[0] : group == 5u ? pre[1] : pre[2];
}

/* The sum of group g, 32 elements by 32 I8: at most 32 * 4 * 128 = 16,384 in
 * magnitude (4,096 for a trit row). */
static int32_t gt2_group(unsigned group, const cint_vdesc *w, const cint_vdesc *x, int64_t g)
{
    int32_t s = 0;
    for (int64_t j = 32 * g; j < 32 * g + 32; ++j) {
        uint64_t off = (uint64_t)x->origin + (uint64_t)j * (uint64_t)x->stride[0];
        int32_t e = group == GT2_PAIR ? cint_pt52_get(w->base, w->stride[3], w->origin + j)
                                      : cint_pt_get(w->base, group, w->origin + j);
        s += e * (int32_t)((const int8_t *)x->base)[cint_rt_sext(off, 64u)];
    }
    return s;
}

/* TR-P52-3: TR-VIEW-1 on the lo plane; P a whole number of bytes. */
bool cint_pt52_view(cint_ctx *ctx, cint_site site, const cint_vdesc *view)
{
    if (cint_rt_faulted(ctx)) return false;
    if (view == NULL || view->rank < 1 || view->rank > 3 || view->stride[3] < 0 || view->stride[3] % 5 != 0)
        return fault_refused(ctx, site);
    int64_t step = view->stride[view->rank - 1];
    if (step != 1 || view->origin % 5 != 0 || (view->rank > 1 && view->stride[0] % 5 != 0) ||
        (view->rank > 2 && view->stride[1] % 5 != 0)) {
        int64_t ops[2] = {view->origin, step};
        return fault_i64s(ctx, site, CINT_E_UNSUPPORTED, "slice.checked.pt5x2", ops, 2u, false, 0);
    }
    return true;
}

/* Packed storage of rank 1 to 3 (TR-GT2-8): whole rows of ceil(k / g) bytes
 * per plane, two planes for PT5x2 with P = 5 * ceil(k / 5) in stride[3]
 * (TR-P52-2). Charge the logical elements: a local passes its saturated
 * count, a stage derives it from the argument and leaves the arena charge
 * unchanged (charged false). */
static bool pt_rows(cint_ctx *ctx, cint_site site, cint_vdesc *v, int64_t count, unsigned group, bool charged)
{
    unsigned g = group == GT2_PAIR ? 5u : group;
    int64_t rows = 1, cols, logical, per = group == GT2_PAIR ? 10 : (int64_t)group;
    if ((group != 4u && group != 5u && group != GT2_PAIR) || v == NULL || v->rank < 1 || v->rank > 3)
        return fault_refused(ctx, site);
    for (int64_t d = 0; d < v->rank; ++d)
        if (v->shape[d] < 0) return fault_refused(ctx, site);
    for (int64_t d = 0; d + 1 < v->rank; ++d)
        if (cint_rt_mul_ovf_i64_p(rows, v->shape[d], &rows)) rows = INT64_MAX;
    cols = v->shape[v->rank - 1];
    if (cint_rt_mul_ovf_i64_p(rows, cols, &logical)) logical = INT64_MAX;
    if (charged && count != logical) return fault_refused(ctx, site);
    if (charged && logical > ctx->frame_arena_bytes / 8)
        return scratch_take(ctx, site, logical, 1u, &v->base, true, 0);
    int64_t bytes = cint_pt_bytes(cols, g);
    if (logical > 0 && (bytes > INT64_MAX / per || rows > INT64_MAX / (bytes * per)))
        return fault_refused(ctx, site);
    v->origin = 0;
    v->stride[v->rank - 1] = 1;
    if (group == GT2_PAIR) v->stride[3] = 5 * bytes;
    if (v->rank >= 2) v->stride[v->rank - 2] = rows == 0 ? 0 : bytes * per;
    if (v->rank == 3) v->stride[0] = rows == 0 ? 0 : v->shape[1] * bytes * per;
    if (!scratch_take(ctx, site, logical, 1u, &v->base, charged, rows * bytes * (per / g))) return false;
    if (logical > 0 && group != GT2_PAIR) ctx->scratch->packed_cols = cols;
    return true;
}

bool cint_rt_pt_alloc(cint_ctx *ctx, cint_site site, cint_vdesc *v, int64_t count, unsigned group, bool charged)
{
    return (group == 4u || group == 5u) ? pt_rows(ctx, site, v, count, group, charged) : fault_refused(ctx, site);
}

bool cint_rt_pt52_alloc(cint_ctx *ctx, cint_site site, cint_vdesc *v, int64_t count)
{
    return pt_rows(ctx, site, v, count, GT2_PAIR, true);
}

/* The checks every group dot makes before it reads an element: rows of rank
 * 1, then len(x) == len(w) (E_SHAPE, dimension 0), then, with scales, len(w)
 * == 32 * len(ls) (E_SHAPE, dimension 1), then the packed view (TR-VIEW-1). */
static bool gt2_shape(cint_ctx *ctx, cint_site site, const char *op, unsigned group, const cint_vdesc *w,
                      const cint_vdesc *ls, const cint_vdesc *x)
{
    if (cint_rt_faulted(ctx)) return false;
    if ((group != 4u && group != 5u && group != GT2_PAIR) || w == NULL || x == NULL || w->rank != 1 || x->rank != 1 ||
        w->shape[0] < 0 ||
        x->shape[0] < 0 || (ls != NULL && (ls->rank != 1 || ls->shape[0] < 0)))
        return fault_refused(ctx, site);
    int64_t n = w->shape[0];
    if (x->shape[0] != n) {
        int64_t ops[2] = {0, x->shape[0]};
        return fault_i64s(ctx, site, CINT_E_SHAPE, op, ops, 2u, true, n);
    }
    if (ls != NULL && (ls->shape[0] > INT64_MAX / 32 || n != 32 * ls->shape[0])) {
        int64_t ops[2] = {1, ls->shape[0]};
        return fault_i64s(ctx, site, CINT_E_SHAPE, op, ops, 2u, true, n);
    }
    return group == GT2_PAIR ? cint_pt52_view(ctx, site, w) : cint_pt_view(ctx, site, group, w);
}

/* TR-GT2-1. A term is at most 128 * 16,384 = 2^21 in magnitude, so a chunk
 * of 2^20 groups sums exactly in int64_t, and the chunks in z128. Narrow once. */
static bool gtdot(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *ls,
                  const cint_vdesc *x, uint32_t result, void *out)
{
    static const char *const names[3] = {"gtdot.checked.pt4.i8", "gtdot.checked.pt5.i8", "gtdot.checked.pt5x2.i8"};
    const char *op = gt2_op(names, group);
    if (ls == NULL || out == NULL) return cint_rt_faulted(ctx) ? false : fault_refused(ctx, site);
    if (!gt2_shape(ctx, site, op, group, w, ls, x)) return false;
    cint_rt_z128 sum = z_make(false, 0u, 0u);
    int64_t ng = ls->shape[0], g = 0;
    while (g < ng) {
        int64_t end = ng - g > (INT64_C(1) << 20) ? g + (INT64_C(1) << 20) : ng;
        int64_t part = 0;
        for (; g < end; ++g) {
            uint64_t off = (uint64_t)ls->origin + (uint64_t)g * (uint64_t)ls->stride[0];
            part += (int64_t)((const int8_t *)ls->base)[cint_rt_sext(off, 64u)] * gt2_group(group, w, x, g);
        }
        sum = cint_rt_z_add(sum, cint_rt_z_from_bits(CINT_TAG_I64, (uint64_t)part));
    }
    if (cint_rt_z_cmp(sum, cint_rt_z_min(result)) < 0 || cint_rt_z_cmp(sum, cint_rt_z_max(result)) > 0) {
        cint_fault_record *rec = cint_rt_record_begin(ctx, site, CINT_E_OVERFLOW);
        if (rec != NULL) {
            cint_rt_record_op(rec, op);
            cint_rt_record_operand(rec, CINT_TAG_I64, (uint64_t)w->shape[0]);
            cint_rt_record_range(rec, sum, result);
        }
        return false;
    }
    int64_t value = cint_rt_sext(z_bits(sum), 64u);
    if (result == CINT_TAG_I32) *(int32_t *)out = (int32_t)value;
    else *(int64_t *)out = value;
    return true;
}

bool cint_gtdot_i32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *ls,
                    const cint_vdesc *x, int32_t *out)
{
    return group == GT2_PAIR ? fault_refused(ctx, site) : gtdot(ctx, site, group, w, ls, x, CINT_TAG_I32, out);
}

bool cint_gtdot_i64(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *ls,
                    const cint_vdesc *x, int64_t *out)
{
    return group == GT2_PAIR ? fault_refused(ctx, site) : gtdot(ctx, site, group, w, ls, x, CINT_TAG_I64, out);
}

bool cint_gtdot52_i32(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *ls, const cint_vdesc *x,
                      int32_t *out)
{
    return gtdot(ctx, site, GT2_PAIR, w, ls, x, CINT_TAG_I32, out);
}

bool cint_gtdot52_i64(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *ls, const cint_vdesc *x,
                      int64_t *out)
{
    return gtdot(ctx, site, GT2_PAIR, w, ls, x, CINT_TAG_I64, out);
}

/* TR-GT2-2. A group sum cannot overflow I32, so its only faults are the
 * length check and the group index (index.checked's record, its own name). */
static bool gtdot32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *x,
                    int64_t j, int32_t *out)
{
    static const char *const names[3] = {"gtdot32.checked.pt4.i8", "gtdot32.checked.pt5.i8",
                                         "gtdot32.checked.pt5x2.i8"};
    const char *op = gt2_op(names, group);
    if (out == NULL) return cint_rt_faulted(ctx) ? false : fault_refused(ctx, site);
    if (!gt2_shape(ctx, site, op, group, w, NULL, x)) return false;
    if (j < 0 || j >= w->shape[0] / 32) {
        int64_t ops[1] = {j};
        return fault_i64s(ctx, site, CINT_E_BOUNDS, op, ops, 1u, true, w->shape[0] / 32);
    }
    *out = gt2_group(group, w, x, j);
    return true;
}

bool cint_gtdot32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *x,
                  int64_t j, int32_t *out)
{
    return group == GT2_PAIR ? fault_refused(ctx, site) : gtdot32(ctx, site, group, w, x, j, out);
}

bool cint_gtdot32_52(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int64_t j,
                     int32_t *out)
{
    return gtdot32(ctx, site, GT2_PAIR, w, x, j, out);
}

/* TR-P52-4: S = 3 * S_hi + S_lo, each plane's sum exact by cint_ternary.c's
 * tdot. A row of n <= 2^53 elements bounds |S| by 512 n < 2^62. Narrow once. */
static bool tdot52(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, uint32_t result,
                   void *out)
{
    const char *op = "tdot.checked.pt5x2.i8";
    int64_t lo = 0, hi = 0;
    if (out == NULL) return cint_rt_faulted(ctx) ? false : fault_refused(ctx, site);
    if (!gt2_shape(ctx, site, op, GT2_PAIR, w, NULL, x)) return false;
    if (w->shape[0] > (INT64_C(1) << 53)) return fault_refused(ctx, site);
    cint_vdesc h = *w;
    h.origin += w->stride[3];
    if (!tdot(ctx, site, 5u, w, x, CINT_TAG_I64, &lo) || !tdot(ctx, site, 5u, &h, x, CINT_TAG_I64, &hi)) return false;
    int64_t s = 3 * hi + lo;
    if (result == CINT_TAG_I32 && (s < INT32_MIN || s > INT32_MAX)) {
        cint_fault_record *rec = cint_rt_record_begin(ctx, site, CINT_E_OVERFLOW);
        if (rec != NULL) {
            cint_rt_record_op(rec, op);
            cint_rt_record_operand(rec, CINT_TAG_I64, (uint64_t)w->shape[0]);
            cint_rt_record_range(rec, cint_rt_z_from_bits(CINT_TAG_I64, (uint64_t)s), result);
        }
        return false;
    }
    if (result == CINT_TAG_I32) *(int32_t *)out = (int32_t)s;
    else *(int64_t *)out = s;
    return true;
}

bool cint_tdot52_i32(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int32_t *out)
{
    return tdot52(ctx, site, w, x, CINT_TAG_I32, out);
}

bool cint_tdot52_i64(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int64_t *out)
{
    return tdot52(ctx, site, w, x, CINT_TAG_I64, out);
}

/* ------------------------------------------------------------------------- */
/* fwht64 and fwht64_scale (TR-GT2-4, TR-GT2-5).                             */

/* Inputs within 2^56 in magnitude give block sums within 2^62, so the int64_t
 * butterfly is exact; a block with a larger I64 input takes the z128 one. */
#define GT2_NARROW (INT64_C(1) << 56)

/* The storage index of element i of the rank-1 view v. */
static int64_t fw_index(const cint_vdesc *v, int64_t i)
{
    return cint_rt_sext((uint64_t)v->origin + (uint64_t)i * (uint64_t)v->stride[0], 64u);
}

/* v divided by 2^shift and rounded once by mode (SPEC-01 4.5); mode 0 is
 * fwht64, which does not divide. */
static cint_rt_z128 fw_round(cint_rt_z128 v, unsigned shift, uint32_t mode)
{
    if (mode == 0u || shift == 0u) return v;
    uint64_t d = (uint64_t)1 << shift;
    cint_rt_z128 q = z_make(false, v.hi >> shift, (v.lo >> shift) | (v.hi << (64u - shift)));
    return round_quotient(q, v.lo & (d - 1u), v.negative, d, mode);
}

/* Block b of in, elements of size bytes, transformed into y: y[p] = the sum
 * over q of (-1)^popcount(p & q) * in[64b + q] by six butterfly stages, then
 * rounded by fw_round. Returns 64 when every result lies in the range of tag,
 * else the least p that does not, with its value in *bad. */
static unsigned fw_block(const cint_vdesc *in, uint32_t tag, size_t size, int64_t b, unsigned shift, uint32_t mode,
                         int64_t *y, cint_rt_z128 *bad)
{
    cint_rt_z128 z[64], lo = cint_rt_z_min(tag), hi = cint_rt_z_max(tag);
    bool narrow = true;
    unsigned h, i, j, p;
    for (p = 0u; p < 64u; ++p) {
        int64_t k = fw_index(in, 64 * b + (int64_t)p);
        y[p] = size == 4u ? ((const int32_t *)in->base)[k] : ((const int64_t *)in->base)[k];
        narrow = narrow && y[p] >= -GT2_NARROW && y[p] <= GT2_NARROW;
    }
    for (p = 0u; !narrow && p < 64u; ++p) z[p] = cint_rt_z_from_bits(CINT_TAG_I64, (uint64_t)y[p]);
    for (h = 1u; h < 64u; h <<= 1) {
        for (i = 0u; i < 64u; i += 2u * h) {
            for (j = i; j < i + h; ++j) {
                if (narrow) {
                    int64_t u = y[j], v = y[j + h];
                    y[j] = u + v;
                    y[j + h] = u - v;
                } else {
                    cint_rt_z128 u = z[j], v = z[j + h];
                    z[j] = cint_rt_z_add(u, v);
                    z[j + h] = cint_rt_z_add(u, cint_rt_z_neg(v));
                }
            }
        }
    }
    for (p = 0u; p < 64u; ++p) {
        cint_rt_z128 v = fw_round(narrow ? cint_rt_z_from_bits(CINT_TAG_I64, (uint64_t)y[p]) : z[p], shift, mode);
        if (cint_rt_z_cmp(v, lo) < 0 || cint_rt_z_cmp(v, hi) > 0) {
            *bad = v;
            return p;
        }
        y[p] = cint_rt_sext(z_bits(v), 64u);
    }
    return 64u;
}

/* A record under fwht64.checked.<t> or fwht64_scale.checked.<t>.<mode>, with
 * n I64 operands and, when has_limit, the I64 limit. Returns NULL with no slot. */
static cint_fault_record *fw_fault(cint_ctx *ctx, cint_site site, uint32_t code, uint32_t tag, uint32_t mode,
                                   const int64_t *ops, unsigned n, bool has_limit, int64_t limit)
{
    cint_fault_record *rec = record_checked(ctx, site, (uint16_t)code, mode != 0u ? "fwht64_scale" : "fwht64", tag);
    if (rec == NULL) return NULL;
    if (mode != 0u) cint_rt_record_op(rec, round_modes[mode]);
    for (unsigned i = 0u; i < n; ++i) cint_rt_record_operand(rec, CINT_TAG_I64, (uint64_t)ops[i]);
    if (has_limit) record_limit_i64(rec, limit);
    return rec;
}

/* The checks in order (lengths, whole blocks, the shift, the storage), then
 * every block checked before any is written. Identical views transform in
 * place: block b is read whole before it is written. An element is stored in
 * size bytes: its type's, or 8 for the SIR interpreter's cells, which hold
 * the value sign-extended. */
bool cint_fwht64(cint_ctx *ctx, cint_site site, uint32_t tag, size_t size, const cint_vdesc *out,
                 const cint_vdesc *in, int64_t shift, uint32_t mode)
{
    cint_rt_z128 bad;
    int64_t y[64], ops[2], n, b;
    unsigned p;
    if (cint_rt_faulted(ctx)) return false;
    if ((tag != CINT_TAG_I32 && tag != CINT_TAG_I64) || (size != 8u && size != cint_rt_tag_width(tag) / 8u) ||
        mode > 9u || out == NULL || in == NULL || out->rank != 1 ||
        in->rank != 1 || out->shape[0] < 0 || in->shape[0] < 0)
        return fault_refused(ctx, site);
    n = out->shape[0];
    if (in->shape[0] != n || n % 64 != 0) {
        ops[0] = in->shape[0] != n ? 0 : 1;
        ops[1] = in->shape[0] != n ? in->shape[0] : n % 64;
        (void)fw_fault(ctx, site, CINT_E_SHAPE, tag, mode, ops, 2u, true, ops[0] == 0 ? n : 0);
        return false;
    }
    if (mode != 0u && (shift < 0 || shift > 63)) {
        (void)fw_fault(ctx, site, CINT_E_SHIFT, tag, mode, &shift, 1u, true, 63);
        return false;
    }
    if (cint_rt_view_relation(out, in) == 2)
        return fault_i64s(ctx, site, CINT_E_ALIAS, mode != 0u ? "fwht64_scale.alias" : "fwht64.alias", NULL, 0u, false,
                          0);
    for (b = 0; b < n / 64; ++b) {
        p = fw_block(in, tag, size, b, (unsigned)shift, mode, y, &bad);
        if (p < 64u) {
            ops[0] = 64 * b + (int64_t)p;
            ops[1] = shift;
            cint_fault_record *rec = fw_fault(ctx, site, CINT_E_OVERFLOW, tag, mode, ops, mode != 0u ? 2u : 1u, false, 0);
            if (rec != NULL) cint_rt_record_range(rec, bad, tag);
            return false;
        }
    }
    for (b = 0; b < n / 64; ++b) {
        (void)fw_block(in, tag, size, b, (unsigned)shift, mode, y, &bad);
        for (p = 0u; p < 64u; ++p) {
            int64_t k = fw_index(out, 64 * b + (int64_t)p);
            if (size == 4u) ((int32_t *)out->base)[k] = (int32_t)y[p];
            else ((int64_t *)out->base)[k] = y[p];
        }
    }
    return true;
}
