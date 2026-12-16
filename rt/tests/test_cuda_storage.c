/* SPEC-02 B-20 through B-21a, built with the emitted storage.c. */
#include "cint_cuda.h"
#include "cint_state.h"
#include "cint_ternary.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const cint_program cg_program;
extern cint_status cx_7_storage_4_ping(cint_ctx *, int64_t, cint_view, cint_view);
extern cint_status cx_7_storage_4_step(cint_ctx *, int64_t, cint_view, cint_view);
extern cint_status cx_7_storage_3_inc(cint_ctx *, int64_t, cint_view);
extern cint_status cx_7_storage_4_both(cint_ctx *, int64_t, cint_view, int64_t, cint_view, cint_view, int64_t *);
extern cint_status cx_7_storage_5_mixed(cint_ctx *, int64_t, cint_view, int64_t *, int64_t *,
                                       cint_view, int64_t *, int64_t *);

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define OK(expr) CHECK((expr) == CINT_OK)

enum { N = 257 };
typedef int64_t data[N];

/* TR-GT-2. A sliced destination may end in live parent data only on a
 * byte boundary. Exercise adjacent outputs, reversed rows and empty rows. */
static void packed_outputs(cint_ctx *ctx, unsigned group)
{
    const cint_site site = {0u, 0u};
    const uint32_t tag = group == 4u ? CINT_TAG_PT4 : CINT_TAG_PT5;
    const int64_t mark = cint_rt_scratch_mark(ctx);
    cint_fault_record fault;
    cint_vdesc p = {0};
    p.rank = 2;
    p.shape[0] = 3;
    p.shape[1] = group + 2u;
    CHECK(cint_rt_pt_alloc(ctx, site, &p, 3 * p.shape[1], group, true));
    CHECK(p.stride[0] == 2 * (int64_t)group && cint_cuda_packed_out(ctx, site, &p, group));
    cint_vdesc q = p;
    q.origin = 2 * p.stride[0] + group;
    q.stride[0] = -p.stride[0];
    q.shape[1] = 2;
    CHECK(cint_cuda_packed_out(ctx, site, &q, group));
    q.shape[1] = 1;
    CHECK(!cint_cuda_packed_out(ctx, site, &q, group));
    OK(cint_ctx_fault(ctx, &fault));
    CHECK(fault.code == CINT_E_UNSUPPORTED);
    OK(cint_ctx_clear_fault(ctx));
    q.shape[1] = 0;
    CHECK(cint_cuda_packed_out(ctx, site, &q, group));
    q = p;
    q.stride[0] = 0;
    CHECK(!cint_cuda_packed_out(ctx, site, &q, group));
    OK(cint_ctx_clear_fault(ctx));
    p.shape[0] = 1;
    p.shape[1] = group;
    q = p;
    q.origin = group;
    q.shape[1] = 2;
    CHECK(cint_cuda_packed_out(ctx, site, &p, group) && cint_cuda_packed_out(ctx, site, &q, group));
    CHECK(cint_rt_dispatch_alias(ctx, site, 0u, 1u, &p, &q, tag, 3u));
    p.shape[1] = 1;
    q.origin = 1;
    CHECK(!cint_rt_dispatch_alias(ctx, site, 0u, 1u, &p, &q, tag, 3u));
    OK(cint_ctx_fault(ctx, &fault));
    CHECK(fault.code == CINT_E_ALIAS);
    OK(cint_ctx_clear_fault(ctx));
    cint_rt_scratch_release(ctx, mark);
}

static cint_view buffer(cint_ctx *ctx, const int64_t *input)
{
    cint_view v = {0};
    v.type.code = CINT_TAG_I64;
    v.rank = 1;
    v.shape[0] = N;
    v.stride[0] = 1;
    v.perm = CINT_VIEW_WRITE;
    OK(cint_buffer_create(ctx, v.type, N, 1, &v.buffer, &v.generation));
    OK(cint_cuda_buffer_write(ctx, v.buffer, v.generation, input, sizeof(data)));
    return v;
}

static void expect(cint_ctx *ctx, cint_view v, const int64_t *wanted)
{
    data got;
    OK(cint_cuda_buffer_read(ctx, v.buffer, v.generation, got, sizeof got));
    CHECK(memcmp(got, wanted, sizeof got) == 0);
}

static cint_cuda_stats stats(cint_ctx *ctx)
{
    cint_cuda_stats s;
    OK(cint_cuda_stats_get(ctx, &s));
    return s;
}

static void report(cint_ctx *ctx, size_t n, cint_buffer_id first, cint_buffer_id second, int64_t count)
{
    size_t got;
    cint_cuda_publication rows[40];
    OK(cint_cuda_publications(ctx, NULL, 0, &got));
    CHECK(got == n);
    OK(cint_cuda_publications(ctx, rows, 40, &got));
    for (size_t i = 0; i < got; i++) {
        CHECK(rows[i].dispatch == (int64_t)i && rows[i].buffer == (i % 2 ? second : first));
        CHECK(rows[i].elements == count && rows[i].tag == CINT_TAG_I64 && rows[i].swap == (uint32_t)(n == 40 && count == N));
    }
}

#if defined(CINT_CUDA_TESTING)
/* The stand-in backs both device and pinned allocations with malloc.
 * A registered page can start at exactly the same host address. Force
 * that collision without depending on the allocator or the build path. */
static void matching_bases(cint_cuda *cuda)
{
    void *host = NULL;
    uint64_t device, mapped;
    OK(cint_cuda_alloc(cuda, 4096u, &device));
    host = (void *)(uintptr_t)device;
    OK(cint_cuda_host_register(cuda, host, 4096u, &mapped));
    CHECK(mapped != device);
    OK(cint_cuda_host_unregister(cuda, host));
    OK(cint_cuda_free(cuda, device));

    OK(cint_cuda_host_alloc(cuda, 4096u, &host, &device));
    OK(cint_cuda_host_register(cuda, host, 4096u, &mapped));
    CHECK(mapped != device);
    OK(cint_cuda_host_unregister(cuda, host));
    OK(cint_cuda_host_free(cuda, host));
}
#endif

static void borrowed(cint_ctx *ctx, cint_view input, const int64_t *want, const char *driver)
{
    cint_cuda *cuda = NULL;
    cint_buffer_desc desc = {0};
    cint_view v = input;
    data got;
#if defined(CINT_CUDA_TESTING)
    OK(cint_cuda_open_driver(driver, NULL, NULL, &cuda, NULL));
    matching_bases(cuda);
#else
    (void)driver;
    OK(cint_cuda_open(NULL, NULL, &cuda, NULL));
#endif
    desc.size = sizeof desc;
    desc.writable = 1;
    desc.type = input.type;
    desc.mem.kind = CINT_MEM_CUDA;
    desc.extent = N;
    desc.device = 1;
    desc.publish = CINT_PUBLISH_COPY;
    OK(cint_cuda_alloc(cuda, sizeof got, &desc.mem.u.cuda.device_ptr));
    OK(cint_buffer_register(ctx, &desc, &v.buffer, &v.generation));
    cint_cuda_stats before = stats(ctx);
    OK(cx_7_storage_4_step(ctx, -1, input, v));
    report(ctx, 1, v.buffer, 0, N);
    CHECK(stats(ctx).program_d2d - before.program_d2d == sizeof got);
    OK(cint_cuda_copy_to_host(cuda, got, desc.mem.u.cuda.device_ptr, sizeof got));
    CHECK(memcmp(got, want, sizeof got) == 0);
    OK(cint_buffer_release(ctx, v.buffer));
    OK(cint_cuda_free(cuda, desc.mem.u.cuda.device_ptr));
    cint_cuda_close(cuda);
}

/* Three units per item plus the dispatch charge. One unit short must
 * restore the exact prefix path, including a replay of the final item. */
static void mixed(cint_ctx *ctx, cint_view a, const int64_t *x)
{
    int64_t used, total, hi, lo, ordered, sum = 0;
    int64_t want[4] = {0}, got[4] = {1, 2, 3, 4};
    cint_view dst = a;
    dst.shape[0] = 4;
    OK(cint_buffer_create(ctx, a.type, 4, 1, &dst.buffer, &dst.generation));
    OK(cint_cuda_buffer_write(ctx, dst.buffer, dst.generation, got, sizeof got));
    for (int i = 0; i < N; i++) {
        sum += x[i];
        want[i % 3] += x[i];
    }
    cint_cuda_stats prev = stats(ctx);
    OK(cx_7_storage_5_mixed(ctx, 4 * N, a, &total, &hi, dst, &ordered, &lo));
    cint_cuda_stats now = stats(ctx);
    CHECK(now.elided == prev.elided + 1 && now.charge_bytes == prev.charge_bytes);
    CHECK(now.device_folds == prev.device_folds + 4 && now.aggregate_bytes == prev.aggregate_bytes + 7 * 24);
    CHECK(now.ordered_bytes == prev.ordered_bytes + 12 * N && now.swaps == prev.swaps + 1);
    CHECK(now.program_d2h == prev.program_d2h && now.program_h2d == prev.program_h2d);
    CHECK(now.program_d2d == prev.program_d2d && now.fault_readback == prev.fault_readback);
    CHECK(total == 3 * sum && ordered == sum && hi == x[N - 1] && lo == x[0]);
    OK(cint_fuel_consumed(ctx, &used));
    CHECK(used == 4 * N);
    OK(cint_cuda_buffer_read(ctx, dst.buffer, dst.generation, got, sizeof got));
    CHECK(memcmp(got, want, sizeof got) == 0);

    total = -1;
    CHECK(cx_7_storage_5_mixed(ctx, 4 * N - 1, a, &total, &hi, dst, &ordered, &lo) == CINT_FAULT);
    cint_fault_record fault;
    OK(cint_ctx_fault(ctx, &fault));
    CHECK(fault.code == CINT_E_FUEL && fault.has_address && fault.address.work_item == N - 1);
    OK(cint_fuel_consumed(ctx, &used));
    CHECK(total == -1 && used == 4 * N - 1 && stats(ctx).charge_bytes == now.charge_bytes + N * 8);
    CHECK(stats(ctx).swaps == now.swaps && stats(ctx).elided == now.elided);
    OK(cint_ctx_clear_fault(ctx));
    OK(cint_cuda_buffer_read(ctx, dst.buffer, dst.generation, got, sizeof got));
    CHECK(memcmp(got, want, sizeof got) == 0);
    OK(cint_buffer_release(ctx, dst.buffer));
}

typedef struct checkpoint {
    uint8_t bytes[4096];
    size_t used;
} checkpoint;

static cint_status append(void *user, const uint8_t *bytes, size_t len)
{
    checkpoint *cp = user;
    if (len > sizeof cp->bytes - cp->used) return CINT_RESOURCE;
    memcpy(cp->bytes + cp->used, bytes, len);
    cp->used += len;
    return CINT_OK;
}

static void restore(cint_ctx *ctx, cint_view c)
{
    checkpoint cp = {{0}, 0u};
    cint_sink sink = {append, &cp};
    cint_checkpoint_info info;
    cint_checkpoint_buffer row;
    size_t cursor = 0u;
    data tmp;
    OK(cint_ctx_bind_state(ctx, NULL));
    OK(cint_ctx_checkpoint(ctx, &sink));
    OK(cint_checkpoint_decode(cp.bytes, cp.used, &info));
    CHECK(info.buffer_count == 1u);
    OK(cint_checkpoint_buffer_next(&info, &cursor, &row));
    CHECK(row.id == c.buffer && row.owner == CINT_OWNER_BRIDGE);
    OK(cint_ctx_restore(ctx, cp.bytes, cp.used));
    CHECK(cint_cuda_buffer_read(ctx, c.buffer, c.generation, tmp, sizeof tmp) == CINT_REFUSED);
    report(ctx, 0, 0, 0, 0);
}

int main(int argc, char **argv)
{
    cint_cuda_device dev = {sizeof dev, 0};
    const void *devices[] = {&dev};
    cint_ctx_config cfg = {0};
    cint_ctx *ctx = NULL;
    data x, y = {0}, z = {0};
    cfg.size = sizeof cfg;
    cfg.program = &cg_program;
    cfg.device_count = 1;
    cfg.devices = devices;
    OK(cint_ctx_create(&cfg, &ctx));
    packed_outputs(ctx, 4u);
    packed_outputs(ctx, 5u);
    for (int i = 0; i < N; i++) x[i] = i + 1;
    cint_view a = buffer(ctx, x), b = buffer(ctx, y), c = buffer(ctx, z);
    cint_view tail = b;
    tail.origin = 1;
    tail.shape[0] = N - 1;
    cint_cuda_stats before = stats(ctx);
    CHECK(before.program_h2d == 3 * sizeof(data));
    CHECK(cint_cuda_buffer_write(ctx, a.buffer, a.generation + 1, y, sizeof y) == CINT_REFUSED);
    CHECK(cint_cuda_buffer_read(ctx, b.buffer, b.generation, y, sizeof y - 1u) == CINT_REFUSED);
    OK(cx_7_storage_4_ping(ctx, -1, a, b));
    cint_cuda_stats after = stats(ctx);
    CHECK(after.dispatches - before.dispatches == 40 && after.swaps - before.swaps == 40);
    CHECK(after.stage_allocations - before.stage_allocations == 2 && after.pool_reuses - before.pool_reuses == 38);
    CHECK(after.program_h2d == before.program_h2d && after.program_d2h == before.program_d2h);
    CHECK(after.program_d2d == before.program_d2d && after.fault_readback == before.fault_readback);
    CHECK(after.control_bytes > before.control_bytes);
    report(ctx, 40, b.buffer, a.buffer, N);
    for (int i = 0; i < N; i++) {
        x[i] += 40;
        y[i] = x[i] - 1;
    }
    expect(ctx, a, x);
    expect(ctx, b, y);
    CHECK(stats(ctx).program_d2h - after.program_d2h == 2 * sizeof(data));
    OK(cx_7_storage_4_step(ctx, -1, a, b));
    for (int i = 0; i < N; i++) y[i] = x[i] + 1;
    expect(ctx, b, y);
    borrowed(ctx, a, y, argc > 1 ? argv[1] : NULL);

    /* Both fault classes must retain both prior mappings and the scalar. */
    for (int pass = 0; pass < 2; pass++) {
        cint_fault_record fault;
        int64_t total = 42;
        cint_cuda_stats prev = stats(ctx);
        CHECK(cx_7_storage_4_both(ctx, -1, a, pass ? INT64_MAX / 2 : INT64_MAX, b, c, &total) == CINT_FAULT);
        OK(cint_ctx_fault(ctx, &fault));
        CHECK(fault.has_address && fault.address.phase == (pass ? CINT_PHASE_EPILOGUE : CINT_PHASE_WORK_ITEM));
        CHECK(total == 42 && stats(ctx).swaps == prev.swaps);
        CHECK((stats(ctx).fault_readback > prev.fault_readback) == !pass);
        report(ctx, 0, 0, 0, 0);
        OK(cint_ctx_clear_fault(ctx));
        expect(ctx, b, y);
        expect(ctx, c, z);
    }
    cint_cuda_stats copy = stats(ctx);
    OK(cx_7_storage_3_inc(ctx, -1, b));
    report(ctx, 1, b.buffer, 0, N);
    CHECK(stats(ctx).program_d2d - copy.program_d2d == 2 * sizeof(data));
    for (int i = 0; i < N; i++) y[i]++;
    expect(ctx, b, y);
    cint_view part = c;
    part.shape[0] = N - 1;
    part.origin = N - 1;
    part.stride[0] = -1;
    OK(cx_7_storage_4_step(ctx, -1, tail, part));
    report(ctx, 1, c.buffer, 0, N - 1);
    for (int i = 1; i < N; i++) z[N - i] = y[i] + 1;
    expect(ctx, c, z);
    OK(cx_7_storage_4_ping(ctx, -1, tail, part));
    report(ctx, 40, c.buffer, b.buffer, N - 1);
    for (int i = 1; i < N; i++) {
        y[i] += 40;
        z[N - i] = y[i] - 1;
    }
    expect(ctx, b, y);
    expect(ctx, c, z);
    CHECK(stats(ctx).swaps == copy.swaps);
    mixed(ctx, a, x);
    CHECK(stats(ctx).program_d2d - copy.program_d2d == 2 * sizeof(data) + 41 * (N - 1) * sizeof(int64_t));
    OK(cint_buffer_release(ctx, b.buffer));
    CHECK(cint_cuda_buffer_read(ctx, b.buffer, b.generation, y, sizeof y) == CINT_REFUSED);
    OK(cint_buffer_release(ctx, a.buffer));
    restore(ctx, c);
    cint_ctx_destroy(ctx);
    printf("{\"dispatches\":%" PRIu64 ",\"swaps\":%" PRIu64 ",\"pool_reuses\":%" PRIu64
           ",\"stage_allocations\":%" PRIu64 ",\"control_bytes\":%" PRIu64 ",\"program_h2d\":%" PRIu64
           ",\"program_d2h\":%" PRIu64 ",\"program_d2d\":%" PRIu64 ",\"fault_readback\":%" PRIu64
           ",\"aggregate_bytes\":%" PRIu64 ",\"ordered_bytes\":%" PRIu64 ",\"charge_bytes\":%" PRIu64 "}\n",
           after.dispatches - before.dispatches, after.swaps - before.swaps, after.pool_reuses - before.pool_reuses,
           after.stage_allocations - before.stage_allocations, after.control_bytes - before.control_bytes,
           after.program_h2d - before.program_h2d, after.program_d2h - before.program_d2h,
           after.program_d2d - before.program_d2d, after.fault_readback - before.fault_readback,
           after.aggregate_bytes - before.aggregate_bytes, after.ordered_bytes - before.ordered_bytes,
           after.charge_bytes - before.charge_bytes);
    return 0;
}
