/* test_ternary.c: the T1, T2 and T27 helpers and the digit operations of
 * rt/cint_ternary.h against cint_ref (unit TS module TS-3).
 *
 * tests/test_cint_rt_ternary.py writes the cases from cint_ref, one per line,
 * `<id> <kind> <tag> <aux> <arg>... = <result>`, and runs this driver on every
 * leg. Each case calls one helper at site 1 of module `ternary.ci` (line 1,
 * column 1) and renders its outcome as the generator does: `V <tag> <hex>`, or
 * `F <hex>`, the canonical bytes of the fault record (cint_fault_encode). A
 * checked helper that faults must leave its result unwritten. Prints the helper
 * mode and the counts, and exits 1 on any failure.
 *
 * Usage: test_ternary <cases>.
 */
/* fopen, sprintf and strcpy over bounded buffers, which MSVC deprecates. */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "cint_rt.h"
#include "cint_rt_host.h"
#include "cint_ternary.h"
#include "cint_wide.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const cint_site_info t_sites[] = {{0u, 0u, NULL}, {1u, 1u, "ternary"}};
static const cint_module t_module = {"ternary.ci", 10u, 2u, t_sites};
static const cint_module *const t_modules[] = {&t_module};
static const cint_program t_program = {1u, 0u, t_modules, NULL};
static const cint_site SITE = {0u, 1u};

#define SENTINEL 0xA5A5A5A5A5A5A5A5u

typedef struct targ {
    uint32_t tag;
    uint64_t limb[16]; /* sign-extended to 16 limbs for a signed or ternary tag */
} targ;

static bool signed_tag(uint32_t tag)
{
    return (tag & 0xF0u) == 0x10u || CINT_T_SCALAR(tag);
}

static unsigned tag_bytes(uint32_t tag)
{
    return tag == CINT_TAG_T27 ? 8u : CINT_T_SCALAR(tag) ? 1u : cint_rt_tag_width(tag) / 8u;
}

static int hexval(int ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
}

/* `<tag>:<hex>`, the little-endian bytes of a value of the tag. */
static int parse_arg(const char *s, targ *out)
{
    char *end;
    unsigned long tag = strtoul(s, &end, 10);
    uint8_t bytes[128];
    unsigned n, i;
    if (*end != ':' || (!CINT_T_SCALAR(tag) && ((tag & 0xF0u) == 0u || (tag & 0xF0u) > 0x20u)))
        return 0;
    out->tag = (uint32_t)tag;
    n = tag_bytes(out->tag);
    if (n == 0u || n > sizeof bytes || strlen(end + 1) != 2u * n) return 0;
    for (i = 0u; i < n; i++) {
        int hi = hexval(end[1 + 2 * i]), lo = hexval(end[2 + 2 * i]);
        if (hi < 0 || lo < 0) return 0;
        bytes[i] = (uint8_t)(hi * 16 + lo);
    }
    memset(out->limb, 0, sizeof out->limb);
    for (i = 0u; i < n; i++) out->limb[i / 8u] |= (uint64_t)bytes[i] << (8u * (i % 8u));
    if (signed_tag(out->tag) && (bytes[n - 1u] >> 7) != 0u) {
        if (n % 8u != 0u) out->limb[n / 8u] |= ~(uint64_t)0 << (8u * (n % 8u));
        for (i = (n + 7u) / 8u; i < 16u; i++) out->limb[i] = ~(uint64_t)0;
    }
    return 1;
}

static void put_hex(char *dst, const uint8_t *bytes, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0u; i < n; i++) {
        dst[2 * i] = digits[bytes[i] >> 4];
        dst[2 * i + 1] = digits[bytes[i] & 15u];
    }
    dst[2 * n] = '\0';
}

/* "V <tag> <hex>" for the value of a tag whose low bytes are in limb. */
static void put_value(char *dst, uint32_t tag, const uint64_t *limb)
{
    uint8_t bytes[128];
    unsigned n = tag_bytes(tag), i;
    int len = sprintf(dst, "V %u ", (unsigned)tag);
    for (i = 0u; i < n; i++) bytes[i] = (uint8_t)(limb[i / 8u] >> (8u * (i % 8u)));
    put_hex(dst + len, bytes, n);
}

static void put_bits(char *dst, uint32_t tag, uint64_t bits)
{
    uint64_t limb[16];
    memset(limb, 0, sizeof limb);
    limb[0] = bits;
    put_value(dst, tag, limb);
}

/* The fault record of a failed helper, as "F <hex>", and the context cleared. */
static void put_fault(cint_ctx *ctx, char *dst)
{
    static cint_fault_record rec;
    static uint8_t bytes[4096];
    size_t n;
    if (cint_ctx_fault(ctx, &rec) != CINT_OK) {
        strcpy(dst, "F none");
        return;
    }
    n = cint_fault_encode(&rec, bytes, sizeof bytes);
    dst[0] = 'F';
    dst[1] = ' ';
    put_hex(dst + 2, bytes, n);
    (void)cint_ctx_clear_fault(ctx);
}

static cint_count make_count(const targ *k)
{
    cint_count c;
    c.bits = k->limb[0];
    c.tag = k->tag;
    c.reserved = 0u;
    c.limbs = (k->tag & 0x0fu) > 4u ? k->limb : NULL;
    return c;
}

static const char *g_note;

/* A checked outcome: the value, or the record with the result unwritten. */
#define CHECKED(ok, r, sentinel, TAG, BITS)                                               \
    do {                                                                                  \
        if (ok) {                                                                         \
            put_bits(res, (TAG), (BITS));                                                 \
        } else {                                                                          \
            if ((r) != (sentinel)) g_note = "a faulting helper wrote its result";         \
            put_fault(ctx, res);                                                          \
        }                                                                                 \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Arithmetic on T1, T2 and T27; T1 and T2 share the int8_t signatures.       */

typedef bool (*t27_checked)(cint_ctx *, cint_site, int64_t, int64_t, int64_t *);
typedef int64_t (*t27_value)(int64_t, int64_t);
typedef bool (*t1_checked)(cint_ctx *, cint_site, int8_t, int8_t, int8_t *);
typedef int8_t (*t1_value)(int8_t, int8_t);

static const struct {
    const char *kind;
    t27_checked c27;
    t27_value v27;
    t1_checked c1, c2;
    t1_value v1, v2;
} arith_ops[] = {
    {"add", cint_add_t27, NULL, cint_add_t1, cint_add_t2, NULL, NULL},
    {"sub", cint_sub_t27, NULL, cint_sub_t1, cint_sub_t2, NULL, NULL},
    {"mul", cint_mul_t27, NULL, cint_mul_t1, cint_mul_t2, NULL, NULL},
    {"div", cint_div_t27, NULL, cint_div_t1, cint_div_t2, NULL, NULL},
    {"rem", cint_rem_t27, NULL, cint_rem_t1, cint_rem_t2, NULL, NULL},
    {"add_wrap", NULL, cint_add_wrap_t27, NULL, NULL, cint_add_wrap_t1, cint_add_wrap_t2},
    {"sub_wrap", NULL, cint_sub_wrap_t27, NULL, NULL, cint_sub_wrap_t1, cint_sub_wrap_t2},
    {"mul_wrap", NULL, cint_mul_wrap_t27, NULL, NULL, cint_mul_wrap_t1, cint_mul_wrap_t2},
    {"add_sat", NULL, cint_add_sat_t27, NULL, NULL, cint_add_sat_t1, cint_add_sat_t2},
    {"sub_sat", NULL, cint_sub_sat_t27, NULL, NULL, cint_sub_sat_t1, cint_sub_sat_t2},
    {"mul_sat", NULL, cint_mul_sat_t27, NULL, NULL, cint_mul_sat_t1, cint_mul_sat_t2},
};

static int run_arith(cint_ctx *ctx, const char *kind, uint32_t tag, const targ *x, int nargs, char *res)
{
    size_t i;
    bool t27 = tag == CINT_TAG_T27, t2 = tag == CINT_TAG_T2;
    int64_t a = cint_rt_sext(x[0].limb[0], 64u), b = nargs > 1 ? cint_rt_sext(x[1].limb[0], 64u) : 0;
    if (strcmp(kind, "neg") == 0 || strcmp(kind, "neg_wrap") == 0) {
        bool wrap = kind[3] != '\0';
        if (t27) {
            int64_t r = INT64_MIN;
            bool ok = wrap ? (r = cint_neg_wrap_t27(a), true) : cint_neg_t27(ctx, SITE, a, &r);
            CHECKED(ok, r, INT64_MIN, tag, (uint64_t)r);
        } else {
            int8_t r = 90;
            bool ok = t2 ? (wrap ? (r = cint_neg_wrap_t2((int8_t)a), true) : cint_neg_t2(ctx, SITE, (int8_t)a, &r))
                         : wrap ? (r = cint_neg_wrap_t1((int8_t)a), true)
                                : cint_neg_t1(ctx, SITE, (int8_t)a, &r);
            CHECKED(ok, r, 90, tag, (uint64_t)(int64_t)r);
        }
        return 1;
    }
    for (i = 0u; i < sizeof arith_ops / sizeof arith_ops[0]; i++) {
        if (strcmp(kind, arith_ops[i].kind) != 0 || nargs != 2) continue;
        if (t27) {
            int64_t r = INT64_MIN;
            bool ok = arith_ops[i].c27 != NULL ? arith_ops[i].c27(ctx, SITE, a, b, &r)
                                               : (r = arith_ops[i].v27(a, b), true);
            CHECKED(ok, r, INT64_MIN, tag, (uint64_t)r);
        } else {
            int8_t r = 90;
            t1_checked c = t2 ? arith_ops[i].c2 : arith_ops[i].c1;
            t1_value v = t2 ? arith_ops[i].v2 : arith_ops[i].v1;
            bool ok = c != NULL ? c(ctx, SITE, (int8_t)a, (int8_t)b, &r) : (r = v((int8_t)a, (int8_t)b), true);
            CHECKED(ok, r, 90, tag, (uint64_t)(int64_t)r);
        }
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Conversions.                                                               */

static int conv_form(const char *kind)
{
    if (strcmp(kind, "as") == 0) return 0;
    if (strcmp(kind, "as_wrap") == 0) return 1;
    return strcmp(kind, "as_sat") == 0 ? 2 : -1;
}

#define BITS_S(r) ((uint64_t)(int64_t)(r))
#define BITS_U(r) ((uint64_t)(r))
#define VAL_S(CS, limb, W) ((CS)cint_rt_sext((limb), (W)))
#define VAL_U(CS, limb, W) ((CS)(limb))

/* Between a narrow type s and T1, T2 or T27, in either direction. */
#define CONV(S, CS, STAG, SK, SW)                                                                      \
    static int conv_##S(cint_ctx *ctx, int form, uint32_t to, const targ *x, char *res)                 \
    {                                                                                                   \
        if (to == CINT_TAG_T27) {                                                                       \
            CS v = VAL_##SK(CS, x->limb[0], (SW));                                                      \
            int64_t r = INT64_MIN;                                                                      \
            bool ok = form == 0 ? cint_as_t27_from_##S(ctx, SITE, v, &r)                                \
                      : form == 1 ? (r = cint_as_wrap_t27_from_##S(v), true)                            \
                                  : (r = cint_as_sat_t27_from_##S(v), true);                            \
            CHECKED(ok, r, INT64_MIN, to, (uint64_t)r);                                                 \
        } else if (to == CINT_TAG_T1) {                                                                 \
            CS v = VAL_##SK(CS, x->limb[0], (SW));                                                      \
            int8_t r = 90;                                                                              \
            bool ok = form == 0 ? cint_as_t1_from_##S(ctx, SITE, v, &r)                                 \
                      : form == 1 ? (r = cint_as_wrap_t1_from_##S(v), true)                             \
                                  : (r = cint_as_sat_t1_from_##S(v), true);                             \
            CHECKED(ok, r, 90, to, (uint64_t)(int64_t)r);                                               \
        } else if (to == CINT_TAG_T2) {                                                                 \
            CS v = VAL_##SK(CS, x->limb[0], (SW));                                                      \
            int8_t r = 90;                                                                              \
            bool ok = form == 0 ? cint_as_t2_from_##S(ctx, SITE, v, &r)                                 \
                      : form == 1 ? (r = cint_as_wrap_t2_from_##S(v), true)                             \
                                  : (r = cint_as_sat_t2_from_##S(v), true);                             \
            CHECKED(ok, r, 90, to, (uint64_t)(int64_t)r);                                               \
        } else if (x->tag == CINT_TAG_T2) {                                                             \
            int8_t v = (int8_t)x->limb[0];                                                              \
            CS r = (CS)0x5A;                                                                            \
            bool ok = form == 0 ? cint_as_##S##_from_t2(ctx, SITE, v, &r)                               \
                      : form == 1 ? (r = cint_as_wrap_##S##_from_t2(v), true)                           \
                                  : (r = cint_as_sat_##S##_from_t2(v), true);                           \
            CHECKED(ok, r, (CS)0x5A, to, BITS_##SK(r));                                                 \
        } else if (x->tag == CINT_TAG_T27) {                                                            \
            int64_t v = cint_rt_sext(x->limb[0], 64u);                                                  \
            CS r = (CS)0x5A;                                                                            \
            bool ok = form == 0 ? cint_as_##S##_from_t27(ctx, SITE, v, &r)                              \
                      : form == 1 ? (r = cint_as_wrap_##S##_from_t27(v), true)                          \
                                  : (r = cint_as_sat_##S##_from_t27(v), true);                          \
            CHECKED(ok, r, (CS)0x5A, to, BITS_##SK(r));                                                 \
        } else {                                                                                        \
            int8_t v = (int8_t)x->limb[0];                                                              \
            CS r = (CS)0x5A;                                                                            \
            bool ok = form == 0 ? cint_as_##S##_from_t1(ctx, SITE, v, &r)                               \
                      : form == 1 ? (r = cint_as_wrap_##S##_from_t1(v), true)                           \
                                  : (r = cint_as_sat_##S##_from_t1(v), true);                           \
            CHECKED(ok, r, (CS)0x5A, to, BITS_##SK(r));                                                 \
        }                                                                                               \
        return 1;                                                                                       \
    }
CONV(i8, int8_t, CINT_TAG_I8, S, 8u)
CONV(i16, int16_t, CINT_TAG_I16, S, 16u)
CONV(i32, int32_t, CINT_TAG_I32, S, 32u)
CONV(i64, int64_t, CINT_TAG_I64, S, 64u)
CONV(u8, uint8_t, CINT_TAG_U8, U, 8u)
CONV(u16, uint16_t, CINT_TAG_U16, U, 16u)
CONV(u32, uint32_t, CINT_TAG_U32, U, 32u)
CONV(u64, uint64_t, CINT_TAG_U64, U, 64u)

/* Between two ternary types: T1, T2 and T27, each to each other. */
#define TCONV(TO, TTAG, CT, SENT, FROM, FTAG, CF)                                                       \
    if (to == (TTAG) && from == (FTAG)) {                                                               \
        CT r = (SENT);                                                                                  \
        bool ok = form == 0 ? cint_as_##TO##_from_##FROM(ctx, SITE, (CF)v, &r)                          \
                  : form == 1 ? (r = cint_as_wrap_##TO##_from_##FROM((CF)v), true)                       \
                              : (r = cint_as_sat_##TO##_from_##FROM((CF)v), true);                       \
        CHECKED(ok, r, (SENT), to, (uint64_t)(int64_t)r);                                               \
        return 1;                                                                                       \
    }

static int run_tconv(cint_ctx *ctx, int form, uint32_t to, uint32_t from, int64_t v, char *res)
{
    TCONV(t27, CINT_TAG_T27, int64_t, INT64_MIN, t1, CINT_TAG_T1, int8_t)
    TCONV(t27, CINT_TAG_T27, int64_t, INT64_MIN, t2, CINT_TAG_T2, int8_t)
    TCONV(t1, CINT_TAG_T1, int8_t, 90, t27, CINT_TAG_T27, int64_t)
    TCONV(t1, CINT_TAG_T1, int8_t, 90, t2, CINT_TAG_T2, int8_t)
    TCONV(t2, CINT_TAG_T2, int8_t, 90, t1, CINT_TAG_T1, int8_t)
    TCONV(t2, CINT_TAG_T2, int8_t, 90, t27, CINT_TAG_T27, int64_t)
    return 0;
}

static int run_conv(cint_ctx *ctx, int form, uint32_t to, uint32_t from, const targ *x, char *res)
{
    bool to_ternary = CINT_T_SCALAR(to);
    uint32_t narrow = to_ternary ? from : to;
    if (x->tag != from) return 0;
    if (to_ternary && CINT_T_SCALAR(from)) return run_tconv(ctx, form, to, from, cint_rt_sext(x->limb[0], 64u), res);
    if (cint_wide_limbs(narrow) != 0u) {
        if (to_ternary) {
            int64_t r = INT64_MIN;
            bool ok = cint_rt_as_ternary_wide(ctx, SITE, (uint32_t)form, to, from, x->limb, &r);
            CHECKED(ok, r, INT64_MIN, to, (uint64_t)r);
        } else {
            uint64_t r[16];
            unsigned i;
            bool ok;
            for (i = 0u; i < 16u; i++) r[i] = SENTINEL;
            ok = cint_rt_as_wide_ternary(ctx, SITE, (uint32_t)form, to, from, cint_rt_sext(x->limb[0], 64u), r);
            if (ok) {
                put_value(res, to, r);
            } else {
                if (r[0] != SENTINEL) g_note = "a faulting helper wrote its result";
                put_fault(ctx, res);
            }
        }
        return 1;
    }
    switch (narrow) {
    case CINT_TAG_I8: return conv_i8(ctx, form, to, x, res);
    case CINT_TAG_I16: return conv_i16(ctx, form, to, x, res);
    case CINT_TAG_I32: return conv_i32(ctx, form, to, x, res);
    case CINT_TAG_I64: return conv_i64(ctx, form, to, x, res);
    case CINT_TAG_U8: return conv_u8(ctx, form, to, x, res);
    case CINT_TAG_U16: return conv_u16(ctx, form, to, x, res);
    case CINT_TAG_U32: return conv_u32(ctx, form, to, x, res);
    case CINT_TAG_U64: return conv_u64(ctx, form, to, x, res);
    default: return 0;
    }
}

/* ------------------------------------------------------------------------- */
/* Digit operations and sign.                                                 */

#define DIGITS(S, CS, STAG, SK, SW, REM)                                                                \
    static int dig_##S(cint_ctx *ctx, const char *kind, const targ *x, const targ *k, char *res)       \
    {                                                                                                   \
        CS v = VAL_##SK(CS, x->limb[0], (SW)), r = (CS)0x5A;                                            \
        cint_count c;                                                                                   \
        bool ok;                                                                                        \
        if (strcmp(kind, "sign") == 0) {                                                                \
            put_bits(res, CINT_TAG_T1, (uint64_t)(int64_t)cint_sign_##S(v));                            \
            return 1;                                                                                   \
        }                                                                                               \
        if (k == NULL) return 0;                                                                        \
        c = make_count(k);                                                                              \
        if (strcmp(kind, "trit") == 0) {                                                                \
            int8_t t = 90;                                                                              \
            ok = cint_trit_##S(ctx, SITE, v, c, &t);                                                    \
            CHECKED(ok, t, 90, CINT_TAG_T1, (uint64_t)(int64_t)t);                                      \
            return 1;                                                                                   \
        }                                                                                               \
        if (strcmp(kind, "shl3") == 0) {                                                                \
            ok = cint_shl3_##S(ctx, SITE, v, c, &r);                                                    \
        } else if (strcmp(kind, "rescale3") == 0) {                                                     \
            ok = cint_rescale3_##S(ctx, SITE, v, c, &r);                                                \
        } else {                                                                                        \
            REM                                                                                         \
        }                                                                                               \
        CHECKED(ok, r, (CS)0x5A, (STAG), BITS_##SK(r));                                                 \
        return 1;                                                                                       \
    }
#define REM_OF(S) ok = cint_rescale3_rem_##S(ctx, SITE, v, c, &r);
#define NO_REM return 0;
DIGITS(i8, int8_t, CINT_TAG_I8, S, 8u, REM_OF(i8))
DIGITS(i16, int16_t, CINT_TAG_I16, S, 16u, REM_OF(i16))
DIGITS(i32, int32_t, CINT_TAG_I32, S, 32u, REM_OF(i32))
DIGITS(i64, int64_t, CINT_TAG_I64, S, 64u, REM_OF(i64))
DIGITS(u8, uint8_t, CINT_TAG_U8, U, 8u, NO_REM)
DIGITS(u16, uint16_t, CINT_TAG_U16, U, 16u, NO_REM)
DIGITS(u32, uint32_t, CINT_TAG_U32, U, 32u, NO_REM)
DIGITS(u64, uint64_t, CINT_TAG_U64, U, 64u, NO_REM)
DIGITS(t27, int64_t, CINT_TAG_T27, S, 64u, REM_OF(t27))
DIGITS(t2, int8_t, CINT_TAG_T2, S, 8u, REM_OF(t2))

static int run_digit_wide(cint_ctx *ctx, const char *kind, uint32_t tag, const targ *x, const targ *k, char *res)
{
    static const char *const names[5] = {"", "trit", "shl3", "rescale3", "rescale3_rem"};
    uint64_t r[16], same[16];
    unsigned i, n = cint_wide_limbs(tag);
    uint32_t op = 0u;
    bool ok;
    if (strcmp(kind, "sign") == 0) {
        put_bits(res, CINT_TAG_T1, (uint64_t)(int64_t)cint_rt_sign_wide(tag, x->limb));
        return 1;
    }
    for (i = 1u; i < 5u; i++) {
        if (strcmp(kind, names[i]) == 0) op = i;
    }
    if (op == 0u || k == NULL) return 0;
    for (i = 0u; i < 16u; i++) r[i] = SENTINEL;
    ok = cint_rt_digit_wide(ctx, SITE, op, tag, x->limb, make_count(k), r);
    if (!ok) {
        if (r[0] != SENTINEL) g_note = "a faulting helper wrote its result";
        put_fault(ctx, res);
        return 1;
    }
    if (op == CINT_T_TRIT) {
        put_bits(res, CINT_TAG_T1, r[0]);
        return 1;
    }
    /* The result slot may alias the operand (EMIT-29). */
    memcpy(same, x->limb, sizeof same);
    if (!cint_rt_digit_wide(ctx, SITE, op, tag, same, make_count(k), same) || memcmp(same, r, 8u * n) != 0)
        g_note = "the result slot aliasing the operand differs";
    put_value(res, tag, r);
    return 1;
}

static int run_digit(cint_ctx *ctx, const char *kind, uint32_t tag, const targ *x, const targ *k, char *res)
{
    if (x->tag != tag) return 0;
    switch (tag) {
    case CINT_TAG_I8: return dig_i8(ctx, kind, x, k, res);
    case CINT_TAG_I16: return dig_i16(ctx, kind, x, k, res);
    case CINT_TAG_I32: return dig_i32(ctx, kind, x, k, res);
    case CINT_TAG_I64: return dig_i64(ctx, kind, x, k, res);
    case CINT_TAG_U8: return dig_u8(ctx, kind, x, k, res);
    case CINT_TAG_U16: return dig_u16(ctx, kind, x, k, res);
    case CINT_TAG_U32: return dig_u32(ctx, kind, x, k, res);
    case CINT_TAG_U64: return dig_u64(ctx, kind, x, k, res);
    case CINT_TAG_T27: return dig_t27(ctx, kind, x, k, res);
    case CINT_TAG_T2: return dig_t2(ctx, kind, x, k, res);
    default: return cint_wide_limbs(tag) != 0u ? run_digit_wide(ctx, kind, tag, x, k, res) : 0;
    }
}

/* ------------------------------------------------------------------------- */

static int run_case(cint_ctx *ctx, char *line, char *got, const char **want)
{
    char *field[8];
    int nf = 0, nargs, i, form;
    char *p = line, *eq = strstr(line, " = ");
    uint32_t tag, aux;
    targ x[2];
    if (eq == NULL) return 0;
    *eq = '\0';
    *want = eq + 3;
    while (*p != '\0' && nf < 8) {
        field[nf++] = p;
        while (*p != '\0' && *p != ' ') p++;
        if (*p == ' ') *p++ = '\0';
    }
    if (nf < 5) return 0;
    tag = (uint32_t)strtoul(field[2], NULL, 10);
    aux = (uint32_t)strtoul(field[3], NULL, 10);
    nargs = nf - 4;
    if (nargs > 2) return 0;
    for (i = 0; i < nargs; i++) {
        if (!parse_arg(field[4 + i], &x[i])) return 0;
    }
    form = conv_form(field[1]);
    if (form >= 0) return nargs == 1 && run_conv(ctx, form, tag, aux, &x[0], got);
    if (strcmp(field[1], "sign") == 0 || strcmp(field[1], "trit") == 0 || strncmp(field[1], "shl3", 4) == 0 ||
        strncmp(field[1], "rescale3", 8) == 0)
        return run_digit(ctx, field[1], tag, &x[0], nargs > 1 ? &x[1] : NULL, got);
    if (!CINT_T_SCALAR(tag)) return 0;
    for (i = 0; i < nargs; i++) {
        if (x[i].tag != tag) return 0;
    }
    return run_arith(ctx, field[1], tag, x, nargs, got);
}

/* The carrier checks of TR-VAL-2 and the tagged values of SER-03. */
static long test_carriers(void)
{
    long bad = 0;
    cint_tvalue v;
    static const uint8_t t1[] = {0x41, 0xff}, t2[] = {0x45, 0xfc}, t27[] = {0x42, 0x08, 0, 0, 0, 0, 0, 0, 0};
    bad += !cint_t1_valid(-1) || !cint_t1_valid(1) || cint_t1_valid(2) || cint_t1_valid(-2);
    bad += !cint_t2_valid(-4) || !cint_t2_valid(4) || cint_t2_valid(5) || cint_t2_valid(-5);
    bad += !cint_t27_valid(CINT_T27_MAX) || !cint_t27_valid(-CINT_T27_MAX) || cint_t27_valid(CINT_T27_MAX + 1) ||
           cint_t27_valid(-CINT_T27_MAX - 1) || cint_t27_valid(INT64_MIN);
    cint_rt_tvalue_ternary(&v, CINT_TAG_T1, -1);
    bad += v.len != sizeof t1 || memcmp(v.bytes, t1, sizeof t1) != 0;
    cint_rt_tvalue_ternary(&v, CINT_TAG_T2, -4);
    bad += v.len != sizeof t2 || memcmp(v.bytes, t2, sizeof t2) != 0;
    {
        char text[64];
        size_t n = cint_tvalue_render(&v, text, sizeof text);
        bad += n != 5u || strcmp(text, "T2 -4") != 0;
    }
    cint_rt_tvalue_ternary(&v, CINT_TAG_T27, 8);
    bad += v.len != sizeof t27 || memcmp(v.bytes, t27, sizeof t27) != 0;
    bad += cint_rt_tag_width(CINT_TAG_T1) != 8u || cint_rt_tag_width(CINT_TAG_T27) != 64u ||
           !cint_rt_tag_signed(CINT_TAG_T1) || !cint_rt_tag_signed(CINT_TAG_T27);
    bad += cint_rt_tag_width(CINT_TAG_T2) != 8u || !cint_rt_tag_signed(CINT_TAG_T2) ||
           !cint_rt_carrier_ok(CINT_TAG_T2, (uint64_t)-4) || !cint_rt_carrier_ok(CINT_TAG_T2, 4u) ||
           cint_rt_carrier_ok(CINT_TAG_T2, 5u) || cint_rt_carrier_ok(CINT_TAG_T2, (uint64_t)-5) ||
           cint_rt_carrier_ok(CINT_TAG_T2, 0xFCu);
    bad += !cint_rt_carrier_ok(CINT_TAG_T1, UINT64_MAX) || cint_rt_carrier_ok(CINT_TAG_T1, 2u) ||
           !cint_rt_carrier_ok(CINT_TAG_T27, (uint64_t)-CINT_T27_MAX) ||
           cint_rt_carrier_ok(CINT_TAG_T27, (uint64_t)CINT_T27_MAX + 1u) || !cint_rt_carrier_ok(CINT_TAG_I8, 200u);
    {
        char text[64];
        size_t n = cint_tvalue_render(&v, text, sizeof text);
        bad += n != 5u || strcmp(text, "T27 8") != 0;
    }
    if (bad != 0) fprintf(stderr, "FAIL carrier checks or SER-03 bytes\n");
    return bad;
}

/* T1-06 (SPEC-05 12.2, TR-VAL-2): a host view of T1 holding the byte 0x02 is refused with
 * CINT_REFUSAL_NARROW (code E_NARROW) when an entry binds it, before any fuel or fault; a
 * T27 view holding M + 1 and a T2 view holding 5 (TR-T2-5) likewise, and valid carriers bind. */
static long test_host_views(cint_ctx *ctx)
{
    static int8_t t1[3] = {-1, 2, 1};
    static int64_t t27[2] = {CINT_T27_MAX, CINT_T27_MAX + 1};
    static int8_t t2[3] = {-4, 5, 4};
    static const cint_type want1 = {CINT_TAG_T1, 0u, 0u, 0u, 0u, 0u, 0u};
    static const cint_type want27 = {CINT_TAG_T27, 0u, 0u, 0u, 0u, 0u, 0u};
    static const cint_type want2 = {CINT_TAG_T2, 0u, 0u, 0u, 0u, 0u, 0u};
    long bad = 0;
    int k;
    for (k = 0; k < 6; k++) {
        cint_buffer_desc d;
        cint_buffer_id id = 0u;
        uint64_t gen = 0u;
        cint_view view;
        cint_bind b;
        uint32_t reason = 99u;
        cint_status st;
        bool is1 = k < 2, is2 = k >= 4, byte = is1 || is2;
        memset(&d, 0, sizeof d);
        d.size = (uint32_t)sizeof d;
        d.type = is1 ? want1 : is2 ? want2 : want27;
        d.mem.kind = CINT_MEM_HOST;
        d.mem.u.host.ptr = is1 ? (void *)t1 : is2 ? (void *)t2 : (void *)t27;
        d.extent = byte ? 3 : 2;
        if (cint_buffer_register(ctx, &d, &id, &gen) != CINT_OK) {
            fprintf(stderr, "FAIL T1-06: register %d\n", k);
            bad++;
            continue;
        }
        memset(&view, 0, sizeof view);
        view.buffer = id;
        view.generation = gen;
        view.type = d.type;
        view.rank = 1u;
        view.perm = CINT_VIEW_READ;
        view.origin = 0;
        view.shape[0] = k % 2 == 0 ? (byte ? 3 : 2) : 1;  /* k odd: the valid first element only */
        view.stride[0] = 1;
        memset(&b, 0, sizeof b);
        b.view = &view;
        b.want = &d.type;
        b.elem_bytes = byte ? 1 : 8;
        b.mode = CINT_MODE_IN;
        b.rank = 1u;
        st = cint_rt_entry_open(ctx, SITE, 100, 8);
        if (st == CINT_OK && cint_rt_bind_views(ctx, SITE, &b, 1u)) (void)cint_rt_bind_finish(ctx, SITE, &b, 1u);
        st = cint_rt_entry_end(ctx);
        (void)cint_ctx_refusal(ctx, &reason);
        if (k % 2 == 0 ? st != CINT_REFUSED || reason != CINT_REFUSAL_NARROW : st != CINT_OK || reason != 0u) {
            fprintf(stderr, "FAIL T1-06: view %d gives status %d, refusal %u\n", k, (int)st, (unsigned)reason);
            bad++;
        }
        (void)cint_buffer_release(ctx, id);
    }
    return bad;
}

/* A host view of records whose fields hold T1 and T27 carriers (SPEC-05 TR-VAL-2, unit TS
 * card TS-5): Cell {T27 v; T1 s} and Outer {I64 n; Cell c[2]; T1 t[3]}, from the module's layout
 * table. A carrier out of range in a field, a nested record or an array field refuses the
 * entry with CINT_REFUSAL_NARROW; valid carriers bind. */
typedef struct {
    int64_t v;
    int8_t s;
} t_cell;
typedef struct {
    int64_t n;
    t_cell c[2];
    int8_t t[3];
} t_outer;

static long test_host_records(void)
{
    static const cint_record_field cell_fields[2] = {
        {0u, 1u, {CINT_TAG_T27, 0u, 0u, 0u, 0u, 0u, 0u}}, {8u, 1u, {CINT_TAG_T1, 0u, 0u, 0u, 0u, 0u, 0u}}};
    static const cint_record_field outer_fields[3] = {
        {0u, 1u, {CINT_TAG_I64, 0u, 0u, 0u, 0u, 0u, 0u}},
        {(uint32_t)offsetof(t_outer, c), 2u, {CINT_TAG_RECORD, 0u, 0u, 0u, 0u, 0u, 0u}},
        {(uint32_t)offsetof(t_outer, t), 3u, {CINT_TAG_T1, 0u, 0u, 0u, 0u, 0u, 0u}}};
    static const cint_record_layout records[2] = {
        {(uint32_t)sizeof(t_cell), 8u, 2u, 0u, cell_fields}, {(uint32_t)sizeof(t_outer), 8u, 3u, 0u, outer_fields}};
    static const cint_module_info module = {CINT_ABI_VERSION, 2u, &t_program, records};
    static const cint_type want = {CINT_TAG_RECORD, 0u, 0u, 0u, 0u, 1u, 0u};
    static t_outer rows[2];
    cint_ctx_config cfg;
    cint_ctx *ctx = NULL;
    long bad = 0;
    int k;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = &t_program;
    cfg.module = &module;
    if (cint_ctx_create(&cfg, &ctx) != CINT_OK) {
        fprintf(stderr, "FAIL host records: cint_ctx_create\n");
        return 1;
    }
    for (k = 0; k < 5; k++) {
        cint_buffer_desc d;
        cint_buffer_id id = 0u;
        uint64_t gen = 0u;
        cint_view view;
        cint_bind b;
        uint32_t reason = 99u;
        cint_status st;
        memset(rows, 0, sizeof rows);
        rows[0].c[1].v = -CINT_T27_MAX;
        rows[1].t[2] = -1;
        /* k 0 valid; 1 a T27 field of a nested record; 2 a T1 field of a nested record; 3 a T1
         * array field; 4 the second element of the view */
        if (k == 1) rows[0].c[1].v = CINT_T27_MAX + 1;
        if (k == 2) rows[0].c[0].s = 2;
        if (k == 3) rows[0].t[2] = -2;
        if (k == 4) rows[1].c[0].v = -CINT_T27_MAX - 1;
        memset(&d, 0, sizeof d);
        d.size = (uint32_t)sizeof d;
        d.type = want;
        d.mem.kind = CINT_MEM_HOST;
        d.mem.u.host.ptr = rows;
        d.extent = 2;
        if (cint_buffer_register(ctx, &d, &id, &gen) != CINT_OK) {
            fprintf(stderr, "FAIL host records: register %d\n", k);
            bad++;
            continue;
        }
        memset(&view, 0, sizeof view);
        view.buffer = id;
        view.generation = gen;
        view.type = want;
        view.rank = 1u;
        view.perm = CINT_VIEW_READ;
        view.shape[0] = 2;
        view.stride[0] = 1;
        memset(&b, 0, sizeof b);
        b.view = &view;
        b.want = &want;
        b.elem_bytes = (int64_t)sizeof(t_outer);
        b.mode = CINT_MODE_IN;
        b.rank = 1u;
        st = cint_rt_entry_open(ctx, SITE, 100, 8);
        if (st == CINT_OK && cint_rt_bind_views(ctx, SITE, &b, 1u)) (void)cint_rt_bind_finish(ctx, SITE, &b, 1u);
        st = cint_rt_entry_end(ctx);
        (void)cint_ctx_refusal(ctx, &reason);
        if (k > 0 ? st != CINT_REFUSED || reason != CINT_REFUSAL_NARROW : st != CINT_OK || reason != 0u) {
            fprintf(stderr, "FAIL host records: case %d gives status %d, refusal %u\n", k, (int)st, (unsigned)reason);
            bad++;
        }
        (void)cint_buffer_release(ctx, id);
    }
    cint_ctx_destroy(ctx);
    return bad;
}

/* Externs with T1 and T27 (SPEC-03 A-15; SPEC-05 TR-IMPL-1 items 1 and 4, TR-VAL-2; unit TS card
 * TS-5): `T27 tri(T27 x)`, `T1 sgn(T1 s, out T27[] buf)` and `void flip(out T1[] t)` called
 * through cint_rt_host_call. A carrier in range passes both ways; a result or an `out` element
 * the host leaves outside its range faults host.result and the `out` cells keep their values;
 * an argument outside its range faults host.call before the host runs. */
static const uint8_t x_sig[3][2] = {{0x42, 0x42}, {0x41, 0x41}, {0x00, 0x41}};  /* stand-ins: hashed only */
static const cint_host_import x_imports[3] = {{{"tri", 3u, 0u}, CINT_PURE, 1u, x_sig[0], 2u},
                                              {{"sgn", 3u, 0u}, CINT_PURE, 2u, x_sig[1], 2u},
                                              {{"flip", 4u, 0u}, CINT_PURE, 1u, x_sig[2], 2u}};
static const cint_host_table x_table = {3u, 0u, x_imports};
static const cint_host_table *const x_tables[1] = {&x_table};
static const cint_host_desc x_desc = {1u, 0u, x_tables};
static int x_mode;   /* 0 values in range; 1 a result out of range; 2 an `out` element out of range */
static int x_calls;

static cint_status x_tri(void *user, const cint_value *args, uint32_t nargs, cint_value *result)
{
    (void)user;
    (void)nargs;
    x_calls++;
    result->as.i64 = x_mode == 1 ? CINT_T27_MAX + 1 : 3 * args[0].as.i64;
    return CINT_OK;
}

static cint_status x_sgn(void *user, const cint_value *args, uint32_t nargs, cint_value *result)
{
    const cint_arg_view *b = &args[1].as.view;
    (void)user;
    (void)nargs;
    x_calls++;
    for (int64_t i = 0; i < b->shape[0]; i++) {
        int64_t v = x_mode == 2 && i == 1 ? -CINT_T27_MAX - 1 : (i + 1) * args[0].as.i64;
        memcpy((uint8_t *)b->mem.u.host.ptr + i * b->byte_stride[0], &v, 8u);
    }
    result->as.i64 = x_mode == 1 ? 2 : -args[0].as.i64;
    return CINT_OK;
}

static cint_status x_flip(void *user, const cint_value *args, uint32_t nargs, cint_value *result)
{
    const cint_arg_view *t = &args[0].as.view;
    (void)user;
    (void)nargs;
    (void)result;
    x_calls++;
    for (int64_t i = 0; i < t->shape[0]; i++) {
        ((int8_t *)t->mem.u.host.ptr)[i * t->byte_stride[0]] = (int8_t)(x_mode == 2 && i == 2 ? 2 : 1 - i);
    }
    return CINT_OK;
}

/* One call of import k in an entry of its own: true when it returns true; else *op is the fault's
 * operation and the fault is cleared. */
static bool x_call(cint_ctx *ctx, uint32_t k, cint_value *args, uint32_t nargs, cint_value *r, char *op)
{
    static cint_fault_record rec;
    bool ok = cint_rt_entry_open(ctx, SITE, 100, 8) == CINT_OK && cint_rt_host_call(ctx, SITE, k, args, nargs, r, 0u);
    op[0] = '\0';
    if (cint_rt_entry_end(ctx) == CINT_OK && ok) {
        return true;
    }
    if (cint_ctx_fault(ctx, &rec) == CINT_OK && rec.code == CINT_E_UNSUPPORTED) {
        memcpy(op, rec.operation, rec.operation_len);
        op[rec.operation_len] = '\0';
    }
    (void)cint_ctx_clear_fault(ctx);
    return false;
}

static long test_host_externs(void)
{
    static cint_status (*const calls[3])(void *, const cint_value *, uint32_t, cint_value *) = {x_tri, x_sgn, x_flip};
    cint_host_fn fns[3];
    cint_ctx_config cfg;
    cint_ctx *ctx = NULL;
    cint_value hv[2], hr;
    int64_t cells[3];
    int8_t t1[3];
    char op[CINT_FAULT_MAX_OPERATION + 1];
    long bad = 0;
    memset(fns, 0, sizeof fns);
    for (unsigned i = 0u; i < 3u; i++) {
        fns[i].name = i == 0u ? "tri" : i == 1u ? "sgn" : "flip";
        fns[i].effect = CINT_PURE;
        cint_signature_hash(x_sig[i], 2u, fns[i].signature);
        fns[i].call = calls[i];
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = &t_program;
    cfg.host_count = 3u;
    cfg.host = fns;
    cfg.imports = &x_desc;
    if (cint_ctx_create(&cfg, &ctx) != CINT_OK) {
        fprintf(stderr, "FAIL host externs: cint_ctx_create\n");
        return 1;
    }
    x_mode = 0;
    cint_rt_arg_scalar(&hv[0], CINT_TAG_T27, (uint64_t)-(CINT_T27_MAX / 3));
    cint_rt_result_init(&hr, CINT_TAG_T27);
    if (!x_call(ctx, 0u, hv, 1u, &hr, op) || hr.as.i64 != -(CINT_T27_MAX / 3) * 3) {
        fprintf(stderr, "FAIL host externs: tri(-M / 3) gives %s %lld\n", op, (long long)hr.as.i64);
        bad++;
    }
    x_mode = 1;
    cint_rt_result_init(&hr, CINT_TAG_T27);
    if (x_call(ctx, 0u, hv, 1u, &hr, op) || strcmp(op, "host.result.tri") != 0) {
        fprintf(stderr, "FAIL host externs: a T27 result of M + 1 gives '%s'\n", op);
        bad++;
    }
    x_mode = 0;
    x_calls = 0;
    cint_rt_arg_scalar(&hv[0], CINT_TAG_T27, (uint64_t)CINT_T27_MAX + 1u);
    cint_rt_result_init(&hr, CINT_TAG_T27);
    if (x_call(ctx, 0u, hv, 1u, &hr, op) || strcmp(op, "host.call.tri") != 0 || x_calls != 0) {
        fprintf(stderr, "FAIL host externs: a T27 argument of M + 1 gives '%s', %d calls\n", op, x_calls);
        bad++;
    }
    for (int k = 0; k < 3; k++) {
        bool want = k == 0;
        cells[0] = cells[1] = cells[2] = 7;
        x_mode = k;
        cint_rt_arg_scalar(&hv[0], CINT_TAG_T1, (uint64_t)-1);
        cint_rt_arg_view(&hv[1], CINT_TAG_T27, cells, 0, 3, 1, CINT_VIEW_WRITE);
        cint_rt_result_init(&hr, CINT_TAG_T1);
        if (x_call(ctx, 1u, hv, 2u, &hr, op) != want ||
            (want ? hr.as.i64 != 1 || cells[0] != -1 || cells[1] != -2 || cells[2] != -3
                  : strcmp(op, "host.result.sgn") != 0 || cells[0] != 7 || cells[1] != 7 || cells[2] != 7)) {
            fprintf(stderr, "FAIL host externs: sgn case %d gives '%s', cells %lld %lld %lld\n", k, op,
                    (long long)cells[0], (long long)cells[1], (long long)cells[2]);
            bad++;
        }
    }
    for (int k = 0; k < 3; k += 2) {
        bool want = k == 0;
        t1[0] = t1[1] = t1[2] = 0;
        x_mode = k;
        cint_rt_arg_view(&hv[0], CINT_TAG_T1, t1, 0, 3, 1, CINT_VIEW_WRITE);
        cint_rt_result_init(&hr, 0u);
        if (x_call(ctx, 2u, hv, 1u, &hr, op) != want ||
            (want ? t1[0] != 1 || t1[1] != 0 || t1[2] != -1
                  : strcmp(op, "host.result.flip") != 0 || t1[0] != 0 || t1[1] != 0 || t1[2] != 0)) {
            fprintf(stderr, "FAIL host externs: flip case %d gives '%s', cells %d %d %d\n", k, op, t1[0], t1[1], t1[2]);
            bad++;
        }
    }
    cint_ctx_destroy(ctx);
    return bad;
}

int main(int argc, char **argv)
{
    static char line[16384];
    static char got[16384];
    static char copy[16384];
    cint_ctx_config cfg;
    cint_ctx *ctx = NULL;
    FILE *f;
    long n = 0, pass = 0, fail = 0;
    printf("helper mode: %s\n", CINT_RT_HELPER_MODE);
    if (argc != 2) {
        fprintf(stderr, "usage: test_ternary <cases>\n");
        return 2;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = &t_program;
    if (cint_ctx_create(&cfg, &ctx) != CINT_OK) {
        fprintf(stderr, "FAIL cint_ctx_create\n");
        return 1;
    }
    fail += test_carriers();
    fail += test_host_views(ctx);
    fail += test_host_records();
    fail += test_host_externs();
    f = fopen(argv[1], "rb");
    if (f == NULL) {
        fprintf(stderr, "FAIL cannot open %s\n", argv[1]);
        cint_ctx_destroy(ctx);
        return 1;
    }
    while (fgets(line, (int)sizeof line, f) != NULL) {
        const char *want = "";
        size_t len = strlen(line);
        if (len > 0u && line[len - 1u] == '\n') line[--len] = '\0';
        if (len == 0u) continue;
        memcpy(copy, line, len + 1u);
        got[0] = '\0';
        g_note = NULL;
        n++;
        if (!run_case(ctx, line, got, &want)) {
            fail++;
            if (fail <= 40) fprintf(stderr, "FAIL unsupported case: %.200s\n", copy);
        } else if (strcmp(got, want) != 0 || g_note != NULL) {
            fail++;
            if (fail <= 40) {
                fprintf(stderr, "FAIL %.300s\n  want %.900s\n  got  %.900s%s%s\n", copy, want, got,
                        g_note != NULL ? "\n  also " : "", g_note != NULL ? g_note : "");
            }
        } else {
            pass++;
        }
    }
    fclose(f);
    cint_ctx_destroy(ctx);
    printf("ternary cases: %ld, passed %ld, failed %ld\n", n, pass, fail);
    return fail == 0 && n > 0 ? 0 : 1;
}
