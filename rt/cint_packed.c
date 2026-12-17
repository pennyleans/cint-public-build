/* cint_packed.c: PT5 and PT4 rows that a host registers and binds (SPEC-05 5.7, TR-HOST-1;
 * docs/cint/OPEN-QUESTIONS.md OQ-52, the recommendation taken). rt/cint_rt.c includes this file
 * before bind_form; it is counted in its own SPEC-09 4.2 row.
 *
 * A packed registration is typed: code CINT_TAG_PT5 or CINT_TAG_PT4 and `trits` the row length
 * k (cint_pt_host_group). Its extent is in slots (TR-PK-5) and holds whole rows of
 * g * ceil(k / g) slots, so it covers extent / g bytes of host memory; a device, an extent that
 * is not whole rows and a misplaced address are refused as for any registration. Its bytes are
 * read when it is registered and again at each entry that binds a view of it, since a borrowed
 * row can change between entries (TR-VAL-3, TR-VIEW-4). At an entry only the registered rows that
 * the view reads are read again, so the cost is one read of the input, as TR-VAL-3 states. An
 * invalid byte or nonzero padding is CINT_REFUSAL_NARROW, code E_NARROW (TR-VAL-2), with nothing
 * recorded.
 *
 * A view of it has its type (so its row length), rank 1 to 4, and slot units: stride 1 on the
 * packed axis, an origin and outer strides that are multiples of g (TR-VIEW-1, TR-VIEW-2;
 * CINT_REFUSAL_STRIDE), and every row inside one registered row, clear of its padding
 * (CINT_REFUSAL_EXTENT). It binds `in` parameters only. The body reads it from the
 * registration's base at the view's origin, so a negative outer stride never forms a negative
 * slot. cint_buffer_create and cint_buffer_read refuse packed types (CINT_REFUSAL_TYPE). */

/* Whether the row of k trits at p holds valid bytes and zero padding: PT5 bytes in
 * [-R(u), R(u)] for the u trits a byte holds, R(u) = (3^u - 1) / 2 (TR-PT5-1 to TR-PT5-3);
 * PT4 fields other than 10, and 00 past the row (TR-PT4-2, TR-PT4-3). */
static bool pk_row_ok(const unsigned char *p, unsigned g, int64_t k)
{
    for (int64_t i = 0; i * g < k; i++) {
        int64_t used = k - i * g < g ? k - i * g : g;
        if (g == 5u) {
            int bound = used == 1 ? 1 : used == 2 ? 4 : used == 3 ? 13 : used == 4 ? 40 : 121;
            if ((int8_t)p[i] < -bound || (int8_t)p[i] > bound) return false;
        } else {
            for (int64_t f = 0; f < 4; f++) {
                unsigned field = (p[i] >> (2 * f)) & 3u;
                if (field == 2u || (f >= used && field != 0u)) return false;
            }
        }
    }
    return true;
}

static bool pk_rows_ok(const unsigned char *base, int64_t bytes, unsigned g, int64_t k)
{
    for (int64_t at = 0; at < bytes; at += (k + g - 1) / g)
        if (!pk_row_ok(base + at, g, k)) return false;
    return true;
}

/* cint_buffer_register for a packed type, after the descriptor's own checks (host memory). */
static cint_status pk_register(cint_ctx *ctx, const cint_buffer_desc *desc, cint_buffer_id *id, uint64_t *gen)
{
    unsigned g = cint_pt_host_group(&desc->type);
    int64_t row = g * (((int64_t)desc->type.trits + g - 1) / g), bytes = desc->extent / g;
    unsigned char *base = desc->mem.u.host.ptr;
    buffer_slot *s;
    if (desc->extent < 0 || desc->extent % row != 0) return registry_refused(ctx, CINT_REFUSAL_EXTENT);
    if ((uint64_t)bytes > UINTPTR_MAX - (uintptr_t)base) return registry_refused(ctx, CINT_REFUSAL_SIZE);
    if (base == NULL && bytes != 0) return registry_refused(ctx, CINT_REFUSAL_ALIGN);
    if (!pk_rows_ok(base, bytes, g, (int64_t)desc->type.trits)) return registry_refused(ctx, CINT_REFUSAL_NARROW);
    s = slot_take(ctx);
    if (s == NULL) {
        cint_rt_busy_give(ctx);
        return CINT_RESOURCE;
    }
    slot_fill(ctx, s, base, bytes, (uint8_t)desc->writable, &desc->type, 1, desc->extent);
    s->publish = (uint8_t)desc->publish;
    *id = s->id;
    *gen = s->generation;
    cint_rt_busy_give(ctx);
    return CINT_OK;
}

/* The declared type of a packed parameter: PT5 or PT4 with no row length, whose element is one
 * byte in a wrapper's bind (compiler/back_c.ci); any registered row length fits it. */
static bool pk_declared(const cint_type *t)
{
    cint_type r = *t;
    r.trits = 1u;
    return t->trits == 0u && cint_pt_host_group(&r) != 0u;
}

static bool pk_want(const cint_bind *b)
{
    return pk_declared(b->want) && b->elem_bytes == 1;
}

static bool pk_fits(const cint_type *view, const cint_type *want)
{
    return pk_declared(want) && cint_pt_host_group(view) != 0u && view->code == want->code;
}

/* bind_form for a view of packed type over the registration s it matched: CINT_REFUSAL_NONE
 * with b->ptr the registration's base, or the reason. */
static uint32_t pk_bind(const cint_bind *b, const buffer_slot *s, void **ptr)
{
    const cint_view *v = b->view;
    unsigned g = cint_pt_host_group(&v->type);
    int64_t k = (int64_t)v->type.trits, row = g * ((k + g - 1) / g), idx[CINT_MAX_RANK] = {0}, last = -1;
    uint32_t d, n = v->rank - 1u, reason;
    bool narrow = false;
    if (s->typed == 0u || b->mode != CINT_MODE_IN) return CINT_REFUSAL_TYPE;
    reason = view_dims(v);
    if (reason != CINT_REFUSAL_NONE) return reason;
    if (v->stride[n] != 1 || v->origin % g != 0) return CINT_REFUSAL_STRIDE;
    for (d = 0u; d < n; d++)
        if (v->stride[d] % g != 0) return CINT_REFUSAL_STRIDE;
    reason = view_within(v, s->extent);
    if (reason != CINT_REFUSAL_NONE) return reason;
    for (; !view_empty(v);) {  /* each row of the view inside one registered row, read again (TR-VAL-3) */
        int64_t at = v->origin;
        for (d = 0u; d < n; d++) at += idx[d] * v->stride[d];
        if (at % row + v->shape[n] > k) return CINT_REFUSAL_EXTENT;
        if (!narrow && at - at % row != last)   /* a row met again next, as by a stride-0 axis, is read once */
            narrow = !pk_row_ok((const unsigned char *)s->base + (at - at % row) / g, g, k);
        last = at - at % row;
        for (d = n; d > 0u; d--) {
            if (++idx[d - 1u] < v->shape[d - 1u]) break;
            idx[d - 1u] = 0;
        }
        if (d == 0u) break;
    }
    if (narrow) return CINT_REFUSAL_NARROW;
    *ptr = s->base;
    return CINT_REFUSAL_NONE;
}

/* The bytes of a nonempty packed view whose slots run from lo to hi (bind_disjoint, T1). */
static void pk_span(const cint_view *v, int64_t *lo, int64_t *hi)
{
    unsigned g = cint_pt_host_group(&v->type);
    if (g == 0u) return;
    *lo /= g;
    *hi /= g;
}
