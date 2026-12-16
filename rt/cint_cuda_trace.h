/* B-19a. Included by cint_cuda_dispatch.c after gpu_run. The conformance
 * harness gives each process a private working directory. Write a JSON
 * header followed by the exact module bytes passed to the driver and a
 * NUL separator. No trace I/O participates in dispatch success or fuel. */
#ifdef CINT_CUDA_TRACE
#include <stdio.h>

// Avoid exporting the MSVC inline definitions of the printf family.
static void trace_number(FILE *f, const char *key, uint64_t value)
{
    char digits[20];
    unsigned i = 0;
    fputs(key, f);
    do {
        digits[i++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (i) fputc(digits[--i], f);
}
#endif

static void trace_launch(const char *const *ptx, const char *entry, const char *path,
                         const char *reason, int64_t items, uint32_t rows, uint32_t cols,
                         int64_t inner, unsigned group,
                         unsigned width, const gpu_run *r, const cint_cuda_launch_info *info)
{
#ifdef CINT_CUDA_TRACE
    const cint_cuda_stats *s = &r->g->stats;
    unsigned ordered = 0u;
    FILE *f = NULL;
    if (info->launches <= 0) return;
#ifdef _MSC_VER
    if (fopen_s(&f, "cuda.trace", "ab") != 0) return;
#else
    f = fopen("cuda.trace", "ab");
    if (f == NULL) return;
#endif
    for (unsigned i = 0u; i < MAX_REDUCTIONS; i++)
        if (r->contrib[i] != NULL) ordered++;
    /* Entry names and reason codes are identifiers supplied by the compiler
     * and runtime. The counters are snapshots before publication. */
    fputs("{\"kernel\":\"", f);
    fputs(entry, f);
    fputs("\",\"entry\":\"", f);
    fputs(path, f);
    fputs("\",\"reason\":\"", f);
    fputs(reason, f);
    trace_number(f, "\",\"items\":", (uint64_t)items);
    trace_number(f, ",\"rows\":", rows);
    trace_number(f, ",\"cols\":", cols);
    if (inner < 0) fputs(",\"inner\":-1", f);
    else trace_number(f, ",\"inner\":", (uint64_t)inner);
    trace_number(f, ",\"group\":", group);
    trace_number(f, ",\"width\":", width);
    trace_number(f, ",\"block\":", info->block);
    trace_number(f, ",\"launches\":", (uint64_t)info->launches);
    trace_number(f, ",\"device_scratch_bytes\":", r->device_bytes);
    trace_number(f, ",\"ordered_folds\":", ordered);
    trace_number(f, ",\"charge_bytes\":", r->charges != NULL ? (uint64_t)items * 8u : 0u);
    trace_number(f, ",\"control_bytes\":", info->fault_reads * 8u);
    trace_number(f, ",\"context_before_publication\":{\"device_folds\":", s->device_folds);
    trace_number(f, ",\"device_scratch_peak\":", s->device_scratch_peak);
    trace_number(f, ",\"aggregate_bytes\":", s->aggregate_bytes);
    trace_number(f, ",\"program_h2d\":", s->program_h2d);
    trace_number(f, ",\"program_d2h\":", s->program_d2h);
    trace_number(f, ",\"program_d2d\":", s->program_d2d);
    trace_number(f, ",\"fault_readback\":", s->fault_readback);
    trace_number(f, ",\"swaps\":", s->swaps);
    fputs("}}\n", f);
    for (size_t i = 0u; ptx[i][0] != '\0'; i++) fputs(ptx[i], f);
    fputc(0, f);
    fclose(f);
#else
    (void)ptx;
    (void)entry;
    (void)path;
    (void)reason;
    (void)items;
    (void)rows;
    (void)cols;
    (void)inner;
    (void)group;
    (void)width;
    (void)r;
    (void)info;
#endif
}
