/* cint_cuda_dispatch.c: the dispatch path of a gpu-cuda build (rt/cint_cuda.h; box 11 units 4, 5).
 *
 * Status: Proposed, with rt/cint_cuda.h. A module's C file compiled with CINT_GPU_CUDA calls
 * these functions from a kernel's function at its first work-item (compiler/back_c.ci): the
 * entry checks, the dispatch charge, staging and the push have run on the host, as on
 * cpu-c17, and the host's item loop then runs at most the one work-item F-11 names. Design
 * note: docs/design/notes/2026-10-05-box11-cuda-backend.md, sections 4.2, 5 and 6.
 *
 * A context's CUDA handle (on the ordinal of config.devices[0], or 0 with device_count 0: SPEC-03
 * A-16a) and the modules and entries it has loaded live in the context's device slot
 * (cint_rt_internal.h) from its first use to cint_ctx_destroy. A dispatch page-locks and maps
 * the pages its host views reach (SPEC-03 M-28a), passes views of device(1) registrations as
 * logical views, takes mapped scratch for dynamic charges and ordered folds, and takes
 * device scratch for B-21. Both are released in cint_cuda_dispatch_end. Host copies
 * (cint_cuda_copy_view; the fault-readback of B-16b) go through malloc. A failed driver call
 * ends the entry CINT_RESOURCE with a boundary record, host.resource (B-16e); the driver's
 * error stays in the handle's cint_cuda_last_error, a diagnostic, never canonical state.
 *
 * CINT_CUDA_BLOCK, when defined, is the block size of every launch: the runner's schedule
 * (SPEC-02 Q-3; 32 or 256). Undefined or 0, the default of 256 (B-16a). */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* sysconf */
#endif

#include "cint_cuda.h"
#include "cint_rt_internal.h"
#include "cint_ternary.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef CINT_CUDA_BLOCK
#define CINT_CUDA_BLOCK 0u
#endif

#define MAX_REDUCTIONS (CINT_CUDA_MAX_PARAMS / 2u)

/* One loaded module, or one entry of it, keyed by the address of the module's PTX lines. */
typedef struct gpu_module {
    struct gpu_module *next;
    const char *const *ptx;
    cint_cuda_module module;
} gpu_module;

typedef struct gpu_entry {
    struct gpu_entry *next;
    const char *const *ptx;
    const char *name;
    cint_cuda_kernel kernel;
} gpu_entry;

typedef struct gpu_storage {
    struct gpu_storage *next;
    uint64_t base, sibling;
    size_t bytes;
    bool flipped;
} gpu_storage;

typedef struct gpu_stage {
    uint64_t device;
    size_t bytes;
    gpu_storage *pair;
    cint_cuda_publication row;
} gpu_stage;

typedef struct gpu_state {
    void (*release)(void *); /* first: cint_ctx_destroy calls it (cint_rt_device) */
    cint_cuda *cuda;
    gpu_module *modules;
    gpu_entry *entries;
    cint_cuda_stats stats;
    uint32_t nshadows; /* the fault-readback copies of the last dispatch (B-16b) */
    void *shadows[CINT_CUDA_MAX_PARAMS];
    uint64_t shadow_entry;
    cint_cuda_publication readbacks[CINT_CUDA_MAX_PARAMS];
    uint64_t stage_entry;   /* the entry (cint_ctx.entries) and the dispatch (cint_ctx.dispatches) */
    int64_t stage_dispatch; /* of the device staging (B-16d), which lives until another stages */
    uint32_t nstages;
    gpu_stage stages[CINT_CUDA_MAX_PARAMS];
    gpu_storage *storage;
    cint_cuda_publication *rows;
    size_t capacity, nrows;
} gpu_state;

/* A page range registered for one dispatch: host [lo, hi), device address of lo. */
typedef struct gpu_range {
    uintptr_t lo;
    uintptr_t hi;
    uint64_t device;
} gpu_range;

typedef struct gpu_run {
    gpu_state *g;
    const cint_cuda_arg *args; /* the caller's, valid until cint_cuda_dispatch_end */
    uint32_t nargs;
    bool dev[CINT_CUDA_MAX_PARAMS]; /* argument j is a view of a device(1) registration */
    uint32_t nranges;
    gpu_range ranges[CINT_CUDA_MAX_PARAMS];
    void *scratch;  /* mapped: dynamic C(i), then ordered contributions and marks */
    uint64_t scratch_device;
    uint64_t device, device_bytes;
    int64_t cost;
    int64_t *charges;
    const int64_t *contrib[MAX_REDUCTIONS];
    const uint32_t *mark[MAX_REDUCTIONS];
} gpu_run;

static size_t page_bytes(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize > 0u ? (size_t)si.dwPageSize : 4096u;
#else
    long p = sysconf(_SC_PAGESIZE);
    return p > 0 ? (size_t)p : 4096u;
#endif
}

static void shadows_free(gpu_state *g)
{
    while (g->nshadows > 0u) free(g->shadows[--g->nshadows]);
}

static void stages_free(gpu_state *g)
{
    while (g->nstages > 0u) {
        gpu_stage *s = &g->stages[--g->nstages];
        if (s->pair == NULL) (void)cint_cuda_free(g->cuda, s->device);
    }
}

static void storage_free(gpu_state *g, gpu_storage *b)
{
    if (b->sibling != 0u) (void)cint_cuda_free(g->cuda, b->sibling);
    (void)cint_cuda_free(g->cuda, b->base);
    free(b);
}

static void storage_reset(gpu_state *g)
{
    shadows_free(g);
    stages_free(g);
    g->nrows = 0u;
    while (g->storage != NULL) {
        gpu_storage *b = g->storage;
        g->storage = b->next;
        storage_free(g, b);
    }
}

void cint_cuda_storage_reset(cint_ctx *ctx)
{
    gpu_state *g = (gpu_state *)*cint_rt_device(ctx);
    if (g != NULL) storage_reset(g);
}

static void state_release(void *p)
{
    gpu_state *g = (gpu_state *)p;
    storage_reset(g);
    free(g->rows);
    while (g->entries != NULL) {
        gpu_entry *e = g->entries;
        g->entries = e->next;
        free(e);
    }
    while (g->modules != NULL) {
        gpu_module *m = g->modules;
        g->modules = m->next;
        (void)cint_cuda_module_unload(g->cuda, &m->module);
        free(m);
    }
    cint_cuda_close(g->cuda);
    free(g);
}

/* A boundary record (SPEC-03 A-6, Proposed encoding): E_UNSUPPORTED with operation `op`, and
 * faulted 2, so that the entry ends CINT_RESOURCE, not CINT_FAULT (SPEC-02 B-16b, B-16e). */
static bool boundary(cint_ctx *ctx, cint_site site, const char *op)
{
    cint_fault_record *rec = cint_rt_record_begin(ctx, site, (uint16_t)CINT_E_UNSUPPORTED);
    if (rec != NULL) {
        cint_rt_record_op(rec, op);
        cint_rt_head_of(ctx)->faulted = 2u;
    }
    return false;
}

static bool resource(cint_ctx *ctx, cint_site site)
{
    return boundary(ctx, site, "host.resource");
}

/* The context's handle, opened at its first dispatch. */
static gpu_state *state_of(cint_ctx *ctx)
{
    void **slot = cint_rt_device(ctx);
    gpu_state *g = (gpu_state *)*slot;
    const cint_cuda_device *dev = (const cint_cuda_device *)ctx->device_record;
    if (g == NULL) {
        g = (gpu_state *)calloc(1u, sizeof *g);
        if (g == NULL) return NULL;
        g->release = state_release;
#if defined(CINT_CUDA_TESTING)
        /* Test builds: the stand-in driver of rt/tests, when CINT_CUDA_DRIVER names it. */
        char path[1024];
#if defined(_WIN32)
        DWORD got = GetEnvironmentVariableA("CINT_CUDA_DRIVER", path, (DWORD)sizeof path);
        bool named = got > 0u && got < sizeof path;
#else
        const char *env = getenv("CINT_CUDA_DRIVER");
        bool named = env != NULL && strlen(env) < sizeof path;
        if (named) memcpy(path, env, strlen(env) + 1u);
#endif
        if (named ? cint_cuda_open_driver(path, dev, NULL, &g->cuda, NULL) != CINT_OK
                  : cint_cuda_open(dev, NULL, &g->cuda, NULL) != CINT_OK) {
#else
        if (cint_cuda_open(dev, NULL, &g->cuda, NULL) != CINT_OK) {
#endif
            free(g);
            return NULL;
        }
        *slot = g;
    }
    return g;
}

/* F-5 check 8, before charging even an empty dispatch. The driver's
 * reported capability, not the requested target, bounds fixed selection. */
bool cint_cuda_check_tier(cint_ctx *ctx, cint_site site)
{
#ifdef CINT_CUDA_TIER
    gpu_state *g = state_of(ctx);
    cint_cuda_info info;
    if (g == NULL || cint_cuda_info_get(g->cuda, &info) != CINT_OK) return resource(ctx, site);
    if ((uint32_t)info.compute_major * 10u + (uint32_t)info.compute_minor < CINT_CUDA_TIER ||
        (CINT_CUDA_TIER == 80u && info.driver_version < 11000)) {
        cint_fault_record *rec = cint_rt_record_begin(ctx, site, (uint16_t)CINT_E_UNSUPPORTED);
        if (rec != NULL) cint_rt_record_op(rec, CINT_CUDA_TIER == 80u ? "target.sm80.cuda" :
                                            CINT_CUDA_TIER == 61u ? "target.sm61.cuda" : "target.sm52.cuda");
        return false;
    }
#else
    (void)ctx;
    (void)site;
#endif
    return true;
}

uint32_t cint_cuda_target(cint_ctx *ctx)
{
#ifdef CINT_CUDA_TIER
    (void)ctx;
    return CINT_CUDA_TIER;
#else
    gpu_state *g = state_of(ctx);
    cint_cuda_info info;
    if (g == NULL || cint_cuda_info_get(g->cuda, &info) != CINT_OK) return 0u;
    uint32_t cc = (uint32_t)info.compute_major * 10u + (uint32_t)info.compute_minor;
    return cc >= 80u && info.driver_version < 11000 ? 61u : cc;
#endif
}

/* Entry `name` of the module whose PTX is `ptx`, loading the module at its first use. */
static const cint_cuda_kernel *entry_of(gpu_state *g, const char *const *ptx, const char *name)
{
    gpu_entry *e;
    gpu_module *m;
    for (e = g->entries; e != NULL; e = e->next)
        if (e->ptx == ptx && strcmp(e->name, name) == 0) return &e->kernel;
    for (m = g->modules; m != NULL && m->ptx != ptx; m = m->next) {}
    if (m == NULL) {
        size_t bytes = 1u, at = 0u, i;
        char *text;
        cint_status s;
        for (i = 0u; ptx[i][0] != '\0'; i++) bytes += strlen(ptx[i]);
        m = (gpu_module *)calloc(1u, sizeof *m);
        text = (char *)malloc(bytes);
        if (m == NULL || text == NULL) {
            free(m);
            free(text);
            return NULL;
        }
        for (i = 0u; ptx[i][0] != '\0'; i++) {
            size_t n = strlen(ptx[i]);
            memcpy(text + at, ptx[i], n);
            at += n;
        }
        text[at] = '\0';
        s = cint_cuda_module_load(g->cuda, text, &m->module);
        free(text);
        if (s != CINT_OK) {
            free(m);
            return NULL;
        }
        m->ptx = ptx;
        m->next = g->modules;
        g->modules = m;
    }
    e = (gpu_entry *)calloc(1u, sizeof *e);
    if (e == NULL) return NULL;
    if (cint_cuda_kernel_get(g->cuda, &m->module, name, &e->kernel) != CINT_OK) {
        free(e);
        return NULL;
    }
    e->ptx = ptx;
    e->name = name;
    e->next = g->entries;
    g->entries = e;
    return &e->kernel;
}

#if defined(CINT_GPU_METAL)
#include "cint_metal_fold.h"
#else
#include "cint_cuda_fold.h"
#endif
#include "cint_cuda_trace.h"
#include "cint_cuda_mma.h"

/* Releases a dispatch's registrations and scratch; false when the driver refuses one. */
static bool run_release(gpu_run *r)
{
    uint32_t i;
    bool ok = true;
    for (i = 0u; i < r->nranges; i++)
        ok = cint_cuda_host_unregister(r->g->cuda, (void *)r->ranges[i].lo) == CINT_OK && ok;
    if (r->scratch != NULL) ok = cint_cuda_host_free(r->g->cuda, r->scratch) == CINT_OK && ok;
    if (r->device != 0u) ok = cint_cuda_free(r->g->cuda, r->device) == CINT_OK && ok;
    free(r);
    return ok;
}

static bool run_failed(cint_ctx *ctx, cint_site site, cint_cuda_run *run)
{
    (void)run_release((gpu_run *)run->state);
    memset(run, 0, sizeof *run);
    return resource(ctx, site);
}

/* V-3a. Bounds are inclusive in slots until the final conversion to [lo, hi)
 * in bytes. The view has passed V-6 or was allocated as a dense stage. */
static bool view_bytes(const cint_cuda_arg *arg, uintptr_t *lo, uintptr_t *hi)
{
    const cint_vdesc *v = arg->view;
    int64_t low = v->origin, high = v->origin, d;
    for (d = 0; d < v->rank && d < 4; d++)
        if (v->shape[d] <= 0) return false;
    for (d = 0; d < v->rank && d < 4; d++) {
        int64_t reach = (v->shape[d] - 1) * v->stride[d];
        if (reach < 0) low += reach;
        else high += reach;
    }
    if (arg->elem == 0u) {
        /* 10: PT5x2, a PT5 view whose hi plane lies P = stride[3] slots on (SPEC-05 TR-P52-3). */
        uint64_t group = arg->value == 10u ? 5u : arg->value;
        if (arg->value == 10u) high += v->stride[3];
        *lo = (uintptr_t)v->base + (uintptr_t)low / group;
        *hi = (uintptr_t)v->base + (uintptr_t)high / group + 1u;
    } else {
        *lo = (uintptr_t)v->base + (uintptr_t)low * arg->elem;
        *hi = (uintptr_t)v->base + ((uintptr_t)high + 1u) * arg->elem;
    }
    return true;
}

/* Registers the pages of every host view argument, merged, so that no page is registered twice. */
static bool map_views(gpu_run *r, const cint_cuda_arg *args, const bool *dev, uint32_t nargs)
{
    const uintptr_t page = (uintptr_t)page_bytes();
    gpu_range want[CINT_CUDA_MAX_PARAMS];
    uint32_t n = 0u, i, j;
    for (i = 0u; i < nargs; i++) {
        uintptr_t lo = 0u, hi = 0u;
        if (args[i].view != NULL && !dev[i] && view_bytes(&args[i], &lo, &hi)) {
            gpu_range g;
            g.lo = lo / page * page;
            g.hi = (hi + page - 1u) / page * page;
            g.device = 0u;
            for (j = n; j > 0u && want[j - 1u].lo > g.lo; j--) want[j] = want[j - 1u];
            want[j] = g;
            n++;
        }
    }
    for (i = 0u; i < n; i++) {
        gpu_range g = want[i];
        if (r->nranges > 0u && g.lo <= r->ranges[r->nranges - 1u].hi) {
            if (g.hi > r->ranges[r->nranges - 1u].hi) r->ranges[r->nranges - 1u].hi = g.hi;
        } else {
            r->ranges[r->nranges++] = g;
        }
    }
    for (i = 0u; i < r->nranges; i++) {
        gpu_range *g = &r->ranges[i];
        if (cint_cuda_host_register(r->g->cuda, (void *)g->lo, (size_t)(g->hi - g->lo), &g->device) != CINT_OK) {
            r->nranges = i;
            return false;
        }
    }
    return true;
}

/* The device address of host address p, inside a registered range. */
static uint64_t device_of(const gpu_run *r, uintptr_t p)
{
    uint32_t i;
    for (i = 0u; i + 1u < r->nranges && p >= r->ranges[i + 1u].lo; i++) {}
    return r->ranges[i].device + (uint64_t)(p - r->ranges[i].lo);
}

#include "cint_cuda_storage.c"

cint_status cint_cuda_stats_get(cint_ctx *ctx, cint_cuda_stats *out)
{
    gpu_state *g;
    if (ctx == NULL || out == NULL) return CINT_REFUSED;
    if (!cint_rt_busy_take(ctx)) return CINT_BUSY;
    g = (gpu_state *)*cint_rt_device(ctx);
    if (g != NULL) *out = g->stats;
    else memset(out, 0, sizeof *out);
    cint_rt_busy_give(ctx);
    return CINT_OK;
}

cint_status cint_ctx_device_stream(cint_ctx *ctx, uint32_t device, cint_sync *out)
{
    gpu_state *g;
    if (ctx == NULL || out == NULL) return CINT_REFUSED;
    if (!cint_rt_busy_take(ctx)) return CINT_BUSY;
    if (device != 1u || ctx->device_record == NULL) {
        cint_rt_busy_give(ctx);
        return CINT_REFUSED;
    }
    g = state_of(ctx);
    cint_rt_busy_give(ctx);
    if (g == NULL) return CINT_RESOURCE;
    memset(out, 0, sizeof *out);
    out->kind = CINT_MEM_CUDA;
    out->u.cuda.stream = (void *)cint_cuda_stream(g->cuda);
    return CINT_OK;
}

/* B-16b: before the host re-executes an item, each device view argument is read back into a
 * host copy, and the caller's descriptor of it is pointed there; the copies live until the
 * context's next dispatch. */
static bool read_back(cint_ctx *ctx, const gpu_run *r)
{
    gpu_state *g = r->g;
    uint32_t j;
    g->shadow_entry = ctx->entries;
    for (j = 0u; j < r->nargs; j++) {
        if (r->dev[j]) {
            cint_vdesc *v = (cint_vdesc *)(uintptr_t)r->args[j].view; /* the caller's own, not const */
            const buffer_slot *s = device_slot(ctx, v);
            cint_cuda_publication row = {ctx->dispatches - 1, 0u, (int64_t)view_count(v), 0u, 0u};
            if (s != NULL) {
                row.buffer = s->id;
                row.tag = s->type.code;
            } else {
                for (uint32_t i = 0u; i < g->nstages; i++) {
                    const gpu_stage *stage = &g->stages[i];
                    if ((uintptr_t)v->base - stage->device < stage->bytes) {
                        row.buffer = stage->row.buffer;
                        row.tag = stage->row.tag;
                        break;
                    }
                }
            }
            void *p = shadow(g, &r->args[j], v);
            if (p == NULL) return false;
            g->readbacks[g->nshadows] = row;
            g->shadows[g->nshadows++] = p;
        }
    }
    return true;
}

static bool device_fold(const cint_cuda_red *red, uint32_t i)
{
    return red != NULL && (red[i].op == 1u || red[i].op == 6u || red[i].op == 7u);
}

/* One allocation per placement. Keep all 64-bit arrays before 32-bit
 * marks, even for odd lengths and interleaved indexed and scalar folds. */
static bool plan_scratch(gpu_run *r, int64_t n, bool fuel, int64_t cost, int64_t allow,
                         const cint_cuda_red *red, uint32_t count, uint64_t *addr)
{
    gpu_state *g = r->g;
    const bool covered = cost == 0 || (cost > 0 && n <= allow / cost);
    const size_t charges = fuel && !covered ? 8u : 0u;
    size_t host = charges, device = 0u, at, dv = 0u, tail;
    uint32_t i;
    for (i = 0u; i < count; i++) {
        if (device_fold(red, i)) device += red[i].bins != NULL ? 16u : 12u;
        else host += 12u;
    }
    if (host + device != 0u && (uint64_t)n > SIZE_MAX / (host + device)) return false;
    if (host != 0u) {
        size_t bytes = (size_t)n * host;
        if (cint_cuda_host_alloc(g->cuda, bytes, &r->scratch, &r->scratch_device) != CINT_OK) return false;
        memset(r->scratch, 0, bytes);
        g->stats.ordered_bytes += (host - charges) * (size_t)n;
        g->stats.charge_bytes += charges * (size_t)n;
    }
    if (device != 0u) {
        size_t bytes = (size_t)n * device;
        if (cint_cuda_alloc(g->cuda, bytes, &r->device) != CINT_OK ||
            cint_cuda_zero(g->cuda, r->device, bytes) != CINT_OK) return false;
        r->device_bytes = bytes;
    }
    if (fuel && covered) {
        r->cost = cost;
        g->stats.elided++;
    }
    if (charges != 0u) r->charges = (int64_t *)r->scratch;
    addr[0] = charges != 0u ? r->scratch_device : 0u;
    addr[1] = (uint64_t)allow;
    at = charges * (size_t)n;
    tail = device * (size_t)n;
    for (i = 0u; i < count; i++) {
        if (device_fold(red, i)) {
            addr[2u + 2u * i] = r->device + dv;
            dv += 8u * (size_t)n;
            if (red[i].bins != NULL) {
                addr[3u + 2u * i] = r->device + dv;
                dv += 8u * (size_t)n;
            } else {
                tail -= 4u * (size_t)n;
                addr[3u + 2u * i] = r->device + tail;
            }
        } else {
            r->contrib[i] = (const int64_t *)(void *)((char *)r->scratch + at);
            addr[2u + 2u * i] = r->scratch_device + at;
            at += 8u * (size_t)n;
        }
    }
    for (i = 0u; i < count; i++) {
        if (device_fold(red, i)) continue;
        r->mark[i] = (const uint32_t *)(void *)((char *)r->scratch + at);
        addr[3u + 2u * i] = r->scratch_device + at;
        at += 4u * (size_t)n;
    }
    return true;
}

static bool fold_results(cint_ctx *ctx, gpu_run *r, int64_t n, unsigned block, cint_cuda_red *red,
                         uint32_t count, const uint64_t *addr)
{
    gpu_state *g = r->g;
    uint32_t i;
    for (i = 0u; i < count; i++) {
        if (device_fold(red, i)) {
            cint_cuda_red *rd = &red[i];
            bool indexed = rd->bins != NULL;
            int64_t nbins = indexed ? rd->bins->shape[0] : 1;
            cint_kbin *out = indexed ? (cint_kbin *)rd->bins->base : &rd->result;
            uint64_t stage = 0u, scratch = 0u, transfer = 0u;
            if (nbins == 0) continue;
            if (indexed && cint_cuda_placed(ctx, rd->stage))
                stage = storage_address(g, (uint64_t)(uintptr_t)rd->stage->base);
            if (!gpu_fold(g, addr[2u + 2u * i], addr[3u + 2u * i], n, block, rd->op,
                          cint_rt_tag_signed(rd->elem), indexed, nbins, out, stage, rd->size,
                          &scratch, &transfer)) return false;
            g->stats.device_folds++;
            g->stats.aggregate_bytes += transfer;
            if (r->device_bytes + scratch > g->stats.device_scratch_peak)
                g->stats.device_scratch_peak = r->device_bytes + scratch;
        }
    }
    return true;
}

bool cint_cuda_dispatch(cint_ctx *ctx, cint_site site, const char *const *ptx, const char *entry, int64_t n,
                        bool fuel, int64_t reductions, const cint_cuda_arg *args, uint32_t nargs,
                        cint_cuda_run *run)
{
    return cint_cuda_dispatch_gt(ctx, site, ptx, entry, n, fuel, -1, reductions, NULL, args, nargs, run);
}

bool cint_cuda_dispatch_gt(cint_ctx *ctx, cint_site site, const char *const *ptx, const char *entry, int64_t n,
                           bool fuel, int64_t cost, int64_t reductions, cint_cuda_red *red,
                           const cint_cuda_arg *args, uint32_t nargs, cint_cuda_run *run)
{
    return cint_cuda_dispatch_plan(ctx, site, NULL, NULL, 0u, ptx, entry, n, fuel, cost,
                                   reductions, red, args, nargs, run);
}

bool cint_cuda_dispatch_plan(cint_ctx *ctx, cint_site site, const char *const *mma,
                             const cint_cuda_projection *plan, uint32_t count,
                             const char *const *ptx, const char *entry, int64_t n,
                             bool fuel, int64_t cost, int64_t reductions, cint_cuda_red *red,
                             const cint_cuda_arg *args, uint32_t nargs, cint_cuda_run *run)
{
    const cint_rt_head *h = cint_rt_head_of(ctx);
    const uint32_t extra = (fuel ? 2u : 0u) + 2u * (uint32_t)reductions;
    void *params[CINT_CUDA_MAX_PARAMS];
    cint_vdesc views[CINT_CUDA_MAX_PARAMS];
    uint64_t scalars[CINT_CUDA_MAX_PARAMS];
    uint64_t addr[2u + 2u * MAX_REDUCTIONS];
    const cint_cuda_kernel *k = NULL;
    cint_cuda_launch_info info;
    gpu_run *r = NULL;
    gpu_state *g = NULL;
    int64_t allow, i, kb, kf, prefix = 0;
    const char *reason = "generic";
    uint32_t p = 0u, j;
    if (cint_rt_faulted(ctx)) return false;
    memset(run, 0, sizeof *run);
    if (nargs > CINT_CUDA_MAX_PARAMS || (nargs != 0u && args == NULL)) return resource(ctx, site);
    for (j = 0u; j < nargs; j++)
        if (args[j].view != NULL && args[j].elem == 0u && args[j].value != 4u && args[j].value != 5u &&
            args[j].value != 10u)
            return resource(ctx, site);
    if (n < 0 || reductions < 0 || reductions > (int64_t)MAX_REDUCTIONS ||
        extra > CINT_CUDA_MAX_PARAMS || nargs > CINT_CUDA_MAX_PARAMS - extra ||
        (g = state_of(ctx)) == NULL ||
        (r = (gpu_run *)calloc(1u, sizeof *r)) == NULL) {
        return resource(ctx, site);
    }
    shadows_free(g);
    for (j = 0u; j < nargs; j++) r->dev[j] = args[j].view != NULL && cint_cuda_placed(ctx, args[j].view);
    r->g = g;
    r->args = args;
    r->nargs = nargs;
    run->n = n;
    run->limit = n;
    run->reductions = reductions;
    run->state = r;
    if (n == 0) return true;
    allow = h->fuel_limit >= 0 ? h->fuel_limit - h->fuel_used : INT64_MAX - h->fuel_used;
    if (plan && count && mma && reductions == 0 && cint_cuda_target(ctx) >= 80u) {
#ifdef CINT_CUDA_TESTING
        reason = "stand-in";
#else
        reason = projection_check(plan, count, r, n, allow, &cost);
#endif
    }
    if (reason && (k = entry_of(g, ptx, entry)) == NULL) return run_failed(ctx, site, run);
    if (!plan_scratch(r, n, fuel, cost, allow, red, (uint32_t)reductions, addr) ||
        !map_views(r, args, r->dev, nargs)) return run_failed(ctx, site, run);
    if (fuel) {
        params[p++] = &addr[0];
        params[p++] = &addr[1];
    }
    for (j = 0u; j < (uint32_t)reductions; j++) {
        params[p++] = &addr[2u + 2u * j];
        params[p++] = &addr[3u + 2u * j];
    }
    for (j = 0u; j < nargs; j++) {
        if (args[j].view != NULL) {
            uintptr_t lo = 0u, hi = 0u;
            views[j] = *args[j].view;
            if (r->dev[j]) {
                views[j].base = (void *)(uintptr_t)storage_address(g, (uint64_t)(uintptr_t)views[j].base);
            } else {
                /* Only the selected pages are mapped. The original base may
                 * precede this mapping and even lie in another range. */
                uintptr_t base = (uintptr_t)views[j].base;
                views[j].base = view_bytes(&args[j], &lo, &hi)
                                    ? (void *)(uintptr_t)(device_of(r, lo) - (lo - base)) : NULL;
            }
            params[p++] = &views[j];
        } else {
            scalars[j] = args[j].value;
            params[p++] = &scalars[j];
        }
    }
    if (!reason) {
        if (!project_rows(mma, entry, plan, count, r, views, n, &info))
            return run_failed(ctx, site, run);
    } else if (cint_cuda_launch(g->cuda, k, n, CINT_CUDA_BLOCK, params, p, &info) != CINT_OK) {
        return run_failed(ctx, site, run);
    }
    g->stats.dispatches++;
    g->stats.control_bytes += info.fault_reads * 8u;
    /* k_b, then k_f by the exact prefix of C(i) over the items below it (B-16c). */
    kb = info.fault < (uint64_t)n ? (int64_t)info.fault : n;
    kf = kb;
    if (r->charges != NULL) {
        for (i = 0; i < kb; i++) {
            if (r->charges[i] > allow - prefix) {
                kf = i;
                break;
            }
            prefix += r->charges[i];
        }
    }
    if (kf == n && !fold_results(ctx, r, n, info.block, red, (uint32_t)reductions, addr))
        return run_failed(ctx, site, run);
    if (reason) {
        int64_t inner = -1;
        if (plan && count == 1u && plan->left < nargs && args[plan->left].view)
            inner = args[plan->left].view->shape[1];
        trace_launch(ptx, entry, entry, reason, n, 0u, 0u, inner, 0u, 0u, r, &info);
    }
    run->limit = kf;
    run->contrib = r->contrib;
    run->mark = r->mark;
    return true;
}

bool cint_cuda_dispatch_end(cint_ctx *ctx, cint_site site, cint_cuda_run *run, int64_t limit)
{
    gpu_run *r = (gpu_run *)run->state;
    uint64_t sum = 0u;
    int64_t i;
    bool ok;
    if (r == NULL) return !cint_rt_faulted(ctx);
    if (r->charges != NULL) {
        for (i = 0; i < limit && i < run->limit; i++) sum += (uint64_t)r->charges[i];
    } else if (limit > 0) {
        sum = (uint64_t)(limit < run->limit ? limit : run->limit) * (uint64_t)r->cost;
    }
    ok = sum == 0u || cint_fuel_charge(ctx, site, sum);
    if (ok && limit < run->n && !read_back(ctx, r)) ok = resource(ctx, site); /* F-11 */
    memset(run, 0, sizeof *run);
    if (!run_release(r)) return resource(ctx, site);
    return ok;
}

bool cint_cuda_dispatch_diverged(cint_ctx *ctx, cint_site site)
{
    return boundary(ctx, site, "host.divergence");
}
