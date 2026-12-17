/* cint_metal.c: the driver interface of rt/cint_cuda.h on Metal, for the gpu-metal backend
 * (unit GT2, module GT2-6; SPEC-02 B-17, Proposed).
 *
 * A gpu-metal build compiles generated C and the runtime with CINT_GPU_CUDA, which selects
 * the device path of rt/cint_cuda.h (rt/cint_cuda_dispatch.c: staging, fuel, the fault-word
 * protocol of B-16b, F-11 replay), and with CINT_GPU_METAL, which selects this file in place
 * of rt/cint_cuda.c and MSL module text (compiler/back_metal.ci) in place of PTX. Every call
 * below goes through the bridge of rt/cint_metal.h.
 *
 * Memory is shared: a buffer's host and device sides are the same bytes, and every dispatch
 * returns once the device is done, so copies are memcpy over the address map and sync has
 * nothing to wait for. A registration wraps whole pages in place. The fault word is one U64
 * in a buffer of its own; kernels lower it with a 64-bit atomic min (checked on Apple9).
 *
 * Kernel parameters are one block at buffer(0): base, end and fault, then the kernel's own
 * parameters in order, with the byte size of each member read from the pipeline (8 for a
 * scalar or an address, 88 for a view). B-21 device folds run the MSL fold kernel of
 * rt/cint_metal_fold.h through cint_cuda_launch_fold; tensor-core projections are a CUDA path,
 * and cint_cuda_launch_mma refuses (back_c writes no projection site for gpu-metal). */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cint_cuda.h"
#include "cint_metal.h"

#include <stdlib.h>
#include <string.h>

#define MAX_BUFFERS 4096u

typedef struct mtl_kernel {
    struct mtl_kernel *next;
    const void *module;      /* the library the pipeline was built from */
    void *pipe;
    uint32_t count;
    uint32_t sizes[CINT_MTL_MAX_PARAMS];
} mtl_kernel;

struct cint_cuda {
    cint_allocator allocator;
    cint_mtl *mtl;
    cint_mtl_buf fault;
    mtl_kernel *kernels;     /* every pipeline built, released with its module */
    uint64_t per_launch;     /* the most work-items one dispatch runs */
    uint32_t nbufs;
    cint_mtl_buf bufs[MAX_BUFFERS];
    cint_cuda_info info;
    cint_cuda_error error;
    char jit_log[4096];
};

static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static cint_status failed(cint_cuda *c, const char *call, const char *why)
{
    memset(&c->error, 0, sizeof c->error);
    copy_text(c->error.call, sizeof c->error.call, call);
    copy_text(c->error.detail, sizeof c->error.detail, why);
    return CINT_RESOURCE;
}

static void *default_alloc(void *user, size_t bytes, size_t align)
{
    (void)user;
    (void)align;
    return malloc(bytes);
}

static void default_release(void *user, void *ptr, size_t bytes, size_t align)
{
    (void)user;
    (void)bytes;
    (void)align;
    free(ptr);
}

/* The buffer holding device address [d, d + bytes), or NULL. */
static cint_mtl_buf *buffer_of(cint_cuda *c, uint64_t d, size_t bytes)
{
    uint32_t i;
    for (i = 0u; i < c->nbufs; i++) {
        cint_mtl_buf *b = &c->bufs[i];
        if (d >= b->device && d - b->device <= b->bytes && bytes <= b->bytes - (size_t)(d - b->device)) return b;
    }
    return NULL;
}

static void *host_of(cint_cuda *c, uint64_t d, size_t bytes)
{
    cint_mtl_buf *b = buffer_of(c, d, bytes);
    return b == NULL ? NULL : (char *)b->host + (d - b->device);
}

static cint_status keep(cint_cuda *c, const cint_mtl_buf *b)
{
    if (c->nbufs == MAX_BUFFERS) return failed(c, "buffer", "too many live buffers");
    c->bufs[c->nbufs++] = *b;
    return CINT_OK;
}

/* Releases the buffer whose host side starts at `host` (when not NULL), else at `device`. */
static cint_status drop(cint_cuda *c, const void *host, uint64_t device)
{
    uint32_t i;
    for (i = 0u; i < c->nbufs; i++) {
        if (host != NULL ? c->bufs[i].host == host : c->bufs[i].device == device) {
            cint_mtl_release(c->mtl, &c->bufs[i]);
            c->bufs[i] = c->bufs[--c->nbufs];
            return CINT_OK;
        }
    }
    return CINT_REFUSED;
}

cint_status cint_cuda_open(const cint_cuda_device *device, const cint_allocator *allocator, cint_cuda **out,
                           cint_cuda_error *err)
{
    cint_allocator a;
    cint_cuda *c;
    char why[160];
    if (out == NULL || (device != NULL && (device->size != sizeof *device || device->ordinal != 0))) {
        return CINT_REFUSED;
    }
    if (allocator != NULL) {
        a = *allocator;
    } else {
        a.alloc = default_alloc;
        a.release = default_release;
        a.user = NULL;
    }
    c = (cint_cuda *)a.alloc(a.user, sizeof *c, _Alignof(struct cint_cuda));
    if (c == NULL) return CINT_RESOURCE;
    memset(c, 0, sizeof *c);
    c->allocator = a;
    c->per_launch = (uint64_t)1 << 30;
    if (cint_mtl_open(&c->mtl, c->info.name, sizeof c->info.name, why, sizeof why) != 0) {
        (void)failed(c, "MTLCreateSystemDefaultDevice", why);
        c->mtl = NULL;
    } else if (cint_mtl_buffer(c->mtl, 8u, &c->fault, why, sizeof why) != 0) {
        (void)failed(c, "newBufferWithLength", why);
    } else {
        c->info.can_map_host_memory = 1;
        c->info.unified_addressing = 1;
        c->info.max_threads_per_block = 1024;
        c->info.max_grid_blocks = INT32_MAX;
        *out = c;
        return CINT_OK;
    }
    if (err != NULL) *err = c->error;
    if (c->mtl != NULL) cint_mtl_close(c->mtl);
    a.release(a.user, c, sizeof *c, _Alignof(struct cint_cuda));
    return CINT_RESOURCE;
}

void cint_cuda_close(cint_cuda *cuda)
{
    cint_allocator a;
    if (cuda == NULL) return;
    while (cuda->kernels != NULL) {
        mtl_kernel *k = cuda->kernels;
        cuda->kernels = k->next;
        cint_mtl_drop(k->pipe);
        free(k);
    }
    while (cuda->nbufs > 0u) cint_mtl_release(cuda->mtl, &cuda->bufs[--cuda->nbufs]);
    cint_mtl_release(cuda->mtl, &cuda->fault);
    cint_mtl_close(cuda->mtl);
    a = cuda->allocator;
    a.release(a.user, cuda, sizeof *cuda, _Alignof(struct cint_cuda));
}

cint_status cint_cuda_info_get(const cint_cuda *cuda, cint_cuda_info *out)
{
    if (cuda == NULL || out == NULL) return CINT_REFUSED;
    *out = cuda->info;
    return CINT_OK;
}

cint_status cint_cuda_last_error(const cint_cuda *cuda, cint_cuda_error *out)
{
    if (cuda == NULL || out == NULL) return CINT_REFUSED;
    *out = cuda->error;
    return CINT_OK;
}

const char *cint_cuda_jit_log(const cint_cuda *cuda)
{
    return cuda != NULL ? cuda->jit_log : "";
}

uintptr_t cint_cuda_stream(const cint_cuda *cuda)
{
    (void)cuda;
    return 0u;
}

/* ------------------------------------------------------------------------- */
/* Memory and copies.                                                         */

cint_status cint_cuda_host_alloc(cint_cuda *cuda, size_t bytes, void **host, uint64_t *device)
{
    cint_mtl_buf b;
    char why[160];
    if (cuda == NULL || bytes == 0u || host == NULL || device == NULL) return CINT_REFUSED;
    if (cint_mtl_buffer(cuda->mtl, bytes, &b, why, sizeof why) != 0) return failed(cuda, "newBufferWithLength", why);
    if (keep(cuda, &b) != CINT_OK) {
        cint_mtl_release(cuda->mtl, &b);
        return CINT_RESOURCE;
    }
    *host = b.host;
    *device = b.device;
    return CINT_OK;
}

cint_status cint_cuda_host_free(cint_cuda *cuda, void *host)
{
    return cuda == NULL || host == NULL ? CINT_REFUSED : drop(cuda, host, 0u);
}

cint_status cint_cuda_host_register(cint_cuda *cuda, void *host, size_t bytes, uint64_t *device)
{
    cint_mtl_buf b;
    char why[160];
    if (cuda == NULL || host == NULL || bytes == 0u || device == NULL) return CINT_REFUSED;
    if (cint_mtl_wrap(cuda->mtl, host, bytes, &b, why, sizeof why) != 0) {
        return failed(cuda, "newBufferWithBytesNoCopy", why);
    }
    if (keep(cuda, &b) != CINT_OK) {
        cint_mtl_release(cuda->mtl, &b);
        return CINT_RESOURCE;
    }
    *device = b.device;
    return CINT_OK;
}

cint_status cint_cuda_host_unregister(cint_cuda *cuda, void *host)
{
    return cuda == NULL || host == NULL ? CINT_REFUSED : drop(cuda, host, 0u);
}

cint_status cint_cuda_alloc(cint_cuda *cuda, size_t bytes, uint64_t *device)
{
    void *host = NULL;
    return cint_cuda_host_alloc(cuda, bytes, &host, device);
}

cint_status cint_cuda_free(cint_cuda *cuda, uint64_t device)
{
    return cuda == NULL || device == 0u ? CINT_REFUSED : drop(cuda, NULL, device);
}

cint_status cint_cuda_copy_to_device(cint_cuda *cuda, uint64_t dst, const void *src, size_t bytes)
{
    void *d;
    if (cuda == NULL || dst == 0u || src == NULL || bytes == 0u) return CINT_REFUSED;
    if ((d = host_of(cuda, dst, bytes)) == NULL) return failed(cuda, "copy", "no buffer holds the destination");
    memmove(d, src, bytes);
    return CINT_OK;
}

cint_status cint_cuda_copy_to_host(cint_cuda *cuda, void *dst, uint64_t src, size_t bytes)
{
    const void *s;
    if (cuda == NULL || dst == NULL || src == 0u || bytes == 0u) return CINT_REFUSED;
    if ((s = host_of(cuda, src, bytes)) == NULL) return failed(cuda, "copy", "no buffer holds the source");
    memmove(dst, s, bytes);
    return CINT_OK;
}

cint_status cint_cuda_copy_on_device(cint_cuda *cuda, uint64_t dst, uint64_t src, size_t bytes)
{
    const void *s;
    if (cuda == NULL || dst == 0u || src == 0u || bytes == 0u) return CINT_REFUSED;
    if ((s = host_of(cuda, src, bytes)) == NULL) return failed(cuda, "copy", "no buffer holds the source");
    return cint_cuda_copy_to_device(cuda, dst, s, bytes);
}

cint_status cint_cuda_zero(cint_cuda *cuda, uint64_t dst, size_t bytes)
{
    void *d;
    if (cuda == NULL || dst == 0u || bytes == 0u || bytes % 4u != 0u) return CINT_REFUSED;
    if ((d = host_of(cuda, dst, bytes)) == NULL) return failed(cuda, "zero", "no buffer holds the destination");
    memset(d, 0, bytes);
    return CINT_OK;
}

cint_status cint_cuda_wait_stream(cint_cuda *cuda, uintptr_t producer)
{
    (void)producer;
    return cuda == NULL ? CINT_REFUSED : CINT_OK;
}

cint_status cint_cuda_sync(cint_cuda *cuda)
{
    return cuda == NULL ? CINT_REFUSED : CINT_OK;
}

/* ------------------------------------------------------------------------- */
/* Modules and kernels.                                                       */

cint_status cint_cuda_module_load(cint_cuda *cuda, const char *text, cint_cuda_module *out)
{
    if (cuda == NULL || text == NULL || out == NULL) return CINT_REFUSED;
    memset(cuda->jit_log, 0, sizeof cuda->jit_log);
    if (cint_mtl_library(cuda->mtl, text, &out->module, cuda->jit_log, sizeof cuda->jit_log) != 0) {
        out->module = NULL;
        return failed(cuda, "newLibraryWithSource", "the MSL text did not compile (cint_cuda_jit_log)");
    }
    cuda->jit_log[0] = '\0';
    return CINT_OK;
}

cint_status cint_cuda_module_unload(cint_cuda *cuda, cint_cuda_module *module)
{
    mtl_kernel **at;
    if (cuda == NULL || module == NULL || module->module == NULL) return CINT_REFUSED;
    for (at = &cuda->kernels; *at != NULL;) {
        mtl_kernel *k = *at;
        if (k->module != module->module) {
            at = &k->next;
            continue;
        }
        *at = k->next;
        cint_mtl_drop(k->pipe);
        free(k);
    }
    cint_mtl_drop(module->module);
    module->module = NULL;
    return CINT_OK;
}

cint_status cint_cuda_kernel_get(cint_cuda *cuda, const cint_cuda_module *module, const char *name,
                                 cint_cuda_kernel *out)
{
    mtl_kernel *k;
    uint32_t threads = 0u;
    if (cuda == NULL || module == NULL || module->module == NULL || name == NULL || out == NULL) return CINT_REFUSED;
    k = (mtl_kernel *)calloc(1u, sizeof *k);
    if (k == NULL) return CINT_RESOURCE;
    if (cint_mtl_pipeline(cuda->mtl, module->module, name, &k->pipe, &threads, k->sizes, &k->count,
                          CINT_MTL_MAX_PARAMS, cuda->jit_log, sizeof cuda->jit_log) != 0) {
        free(k);
        return failed(cuda, "newComputePipelineState", "the kernel did not build (cint_cuda_jit_log)");
    }
    k->module = module->module;
    k->next = cuda->kernels;
    cuda->kernels = k;
    memset(out, 0, sizeof *out);
    out->function = k;
    out->max_threads = (int32_t)threads;
    return CINT_OK;
}

/* A fold kernel (rt/cint_metal_fold.h) has no base, end or fault: its parameter block is its
 * own parameters, 8 bytes each, and it runs blocks * block work-items. */
cint_status cint_cuda_launch_fold(cint_cuda *cuda, const cint_cuda_kernel *kernel,
                                  uint32_t blocks, uint32_t block, void **params)
{
    unsigned char args[CINT_MTL_MAX_PARAMS * 8u];
    const mtl_kernel *k;
    char why[160];
    uint32_t i;
    if (cuda == NULL || kernel == NULL || kernel->function == NULL || params == NULL || blocks == 0u ||
        block == 0u || (uint64_t)blocks * block > UINT32_MAX) {
        return CINT_REFUSED;
    }
    k = (const mtl_kernel *)kernel->function;
    if (kernel->max_threads < 1 || block > (uint32_t)kernel->max_threads) {
        return failed(cuda, "maxTotalThreadsPerThreadgroup", "the block size exceeds what the fold can run");
    }
    for (i = 0u; i < k->count; i++) {
        if (params[i] == NULL || k->sizes[i] != 8u) return CINT_REFUSED;
        memcpy(args + 8u * i, params[i], 8u);
    }
    if (cint_mtl_dispatch(cuda->mtl, k->pipe, args, 8u * k->count, blocks * block, block, why, sizeof why) != 0) {
        return failed(cuda, "dispatchThreads", why);
    }
    return CINT_OK;
}

cint_status cint_cuda_launch_mma(cint_cuda *cuda, const cint_cuda_kernel *kernel, uint32_t blocks,
                                 uint32_t block, void **args, cint_cuda_launch_info *info)
{
    (void)kernel;
    (void)blocks;
    (void)block;
    (void)args;
    (void)info;
    return cuda == NULL ? CINT_REFUSED : failed(cuda, "mma", "tensor-core projections are a gpu-cuda path");
}

/* ------------------------------------------------------------------------- */
/* Launches (SPEC-02 B-16a, B-16b; F-2, F-3, F-9, F-10).                      */

static uint64_t fault_word(cint_cuda *c)
{
    uint64_t w;
    memcpy(&w, c->fault.host, sizeof w);
    return w;
}

/* One dispatch of items [first, first + count): base and end are rewritten in the block. */
static cint_status one(cint_cuda *c, const mtl_kernel *k, unsigned char *block, size_t bytes, uint64_t first,
                       uint64_t count, uint32_t group)
{
    char why[160];
    uint64_t end = first + count;
    memcpy(block, &first, 8u);
    memcpy(block + 8u, &end, 8u);
    if (cint_mtl_dispatch(c->mtl, k->pipe, block, bytes, (uint32_t)count, group, why, sizeof why) != 0) {
        return failed(c, "dispatchThreads", why);
    }
    return CINT_OK;
}

cint_status cint_cuda_launch(cint_cuda *cuda, const cint_cuda_kernel *kernel, int64_t n, uint32_t block,
                             void *const *params, uint32_t nparams, cint_cuda_launch_info *info)
{
    unsigned char args[3u * 8u + CINT_CUDA_MAX_PARAMS * 88u];
    const mtl_kernel *k;
    cint_cuda_launch_info result;
    size_t at = 24u;
    cint_status s = CINT_OK;
    uint32_t i;
    if (cuda == NULL || kernel == NULL || kernel->function == NULL || n < 0 || info == NULL ||
        nparams > CINT_CUDA_MAX_PARAMS || (nparams > 0u && params == NULL)) {
        return CINT_REFUSED;
    }
    k = (const mtl_kernel *)kernel->function;
    if (block == 0u) block = CINT_CUDA_DEFAULT_BLOCK;
    if (k->count != 3u + nparams) return failed(cuda, "launch", "the parameter count differs from the kernel's");
    if (kernel->max_threads < 1 || block > (uint32_t)kernel->max_threads) {
        return failed(cuda, "maxTotalThreadsPerThreadgroup", "the block size exceeds what the kernel can run");
    }
    for (i = 0u; i < nparams; i++) {
        if (params[i] == NULL || (k->sizes[3u + i] != 8u && k->sizes[3u + i] != 88u)) return CINT_REFUSED;
        memcpy(args + at, params[i], k->sizes[3u + i]);
        at += k->sizes[3u + i];
    }
    memcpy(args + 16u, &cuda->fault.device, 8u);
    memset(&result, 0, sizeof result);
    result.block = block;
    result.fault = UINT64_MAX;
    if (n == 0) {
        *info = result;
        return CINT_OK;
    }
    memset(cuda->fault.host, 0xFF, 8u);
#if defined(CINT_CUDA_DIAGNOSTIC_ORDER)
    /* B-22: singleton ranges in the requested order, one fault word. */
    for (uint64_t slot = 0; slot < (uint64_t)n && s == CINT_OK; ++slot) {
#if CINT_CUDA_DIAGNOSTIC_ORDER == 1
        const uint64_t item = (uint64_t)n - 1u - slot;
#elif CINT_CUDA_DIAGNOSTIC_ORDER == 2
        const uint64_t item = (slot + (uint64_t)n / 2u) % (uint64_t)n;
#else
#error Invalid diagnostic launch order
#endif
        s = one(cuda, k, args, at, item, 1u, block);
        result.launches++;
    }
#else
    for (uint64_t first = 0; first < (uint64_t)n && s == CINT_OK; first += cuda->per_launch) {
        const uint64_t rest = (uint64_t)n - first;
        if (result.launches > 0) {
            const uint64_t word = fault_word(cuda);
            result.fault_reads++;
            if (first > word) break; /* F-3: the whole range lies above a recorded fault */
        }
        s = one(cuda, k, args, at, first, rest < cuda->per_launch ? rest : cuda->per_launch, block);
        result.launches++;
    }
#endif
    if (s != CINT_OK) return s;
    result.fault = fault_word(cuda);
    result.fault_reads++;
    *info = result;
    return CINT_OK;
}

#if defined(CINT_CUDA_TESTING)
cint_status cint_cuda_open_driver(const char *path, const cint_cuda_device *device, const cint_allocator *allocator,
                                  cint_cuda **out, cint_cuda_error *err)
{
    (void)path;
    return cint_cuda_open(device, allocator, out, err);
}

cint_status cint_cuda_test_grid_limit(cint_cuda *cuda, int64_t max_blocks)
{
    if (cuda == NULL || max_blocks < 1 || max_blocks > (int64_t)1 << 20) return CINT_REFUSED;
    cuda->per_launch = (uint64_t)max_blocks * CINT_CUDA_DEFAULT_BLOCK;
    return CINT_OK;
}
#endif
