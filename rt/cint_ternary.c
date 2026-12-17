/* cint_ternary.c: the fault records of T1, T27 and T2 and the digit operations and
 * conversions of the wide types (rt/cint_ternary.h; unit TS module TS-3).
 * rt/cint_rt.c includes this file after rt/cint_wide.c, whose exact integers
 * (wide_z), operand writers and limb steps it uses; it is counted in its own
 * SPEC-09 4.2 row. */
#include "cint_ternary.h"

static bool t_ternary(uint32_t tag)
{
    return CINT_T_SCALAR(tag);
}

static int64_t t_max(uint32_t tag)
{
    return (int64_t)CINT_T_RANGE(tag);
}

static const char *t_ident(uint32_t tag)
{
    return tag == CINT_TAG_T1 ? "t1" : tag == CINT_TAG_T27 ? "t27" : tag == CINT_TAG_T2 ? "t2" : cint_rt_type_ident(tag);
}

/* K, the trit capacity of SPEC-05 section 2, of T27, T2 and the I- and U-types. */
static unsigned t_capacity(uint32_t tag)
{
    switch (tag) {
    case CINT_TAG_T27: return 27u;
    case CINT_TAG_T2: return 2u;
    case CINT_TAG_I8: case CINT_TAG_U8: return 6u;
    case CINT_TAG_I16: case CINT_TAG_U16: return 11u;
    case CINT_TAG_I32: case CINT_TAG_U32: return 21u;
    case CINT_TAG_I64: return 41u;
    case CINT_TAG_U64: return 42u;
    case CINT_TAG_I128: return 81u;
    case CINT_TAG_U128: return 82u;
    case CINT_TAG_I256: return 162u;
    case CINT_TAG_U256: return 163u;
    case CINT_TAG_I512: case CINT_TAG_U512: return 324u;
    case CINT_TAG_I1024: return 647u;
    default: return 0u;
    }
}

void cint_rt_tvalue_ternary(cint_tvalue *v, uint32_t tag, int64_t x)
{
    unsigned n = tag == CINT_TAG_T27 ? 8u : 1u, i;
    uint64_t bits = (uint64_t)x;
    memset(v, 0, sizeof *v);
    v->bytes[0] = (uint8_t)tag;
    for (i = 0u; i < n; i++) v->bytes[1u + i] = (uint8_t)(bits >> (8u * i));
    v->len = (uint16_t)(1u + n);
}

/* An operand: a ternary carrier, a narrow pattern or a wide value's limbs. */
static void t_operand(cint_fault_record *rec, uint32_t tag, const uint64_t *x)
{
    if (!t_ternary(tag)) {
        wide_operand(rec, tag, x);
    } else if (rec->operand_count < CINT_FAULT_MAX_OPERANDS) {
        cint_rt_tvalue_ternary(&rec->operands[rec->operand_count], tag, cint_rt_sext(x[0], 64u));
        rec->operand_count++;
    }
}

static void t_z(wide_z *z, uint32_t tag, const uint64_t *x)
{
    wz_of(z, t_ternary(tag) ? (uint32_t)CINT_TAG_I64 : tag, x);
}

/* exact, and the limit: the bound of rtag on exact's side (IM-106, TR-T27-6). */
static void t_range(cint_fault_record *rec, const wide_z *exact, uint32_t rtag)
{
    if (!t_ternary(rtag)) {
        wz_record_range(rec, exact, rtag);
        return;
    }
    rec->has_exact = (uint8_t)wz_tvalue_z(&rec->exact, exact);
    rec->has_limit = 1u;
    cint_rt_tvalue_ternary(&rec->limit, rtag, exact->negative ? -t_max(rtag) : t_max(rtag));
}

/* cint_rt_record_begin, then the identifier <name>.checked.<t>. */
static cint_fault_record *t_record(cint_ctx *ctx, cint_site site, uint16_t code, const char *name, uint32_t tag)
{
    cint_fault_record *rec = cint_rt_record_begin(ctx, site, code);
    if (rec != NULL) {
        cint_rt_record_op(rec, name);
        cint_rt_record_op(rec, "checked");
        cint_rt_record_op(rec, t_ident(tag));
    }
    return rec;
}

/* m (n limbs) times 3^k in place, by factors of at most 3^40; the product must fit. */
static void t_mul_pow3(uint64_t *m, unsigned n, unsigned k)
{
    while (k > 0u) {
        unsigned c = k > 40u ? 40u : k, i;
        uint64_t d = cint_t_pow3(c), carry = 0u, hi = 0u;
        for (i = 0u; i < n; i++) {
            uint64_t lo = cint_w_mul64(m[i], d, &hi);
            m[i] = lo + carry;
            carry = hi + (m[i] < lo ? 1u : 0u); /* hi < d - 1: no overflow */
        }
        k -= c;
    }
}

bool cint_rt_fault_ternary(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, int64_t a, int64_t b)
{
    static const char *const names[7] = {"", "add", "sub", "mul", "", "div", "rem"};
    uint64_t x[2];
    wide_z za, zb, exact;
    cint_fault_record *rec;
    bool divides = op == CINT_RT_OP_DIV || op == CINT_RT_OP_REM;
    /* A ternary negation, quotient or remainder is never out of range: only div and rem by 0. */
    if (op < CINT_RT_OP_ADD || op > CINT_RT_OP_REM || op == CINT_RT_OP_NEG || !t_ternary(tag) || (divides && b != 0))
        return fault_refused(ctx, site);
    x[0] = (uint64_t)a;
    x[1] = (uint64_t)b;
    rec = t_record(ctx, site, (uint16_t)(divides ? CINT_E_DIV_ZERO : CINT_E_OVERFLOW), names[op], tag);
    if (rec == NULL) return false;
    t_operand(rec, tag, &x[0]);
    t_operand(rec, tag, &x[1]);
    if (divides) return false; /* no exact and no limit (SPEC-01 9.2) */
    t_z(&za, tag, &x[0]);
    t_z(&zb, tag, &x[1]);
    if (op == CINT_RT_OP_MUL) {
        wz_mul(&exact, &za, &zb);
    } else {
        if (op == CINT_RT_OP_SUB) zb.negative = !zb.negative && !cint_w_is_zero(zb.m, WZ_LIMBS);
        wz_add(&exact, &za, &zb);
    }
    t_range(rec, &exact, tag);
    return false;
}

bool cint_rt_fault_tconv(cint_ctx *ctx, cint_site site, uint32_t from_tag, uint32_t to_tag, const uint64_t *x)
{
    cint_fault_record *rec;
    wide_z exact;
    if (x == NULL || !(t_ternary(from_tag) || any_int_tag(from_tag)) || !(t_ternary(to_tag) || any_int_tag(to_tag)) ||
        !(t_ternary(from_tag) || t_ternary(to_tag)))
        return fault_refused(ctx, site);
    rec = t_record(ctx, site, (uint16_t)CINT_E_NARROW, "as", from_tag);
    if (rec == NULL) return false;
    cint_rt_record_op(rec, t_ident(to_tag));
    t_operand(rec, from_tag, x);
    t_z(&exact, from_tag, x);
    t_range(rec, &exact, to_tag);
    return false;
}

bool cint_rt_fault_digit(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, const uint64_t *x, cint_count k)
{
    static const char *const names[5] = {"", "trit", "shl3", "rescale3", "rescale3_rem"};
    unsigned top, pos = 0u;
    bool bad;
    wide_z exact;
    cint_fault_record *rec;
    if (op < CINT_T_TRIT || op > CINT_T_RESCALE3_REM || x == NULL || t_capacity(tag) == 0u || !count_ok(k))
        return fault_refused(ctx, site);
    top = t_capacity(tag) - (op == CINT_T_TRIT ? 1u : 0u);
    bad = !cint_t_pos(k, top, &pos);
    if (!bad && op != CINT_T_SHL3) return fault_refused(ctx, site); /* only shl3 overflows (TR-DIG-6) */
    rec = t_record(ctx, site, (uint16_t)(bad ? CINT_E_SHIFT : CINT_E_OVERFLOW), names[op], tag);
    if (rec == NULL) return false;
    t_operand(rec, tag, x);
    count_operand(rec, k);
    if (bad) {
        record_limit_i64(rec, (int64_t)top); /* the largest position, as for a shift (REF-OQ-04) */
        return false;
    }
    t_z(&exact, tag, x);
    t_mul_pow3(exact.m, WZ_LIMBS, pos);
    t_range(rec, &exact, tag);
    return false;
}

/* ------------------------------------------------------------------------- */
/* Wide types: magnitudes of at most 16 limbs, with room for R(k) and 3^k.    */

#define T_LIMBS 18u

bool cint_rt_digit_wide(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, const uint64_t *x, cint_count k,
                        uint64_t *out)
{
    unsigned n = cint_wide_limbs(tag), pos = 0u, i, c;
    bool s = cint_rt_tag_signed(tag), neg, in;
    uint64_t m[T_LIMBS], q[T_LIMBS], d[T_LIMBS];
    if (n == 0u || x == NULL || out == NULL || op < CINT_T_TRIT || op > CINT_T_RESCALE3_REM ||
        (op == CINT_T_RESCALE3_REM && !s) || !count_ok(k))
        return fault_refused(ctx, site);
    in = cint_t_pos(k, t_capacity(tag) - (op == CINT_T_TRIT ? 1u : 0u), &pos);
    if (cint_rt_faulted(ctx)) return false;
    if (!in) return (void)cint_rt_fault_digit(ctx, site, op, tag, x, k), false;
    memset(m, 0, sizeof m);
    cint_w_copy(m, x, n);
    neg = cint_w_magnitude(m, m, n, s);
    if (op == CINT_T_SHL3) {
        wide_z p;
        bool fits;
        memset(&p, 0, sizeof p);
        cint_w_copy(p.m, m, n);
        t_mul_pow3(p.m, WZ_LIMBS, pos);
        fits = cint_w_is_zero(p.m + n, WZ_LIMBS - n);
        if (fits && s) {
            uint64_t top = p.m[n - 1u] >> 63; /* below 2^(w-1), or exactly 2^(w-1) when negative */
            fits = top == 0u || (neg && p.m[n - 1u] == (uint64_t)1 << 63 && cint_w_is_zero(p.m, n - 1u));
        }
        if (!fits) return (void)cint_rt_fault_digit(ctx, site, op, tag, x, k), false;
        cint_w_cneg(out, p.m, n, neg);
        return true;
    }
    /* q = floor((|x| + R(k)) / 3^k), dividing by 3^40 at a time (floor of floors). */
    memset(d, 0, sizeof d);
    d[0] = 1u;
    t_mul_pow3(d, T_LIMBS, pos);
    cint_w_shr_raw(d, d, 1u, T_LIMBS, false); /* R(k) = floor(3^k / 2), 3^k being odd */
    (void)cint_w_addc(q, m, d, T_LIMBS);
    for (c = pos; c > 0u; c -= c > 40u ? 40u : c) (void)cint_w_udiv1(q, q, T_LIMBS, cint_t_pow3(c > 40u ? 40u : c));
    if (op == CINT_T_TRIT) {
        uint64_t r = 0u;
        for (i = 0u; i < T_LIMBS; i++) r += q[i] % 3u; /* 2^64 = 1 (mod 3) */
        out[0] = (uint64_t)(int64_t)cint_t1_of_mag(neg, r);
        return true;
    }
    if (op == CINT_T_RESCALE3) {
        cint_w_cneg(out, q, n, neg);
        return true;
    }
    /* rescale3_rem: |x| - q 3^k, which lies in [-R(k), R(k)] and in the type. */
    t_mul_pow3(q, T_LIMBS, pos);
    if (cint_w_ucmp(m, q, T_LIMBS) >= 0) {
        (void)cint_w_subb(d, m, q, T_LIMBS);
    } else {
        (void)cint_w_subb(d, q, m, T_LIMBS);
        neg = !neg;
    }
    cint_w_cneg(out, d, n, neg);
    return true;
}

bool cint_rt_as_ternary_wide(cint_ctx *ctx, cint_site site, uint32_t form, uint32_t to_tag, uint32_t from_tag,
                             const uint64_t *x, int64_t *out)
{
    unsigned n = cint_wide_limbs(from_tag);
    uint64_t m[16], r = (uint64_t)t_max(to_tag);
    bool neg, big;
    int64_t v;
    if (n == 0u || !t_ternary(to_tag) || form > CINT_T_AS_SAT || x == NULL || out == NULL)
        return fault_refused(ctx, site);
    cint_w_copy(m, x, n);
    neg = cint_w_magnitude(m, m, n, cint_rt_tag_signed(from_tag));
    big = !cint_w_is_zero(m + 1, n - 1u) || m[0] > r;
    if (form == CINT_T_AS_WRAP) {
        uint64_t mod = 2u * r + 1u;
        v = (int64_t)cint_w_udiv1(m, m, n, mod);
        v = neg ? -v : v;
        *out = v > (int64_t)r ? v - (int64_t)mod : v < -(int64_t)r ? v + (int64_t)mod : v;
        return true;
    }
    if (form == CINT_T_AS) {
        if (cint_rt_faulted(ctx)) return false;
        if (big) return (void)cint_rt_fault_tconv(ctx, site, from_tag, to_tag, x), false;
    }
    v = big ? (int64_t)r : (int64_t)m[0];
    *out = neg ? -v : v;
    return true;
}

bool cint_rt_as_wide_ternary(cint_ctx *ctx, cint_site site, uint32_t form, uint32_t to_tag, uint32_t from_tag,
                             int64_t x, uint64_t *out)
{
    unsigned n = cint_wide_limbs(to_tag);
    uint64_t bits = (uint64_t)x;
    bool clip = x < 0 && !cint_rt_tag_signed(to_tag);
    if (n == 0u || !t_ternary(from_tag) || form > CINT_T_AS_SAT || out == NULL) return fault_refused(ctx, site);
    if (form == CINT_T_AS) {
        if (cint_rt_faulted(ctx)) return false;
        if (clip) return (void)cint_rt_fault_tconv(ctx, site, from_tag, to_tag, &bits), false;
    }
    cint_w_from_narrow(out, n, CINT_TAG_I64, form == CINT_T_AS_SAT && clip ? 0u : bits);
    return true;
}

/* A packed view is formed after the ordinary slice checks, before it can be
 * passed to a function or used as an operand (TR-VIEW-1). */
bool cint_pt_view(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *view)
{
    if (cint_rt_faulted(ctx)) return false;
    if ((group != 4u && group != 5u) || view == NULL || view->rank < 1 || view->rank > 3)
        return fault_refused(ctx, site);
    int64_t step = view->stride[view->rank - 1];
    if (step != 1 || view->origin % group != 0 || (view->rank > 1 && view->stride[0] % group != 0) ||
        (view->rank > 2 && view->stride[1] % group != 0)) {
        int64_t ops[2] = {view->origin, step};
        return fault_i64s(ctx, site, CINT_E_UNSUPPORTED, group == 4u ? "slice.checked.pt4" : "slice.checked.pt5",
                          ops, 2u, false, 0);
    }
    return true;
}

/* Publish selected trits only, including a ragged final byte shared with the parent. */
void cint_pt_copy(unsigned group, const cint_vdesc *dst, const cint_vdesc *src)
{
    int64_t r = dst->rank, outer = r == 3 ? dst->shape[0] : 1, rows = r > 1 ? dst->shape[r - 2] : 1;
    int64_t cols = dst->shape[r - 1];
    if (cols == 0) return;
    for (int64_t h = 0; h < outer; ++h)
        for (int64_t i = 0; i < rows; ++i) {
            int64_t d = dst->origin + (r == 3 ? h * dst->stride[0] : 0) + (r > 1 ? i * dst->stride[r - 2] : 0);
            int64_t s = src->origin + (r == 3 ? h * src->stride[0] : 0) + (r > 1 ? i * src->stride[r - 2] : 0);
            for (int64_t j = 0; j < cols; ++j)
                cint_pt_set(dst->base, group, d + j, cint_pt_get(src->base, group, s + j));
        }
}

/* TR-DOT-5. A chunk contributes at most 65520 * 128 in magnitude and
 * all n <= INT64_MAX products together less than 2^70. Narrow once.
 * No reduction fuel is charged (TR-FUEL-1). */
static bool tdot(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w,
                 const cint_vdesc *x, uint32_t result, void *out)
{
    const char *op = group == 4u ? "tdot.checked.pt4.i8" : "tdot.checked.pt5.i8";
    cint_rt_z128 sum = z_make(false, 0u, 0u);
    int64_t n, i = 0;
    if (cint_rt_faulted(ctx)) return false;
    if ((group != 4u && group != 5u) || w == NULL || x == NULL || out == NULL ||
        w->rank != 1 || x->rank != 1 || x->shape[0] < 0 || w->shape[0] < 0) {
        return fault_refused(ctx, site);
    }
    n = x->shape[0];
    if (w->shape[0] != n) {
        int64_t ops[2] = {0, n};
        return fault_i64s(ctx, site, CINT_E_SHAPE, op, ops, 2u, true, w->shape[0]);
    }
    if (!cint_pt_view(ctx, site, group, w)) return false;
    while (i < n) {
        /* Each nonfinal chunk advances both packed formats by whole bytes. */
        int64_t count = n - i > 65520 ? 65520 : n - i;
        int64_t part = 0;
#if defined(CINT_SIMD_DOT)
        if (x->stride[0] == 1) {
            part = cint_simd_tdot_i8((const unsigned char *)w->base + (w->origin + i) / group, group,
                                     (const unsigned char *)x->base + x->origin + i, (size_t)count);
        } else
#endif
        {
            for (int64_t j = i; j < i + count; ++j) {
                uint64_t off = (uint64_t)x->origin + (uint64_t)j * (uint64_t)x->stride[0];
                int8_t a = ((const int8_t *)x->base)[cint_rt_sext(off, 64u)];
                part += (int)cint_pt_get(w->base, group, w->origin + j) * (int)a;
            }
        }
        sum = cint_rt_z_add(sum, cint_rt_z_from_bits(CINT_TAG_I64, (uint64_t)part));
        i += count;
    }
    if (cint_rt_z_cmp(sum, cint_rt_z_min(result)) < 0 || cint_rt_z_cmp(sum, cint_rt_z_max(result)) > 0) {
        cint_fault_record *rec = cint_rt_record_begin(ctx, site, CINT_E_OVERFLOW);
        if (rec != NULL) {
            cint_rt_record_op(rec, op);
            /* IM-81 defers view identities until arrays have canonical identifiers. */
            cint_rt_record_operand(rec, CINT_TAG_I64, (uint64_t)n);
            cint_rt_record_range(rec, sum, result);
        }
        return false;
    }
    int64_t value = cint_rt_sext(z_bits(sum), 64u);
    if (result == CINT_TAG_I32) *(int32_t *)out = (int32_t)value;
    else *(int64_t *)out = value;
    return true;
}

bool cint_tdot_i32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w,
                   const cint_vdesc *x, int32_t *out)
{
    return tdot(ctx, site, group, w, x, CINT_TAG_I32, out);
}

bool cint_tdot_i64(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w,
                   const cint_vdesc *x, int64_t *out)
{
    return tdot(ctx, site, group, w, x, CINT_TAG_I64, out);
}
