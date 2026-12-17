/* GT-5. Included by cint_cuda_dispatch.c after argument mapping helpers.
 * The compiler proves the expression and indices. Recheck the live shapes,
 * physical pitches, step-one rows and full fuel prefix before any work. */

static unsigned projection_group(const cint_cuda_arg *arg)
{
    return arg->elem == 1u ? 1u : (unsigned)arg->value;
}

#ifndef CINT_CUDA_TESTING
/* Group 10 is PT5x2: two PT5 planes of P slots per row, the hi plane
 * stride[3] = P slots after the lo plane (SPEC-05 TR-P52-3). */
static bool projection_shape(const cint_vdesc *v, int64_t rows, int64_t cols, unsigned group)
{
    const int64_t g = group == 10u ? 5 : (int64_t)group;
    const int64_t plane = ((cols + g - 1) / g) * g;
    const int64_t pitch = group == 10u ? 2 * plane : plane;
    return v != NULL && v->rank == 2 && v->origin == 0 &&
           v->shape[0] == rows && v->shape[1] == cols &&
           (cols == 0 || (v->stride[1] == 1 && v->stride[0] == pitch &&
                          (group != 10u || v->stride[3] == plane)));
}

static const char *projection_check(const cint_cuda_projection *plan, uint32_t count,
                                    const gpu_run *r, int64_t n, int64_t allow, int64_t *cost)
{
    const cint_cuda_arg *args = r->args;
    cint_cuda_info info;
    const uint32_t block = CINT_CUDA_BLOCK == 0u ? CINT_CUDA_DEFAULT_BLOCK : CINT_CUDA_BLOCK;
    int64_t per = 0;
    if (block != 32u && block != 256u) return "block";
    if (cint_cuda_info_get(r->g->cuda, &info) != CINT_OK || info.driver_version < 11000)
        return "driver";
    for (uint32_t i = 0; i < count; i++) {
        const cint_cuda_projection *d = &plan[i];
        if (d->rows >= r->nargs || d->cols >= r->nargs || d->left >= r->nargs ||
            d->right >= r->nargs || d->out >= r->nargs) return "arguments";
        const cint_cuda_arg *a = &args[d->left], *x = &args[d->right], *y = &args[d->out];
        const unsigned group = projection_group(a);
        if (a->view == NULL || (group != 1u && group != 4u && group != 5u && group != 10u) || x->elem != 1u ||
            (y->elem != 4u && y->elem != 8u)) return "operands";
        const uint64_t rows = args[d->rows].value, cols = args[d->cols].value;
        const int64_t k = a->view->shape[1];
        if (rows > INT32_MAX || cols > INT32_MAX || k < 0 || k > INT32_MAX ||
            rows * cols != (uint64_t)n || n > INT32_MAX) return "extent";
        if (!projection_shape(a->view, (int64_t)rows, k, group) ||
            !projection_shape(x->view, (int64_t)cols, k, 1u) ||
            !projection_shape(y->view, (int64_t)rows, (int64_t)cols, 1u)) return "layout";
        const uint64_t tiles = ((rows + 15u) / 16u) * ((cols + 7u) / 8u);
        if ((tiles + block / 32u - 1u) / (block / 32u) > (uint64_t)info.max_grid_blocks)
            return "grid";
        if (group == 1u) per += (k + 63) / 64;
    }
    /* On a short allowance the scalar tier measures each item at the
     * actual source positions. A failed charge cannot reach an MMA. */
    if (per > allow / n) return "fuel";
    *cost = per;
    return NULL;
}

#endif

/* One grid per source store, with disjoint staging. No mapped input is
 * writable. Combine minima across grids before choosing a replay item. */
static bool project_rows(const char *const *mma, const char *entry, const cint_cuda_projection *plan,
                         uint32_t count, gpu_run *r, const cint_vdesc *views, int64_t n,
                         cint_cuda_launch_info *result)
{
    const uint32_t block = CINT_CUDA_BLOCK == 0u ? CINT_CUDA_DEFAULT_BLOCK : CINT_CUDA_BLOCK;
    const uint32_t warps = block / 32u;
#if defined(CINT_CUDA_DIAGNOSTIC_ORDER)
    uint32_t order = CINT_CUDA_DIAGNOSTIC_ORDER;
#else
    uint32_t order = 0u;
#endif
    memset(result, 0, sizeof *result);
    result->fault = UINT64_MAX;
    result->block = block;
    for (uint32_t i = 0; i < count; i++) {
        const cint_cuda_projection *d = &plan[i];
        const cint_vdesc *av = &views[d->left], *xv = &views[d->right], *yv = &views[d->out];
        uint32_t m = (uint32_t)av->shape[0], cols = (uint32_t)xv->shape[0], k = (uint32_t)av->shape[1];
        uint32_t group = projection_group(&r->args[d->left]), width = (uint32_t)r->args[d->out].elem;
        uint64_t a = (uintptr_t)av->base, x = (uintptr_t)xv->base, y = (uintptr_t)yv->base;
        uint64_t base = 0u, end = (uint64_t)n;
        void *args[] = {&base, &end, NULL, &a, &x, &y, &m, &cols, &k, &group, &width, &order};
        /* Absolute product bounds allow every I32 partial, including the
         * last: 128 * 128, 128 or, for PT5x2, 4 * 128 per term. These entries
         * use 16-byte transfers and U32 element indices. */
        const uint32_t cap = group == 1u ? 131040u : group == 10u ? 4194272u : 16777184u;
        bool fast = width == 4u && order == 0u && block == 256u &&
                    ((a | x | y) & 15u) == 0u && (m | cols) % 128u == 0u &&
                    k > 0u && k % 64u == 0u && k <= cap &&
                    (uint64_t)m * k <= INT32_MAX && (uint64_t)cols * k <= INT32_MAX;
        uint32_t tiles = ((m + 15u) / 16u) * ((cols + 7u) / 8u);
        uint32_t grid = fast ? (m / 128u) * (cols / 128u) : (tiles + warps - 1u) / warps;
        const char *name = !fast ? "cint_mma_tile" : group == 1u ? "cint_mma_fast_i8" :
                           group == 4u ? "cint_mma_fast_pt4" : group == 5u ? "cint_mma_fast_pt5" :
                           "cint_mma_fast_pt5x2";
        const cint_cuda_kernel *kernel = entry_of(r->g, mma, name);
        cint_cuda_launch_info info;
        if (!kernel || cint_cuda_launch_mma(r->g->cuda, kernel, grid, block, args, &info) != CINT_OK)
            return false;
        if (info.fault < result->fault) result->fault = info.fault;
        result->fault_reads += info.fault_reads;
        result->launches += info.launches;
        trace_launch(mma, entry, name, fast ? "aligned" : "projection", n, m, cols, k, group, width, r, &info);
    }
    return true;
}
