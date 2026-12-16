/* cint_par.c: thread-parallel dispatch of kernels on cpu-c17 (OQ-504 A; SIMD-5; rt/cint_par.h).
 *
 * rt/cint_rt.c includes this file, so the code is part of the cint_rt library, counted in its own
 * SPEC-09 4.2 row. A context with 2 or more threads makes its pool at the first dispatch that can
 * use it: one worker context per thread (the calling thread uses worker context 0) and the other
 * threads, which wait between dispatches and end at cint_ctx_destroy. Worker contexts never
 * allocate after creation, so a host allocator is called from the creating thread only.
 *
 * A worker context differs from its caller in what the kernel may observe of it: none of it. A
 * kernel body makes no call, reads no module state and holds its private arrays in C locals
 * (cintc C9102, C5025), so it touches its context through the head (fuel, the fault flag) and
 * the fault record only. Each chunk starts from a clean head: no fault, the caller's depth and
 * depth limit, and a fuel allowance of the dispatch charge N plus what the caller's entry has
 * left, so a chunk that would pass the allowance faults in the worker too. A chunk that faults
 * for any reason only marks where the calling thread resumes; a fault the caller would not see
 * costs time, never bytes. */

/* A worker context's chunk and the staging views it substitutes (cint_rt_dispatch_stage). */
typedef struct par_slot {
    struct cint_par *pool;
    int64_t lo, hi;
    uint32_t stage;
} par_slot;

#if !defined(CINT_RT_NO_THREADS)
#if defined(_WIN32)
typedef HANDLE par_thread;
typedef CRITICAL_SECTION par_mutex;
typedef CONDITION_VARIABLE par_cond;
#define PAR_LOCK(m) EnterCriticalSection(m)
#define PAR_UNLOCK(m) LeaveCriticalSection(m)
#define PAR_WAIT(c, m) ((void)SleepConditionVariableCS((c), (m), INFINITE))
#define PAR_WAKE(c) WakeAllConditionVariable(c)
#else
#include <pthread.h>
typedef pthread_t par_thread;
typedef pthread_mutex_t par_mutex;
typedef pthread_cond_t par_cond;
#define PAR_LOCK(m) ((void)pthread_mutex_lock(m))
#define PAR_UNLOCK(m) ((void)pthread_mutex_unlock(m))
#define PAR_WAIT(c, m) ((void)pthread_cond_wait((c), (m)))
#define PAR_WAKE(c) ((void)pthread_cond_broadcast(c))
#endif

#define PAR_CHUNKS_PER_THREAD 8u
#define PAR_MIN_CHUNK 64

typedef struct par_chunk {
    int64_t lo, hi;   /* the work-items [lo, hi) */
    int64_t charges;  /* in-body fuel charges of a clean chunk */
    uint32_t clean;   /* 1 once a worker ran every item of it with no fault */
} par_chunk;

typedef struct par_arg {
    struct cint_par *pool;
    uint32_t index;
} par_arg;

struct cint_par {
    uint32_t threads;  /* worker contexts; threads - 1 threads were started */
    cint_ctx *wctx[CINT_PAR_MAX_THREADS];
    par_slot slot[CINT_PAR_MAX_THREADS];
    par_arg arg[CINT_PAR_MAX_THREADS];
    par_thread thread[CINT_PAR_MAX_THREADS];
    par_mutex mutex;
    par_cond go, done;
    uint64_t generation;
    uint32_t quit, running;
    /* The dispatch in progress. */
    const cint_ctx *caller;
    cint_par_fn fn;
    void *const *params;
    cint_vdesc *const *stages;
    uint32_t nstages, nchunks, next, first_bad;
    int64_t n, room;
    par_chunk chunk[CINT_PAR_MAX_THREADS * PAR_CHUNKS_PER_THREAD];
};

/* Runs chunk c on worker context k. */
static void par_run_chunk(struct cint_par *pool, uint32_t k, uint32_t c)
{
    cint_ctx *w = pool->wctx[k];
    par_chunk *ch = &pool->chunk[c];
    const cint_ctx *caller = pool->caller;
    bool ok;
    w->head.faulted = 0u;
    w->head.in_entry = 1u;
    w->head.fuel_used = 0;
    w->head.fuel_limit = pool->room > INT64_MAX - pool->n ? INT64_MAX : pool->n + pool->room;
    w->head.depth_limit = caller->head.depth_limit;
    w->head.depth = caller->head.depth;
    w->head.stack_count = 0u;
    memset(&w->fault, 0, sizeof w->fault);
    w->desc_count = 0u;
    w->refusal = CINT_REFUSAL_NONE;
    pool->slot[k].lo = ch->lo;
    pool->slot[k].hi = ch->hi;
    pool->slot[k].stage = 0u;
    ok = pool->fn(w, pool->params) && w->head.faulted == 0u;
    ch->charges = ok ? w->head.fuel_used - pool->n : 0;
    ch->clean = ok ? 1u : 0u;
    if (!ok) {
        PAR_LOCK(&pool->mutex);
        if (c < pool->first_bad) pool->first_bad = c;
        PAR_UNLOCK(&pool->mutex);
    }
}

/* Takes chunks in ascending order until none is left below the lowest faulted one. */
static void par_drain(struct cint_par *pool, uint32_t k)
{
    for (;;) {
        uint32_t c;
        bool run;
        PAR_LOCK(&pool->mutex);
        c = pool->next;
        run = c < pool->nchunks && c < pool->first_bad;
        if (run) pool->next = c + 1u;
        PAR_UNLOCK(&pool->mutex);
        if (!run) return;
        par_run_chunk(pool, k, c);
    }
}

#if defined(_WIN32)
static DWORD WINAPI par_main(LPVOID p)
#else
static void *par_main(void *p)
#endif
{
    par_arg *a = (par_arg *)p;
    struct cint_par *pool = a->pool;
    uint64_t seen = 0u;
    for (;;) {
        PAR_LOCK(&pool->mutex);
        while (pool->quit == 0u && pool->generation == seen) PAR_WAIT(&pool->go, &pool->mutex);
        if (pool->quit != 0u) {
            PAR_UNLOCK(&pool->mutex);
            break;
        }
        seen = pool->generation;
        PAR_UNLOCK(&pool->mutex);
        par_drain(pool, a->index);
        PAR_LOCK(&pool->mutex);
        if (--pool->running == 0u) PAR_WAKE(&pool->done);
        PAR_UNLOCK(&pool->mutex);
    }
#if defined(_WIN32)
    return 0u;
#else
    return NULL;
#endif
}

static void par_destroy(cint_ctx *ctx)
{
    struct cint_par *pool = ctx->par;
    uint32_t k;
    if (pool == NULL) return;
    PAR_LOCK(&pool->mutex);
    pool->quit = 1u;
    PAR_WAKE(&pool->go);
    PAR_UNLOCK(&pool->mutex);
    for (k = 1u; k < pool->threads; k++) {
#if defined(_WIN32)
        (void)WaitForSingleObject(pool->thread[k], INFINITE);
        (void)CloseHandle(pool->thread[k]);
#else
        (void)pthread_join(pool->thread[k], NULL);
#endif
    }
    for (k = 0u; k < CINT_PAR_MAX_THREADS; k++) {
        if (pool->wctx[k] != NULL) cint_ctx_destroy(pool->wctx[k]);
    }
#if defined(_WIN32)
    DeleteCriticalSection(&pool->mutex);
#else
    (void)pthread_mutex_destroy(&pool->mutex);
    (void)pthread_cond_destroy(&pool->go);
    (void)pthread_cond_destroy(&pool->done);
#endif
    ctx->allocator.release(ctx->allocator.user, pool, sizeof *pool, _Alignof(struct cint_par));
    ctx->par = NULL;
}

/* The pool of ctx, made at its first use; NULL when it cannot stand with 2 threads. A thread
 * that cannot be started leaves the pool smaller (the count is never observable). */
static struct cint_par *par_pool(cint_ctx *ctx)
{
    struct cint_par *pool = ctx->par;
    cint_allocator a = ctx->allocator;
    cint_ctx_config cfg;
    uint32_t k, made;
    if (pool != NULL || ctx->par_failed != 0u) return pool;
    ctx->par_failed = 1u;  /* until the pool stands */
    pool = (struct cint_par *)a.alloc(a.user, sizeof *pool, _Alignof(struct cint_par));
    if (pool == NULL) return NULL;
    memset(pool, 0, sizeof *pool);
#if defined(_WIN32)
    InitializeCriticalSection(&pool->mutex);
    InitializeConditionVariable(&pool->go);
    InitializeConditionVariable(&pool->done);
#else
    if (pthread_mutex_init(&pool->mutex, NULL) != 0) {
        a.release(a.user, pool, sizeof *pool, _Alignof(struct cint_par));
        return NULL;
    }
    if (pthread_cond_init(&pool->go, NULL) != 0 || pthread_cond_init(&pool->done, NULL) != 0) {
        (void)pthread_mutex_destroy(&pool->mutex);
        a.release(a.user, pool, sizeof *pool, _Alignof(struct cint_par));
        return NULL;
    }
#endif
    ctx->par = pool;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = ctx->program;
    cfg.allocator = ctx->allocator;
    cfg.depth_limit = ctx->config_depth;
    cfg.frame_arena_bytes = ctx->frame_arena_bytes;
    cfg.module = ctx->module;
    for (k = 0u; k < ctx->threads; k++) {
        if (cint_ctx_create(&cfg, &pool->wctx[k]) != CINT_OK) {
            pool->wctx[k] = NULL;
            break;
        }
        pool->slot[k].pool = pool;
        pool->wctx[k]->par_slot = &pool->slot[k];
        pool->arg[k].pool = pool;
        pool->arg[k].index = k;
    }
    made = k;
    pool->threads = made > 0u ? 1u : 0u;  /* worker context 0 runs on the calling thread */
    for (k = 1u; k < made; k++) {
#if defined(_WIN32)
        pool->thread[k] = CreateThread(NULL, 0u, par_main, &pool->arg[k], 0u, NULL);
        if (pool->thread[k] == NULL) break;
#else
        if (pthread_create(&pool->thread[k], NULL, par_main, &pool->arg[k]) != 0) break;
#endif
        pool->threads = k + 1u;
    }
    if (pool->threads < 2u) {
        par_destroy(ctx);
        return NULL;
    }
    ctx->par_failed = 0u;
    return pool;
}
#endif /* !CINT_RT_NO_THREADS */

/* CINT_THREADS: 0 when it is not set, 1 with the count in *threads, -1 when it is not a decimal
 * count from 1 to CINT_PAR_MAX_THREADS (cint_ctx_create then keeps 1 thread, and
 * cint_program_run_* refuse it as a usage error). */
static int par_env(uint32_t *threads)
{
    uint32_t n = 0u;
    size_t i = 0u;
#if defined(_WIN32)
    /* Not getenv: MSVC warns C4996 on it, and the runtime builds with /W4 /WX. */
    char t[8];
    DWORD got;
    SetLastError(ERROR_SUCCESS);
    got = GetEnvironmentVariableA("CINT_THREADS", t, (DWORD)sizeof t);
    if (got == 0u) return GetLastError() == ERROR_ENVVAR_NOT_FOUND ? 0 : -1;  /* set and empty: -1 */
    if (got >= sizeof t) return -1;
#else
    const char *t = getenv("CINT_THREADS");
    if (t == NULL) return 0;
#endif
    for (; t[i] >= '0' && t[i] <= '9' && n <= CINT_PAR_MAX_THREADS; i++) n = n * 10u + (uint32_t)(t[i] - '0');
    if (i == 0u || t[i] != '\0' || n < 1u || n > CINT_PAR_MAX_THREADS) return -1;
    *threads = n;
    return 1;
}

/* For cint_program_run_*: whether CINT_THREADS is set to something that is not a thread count,
 * which is then reported on stderr as a usage error. */
static bool par_env_usage(void)
{
    uint32_t n = 0u;
    if (par_env(&n) >= 0) return false;
    (void)fputs("usage: CINT_THREADS is a thread count from 1 to 64\n", stderr);
    (void)fflush(stderr);
    return true;
}

void cint_rt_par_threads(cint_ctx *ctx, uint32_t threads)
{
    ctx->threads = threads < 1u ? 1u : threads > CINT_PAR_MAX_THREADS ? CINT_PAR_MAX_THREADS : threads;
}

bool cint_rt_par_worker(const cint_ctx *ctx)
{
    return ctx->par_slot != NULL;
}

bool cint_rt_par_items(cint_ctx *ctx, cint_site site, cint_par_fn fn, void *const *params, cint_vdesc *const *stages,
                       uint32_t nstages, int64_t *item, int64_t *count)
{
#if !defined(CINT_RT_NO_THREADS)
    struct cint_par *pool;
    int64_t items, size, spent = 0, resume;
    uint32_t c, nchunks;
#endif
    (void)site;
    if (ctx->par_slot != NULL) {  /* a worker: its chunk */
        *item = ctx->par_slot->lo;
        *count = ctx->par_slot->hi;
        return true;
    }
#if defined(CINT_RT_NO_THREADS)
    (void)fn, (void)params, (void)stages, (void)nstages, (void)item, (void)count;
    return true;
#else
    items = *count - *item;
    if (ctx->threads < 2u || items < CINT_PAR_MIN_ITEMS || ctx->width != NULL || ctx->head.faulted != 0u) return true;
    pool = par_pool(ctx);
    if (pool == NULL) return true;
    nchunks = pool->threads * PAR_CHUNKS_PER_THREAD;
    if (items / (int64_t)nchunks < PAR_MIN_CHUNK) {
        int64_t fit = items / PAR_MIN_CHUNK;
        nchunks = fit < (int64_t)pool->threads ? pool->threads : (uint32_t)fit;
    }
    size = items / (int64_t)nchunks;
    for (c = 0u; c < nchunks; c++) {
        /* The first items % nchunks chunks take one item more. */
        int64_t extra = (int64_t)c < items % (int64_t)nchunks ? (int64_t)c : items % (int64_t)nchunks;
        pool->chunk[c].lo = *item + (int64_t)c * size + extra;
        pool->chunk[c].hi = pool->chunk[c].lo + size + ((int64_t)c < items % (int64_t)nchunks ? 1 : 0);
        pool->chunk[c].charges = 0;
        pool->chunk[c].clean = 0u;
    }
    pool->caller = ctx;
    pool->fn = fn;
    pool->params = params;
    pool->stages = stages;
    pool->nstages = nstages;
    pool->n = *count;
    pool->room = ctx->head.fuel_limit >= 0 ? ctx->head.fuel_limit - ctx->head.fuel_used : INT64_MAX - ctx->head.fuel_used;
    pool->nchunks = nchunks;
    pool->next = 0u;
    pool->first_bad = UINT32_MAX;
    PAR_LOCK(&pool->mutex);
    pool->running = pool->threads - 1u;
    pool->generation++;
    PAR_WAKE(&pool->go);
    PAR_UNLOCK(&pool->mutex);
    par_drain(pool, 0u);
    PAR_LOCK(&pool->mutex);
    while (pool->running != 0u) PAR_WAIT(&pool->done, &pool->mutex);
    PAR_UNLOCK(&pool->mutex);
    /* The walk: the first chunk that is not clean, or whose charges pass what is left. */
    resume = *count;
    for (c = 0u; c < nchunks; c++) {
        const par_chunk *ch = &pool->chunk[c];
        if (ch->clean == 0u || ch->charges > pool->room - spent) {
            resume = ch->lo;
            break;
        }
        spent += ch->charges;
    }
    ctx->head.fuel_used += spent;
    *item = resume;
    return true;
#endif
}

/* A worker's staging view: the caller's, in the order the kernel stages them. */
static bool par_stage(cint_ctx *ctx, cint_site site, cint_vdesc *stage)
{
#if !defined(CINT_RT_NO_THREADS)
    par_slot *s = ctx->par_slot;
    if (s->stage < s->pool->nstages) {
        *stage = *s->pool->stages[s->stage++];
        return true;
    }
#else
    (void)stage;
#endif
    return fault_refused(ctx, site);
}
