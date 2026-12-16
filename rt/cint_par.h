/* cint_par.h: thread-parallel dispatch of kernels on cpu-c17 (OQ-504 A; SIMD unit module SIMD-5;
 * SPEC-02 X-1, X-2, X-8; docs/design/notes/2026-12-11-kernel-threads.md).
 *
 * Not a host interface. A module whose C carries a kernel with a range hook (compiler/back_c.ci,
 * par_item) includes this header after cint_rt.h. The functions are in rt/cint_par.c, which
 * rt/cint_rt.c includes.
 *
 * The hook runs once per dispatch, at the first work-item, after the entry checks. On the calling
 * thread, with a context of 2 or more threads and at least CINT_PAR_MIN_ITEMS items left, the
 * runtime cuts the items [*item, *count) into contiguous chunks and runs them on worker contexts:
 * each worker re-enters the kernel through `fn` with the dispatch's own parameters (`params`, in
 * prototype order after ctx), its entry checks pass as the caller's did, its staging views are
 * the caller's (`stages`, in the order of the kernel's SO_KSTAGE nodes), and the hook gives it one
 * chunk. Work-items write only their own blocks (X-2, K-10), so no two workers write one element.
 * After the join, the caller walks the chunks in ascending order: the first that faulted, or whose
 * fuel would pass the entry's allowance, is where the calling thread resumes the scalar loop; the
 * fuel of the chunks below it is charged; with none, *item becomes *count. The scalar loop then
 * reports the canonical fault itself, so the outcome is the sequential one at every thread count.
 * In a worker context the hook sets [*item, *count) to its chunk, and cint_rt_par_worker tells the
 * kernel to return at the end of the loop instead of publishing.
 *
 * The thread count is never observable (SIMD unit law 1). cint_program_run_* read it from the
 * CINT_THREADS environment variable (1 to CINT_PAR_MAX_THREADS; default 1). A build with
 * CINT_RT_NO_THREADS (Daphnis's one CPU) runs every dispatch on the calling thread. */
#ifndef CINT_PAR_H
#define CINT_PAR_H

#include "cint_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility push(hidden)
#endif

#define CINT_PAR_MAX_THREADS 64u
#ifndef CINT_PAR_MIN_ITEMS
#define CINT_PAR_MIN_ITEMS 1024
#endif

/* A kernel's re-entry: the kernel called with `ctx` and the parameters params[0..] point to. */
typedef bool (*cint_par_fn)(cint_ctx *ctx, void *const *params);

bool cint_rt_par_items(cint_ctx *ctx, cint_site site, cint_par_fn fn, void *const *params, cint_vdesc *const *stages,
                       uint32_t nstages, int64_t *item, int64_t *count);
bool cint_rt_par_worker(const cint_ctx *ctx);
/* The context's thread count, 1 to CINT_PAR_MAX_THREADS (0 and larger values are clamped). */
void cint_rt_par_threads(cint_ctx *ctx, uint32_t threads);

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility pop
#endif

#ifdef __cplusplus
}
#endif

#endif /* CINT_PAR_H */
