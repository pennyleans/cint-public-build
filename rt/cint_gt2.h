/* cint_gt2.h: the group-scaled ternary dots (SPEC-05 TR-GT2-1 to TR-GT2-3;
 * GT2-3), the exact Walsh-Hadamard transforms (TR-GT2-4, TR-GT2-5; GT2-5)
 * and the two-plane packed type PT5x2 (5.2a; GT2-1) of unit GT2.
 * rt/cint_ternary.h includes this header, so a module that uses a packed type
 * sees it; back_c includes it for a module that uses fwht64.
 *
 * A PT5x2 view is a cint_vdesc of rank 1 to 3 over its lo plane, in PT5 slots
 * (TR-P52-3); stride[3] holds P, the slots of one plane of the registered row,
 * and the hi trit of the element at slot s sits at slot s + P.
 *   cint_pt52_get(base, plane, slot), cint_pt52_set(base, plane, slot, v): the
 *       T2 element 3 * hi + lo, read or written as its two trits
 *   bool cint_pt52_view(ctx, site, view): TR-VIEW-1 on the lo plane, E_UNSUPPORTED
 *       slice.checked.pt5x2
 *   bool cint_rt_pt52_alloc(ctx, site, v, count): zeroed rows of 2 * ceil(k / 5)
 *       bytes from the scratch arena, charged count == m * k elements
 *   cint_tdot52_i32, cint_tdot52_i64, cint_gtdot52_i32, cint_gtdot52_i64 and
 *   cint_gtdot32_52: tdot, gtdot and gtdot32 of a PT5x2 row, as below
 *
 * group is 5 for PT5 and 4 for PT4; w is a packed row, ls and x are I8 rows,
 * all of rank 1 (TR-VIEW-1 alignment as for tdot).
 *   bool cint_gtdot_i32(ctx, site, group, w, ls, x, int32_t *out) and
 *   bool cint_gtdot_i64(..., int64_t *out): the sum over g of ls[g] times the
 *       sum of w[i] * x[i] for i in 32g..32g + 31, exact and checked once;
 *       E_SHAPE when len(x) != len(w) (dimension 0) or len(w) != 32 * len(ls)
 *       (dimension 1); E_OVERFLOW with the exact sum
 *   bool cint_gtdot32(ctx, site, group, w, x, int64_t j, int32_t *out): the
 *       sum of w[i] * x[i] for i in 32j..32j + 31, within 4,096 of 0; E_SHAPE
 *       as above, then E_BOUNDS when j is outside [0, len(w) / 32)
 *   bool cint_fwht64(ctx, site, tag, size, out, in, shift, mode): tag
 *       CINT_TAG_I32 or CINT_TAG_I64, out and in of that type and rank 1,
 *       identical or disjoint, each element in size bytes (the type's, or 8
 *       for a sign-extended cell). out[64b + p] = the sum over q of (-1)^popcount(p & q) *
 *       in[64b + q], exact; mode 0 is fwht64 (shift unused), modes 1 to 9 are
 *       fwht64_scale, the sum divided by 2^shift and rounded once. E_SHAPE when
 *       len(in) != len(out) (dimension 0) or len(out) % 64 != 0 (dimension 1),
 *       E_SHIFT when shift is outside 0..63, E_ALIAS on partial overlap, then
 *       E_OVERFLOW at the least position whose result does not fit; nothing is
 *       written on a fault
 * None charges fuel (TR-FUEL-1). */
#ifndef CINT_GT2_H
#define CINT_GT2_H

#include "cint_ternary.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility push(hidden)
#endif

bool cint_gtdot_i32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *ls,
                    const cint_vdesc *x, int32_t *out);
bool cint_gtdot_i64(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *ls,
                    const cint_vdesc *x, int64_t *out);
bool cint_gtdot32(cint_ctx *ctx, cint_site site, unsigned group, const cint_vdesc *w, const cint_vdesc *x,
                  int64_t j, int32_t *out);
bool cint_fwht64(cint_ctx *ctx, cint_site site, uint32_t tag, size_t size, const cint_vdesc *out,
                 const cint_vdesc *in, int64_t shift, uint32_t mode);
bool cint_pt52_view(cint_ctx *ctx, cint_site site, const cint_vdesc *view);
bool cint_rt_pt52_alloc(cint_ctx *ctx, cint_site site, cint_vdesc *v, int64_t count);
bool cint_tdot52_i32(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int32_t *out);
bool cint_tdot52_i64(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int64_t *out);
bool cint_gtdot52_i32(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *ls, const cint_vdesc *x,
                      int32_t *out);
bool cint_gtdot52_i64(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *ls, const cint_vdesc *x,
                      int64_t *out);
bool cint_gtdot32_52(cint_ctx *ctx, cint_site site, const cint_vdesc *w, const cint_vdesc *x, int64_t j,
                     int32_t *out);

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility pop
#endif

static inline int8_t cint_pt52_get(const void *base, int64_t plane, int64_t slot)
{
    return (int8_t)(3 * cint_pt_get(base, 5u, slot + plane) + cint_pt_get(base, 5u, slot));
}

/* lo is the balanced residue of v modulo 3, so v - lo is 3 * hi exactly. */
static inline void cint_pt52_set(void *base, int64_t plane, int64_t slot, int8_t v)
{
    int8_t lo = (int8_t)((v + 4) % 3 - 1);
    cint_pt_set(base, 5u, slot, lo);
    cint_pt_set(base, 5u, slot + plane, (int8_t)((v - lo) / 3));
}

#ifdef __cplusplus
}
#endif

#endif
