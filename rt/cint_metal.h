/* cint_metal.h: the Metal bridge of the gpu-metal backend (unit GT2, module GT2-6; SPEC-02
 * B-17, Proposed).
 *
 * A gpu-metal build runs the same dispatch path as gpu-cuda (rt/cint_cuda_dispatch.c):
 * rt/cint_metal.c implements the driver interface of rt/cint_cuda.h and keeps the
 * device addresses, the fault word, the launch ranges and the parameter blocks in portable C
 * over the few calls below. rt/cint_metal_bridge.m implements them on Metal.framework
 * (macOS, an Apple9 GPU or later); rt/tests/metal_fake.c implements them on the host, so the
 * whole path runs on any test machine (compiler/back_metal.ci writes MSL that also compiles
 * as C++ under the shim rt/tests/msl/metal_stdlib).
 *
 * Every call returns 0 on success, or nonzero with a NUL-terminated reason in `why` (at most
 * `cap` bytes). Buffers are shared between host and device: `host` is where the host reads
 * and writes them, `device` the 64-bit address device code uses. The bridge keeps every live
 * buffer resident for every dispatch, and a dispatch returns once the device is done. */
#ifndef CINT_METAL_H
#define CINT_METAL_H

#include <stddef.h>
#include <stdint.h>

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility push(hidden)
#endif

#define CINT_MTL_MAX_PARAMS 70u /* base, end and fault, then at most 67 parameters */

typedef struct cint_mtl cint_mtl;   /* one device and its command queue */
typedef struct cint_mtl_buf {
    void *handle;     /* the bridge's buffer object */
    void *host;
    uint64_t device;
    size_t bytes;
} cint_mtl_buf;

/* Opens the default device; `name` receives its name. */
int cint_mtl_open(cint_mtl **out, char *name, size_t name_cap, char *why, size_t cap);
void cint_mtl_close(cint_mtl *m);
/* A new zeroed buffer of `bytes`, or `bytes` of host memory at page-aligned `host`, used in
 * place (a whole number of pages). */
int cint_mtl_buffer(cint_mtl *m, size_t bytes, cint_mtl_buf *out, char *why, size_t cap);
int cint_mtl_wrap(cint_mtl *m, void *host, size_t bytes, cint_mtl_buf *out, char *why, size_t cap);
void cint_mtl_release(cint_mtl *m, cint_mtl_buf *b);
/* Compiles MSL `source` (language 3.1). `*lib`, and each pipeline built from it, is released
 * with cint_mtl_drop, the pipelines first. */
int cint_mtl_library(cint_mtl *m, const char *source, void **lib, char *why, size_t cap);
/* The pipeline of kernel `name`: the most threads per group it runs, and the byte size of
 * each member of its parameter block at buffer(0), in order (`*count` of them, at most
 * `max`). */
int cint_mtl_pipeline(cint_mtl *m, void *lib, const char *name, void **pipe, uint32_t *max_threads,
                      uint32_t *sizes, uint32_t *count, uint32_t max, char *why, size_t cap);
void cint_mtl_drop(void *object);
/* Runs `threads` threads in groups of `group` with the parameter block `args` (`bytes`) at
 * buffer(0); thread t sees thread_position_in_grid t. Returns once the device is done. */
int cint_mtl_dispatch(cint_mtl *m, void *pipe, const void *args, size_t bytes, uint32_t threads, uint32_t group,
                      char *why, size_t cap);

#if defined(CINT_RT_LIBRARY) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC visibility pop
#endif

#endif
