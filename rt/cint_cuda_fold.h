/* B-21. Included by cint_cuda_dispatch.c after entry_of. Use one grid
 * per bin and reuse its scratch. Each block writes (lo, hi, count), then
 * one block folds those records in place. Only the final record crosses
 * to the host. An empty set is (0, 0, 0), including in the extrema tree.
 *
 * Every subset contains fewer than 2^63 terms of magnitude below 2^64.
 * Extend each term to two limbs and propagate carry in registers. */
#define CINT_FOLD_COMBINE(label)                                                    \
    "    @!sum bra.uni compare_" label ";\n",                                       \
    "    add.cc.u64 lo, lo, x;\n",                                                  \
    "    addc.u64 hi, hi, y;\n",                                                    \
    "    bra.uni count_" label ";\n",                                               \
    "compare_" label ":\n",                                                         \
    "    @sgn setp.lt.s64 take, x, lo;\n",                                          \
    "    @!sgn setp.lt.u64 take, x, lo;\n",                                         \
    "    xor.pred take, take, maximum;\n",                                          \
    "    setp.eq.or.u64 take, cnt, 0, take;\n",                                     \
    "    setp.ne.and.u64 take, num, 0, take;\n",                                    \
    "    @take mov.b64 lo, x;\n",                                                   \
    "    @take mov.b64 hi, y;\n",                                                   \
    "count_" label ":\n",                                                           \
    "    add.u64 cnt, cnt, num;\n"

/* All lanes shuffle. Only lanes below the current offset take a partner,
 * so even intermediate nodes combine disjoint subsets. */
#define CINT_FOLD_SHUFFLE(src, dst)                                                 \
    "    mov.b64 {a, b}, " src ";\n",                                               \
    "    shfl.sync.down.b32 a, a, delta, 31, 0xffffffff;\n",                        \
    "    shfl.sync.down.b32 b, b, delta, 31, 0xffffffff;\n",                        \
    "    mov.b64 " dst ", {a, b};\n",                                               \
    "    @!live mov.b64 " dst ", 0;\n"

static const char *const gpu_fold_ptx[] = {
    ".version 6.0\n",
    ".target sm_52\n",
    ".address_size 64\n",
    ".visible .entry cint_gpu_fold(\n",
    "    .param .u64 values, .param .u64 marks, .param .u64 length,\n",
    "    .param .u64 partials, .param .u64 wanted, .param .u64 stage,\n",
    "    .param .u32 operation, .param .u32 flags, .param .u32 width)\n",
    "{\n",
    "    .shared .align 8 .b8 warps[768];\n",
    "    .reg .pred sgn, indexed, sum, maximum, records, take, live, second;\n",
    "    .reg .u32 tid, threads, cta, blocks, lane, warp, delta, a, b, addr;\n",
    "    .reg .u64 src, tags, end, dest, bin, i, stride, ptr, tag;\n",
    "    .reg .u64 lo, hi, cnt, x, y, num;\n",
    "    ld.param.u64 src, [values];\n",
    "    ld.param.u64 tags, [marks];\n",
    "    ld.param.u64 end, [length];\n",
    "    ld.param.u64 dest, [partials];\n",
    "    ld.param.u64 bin, [wanted];\n",
    "    ld.param.u32 a, [operation];\n",
    "    setp.eq.u32 sum, a, 1;\n",
    "    setp.eq.u32 maximum, a, 7;\n",
    "    ld.param.u32 a, [flags];\n",
    "    and.b32 b, a, 1;\n",
    "    setp.ne.u32 sgn, b, 0;\n",
    "    setp.ge.u32 indexed, a, 2;\n",
    "    setp.eq.u64 records, tags, 0;\n",
    "    mov.u32 tid, %tid.x;\n",
    "    mov.u32 threads, %ntid.x;\n",
    "    mov.u32 cta, %ctaid.x;\n",
    "    mov.u32 blocks, %nctaid.x;\n",
    "    and.b32 lane, tid, 31;\n",
    "    shr.u32 warp, tid, 5;\n",
    "    cvt.u64.u32 i, tid;\n",
    "    mad.wide.u32 i, cta, threads, i;\n",
    "    mul.wide.u32 stride, blocks, threads;\n",
    "    mov.u64 lo, 0;\n",
    "    mov.u64 hi, 0;\n",
    "    mov.u64 cnt, 0;\n",
    /* Never read the payload of a skipped contribution. */
    "items:\n",
    "    setp.ge.u64 take, i, end;\n",
    "    @take bra done;\n",
    "    @records bra partial;\n",
    "    @indexed mad.lo.u64 ptr, i, 8, tags;\n",
    "    @indexed ld.global.u64 tag, [ptr];\n",
    "    @!indexed mad.lo.u64 ptr, i, 4, tags;\n",
    "    @!indexed ld.global.u32 a, [ptr];\n",
    "    @!indexed cvt.u64.u32 tag, a;\n",
    "    setp.ne.u64 take, tag, bin;\n",
    "    @take bra next;\n",
    "    mad.lo.u64 ptr, i, 8, src;\n",
    "    ld.global.u64 x, [ptr];\n",
    "    @sgn shr.s64 y, x, 63;\n",
    "    @!sgn mov.u64 y, 0;\n",
    "    mov.u64 num, 1;\n",
    "    bra combine;\n",
    "partial:\n",
    "    mad.lo.u64 ptr, i, 24, src;\n",
    "    ld.global.u64 x, [ptr];\n",
    "    ld.global.u64 y, [ptr+8];\n",
    "    ld.global.u64 num, [ptr+16];\n",
    "combine:\n",
    CINT_FOLD_COMBINE("item"),
    "next:\n",
    "    add.u64 i, i, stride;\n",
    "    bra items;\n",
    "done:\n",
    "    mov.pred second, 0;\n",
    "tree:\n",
    "    mov.u32 delta, 16;\n",
    "shuffle:\n",
    "    setp.lt.u32 live, lane, delta;\n",
    CINT_FOLD_SHUFFLE("lo", "x"),
    CINT_FOLD_SHUFFLE("hi", "y"),
    CINT_FOLD_SHUFFLE("cnt", "num"),
    CINT_FOLD_COMBINE("warp"),
    "    shr.u32 delta, delta, 1;\n",
    "    setp.ne.u32 take, delta, 0;\n",
    "    @take bra.uni shuffle;\n",
    "    @second bra.uni emit;\n",
    /* Each warp writes one tuple. The CTA barrier also orders all
     * partial reads before the in-place final store. */
    "    mov.u32 addr, warps;\n",
    "    mad.lo.u32 addr, warp, 24, addr;\n",
    "    setp.eq.u32 take, lane, 0;\n",
    "    @take st.shared.u64 [addr], lo;\n",
    "    @take st.shared.u64 [addr+8], hi;\n",
    "    @take st.shared.u64 [addr+16], cnt;\n",
    "    bar.sync 0;\n",
    "    setp.ne.u32 take, warp, 0;\n",
    "    @take ret;\n",
    "    shr.u32 a, threads, 5;\n",
    "    setp.lt.u32 live, lane, a;\n",
    "    mad.lo.u32 addr, lane, 24, addr;\n",
    "    @live ld.shared.u64 lo, [addr];\n",
    "    @live ld.shared.u64 hi, [addr+8];\n",
    "    @live ld.shared.u64 cnt, [addr+16];\n",
    "    @!live mov.u64 lo, 0;\n",
    "    @!live mov.u64 hi, 0;\n",
    "    @!live mov.u64 cnt, 0;\n",
    "    mov.pred second, 1;\n",
    "    bra.uni tree;\n",
    "emit:\n",
    "    setp.ne.u32 take, tid, 0;\n",
    "    @take ret;\n",
    "    mad.wide.u32 ptr, cta, 24, dest;\n",
    "    st.global.u64 [ptr], lo;\n",
    "    st.global.u64 [ptr+8], hi;\n",
    "    st.global.u64 [ptr+16], cnt;\n",
    /* This stage stays private until the host checks every full sum. */
    "    ld.param.u64 ptr, [stage];\n",
    "    setp.eq.u64 take, ptr, 0;\n",
    "    @take ret;\n",
    "    ld.param.u32 a, [width];\n",
    "    cvt.u32.u64 b, lo;\n",
    "    setp.eq.u32 take, a, 1;\n",
    "    @take st.global.u8 [ptr], b;\n",
    "    setp.eq.u32 take, a, 2;\n",
    "    @take st.global.u16 [ptr], b;\n",
    "    setp.eq.u32 take, a, 4;\n",
    "    @take st.global.u32 [ptr], b;\n",
    "    setp.eq.u32 take, a, 8;\n",
    "    @take st.global.u64 [ptr], lo;\n",
    "    ret;\n",
    "}\n",
    ""
};

#undef CINT_FOLD_SHUFFLE
#undef CINT_FOLD_COMBINE

static bool gpu_fold(gpu_state *g, uint64_t values, uint64_t marks, int64_t n, unsigned block,
                     unsigned op, bool is_signed, bool indexed, int64_t nbins, cint_kbin *out,
                     uint64_t device_result, size_t size, uint64_t *scratch_bytes, uint64_t *transfer_bytes)
{
    const cint_cuda_kernel *kernel;
    cint_cuda_info info;
    uint64_t record[3], partials, groups;
    uint32_t flags = (is_signed ? 1u : 0u) | (indexed ? 2u : 0u);
    uint32_t operation = op, width = (uint32_t)size;
    bool ok = true;

    *scratch_bytes = *transfer_bytes = 0u;
    if (block == 0u) block = CINT_CUDA_DEFAULT_BLOCK;
    if (n <= 0 || nbins <= 0 || (uint64_t)nbins > SIZE_MAX / sizeof *out ||
        (device_result != 0u && (!indexed || op != 1u ||
            (size != 1u && size != 2u && size != 4u && size != 8u) ||
            (uint64_t)nbins > (UINT64_MAX - device_result) / size))) return false;
    if (cint_cuda_info_get(g->cuda, &info) != CINT_OK ||
        (kernel = entry_of(g, gpu_fold_ptx, "cint_gpu_fold")) == NULL) return false;

    /* Bound partial storage to 24 KiB. Grid strides cover longer inputs. */
    groups = 1u + ((uint64_t)n - 1u) / block;
    if (groups > 1024u) groups = 1024u;
    if (groups > (uint64_t)info.max_grid_blocks) groups = (uint64_t)info.max_grid_blocks;
    *scratch_bytes = groups * sizeof record;
    if (cint_cuda_alloc(g->cuda, (size_t)*scratch_bytes, &partials) != CINT_OK) return false;
    for (int64_t j = 0; j < nbins; ++j) {
        uint64_t bin = (uint64_t)j + 1u;
        uint64_t dst = device_result == 0u ? 0u : device_result + (uint64_t)j * size;
        uint64_t src = values, tags = marks, length = (uint64_t)n, stage = groups == 1u ? dst : 0u;
        void *params[] = {&src, &tags, &length, &partials, &bin, &stage, &operation, &flags, &width};
        ok = cint_cuda_launch_fold(g->cuda, kernel, (uint32_t)groups, block, params) == CINT_OK;
        if (ok && groups > 1u) {
            src = partials;
            tags = 0u; /* read complete tuples */
            length = groups;
            stage = dst;
            ok = cint_cuda_launch_fold(g->cuda, kernel, 1u, block, params) == CINT_OK;
        }
        ok = ok && cint_cuda_copy_to_host(g->cuda, record, partials, sizeof record) == CINT_OK;
        if (!ok) break;
        *transfer_bytes += sizeof record;
        out[j].z.limb[0] = record[0];
        out[j].z.limb[1] = record[1];
        out[j].z.limb[2] = out[j].z.limb[3] = is_signed && (record[1] >> 63) ? UINT64_MAX : 0u;
        out[j].n = (int64_t)record[2];
    }
    return cint_cuda_free(g->cuda, partials) == CINT_OK && ok;
}
