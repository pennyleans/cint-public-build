/* cint_ternary.h: the ternary scalars T1 and T27 and the digit operations of
 * unit TS (SPEC-05I.6 sections 3, 4 and 9.4, TR-T27-6, TR-IMPL-1 items 1 to 3;
 * docs/design/notes/2026-11-30-t27-scalar-unit.md, module TS-3), and the
 * 2-trit scalar T2 of unit GT2 (SPEC-05 3.2a): an int8_t in [-4, 4], tag 45,
 * with the helpers of T1 under the suffix t2 (section 3a).
 *
 * Carriers (TR-T1-6, TR-T27-4): a T1 is an int8_t in [-1, 1] and a T27 an
 * int64_t in [-M, M], M = R(27) = (3^27 - 1) / 2; their tags are 41 and 42
 * (SPEC-01 IM-146). Every helper takes carriers in range. A carrier from the
 * host, a checkpoint or a buffer is checked first by cint_t1_valid or
 * cint_t27_valid (TR-VAL-2). No helper reads the bits of a ternary value, and
 * the binary fault writers of cint_rt.h refuse a ternary tag.
 *
 * For t in t1 t27, with C type CT (int8_t, int64_t):
 *   checked     bool cint_<op>_<t>(ctx, site, CT a, CT b, CT *out) for add,
 *               sub, mul, div and rem (floor, SPEC-01 4.4); bool
 *               cint_neg_<t>(ctx, site, CT a, CT *out), which never faults
 *   wrapping    CT cint_<op>_wrap_<t>(CT a, CT b) for add, sub and mul, and
 *               CT cint_neg_wrap_<t>(CT a): balres modulo 3^n (X-1)
 *   saturating  CT cint_<op>_sat_<t>(CT a, CT b) for add, sub and mul: clamp
 *   conversions for s in i8 i16 i32 i64 u8 u16 u32 u64 and the other ternary
 *               type, with C type CS: bool cint_as_<t>_from_<s>(ctx, site,
 *               CS x, CT *out), CT cint_as_wrap_<t>_from_<s>(CS x), CT
 *               cint_as_sat_<t>_from_<s>(CS x), and the reverse, bool
 *               cint_as_<s>_from_<t>(ctx, site, CT x, CS *out), CS
 *               cint_as_wrap_<s>_from_<t>(CT x), CS cint_as_sat_<s>_from_<t>(CT x)
 * For s in i8 i16 i32 i64 u8 u16 u32 u64 t27, with K its trit capacity
 * (SPEC-05 section 2) and k a position of any integer type (cint_count):
 *   digits      bool cint_trit_<s>(ctx, site, CS x, cint_count i, int8_t *out),
 *               bool cint_shl3_<s> and cint_rescale3_<s>(ctx, site, CS x,
 *               cint_count k, CS *out), and cint_rescale3_rem_<s> for the
 *               signed s and t27 (TR-DIG-5); int8_t cint_sign_<s>(CS x)
 * For the wide types I128 to I1024 and U128 to U512, by tag and limbs
 * (rt/cint_wide.h; out may alias x):
 *   bool cint_rt_digit_wide(ctx, site, op, tag, x, k, out): op CINT_T_TRIT
 *               (out[0] the T1 as an int64_t pattern), CINT_T_SHL3,
 *               CINT_T_RESCALE3 or CINT_T_RESCALE3_REM (signed tags)
 *   bool cint_rt_as_ternary_wide(ctx, site, form, to, from, x, int64_t *out)
 *               and cint_rt_as_wide_ternary(ctx, site, form, to, from,
 *               int64_t x, uint64_t *out), form CINT_T_AS, CINT_T_AS_WRAP or
 *               CINT_T_AS_SAT; a T1 result is written as an int64_t
 *   int8_t cint_rt_sign_wide(tag, x)
 * A failed check writes its record through cint_rt_fault_ternary,
 * cint_rt_fault_tconv or cint_rt_fault_digit (rt/cint_ternary.c, which
 * rt/cint_rt.c includes): operation identifiers with the components t1 and
 * t27, operands with their own tags, and the limit of a ternary result typed
 * by it (TR-T27-6). A digit position outside 0 to K - 1 (trit) or 0 to K
 * faults E_SHIFT with that upper bound as an I64 limit (TR-DIG-6, REF-OQ-51).
 *
 * T27 multiplication splits a magnitude at 2^21, so every product it forms is
 * below 2^63 and no 128-bit type is used (9.4). rescale3 works on magnitudes
 * and compares the remainder with R(k), never 2r with 3^k (9.4; fixtures
 * RS-09, RS-21 to RS-24). No binary floating-point types (EMIT-01).
 */
#ifndef CINT_TERNARY_H
#define CINT_TERNARY_H

#include "cint_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility push(hidden)
#endif

/* ------------------------------------------------------------------------- */
/* 1. Tags, bounds and the out-of-line writers.                               */

/* SPEC-05 5.1-5.6. Slot counts, origins and strides stay in trits. Only the
 * storage count and the final address of a load or store are in bytes. */
static inline int64_t cint_pt_bytes(int64_t slots, unsigned group)
{
    return slots / group + (slots % group != 0);
}

static inline int8_t cint_pt_get(const void *base, unsigned group, int64_t slot)
{
    unsigned b = ((const unsigned char *)base)[slot / group];
    unsigned i = (unsigned)(slot % group);
    if (group == 4u) {
        unsigned field = (b >> (2u * i)) & 3u;
        return (int8_t)(field == 3u ? -1 : field == 1u ? 1 : 0);
    }
    /* Adding 121 changes balanced digits to ordinary base-3 digits plus one.
     * Invalid bytes decode to zero, keeping every result in T1 (TR-VAL-4). */
    if (b > 121u && b < 135u) return 0;
    b = (b + 121u) & 255u;
    while (i != 0u) {
        b /= 3u;
        --i;
    }
    return (int8_t)((int)(b % 3u) - 1);
}

static inline void cint_pt_set(void *base, unsigned group, int64_t slot, int8_t value)
{
    unsigned char *p = (unsigned char *)base + slot / group;
    unsigned i = (unsigned)(slot % group);
    if (group == 4u) {
        unsigned shift = 2u * i;
        unsigned field = value < 0 ? 3u : (unsigned)value;
        *p = (unsigned char)(((unsigned)*p & ~(3u << shift)) | (field << shift));
    } else {
        int factor = 1;
        int old = cint_pt_get(base, group, slot);
        while (i != 0u) {
            factor *= 3;
            --i;
        }
        *p = (unsigned char)((int)*p + ((int)value - old) * factor);
    }
}

/* A packed local consumes count trits of quota and ceil(count/group) bytes of storage. */
bool cint_rt_scratch_pt(cint_ctx *ctx, cint_site site, int64_t count, unsigned group, void **out);

bool cint_rt_pt_alloc(cint_ctx *ctx, cint_site site, cint_vdesc *v, int64_t count, unsigned group, bool charged);
void cint_pt_copy(unsigned group, const cint_vdesc *dst, const cint_vdesc *src);
bool cint_tdot_i64(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w,
                   const cint_vdesc *x, int64_t *out);
bool cint_pt_view(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *view);
bool cint_tdot_i32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w,
                   const cint_vdesc *x, int32_t *out);

#define CINT_TAG_T1 0x41
#define CINT_TAG_T27 0x42
#define CINT_TAG_PT5 0x43
#define CINT_TAG_PT4 0x44
#define CINT_TAG_T2 0x45
#define CINT_TAG_PT5X2 0x46   /* PT5x2 of unit GT2 (SPEC-05 TR-P52-5) */
/* The group g of a host row type (SPEC-05 5.7; rt/cint_packed.c): 5 for PT5 and 4 for PT4 with a
 * row length of 1 or more trits and no other field set; 0 for every other type. */
static inline unsigned cint_pt_host_group(const cint_type *t)
{
    if (t->trits == 0u || t->storage != 0u || t->reserved0 != 0u || t->frac_bits != 0u || t->reserved1 != 0u ||
        t->record_id != 0u)
        return 0u;
    return t->code == CINT_TAG_PT5 ? 5u : t->code == CINT_TAG_PT4 ? 4u : 0u;
}
#define CINT_T27_MAX INT64_C(3812798742493) /* M = R(27) */
#define CINT_T27_MOD INT64_C(7625597484987) /* 3^27 */
/* Whether tag is a ternary scalar, and its largest magnitude R(n). */
#define CINT_T_SCALAR(tag) ((tag) == CINT_TAG_T1 || (tag) == CINT_TAG_T27 || (tag) == CINT_TAG_T2)
#define CINT_T_RANGE(tag) ((tag) == CINT_TAG_T1 ? 1u : (tag) == CINT_TAG_T2 ? 4u : (uint64_t)CINT_T27_MAX)

#define CINT_T_TRIT 1u
#define CINT_T_SHL3 2u
#define CINT_T_RESCALE3 3u
#define CINT_T_RESCALE3_REM 4u

#define CINT_T_AS 0u
#define CINT_T_AS_WRAP 1u
#define CINT_T_AS_SAT 2u

/* add, sub or mul out of range, or div or rem by zero (op as cint_rt_fault_arith),
 * on T1 or T27 operands a and b. Returns false. */
bool cint_rt_fault_ternary(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, int64_t a, int64_t b);
/* E_NARROW of as.checked.<from>.<to> where either side is ternary: x is one 64-bit
 * pattern, or a wide source's limbs. Returns false. */
bool cint_rt_fault_tconv(cint_ctx *ctx, cint_site site, uint32_t from_tag, uint32_t to_tag, const uint64_t *x);
/* E_SHIFT for a position outside the operation's range, else E_OVERFLOW of shl3:
 * x as for cint_rt_fault_tconv, of an I-type, a U-type or T27. Returns false. */
bool cint_rt_fault_digit(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, const uint64_t *x, cint_count k);
/* The tagged value of a T1 or T27 carrier (SPEC-05 SER-03). */
void cint_rt_tvalue_ternary(cint_tvalue *v, uint32_t tag, int64_t x);
bool cint_rt_digit_wide(cint_ctx *ctx, cint_site site, uint32_t op, uint32_t tag, const uint64_t *x, cint_count k,
                        uint64_t *out);
bool cint_rt_as_ternary_wide(cint_ctx *ctx, cint_site site, uint32_t form, uint32_t to_tag, uint32_t from_tag,
                             const uint64_t *x, int64_t *out);
bool cint_rt_as_wide_ternary(cint_ctx *ctx, cint_site site, uint32_t form, uint32_t to_tag, uint32_t from_tag,
                             int64_t x, uint64_t *out);

static inline bool cint_t1_valid(int8_t x)
{
    return x >= -1 && x <= 1;
}

static inline bool cint_t27_valid(int64_t x)
{
    return x >= -CINT_T27_MAX && x <= CINT_T27_MAX;
}

static inline bool cint_t2_valid(int8_t x)
{
    return x >= -4 && x <= 4;
}

/* Whether the sign-extended 64-bit pattern `bits` of a value of type `tag` is a valid carrier:
 * -1 to 1 for T1, -4 to 4 for T2, -M to M for T27 (TR-T1-6, TR-T2-5, TR-T27-4, TR-VAL-2); true
 * for any other tag, so the registry, the decoders and the harness test every tag with it. */
static inline bool cint_rt_carrier_ok(uint32_t tag, uint64_t bits)
{
    uint64_t r = CINT_T_RANGE(tag);
    return !CINT_T_SCALAR(tag) || bits + r <= 2u * r;
}

/* ------------------------------------------------------------------------- */
/* 2. Powers of three and positions.                                          */

/* 3^k for k <= 40 (3^40 < 2^64 < 3^41). */
static inline uint64_t cint_t_pow3(unsigned k)
{
    static const uint64_t p[41] = {
        UINT64_C(1), UINT64_C(3), UINT64_C(9), UINT64_C(27), UINT64_C(81), UINT64_C(243), UINT64_C(729),
        UINT64_C(2187), UINT64_C(6561), UINT64_C(19683), UINT64_C(59049), UINT64_C(177147),
        UINT64_C(531441), UINT64_C(1594323), UINT64_C(4782969), UINT64_C(14348907), UINT64_C(43046721),
        UINT64_C(129140163), UINT64_C(387420489), UINT64_C(1162261467), UINT64_C(3486784401),
        UINT64_C(10460353203), UINT64_C(31381059609), UINT64_C(94143178827), UINT64_C(282429536481),
        UINT64_C(847288609443), UINT64_C(2541865828329), UINT64_C(7625597484987), UINT64_C(22876792454961),
        UINT64_C(68630377364883), UINT64_C(205891132094649), UINT64_C(617673396283947),
        UINT64_C(1853020188851841), UINT64_C(5559060566555523), UINT64_C(16677181699666569),
        UINT64_C(50031545098999707), UINT64_C(150094635296999121), UINT64_C(450283905890997363),
        UINT64_C(1350851717672992089), UINT64_C(4052555153018976267), UINT64_C(12157665459056928801)};
    return p[k];
}

/* R(k) = (3^k - 1) / 2 for k <= 41 (SPEC-05 1.2). */
static inline uint64_t cint_t_r(unsigned k)
{
    return k <= 40u ? (cint_t_pow3(k) - 1u) / 2u : UINT64_C(18236498188585393201);
}

/* round(a / 3^k) of a magnitude, k <= 42 (9.4): 3^k is odd, so there is no tie,
 * and the remainder is compared with R(k), never doubled. */
static inline uint64_t cint_t_rescale_mag(uint64_t a, unsigned k)
{
    uint64_t d, q;
    if (k > 40u) return k == 41u && a > cint_t_r(41u) ? 1u : 0u; /* R(42) > 2^64 */
    d = cint_t_pow3(k);
    q = a / d;
    return a - q * d > cint_t_r(k) ? q + 1u : q;
}

/* Whether a digit position of any integer type lies in 0 to top (TR-DIG-0); its
 * value in *pos. A wide count is read from its limbs (RT-OQ-52). */
static inline bool cint_t_pos(cint_count k, unsigned top, unsigned *pos)
{
    uint64_t v = k.bits;
    if ((k.tag & 0x0fu) > 4u) {
        unsigned n = cint_rt_tag_width(k.tag) / 64u, i;
        for (i = 1u; i < n; i++) {
            if (k.limbs[i] != 0u) return false;
        }
        v = k.limbs[0];
    } else if (cint_rt_tag_signed(k.tag) && (v >> 63) != 0u) {
        return false;
    }
    if (v > top) return false;
    *pos = (unsigned)v;
    return true;
}

static inline int8_t cint_rt_sign_wide(uint32_t tag, const uint64_t *x)
{
    unsigned n = cint_rt_tag_width(tag) / 64u, i;
    if (cint_rt_tag_signed(tag) && (x[n - 1u] >> 63) != 0u) return -1;
    for (i = 0u; i < n; i++) {
        if (x[i] != 0u) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* 3. T27 and T1 arithmetic.                                                  */

/* balres_(3^27)(r) for |r| < 3^27 + M. */
static inline int64_t cint_t27_fold(int64_t r)
{
    return r > CINT_T27_MAX ? r - CINT_T27_MOD : r < -CINT_T27_MAX ? r + CINT_T27_MOD : r;
}

static inline int64_t cint_t27_clamp(int64_t r)
{
    return r > CINT_T27_MAX ? CINT_T27_MAX : r < -CINT_T27_MAX ? -CINT_T27_MAX : r;
}

static inline uint64_t cint_t27_mag(int64_t a)
{
    return (uint64_t)(a < 0 ? -a : a);
}

/* The product of two T27 magnitudes (below 2^42): true when it exceeds M, else
 * the product in *p. When either is below 2^21 the product is below 2^63. */
static inline bool cint_t27_mul_over(uint64_t a, uint64_t b, uint64_t *p)
{
    if ((a >> 21) != 0u && (b >> 21) != 0u) return true; /* at least 2^42 > M */
    *p = a * b;
    return *p > (uint64_t)CINT_T27_MAX;
}

/* a * b reduced modulo 3^27, b split at 2^21: each partial product is below
 * 2^63, and (t << 21) + u stays below 2^64 for t, u < 3^27 < 2^43. */
static inline uint64_t cint_t27_mul_mod(uint64_t a, uint64_t b)
{
    const uint64_t p = (uint64_t)CINT_T27_MOD;
    uint64_t t = (a * (b >> 21)) % p;
    return ((t << 21) + (a * (b & 0x1FFFFFu)) % p) % p;
}

static inline bool cint_add_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t b, int64_t *out)
{
    int64_t r = a + b; /* 2M < 2^63 (9.4) */
    if (cint_rt_faulted(ctx)) return false;
    if (!cint_t27_valid(r)) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_ADD, CINT_TAG_T27, a, b), false;
    *out = r;
    return true;
}

static inline bool cint_sub_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t b, int64_t *out)
{
    int64_t r = a - b;
    if (cint_rt_faulted(ctx)) return false;
    if (!cint_t27_valid(r)) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_SUB, CINT_TAG_T27, a, b), false;
    *out = r;
    return true;
}

static inline bool cint_mul_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t b, int64_t *out)
{
    uint64_t p = 0u;
    bool over = cint_t27_mul_over(cint_t27_mag(a), cint_t27_mag(b), &p);
    if (cint_rt_faulted(ctx)) return false;
    if (over) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_MUL, CINT_TAG_T27, a, b), false;
    *out = (a < 0) != (b < 0) ? -(int64_t)p : (int64_t)p;
    return true;
}

static inline bool cint_neg_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = -a;
    return true;
}

/* Floor division; a T27 quotient is never out of range, so only E_DIV_ZERO. */
static inline bool cint_div_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t b, int64_t *out)
{
    int64_t q = b != 0 ? a / b : 0, r = b != 0 ? a % b : 0;
    if (r != 0 && (r < 0) != (b < 0)) q -= 1;
    if (cint_rt_faulted(ctx)) return false;
    if (b == 0) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_DIV, CINT_TAG_T27, a, b), false;
    *out = q;
    return true;
}

static inline bool cint_rem_t27(cint_ctx *ctx, cint_site site, int64_t a, int64_t b, int64_t *out)
{
    int64_t r = b != 0 ? a % b : 0;
    if (r != 0 && (r < 0) != (b < 0)) r += b;
    if (cint_rt_faulted(ctx)) return false;
    if (b == 0) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_REM, CINT_TAG_T27, a, b), false;
    *out = r;
    return true;
}

static inline int64_t cint_add_wrap_t27(int64_t a, int64_t b)
{
    return cint_t27_fold(a + b);
}

static inline int64_t cint_sub_wrap_t27(int64_t a, int64_t b)
{
    return cint_t27_fold(a - b);
}

static inline int64_t cint_mul_wrap_t27(int64_t a, int64_t b)
{
    int64_t v = (int64_t)cint_t27_mul_mod(cint_t27_mag(a), cint_t27_mag(b));
    return cint_t27_fold((a < 0) != (b < 0) ? -v : v);
}

static inline int64_t cint_neg_wrap_t27(int64_t a)
{
    return -a;
}

static inline int64_t cint_add_sat_t27(int64_t a, int64_t b)
{
    return cint_t27_clamp(a + b);
}

static inline int64_t cint_sub_sat_t27(int64_t a, int64_t b)
{
    return cint_t27_clamp(a - b);
}

static inline int64_t cint_mul_sat_t27(int64_t a, int64_t b)
{
    uint64_t p = 0u;
    bool neg = (a < 0) != (b < 0);
    int64_t v = cint_t27_mul_over(cint_t27_mag(a), cint_t27_mag(b), &p) ? CINT_T27_MAX : (int64_t)p;
    return neg ? -v : v;
}

/* T1: sums and differences lie in [-2, 2]; a product never leaves [-1, 1]. */
static inline int8_t cint_t1_fold(int r)
{
    return (int8_t)(r > 1 ? r - 3 : r < -1 ? r + 3 : r);
}

static inline int8_t cint_t1_clamp(int r)
{
    return (int8_t)(r > 1 ? 1 : r < -1 ? -1 : r);
}

static inline bool cint_add_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out)
{
    int r = a + b;
    if (cint_rt_faulted(ctx)) return false;
    if (r > 1 || r < -1) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_ADD, CINT_TAG_T1, a, b), false;
    *out = (int8_t)r;
    return true;
}

static inline bool cint_sub_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out)
{
    int r = a - b;
    if (cint_rt_faulted(ctx)) return false;
    if (r > 1 || r < -1) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_SUB, CINT_TAG_T1, a, b), false;
    *out = (int8_t)r;
    return true;
}

static inline bool cint_mul_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = (int8_t)(a * b);
    return true;
}

static inline bool cint_neg_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = (int8_t)-a;
    return true;
}

/* b is -1 or 1 when it is not 0: the quotient is a * b, exactly, and the remainder 0. */
static inline bool cint_div_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out)
{
    if (cint_rt_faulted(ctx)) return false;
    if (b == 0) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_DIV, CINT_TAG_T1, a, b), false;
    *out = (int8_t)(a * b);
    return true;
}

static inline bool cint_rem_t1(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out)
{
    if (cint_rt_faulted(ctx)) return false;
    if (b == 0) return (void)cint_rt_fault_ternary(ctx, site, CINT_RT_OP_REM, CINT_TAG_T1, a, b), false;
    *out = 0;
    return true;
}

static inline int8_t cint_add_wrap_t1(int8_t a, int8_t b)
{
    return cint_t1_fold(a + b);
}

static inline int8_t cint_sub_wrap_t1(int8_t a, int8_t b)
{
    return cint_t1_fold(a - b);
}

static inline int8_t cint_mul_wrap_t1(int8_t a, int8_t b)
{
    return (int8_t)(a * b);
}

static inline int8_t cint_neg_wrap_t1(int8_t a)
{
    return (int8_t)-a;
}

static inline int8_t cint_add_sat_t1(int8_t a, int8_t b)
{
    return cint_t1_clamp(a + b);
}

static inline int8_t cint_sub_sat_t1(int8_t a, int8_t b)
{
    return cint_t1_clamp(a - b);
}

static inline int8_t cint_mul_sat_t1(int8_t a, int8_t b)
{
    return (int8_t)(a * b);
}

/* ------------------------------------------------------------------------- */
/* 3a. T2 arithmetic (SPEC-05 TR-T2-2): every exact result lies in [-16, 16]. */

static inline int8_t cint_t2_fold(int r)
{
    r %= 9;
    return (int8_t)(r > 4 ? r - 9 : r < -4 ? r + 9 : r);
}

static inline int8_t cint_t2_clamp(int r)
{
    return (int8_t)(r > 4 ? 4 : r < -4 ? -4 : r);
}

/* Checked add, sub and mul, and floor div and rem, whose results never leave the range. */
#define CINT_T2_CHECKED(NAME, OP, EXACT, BAD)                                                          \
    static inline bool cint_##NAME##_t2(cint_ctx *ctx, cint_site site, int8_t a, int8_t b, int8_t *out) \
    {                                                                                                  \
        int r = (EXACT);                                                                               \
        if (cint_rt_faulted(ctx)) return false;                                                        \
        if (BAD) return (void)cint_rt_fault_ternary(ctx, site, (OP), CINT_TAG_T2, a, b), false;        \
        *out = (int8_t)r;                                                                              \
        return true;                                                                                   \
    }
CINT_T2_CHECKED(add, CINT_RT_OP_ADD, a + b, r > 4 || r < -4)
CINT_T2_CHECKED(sub, CINT_RT_OP_SUB, a - b, r > 4 || r < -4)
CINT_T2_CHECKED(mul, CINT_RT_OP_MUL, a * b, r > 4 || r < -4)
CINT_T2_CHECKED(div, CINT_RT_OP_DIV, b == 0 ? 0 : a / b - (a % b != 0 && (a % b < 0) != (b < 0)), b == 0)
CINT_T2_CHECKED(rem, CINT_RT_OP_REM, b == 0 ? 0 : a % b + (a % b != 0 && (a % b < 0) != (b < 0) ? b : 0), b == 0)

static inline bool cint_neg_t2(cint_ctx *ctx, cint_site site, int8_t a, int8_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = (int8_t)-a;
    return true;
}

static inline int8_t cint_add_wrap_t2(int8_t a, int8_t b) { return cint_t2_fold(a + b); }
static inline int8_t cint_sub_wrap_t2(int8_t a, int8_t b) { return cint_t2_fold(a - b); }
static inline int8_t cint_mul_wrap_t2(int8_t a, int8_t b) { return cint_t2_fold(a * b); }
static inline int8_t cint_neg_wrap_t2(int8_t a) { return (int8_t)-a; }
static inline int8_t cint_add_sat_t2(int8_t a, int8_t b) { return cint_t2_clamp(a + b); }
static inline int8_t cint_sub_sat_t2(int8_t a, int8_t b) { return cint_t2_clamp(a - b); }
static inline int8_t cint_mul_sat_t2(int8_t a, int8_t b) { return cint_t2_clamp(a * b); }

/* ------------------------------------------------------------------------- */
/* 4. Conversions (TR-T1-5, TR-T27-3; SPEC-01 IM-50, IM-165).                 */

/* The sign and magnitude of a narrow value, and a value from them. */
#define CINT_T_NEG_S(x) ((x) < 0)
#define CINT_T_NEG_U(x) false
#define CINT_T_MAG_S(x) ((x) < 0 ? (uint64_t)0 - (uint64_t)(int64_t)(x) : (uint64_t)(int64_t)(x))
#define CINT_T_MAG_U(x) ((uint64_t)(x))
#define CINT_T_OF_S(CT, neg, m) ((CT)cint_rt_sext((neg) ? (uint64_t)0 - (m) : (m), 64u))
#define CINT_T_OF_U(CT, neg, m) ((void)(neg), (CT)(m))

/* balres modulo 3 of a signed magnitude: (neg ? -1 : 1) * balres_3(m). */
static inline int8_t cint_t1_of_mag(bool neg, uint64_t m)
{
    int r = (int)(m % 3u);
    if (r == 2) r = -1;
    return (int8_t)(neg ? -r : r);
}

static inline int64_t cint_t27_of_mag(bool neg, uint64_t m)
{
    int64_t v = (int64_t)(m % (uint64_t)CINT_T27_MOD);
    return cint_t27_fold(neg ? -v : v);
}

/* m <= r, as a call: for a narrow source the compare is constant, which -Wtype-limits reports. */
static inline bool cint_t_within(uint64_t m, uint64_t r)
{
    return m <= r;
}

#define CINT_T_CONV(S, CS, STAG, SK, SW)                                                              \
    static inline bool cint_as_t27_from_##S(cint_ctx *ctx, cint_site site, CS x, int64_t *out)        \
    {                                                                                                 \
        uint64_t bits = CINT_RT_BITS_##SK(x);                                                         \
        bool fits = cint_t_within(CINT_T_MAG_##SK(x), (uint64_t)CINT_T27_MAX);                        \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, (STAG), CINT_TAG_T27, &bits), false;   \
        *out = (int64_t)x;                                                                            \
        return true;                                                                                  \
    }                                                                                                 \
    static inline int64_t cint_as_wrap_t27_from_##S(CS x)                                             \
    {                                                                                                 \
        return cint_t27_of_mag(CINT_T_NEG_##SK(x), CINT_T_MAG_##SK(x));                               \
    }                                                                                                 \
    static inline int64_t cint_as_sat_t27_from_##S(CS x)                                              \
    {                                                                                                 \
        uint64_t m = CINT_T_MAG_##SK(x);                                                              \
        int64_t v = m > (uint64_t)CINT_T27_MAX ? CINT_T27_MAX : (int64_t)m;                           \
        return CINT_T_NEG_##SK(x) ? -v : v;                                                           \
    }                                                                                                 \
    static inline bool cint_as_t1_from_##S(cint_ctx *ctx, cint_site site, CS x, int8_t *out)          \
    {                                                                                                 \
        uint64_t bits = CINT_RT_BITS_##SK(x);                                                         \
        bool fits = cint_t_within(CINT_T_MAG_##SK(x), 1u);                                            \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, (STAG), CINT_TAG_T1, &bits), false;    \
        *out = (int8_t)x;                                                                             \
        return true;                                                                                  \
    }                                                                                                 \
    static inline int8_t cint_as_wrap_t1_from_##S(CS x)                                               \
    {                                                                                                 \
        return cint_t1_of_mag(CINT_T_NEG_##SK(x), CINT_T_MAG_##SK(x));                                \
    }                                                                                                 \
    static inline int8_t cint_as_sat_t1_from_##S(CS x)                                                \
    {                                                                                                 \
        int8_t v = (int8_t)(CINT_T_MAG_##SK(x) != 0u ? 1 : 0);                                        \
        return (int8_t)(CINT_T_NEG_##SK(x) ? -v : v);                                                 \
    }                                                                                                 \
    static inline bool cint_as_##S##_from_t27(cint_ctx *ctx, cint_site site, int64_t x, CS *out)      \
    {                                                                                                 \
        uint64_t bits = (uint64_t)x;                                                                  \
        bool fits = cint_rt_fits(bits, true, (STAG));                                                 \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, CINT_TAG_T27, (STAG), &bits), false;   \
        *out = (CS)CINT_RT_NARROW_##SK(bits, (SW));                                                   \
        return true;                                                                                  \
    }                                                                                                 \
    static inline CS cint_as_wrap_##S##_from_t27(int64_t x)                                           \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK((uint64_t)x, (SW));                                            \
    }                                                                                                 \
    static inline CS cint_as_sat_##S##_from_t27(int64_t x)                                            \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK(cint_rt_sat_bits((uint64_t)x, true, (STAG)), (SW));            \
    }                                                                                                 \
    static inline bool cint_as_##S##_from_t1(cint_ctx *ctx, cint_site site, int8_t x, CS *out)       \
    {                                                                                                 \
        uint64_t bits = (uint64_t)(int64_t)x;                                                         \
        bool fits = cint_rt_fits(bits, true, (STAG));                                                 \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, CINT_TAG_T1, (STAG), &bits), false;    \
        *out = (CS)CINT_RT_NARROW_##SK(bits, (SW));                                                   \
        return true;                                                                                  \
    }                                                                                                 \
    static inline CS cint_as_wrap_##S##_from_t1(int8_t x)                                             \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK((uint64_t)(int64_t)x, (SW));                                   \
    }                                                                                                 \
    static inline CS cint_as_sat_##S##_from_t1(int8_t x)                                              \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK(cint_rt_sat_bits((uint64_t)(int64_t)x, true, (STAG)), (SW));   \
    }
CINT_T_CONV(i8, int8_t, CINT_TAG_I8, S, 8u)
CINT_T_CONV(i16, int16_t, CINT_TAG_I16, S, 16u)
CINT_T_CONV(i32, int32_t, CINT_TAG_I32, S, 32u)
CINT_T_CONV(i64, int64_t, CINT_TAG_I64, S, 64u)
CINT_T_CONV(u8, uint8_t, CINT_TAG_U8, U, 8u)
CINT_T_CONV(u16, uint16_t, CINT_TAG_U16, U, 16u)
CINT_T_CONV(u32, uint32_t, CINT_TAG_U32, U, 32u)
CINT_T_CONV(u64, uint64_t, CINT_TAG_U64, U, 64u)

/* T2 (TR-T2-3): into T2 from an integer, T1 or T27 source S, and from T2 into a binary S. */
static inline int8_t cint_t2_of_mag(bool neg, uint64_t m)
{
    int r = (int)(m % 9u);
    return cint_t2_fold(neg ? -r : r);
}

#define CINT_T2_CONV_TO(S, CS, STAG, SK)                                                              \
    static inline bool cint_as_t2_from_##S(cint_ctx *ctx, cint_site site, CS x, int8_t *out)          \
    {                                                                                                 \
        uint64_t bits = CINT_RT_BITS_##SK(x);                                                         \
        bool fits = cint_t_within(CINT_T_MAG_##SK(x), 4u);                                            \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, (STAG), CINT_TAG_T2, &bits), false;    \
        *out = (int8_t)x;                                                                             \
        return true;                                                                                  \
    }                                                                                                 \
    static inline int8_t cint_as_wrap_t2_from_##S(CS x)                                               \
    {                                                                                                 \
        return cint_t2_of_mag(CINT_T_NEG_##SK(x), CINT_T_MAG_##SK(x));                                \
    }                                                                                                 \
    static inline int8_t cint_as_sat_t2_from_##S(CS x)                                                \
    {                                                                                                 \
        uint64_t m = CINT_T_MAG_##SK(x);                                                              \
        int8_t v = (int8_t)(m > 4u ? 4u : m);                                                         \
        return (int8_t)(CINT_T_NEG_##SK(x) ? -v : v);                                                 \
    }
#define CINT_T2_CONV(S, CS, STAG, SK, SW)                                                             \
    CINT_T2_CONV_TO(S, CS, STAG, SK)                                                                  \
    static inline bool cint_as_##S##_from_t2(cint_ctx *ctx, cint_site site, int8_t x, CS *out)       \
    {                                                                                                 \
        uint64_t bits = (uint64_t)(int64_t)x;                                                         \
        bool fits = cint_rt_fits(bits, true, (STAG));                                                 \
        if (cint_rt_faulted(ctx)) return false;                                                       \
        if (!fits) return (void)cint_rt_fault_tconv(ctx, site, CINT_TAG_T2, (STAG), &bits), false;    \
        *out = (CS)CINT_RT_NARROW_##SK(bits, (SW));                                                   \
        return true;                                                                                  \
    }                                                                                                 \
    static inline CS cint_as_wrap_##S##_from_t2(int8_t x)                                             \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK((uint64_t)(int64_t)x, (SW));                                   \
    }                                                                                                 \
    static inline CS cint_as_sat_##S##_from_t2(int8_t x)                                              \
    {                                                                                                 \
        return (CS)CINT_RT_NARROW_##SK(cint_rt_sat_bits((uint64_t)(int64_t)x, true, (STAG)), (SW));   \
    }
CINT_T2_CONV(i8, int8_t, CINT_TAG_I8, S, 8u)
CINT_T2_CONV(i16, int16_t, CINT_TAG_I16, S, 16u)
CINT_T2_CONV(i32, int32_t, CINT_TAG_I32, S, 32u)
CINT_T2_CONV(i64, int64_t, CINT_TAG_I64, S, 64u)
CINT_T2_CONV(u8, uint8_t, CINT_TAG_U8, U, 8u)
CINT_T2_CONV(u16, uint16_t, CINT_TAG_U16, U, 16u)
CINT_T2_CONV(u32, uint32_t, CINT_TAG_U32, U, 32u)
CINT_T2_CONV(u64, uint64_t, CINT_TAG_U64, U, 64u)
CINT_T2_CONV_TO(t1, int8_t, CINT_TAG_T1, S)
CINT_T2_CONV_TO(t27, int64_t, CINT_TAG_T27, S)

/* T2 into T27 always fits; into T1 it is checked, wraps by balres_3 and clamps. */
static inline bool cint_as_t27_from_t2(cint_ctx *ctx, cint_site site, int8_t x, int64_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = x;
    return true;
}

static inline int64_t cint_as_wrap_t27_from_t2(int8_t x) { return x; }
static inline int64_t cint_as_sat_t27_from_t2(int8_t x) { return x; }

static inline bool cint_as_t1_from_t2(cint_ctx *ctx, cint_site site, int8_t x, int8_t *out)
{
    uint64_t bits = (uint64_t)(int64_t)x;
    if (cint_rt_faulted(ctx)) return false;
    if (x > 1 || x < -1) return (void)cint_rt_fault_tconv(ctx, site, CINT_TAG_T2, CINT_TAG_T1, &bits), false;
    *out = x;
    return true;
}

static inline int8_t cint_as_wrap_t1_from_t2(int8_t x) { return cint_t1_of_mag(x < 0, CINT_T_MAG_S(x)); }
static inline int8_t cint_as_sat_t1_from_t2(int8_t x) { return (int8_t)(x > 0 ? 1 : x < 0 ? -1 : 0); }

/* Between the ternary types: T1 into T27 always fits. */
static inline bool cint_as_t27_from_t1(cint_ctx *ctx, cint_site site, int8_t x, int64_t *out)
{
    (void)site;
    if (cint_rt_faulted(ctx)) return false;
    *out = x;
    return true;
}

static inline int64_t cint_as_wrap_t27_from_t1(int8_t x)
{
    return x;
}

static inline int64_t cint_as_sat_t27_from_t1(int8_t x)
{
    return x;
}

static inline bool cint_as_t1_from_t27(cint_ctx *ctx, cint_site site, int64_t x, int8_t *out)
{
    uint64_t bits = (uint64_t)x;
    if (cint_rt_faulted(ctx)) return false;
    if (x > 1 || x < -1) return (void)cint_rt_fault_tconv(ctx, site, CINT_TAG_T27, CINT_TAG_T1, &bits), false;
    *out = (int8_t)x;
    return true;
}

static inline int8_t cint_as_wrap_t1_from_t27(int64_t x)
{
    return cint_t1_of_mag(x < 0, cint_t27_mag(x));
}

static inline int8_t cint_as_sat_t1_from_t27(int64_t x)
{
    return (int8_t)(x > 0 ? 1 : x < 0 ? -1 : 0);
}

/* ------------------------------------------------------------------------- */
/* 5. Digit operations (SPEC-05 section 4) and sign (TR-T1-4).                */

#define CINT_T_DIGITS(T, CT, TAG, K, SK, MAXP, MAXN)                                                    \
    static inline bool cint_trit_##T(cint_ctx *ctx, cint_site site, CT x, cint_count i, int8_t *out)   \
    {                                                                                                   \
        unsigned p = 0u;                                                                                \
        bool in = cint_t_pos(i, (K) - 1u, &p);                                                          \
        if (cint_rt_faulted(ctx)) return false;                                                         \
        if (!in) {                                                                                      \
            uint64_t bits = CINT_RT_BITS_##SK(x);                                                       \
            return (void)cint_rt_fault_digit(ctx, site, CINT_T_TRIT, (TAG), &bits, i), false;           \
        }                                                                                               \
        *out = cint_t1_of_mag(CINT_T_NEG_##SK(x), cint_t_rescale_mag(CINT_T_MAG_##SK(x), p));           \
        return true;                                                                                    \
    }                                                                                                   \
    static inline bool cint_shl3_##T(cint_ctx *ctx, cint_site site, CT x, cint_count k, CT *out)        \
    {                                                                                                   \
        unsigned p = 0u;                                                                                \
        bool in = cint_t_pos(k, (K), &p), neg = CINT_T_NEG_##SK(x), over = false;                      \
        uint64_t m = CINT_T_MAG_##SK(x), hi = 0u, lo = 0u;                                              \
        if (in && m != 0u) {                                                                            \
            if (p > 40u) {                                                                              \
                over = true; /* 3^41 > 2^64 */                                                          \
            } else {                                                                                    \
                lo = cint_rt_mul_wide(m, cint_t_pow3(p), &hi);                                          \
                over = hi != 0u || lo > (neg ? (uint64_t)(MAXN) : (uint64_t)(MAXP));                    \
            }                                                                                           \
        }                                                                                               \
        if (cint_rt_faulted(ctx)) return false;                                                         \
        if (!in || over) {                                                                              \
            uint64_t bits = CINT_RT_BITS_##SK(x);                                                       \
            return (void)cint_rt_fault_digit(ctx, site, CINT_T_SHL3, (TAG), &bits, k), false;           \
        }                                                                                               \
        *out = CINT_T_OF_##SK(CT, neg, lo);                                                             \
        return true;                                                                                    \
    }                                                                                                   \
    static inline bool cint_rescale3_##T(cint_ctx *ctx, cint_site site, CT x, cint_count k, CT *out)    \
    {                                                                                                   \
        unsigned p = 0u;                                                                                \
        bool in = cint_t_pos(k, (K), &p);                                                               \
        if (cint_rt_faulted(ctx)) return false;                                                         \
        if (!in) {                                                                                      \
            uint64_t bits = CINT_RT_BITS_##SK(x);                                                       \
            return (void)cint_rt_fault_digit(ctx, site, CINT_T_RESCALE3, (TAG), &bits, k), false;       \
        }                                                                                               \
        *out = CINT_T_OF_##SK(CT, CINT_T_NEG_##SK(x), cint_t_rescale_mag(CINT_T_MAG_##SK(x), p));       \
        return true;                                                                                    \
    }                                                                                                   \
    static inline int8_t cint_sign_##T(CT x)                                                            \
    {                                                                                                   \
        return (int8_t)(CINT_T_NEG_##SK(x) ? -1 : CINT_T_MAG_##SK(x) != 0u ? 1 : 0);                    \
    }

/* x - rescale3(x, k) * 3^k on a signed type: a nonzero quotient needs |x| > R(k),
 * so k <= 40, and the product is at most |x| + R(k) < 2^64. */
#define CINT_T_DIGITS_REM(T, CT, TAG, K)                                                                \
    static inline bool cint_rescale3_rem_##T(cint_ctx *ctx, cint_site site, CT x, cint_count k, CT *out) \
    {                                                                                                   \
        unsigned p = 0u;                                                                                \
        bool in = cint_t_pos(k, (K), &p), neg = x < 0;                                                  \
        uint64_t m = CINT_T_MAG_S(x), q = 0u, d = 0u;                                                   \
        if (in) {                                                                                       \
            q = cint_t_rescale_mag(m, p);                                                               \
            d = q != 0u && p <= 40u ? q * cint_t_pow3(p) : 0u;                                          \
        }                                                                                               \
        if (cint_rt_faulted(ctx)) return false;                                                         \
        if (!in) {                                                                                      \
            uint64_t bits = CINT_RT_BITS_S(x);                                                          \
            return (void)cint_rt_fault_digit(ctx, site, CINT_T_RESCALE3_REM, (TAG), &bits, k), false;   \
        }                                                                                               \
        *out = m >= d ? CINT_T_OF_S(CT, neg, m - d) : CINT_T_OF_S(CT, !neg, d - m);                     \
        return true;                                                                                    \
    }

CINT_T_DIGITS(i8, int8_t, CINT_TAG_I8, 6u, S, 127u, 128u)
CINT_T_DIGITS(i16, int16_t, CINT_TAG_I16, 11u, S, 32767u, 32768u)
CINT_T_DIGITS(i32, int32_t, CINT_TAG_I32, 21u, S, 2147483647u, 2147483648u)
CINT_T_DIGITS(i64, int64_t, CINT_TAG_I64, 41u, S, UINT64_C(9223372036854775807), UINT64_C(9223372036854775808))
CINT_T_DIGITS(u8, uint8_t, CINT_TAG_U8, 6u, U, 255u, 0u)
CINT_T_DIGITS(u16, uint16_t, CINT_TAG_U16, 11u, U, 65535u, 0u)
CINT_T_DIGITS(u32, uint32_t, CINT_TAG_U32, 21u, U, 4294967295u, 0u)
CINT_T_DIGITS(u64, uint64_t, CINT_TAG_U64, 42u, U, UINT64_MAX, 0u)
CINT_T_DIGITS(t27, int64_t, CINT_TAG_T27, 27u, S, CINT_T27_MAX, CINT_T27_MAX)
CINT_T_DIGITS(t2, int8_t, CINT_TAG_T2, 2u, S, 4u, 4u)
CINT_T_DIGITS_REM(i8, int8_t, CINT_TAG_I8, 6u)
CINT_T_DIGITS_REM(i16, int16_t, CINT_TAG_I16, 11u)
CINT_T_DIGITS_REM(i32, int32_t, CINT_TAG_I32, 21u)
CINT_T_DIGITS_REM(i64, int64_t, CINT_TAG_I64, 41u)
CINT_T_DIGITS_REM(t27, int64_t, CINT_TAG_T27, 27u)
CINT_T_DIGITS_REM(t2, int8_t, CINT_TAG_T2, 2u)

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility pop
#endif

#ifdef __cplusplus
}
#endif

#include "cint_gt2.h" /* the group-scaled dots of unit GT2 (SPEC-05 TR-GT2-1 to TR-GT2-3) */

#endif
