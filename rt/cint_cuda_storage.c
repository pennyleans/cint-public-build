/* Included by cint_cuda_dispatch.c. Both allocations stay live for the buffer's
 * lifetime. The original address names the published view, the second names
 * staging. Only the final translation to driver addresses changes on Swap.
 * Thus even an interior base bound once outside a .ci loop sees every update. */
static uint64_t storage_address(gpu_state *g, uint64_t p)
{
    for (gpu_storage *b = g->storage; b != NULL; b = b->next) {
        if (!b->flipped) continue;
        if (p - b->base < b->bytes) return b->sibling + (p - b->base);
        if (p - b->sibling < b->bytes) return b->base + (p - b->sibling);
    }
    return p;
}

static size_t padded(size_t bytes)
{
    return bytes == 0u ? 8u : (bytes + 7u) & ~(size_t)7u;
}

/* Packed outputs come from rank-two locals or rank-three banks, including
 * slices through private parameters. Each item writes one row in a separate
 * zero-filled stage. Prove the destination also selects exclusive bytes
 * before the dispatch charge. A view's length alone cannot identify padding.
 * A bank is proved one matrix at a time (SPEC-05 TR-GT2-8). */
static bool packed_rows(const cint_ctx *ctx, const cint_vdesc *v, unsigned group)
{
    if (v != NULL && v->rank == 3) {
        cint_vdesc m = *v;
        m.rank = 2;
        m.shape[0] = v->shape[1];
        m.shape[1] = v->shape[2];
        m.stride[0] = v->stride[1];
        m.stride[1] = v->stride[2];
        for (int64_t a = 0; a < v->shape[0]; a++) {
            m.origin = v->origin + a * v->stride[0];
            if (!packed_rows(ctx, &m, group)) return false;
        }
        return v->shape[0] >= 0;
    }
    if ((group != 4u && group != 5u) || v == NULL || v->rank != 2 || v->stride[1] != 1 ||
        v->origin % group != 0 || v->stride[0] % group != 0 || v->shape[0] < 0 || v->shape[1] < 0)
        return false;
    if (v->shape[0] == 0 || v->shape[1] == 0) return true;
    if (v->origin < 0) return false;
    for (const scratch_block *b = ctx->scratch; b != NULL; b = b->prev) {
        if (b + 1 != v->base || b->packed_cols == 0) continue;
        int64_t pitch = cint_pt_bytes(b->packed_cols, group) * group;
        int64_t col = v->origin % pitch;
        if (v->shape[1] > b->packed_cols - col ||
            (v->shape[1] % group != 0 && v->shape[1] != b->packed_cols - col)) return false;
        int64_t row = v->origin / pitch, rows = b->elements / b->packed_cols;
        if (row >= rows) return false;
        if (v->shape[0] == 1) return true;
        if (v->stride[0] == 0 || v->stride[0] % pitch != 0) return false;
        int64_t step = v->stride[0] / pitch;
        return v->shape[0] - 1 <= (step < 0 ? row / -step : (rows - 1 - row) / step);
    }
    return false;
}

bool cint_cuda_packed_out(cint_ctx *ctx, cint_site site, const cint_vdesc *v, unsigned group)
{
    if (cint_rt_faulted(ctx)) return false;
    if (packed_rows(ctx, v, group)) return true;
    cint_fault_record *rec = cint_rt_record_begin(ctx, site, (uint16_t)CINT_E_UNSUPPORTED);
    if (rec != NULL) cint_rt_record_op(rec, group == 4u ? "store.pt4.cuda" : "store.pt5.cuda");
    return false;
}

bool cint_cuda_storage_create(cint_ctx *ctx, size_t bytes, void **base)
{
    gpu_state *g = state_of(ctx);
    gpu_storage *b;
    if (g == NULL || bytes > SIZE_MAX - 7u) return false;
    b = (gpu_storage *)calloc(1u, sizeof *b);
    if (b == NULL) return false;
    b->bytes = padded(bytes);
    if (cint_cuda_alloc(g->cuda, b->bytes, &b->base) != CINT_OK ||
        cint_cuda_zero(g->cuda, b->base, b->bytes) != CINT_OK || cint_cuda_sync(g->cuda) != CINT_OK) {
        if (b->base != 0u) (void)cint_cuda_free(g->cuda, b->base);
        free(b);
        return false;
    }
    b->next = g->storage;
    g->storage = b;
    *base = (void *)(uintptr_t)b->base;
    return true;
}

void cint_cuda_storage_release(cint_ctx *ctx, void *base)
{
    gpu_state *g = (gpu_state *)*cint_rt_device(ctx);
    gpu_storage **link = &g->storage;
    while (*link != NULL && (*link)->base != (uintptr_t)base) link = &(*link)->next;
    if (*link != NULL) {
        gpu_storage *b = *link;
        stages_free(g);
        *link = b->next;
        storage_free(g, b);
    }
}

static cint_status transfer(cint_ctx *ctx, cint_buffer_id id, uint64_t generation,
                            const void *src, void *dst, size_t bytes)
{
    cint_status st = cint_rt_host_take(ctx, src == NULL && dst == NULL && bytes != 0u);
    if (st != CINT_OK) return st;
    st = CINT_REFUSED;
    for (uint32_t i = 0u; i < ctx->buffer_used; i++) {
        const buffer_slot *s = &ctx->buffers[i];
        if (s->id != id || !s->live || s->generation != generation || s->storage != CINT_CUDA_STORAGE ||
            (uint64_t)s->bytes != bytes) continue;
        gpu_state *g = (gpu_state *)*cint_rt_device(ctx);
        uint64_t p = storage_address(g, (uintptr_t)s->base);
        if (bytes == 0u) st = CINT_OK;
        else if (src != NULL) {
            st = cint_cuda_copy_to_device(g->cuda, p, src, bytes);
            if (st == CINT_OK) {
                g->stats.program_h2d += bytes;
                st = cint_cuda_sync(g->cuda);
            }
        } else {
            st = cint_cuda_copy_to_host(g->cuda, dst, p, bytes);
            if (st == CINT_OK) g->stats.program_d2h += bytes;
        }
        break;
    }
    cint_rt_busy_give(ctx);
    return st;
}

cint_status cint_cuda_buffer_write(cint_ctx *ctx, cint_buffer_id id, uint64_t generation,
                                   const void *src, size_t bytes)
{
    return transfer(ctx, id, generation, src, NULL, bytes);
}

cint_status cint_cuda_buffer_read(cint_ctx *ctx, cint_buffer_id id, uint64_t generation,
                                  void *dst, size_t bytes)
{
    return transfer(ctx, id, generation, NULL, dst, bytes);
}

static cint_status copy_report(cint_ctx *ctx, cint_cuda_publication *rows, size_t capacity,
                               size_t *count, bool readback)
{
    cint_status st = cint_rt_host_take(ctx, count == NULL || (rows == NULL && capacity != 0u));
    if (st != CINT_OK) return st;
    gpu_state *g = (gpu_state *)*cint_rt_device(ctx);
    size_t n = 0u;
    if (g != NULL && (readback ? g->shadow_entry : g->stage_entry) == ctx->entries)
        n = readback ? g->nshadows : g->nrows;
    if (rows != NULL && capacity < n) st = CINT_REFUSED;
    else {
        *count = n;
        if (rows != NULL && n != 0u) memcpy(rows, readback ? g->readbacks : g->rows, n * sizeof *rows);
    }
    cint_rt_busy_give(ctx);
    return st;
}

cint_status cint_cuda_publications(cint_ctx *ctx, cint_cuda_publication *rows, size_t capacity, size_t *count)
{
    return copy_report(ctx, rows, capacity, count, false);
}

cint_status cint_cuda_readbacks(cint_ctx *ctx, cint_cuda_publication *rows, size_t capacity, size_t *count)
{
    return copy_report(ctx, rows, capacity, count, true);
}

static const buffer_slot *device_slot(cint_ctx *ctx, const cint_vdesc *v)
{
    uintptr_t p = (uintptr_t)v->base;
    if (ctx->device_record == NULL || p == 0u) return NULL;
    /* A previous entry can still have a live registration of the same
     * allocation. Resolve only the current wrapper's whole, bound views. */
    for (uint32_t i = 0u; i < ctx->entry_count; i++) {
        const cint_bind *b = &ctx->entry_binds[i];
        if (b->ptr != v->base || b->rank != v->rank ||
            memcmp(b->view->shape, v->shape, b->rank * sizeof v->shape[0]) != 0 ||
            memcmp(b->view->stride, v->stride, b->rank * sizeof v->stride[0]) != 0) continue;
        for (uint32_t j = 0u; j < ctx->buffer_used; j++) {
            const buffer_slot *s = &ctx->buffers[j];
            if (s->live && s->device && s->id == b->view->buffer) return s;
        }
    }
    /* Outside a wrapper the low-level placement query still accepts an
     * interior address. It cannot override an active argument's identity. */
    for (uint32_t j = 0u; ctx->entry_count == 0u && j < ctx->buffer_used; j++) {
        const buffer_slot *s = &ctx->buffers[j];
        if (s->live && s->device && (p == (uintptr_t)s->base || p - (uintptr_t)s->base < (uintptr_t)s->bytes))
            return s;
    }
    return NULL;
}

bool cint_cuda_placed(cint_ctx *ctx, const cint_vdesc *v)
{
    const gpu_state *g = ctx->device_record != NULL ? (const gpu_state *)*cint_rt_device(ctx) : NULL;
    if (device_slot(ctx, v) != NULL) return true;
    for (uint32_t i = 0u; g != NULL && i < g->nstages; i++)
        if ((uintptr_t)v->base - g->stages[i].device < g->stages[i].bytes) return true;
    return false;
}

static gpu_storage *whole_output(gpu_state *g, const buffer_slot *s, const cint_vdesc *v,
                                 int64_t count, size_t size)
{
    if (s->storage != CINT_CUDA_STORAGE || s->leases || s->extent != count || size != (size_t)s->elem_bytes ||
        v->base != s->base || v->origin != 0 || count == 0) return NULL;
    int64_t stride = 1;
    for (int64_t d = v->rank - 1; d >= 0; d--) {
        if (v->stride[d] != stride) return NULL;
        stride *= v->shape[d];
    }
    for (gpu_storage *b = g->storage; b != NULL; b = b->next)
        if (b->base == (uintptr_t)s->base) return b;
    return NULL;
}

/* Reserve report space before executing. Publication cannot need a host allocation. */
static bool reserve_row(gpu_state *g)
{
    if (g->nrows + g->nstages < g->capacity) return true;
    if (g->capacity > SIZE_MAX / 2u / sizeof *g->rows) return false;
    size_t capacity = g->capacity == 0u ? 16u : 2u * g->capacity;
    cint_cuda_publication *rows = (cint_cuda_publication *)realloc(g->rows, capacity * sizeof *rows);
    if (rows == NULL) return false;
    g->capacity = capacity;
    g->rows = rows;
    return true;
}

bool cint_cuda_stage(cint_ctx *ctx, cint_site site, const cint_vdesc *arg, bool copy_in,
                     int64_t count, size_t size, void **out)
{
    gpu_state *g = state_of(ctx);
    const buffer_slot *s = device_slot(ctx, arg);
    if (g == NULL || s == NULL || count < 0 || size == 0u || (uint64_t)count > (SIZE_MAX - 7u) / size)
        return resource(ctx, site);
    if (g->stage_entry != ctx->entries || g->stage_dispatch != ctx->dispatches) {
        stages_free(g);
        if (g->stage_entry != ctx->entries) g->nrows = 0u;
        g->stage_entry = ctx->entries;
        g->stage_dispatch = ctx->dispatches;
    }
    if (g->nstages == CINT_CUDA_MAX_PARAMS || !reserve_row(g)) return resource(ctx, site);
    gpu_stage *stage = &g->stages[g->nstages];
    gpu_storage *pair = copy_in ? NULL : whole_output(g, s, arg, count, size);
    stage->bytes = padded((size_t)count * size);
    stage->pair = pair;
    stage->row = (cint_cuda_publication){ctx->dispatches - 1, s->id, count, s->type.code, pair != NULL};
    if (pair != NULL && pair->sibling != 0u) {
        stage->device = pair->sibling;
        g->stats.pool_reuses++;
    } else {
        if (cint_cuda_alloc(g->cuda, stage->bytes, &stage->device) != CINT_OK) return resource(ctx, site);
        if (pair != NULL) pair->sibling = stage->device;
        g->stats.stage_allocations++;
    }
    g->nstages++;
    if (cint_cuda_zero(g->cuda, storage_address(g, stage->device), stage->bytes) != CINT_OK)
        return resource(ctx, site);
    *out = (void *)(uintptr_t)stage->device;
    return true;
}

/* A malloc'd host copy of the bytes the device view reaches, read from the
 * device, and *h, v over it; NULL when malloc or the driver fails. An empty view gets a 1-byte
 * copy, which no element addresses. */
static void *shadow(gpu_state *g, const cint_cuda_arg *arg, cint_vdesc *h)
{
    const cint_vdesc *v = arg->view;
    uintptr_t lo = (uintptr_t)v->base, hi = lo;
    unsigned char *p;
    (void)view_bytes(arg, &lo, &hi);
    p = (unsigned char *)malloc(hi > lo ? (size_t)(hi - lo) : 1u);
    if (p != NULL && hi > lo && cint_cuda_copy_to_host(g->cuda, p, storage_address(g, lo), (size_t)(hi - lo)) != CINT_OK) {
        free(p);
        return NULL;
    }
    if (hi > lo) g->stats.fault_readback += hi - lo;
    *h = *v;
    h->base = (void *)((uintptr_t)p + (uintptr_t)v->base - lo);
    return p;
}

/* The elements of a view, at most INT64_MAX (its extents were admitted when it was bound). */
static uint64_t view_count(const cint_vdesc *v)
{
    uint64_t n = 1u;
    int64_t d;
    for (d = 0; d < v->rank && d < 4; d++) n *= v->shape[d] > 0 ? (uint64_t)v->shape[d] : 0u;
    return n;
}

/* The address of v's element at index tuple idx, modulo 2^64. */
static uint64_t elem_at(const cint_vdesc *v, const int64_t *idx, size_t size)
{
    uint64_t off = (uint64_t)v->origin;
    int64_t d;
    for (d = 0; d < v->rank && d < 4; d++) off += (uint64_t)idx[d] * (uint64_t)v->stride[d];
    return (uint64_t)(uintptr_t)v->base + off * (uint64_t)size;
}

/* Copies the elements of src to dst (of equal extents, dd and ds telling which are in device
 * memory) in row-major order, one driver copy per run of elements adjacent in both, then waits
 * for the stream: a copy between device views stays on the device (B-16d). */
static bool copy_runs(gpu_state *g, const cint_vdesc *dst, bool dd, const cint_vdesc *src, bool ds, size_t size)
{
    int64_t idx[4] = {0, 0, 0, 0}, d;
    uint64_t n = view_count(dst), to = 0u, from = 0u, len = 0u, k;
    cint_status st = CINT_OK;
    for (k = 0u; k <= n && st == CINT_OK; k++) {
        const uint64_t a = k < n ? elem_at(dst, idx, size) : 0u, b = k < n ? elem_at(src, idx, size) : 0u;
        if (len > 0u && (k == n || a != to + len || b != from + len)) {
            if (dd) to = storage_address(g, to);
            if (ds) from = storage_address(g, from);
            st = dd && ds ? cint_cuda_copy_on_device(g->cuda, to, from, (size_t)len)
                 : dd     ? cint_cuda_copy_to_device(g->cuda, to, (const void *)(uintptr_t)from, (size_t)len)
                          : cint_cuda_copy_to_host(g->cuda, (void *)(uintptr_t)to, from, (size_t)len);
            if (st == CINT_OK) {
                if (dd && ds) g->stats.program_d2d += len;
                else if (dd) g->stats.program_h2d += len;
                else g->stats.program_d2h += len;
            }
            len = 0u;
        }
        if (len == 0u) {
            to = a;
            from = b;
        }
        len += size;
        for (d = dst->rank - 1; d >= 0 && ++idx[d] == dst->shape[d]; d--) idx[d] = 0;
    }
    return st == CINT_OK && cint_cuda_sync(g->cuda) == CINT_OK;
}

/* Generated publication runs after the body and every epilogue check, under
 * the busy flag. The stream has drained. A program fault skips this path. */
bool cint_cuda_copy_view(cint_ctx *ctx, cint_site site, const cint_vdesc *dst, const cint_vdesc *src, size_t size)
{
    gpu_state *g = state_of(ctx);
    gpu_stage *pub = NULL;
    if (g == NULL) return resource(ctx, site);
    for (uint32_t i = 0u; i < g->nstages; i++)
        if (g->stages[i].row.buffer != 0u && g->stages[i].device == (uintptr_t)src->base) pub = &g->stages[i];
    if (pub != NULL && pub->pair != NULL) {
        pub->pair->flipped = !pub->pair->flipped;
        g->stats.swaps++;
    } else if (!copy_runs(g, dst, cint_cuda_placed(ctx, dst), src, cint_cuda_placed(ctx, src), size)) {
        return resource(ctx, site);
    }
    if (pub != NULL) {
        g->rows[g->nrows++] = pub->row;
        pub->row.buffer = 0u;
    }
    return true;
}

bool cint_cuda_bind_finish(cint_ctx *ctx, cint_site site, const cint_bind *b, uint32_t count, uint64_t marks)
{
    bool ok;
    if (ctx == NULL) return false;
    ctx->bind_marks = ctx->device_record != NULL ? marks : 0u;
    ok = cint_rt_bind_finish(ctx, site, b, count);
    ctx->bind_marks = 0u;
    return ok;
}

/* Where the view v of a dispatch issued from `.ci` lies: 0 in device(1) memory, 1 in a host
 * registration, 2 elsewhere, in storage the context owns (SPEC-03 M-28a). */
static int placement(cint_ctx *ctx, const cint_vdesc *v)
{
    const uintptr_t p = (uintptr_t)v->base;
    uint32_t i;
    if (cint_cuda_placed(ctx, v)) return 0;
    for (i = 0u; p != 0u && i < ctx->buffer_used; i++) {
        const buffer_slot *s = &ctx->buffers[i];
        if (s->live != 0u && p - (uintptr_t)s->base < (uintptr_t)s->bytes) return 1;
    }
    return 2;
}

bool cint_cuda_dispatch_placed(cint_ctx *ctx, cint_site site, const cint_vdesc *const *views, uint32_t count)
{
    int first = -1, at;
    uint32_t j;
    if (cint_rt_faulted(ctx)) return false;
    for (j = 0u; ctx->host_binds == NULL && ctx->device_record != NULL && j < count; j++) {
        if (views[j] == NULL) continue;
        at = placement(ctx, views[j]);
        if (at == 1 || (first >= 0 && at != first)) {
            cint_fault_record *rec = cint_rt_record_begin(ctx, site, (uint16_t)CINT_E_UNSUPPORTED);
            if (rec != NULL) {
                cint_rt_record_op(rec, "bind.placement");
                cint_rt_record_operand(rec, CINT_TAG_I64, (uint64_t)j);
            }
            return false;
        }
        first = at;
    }
    return true;
}
