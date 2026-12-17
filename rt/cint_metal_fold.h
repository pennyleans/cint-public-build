/* B-21 on gpu-metal (unit GT2, module GT2-6). Included by cint_cuda_dispatch.c after entry_of,
 * in place of cint_cuda_fold.h. The fold runs on the device in two dispatches per bin, with
 * no threadgroup memory and no barrier: first G work-items each fold the disjoint subset of
 * items i = g, g + G, g + 2G, ... into one record (lo, hi, count), then one work-item folds
 * the G records and, for an R-1a sum, stages the bin's low `width` bytes. Only the final
 * record crosses to the host. The combine is the CUDA fold kernel's: an exact two-limb sum,
 * or the least (op 6) or greatest (op 7) value with the count of its subset; an empty subset
 * is (0, 0, 0). Every parameter is 8 bytes (cint_cuda_launch_fold of rt/cint_metal.c). */
#define METAL_FOLD_ITEMS 1024u   /* G: the records of the first dispatch, 24 KiB */

static const char *const gpu_fold_msl[] = {
    "#include <metal_stdlib>\n",
    "using namespace metal;\n",
    "struct cint_gpu_fold_p {\n",
    "    ulong values;\n",
    "    ulong marks;\n",
    "    ulong length;\n",
    "    ulong partials;\n",
    "    ulong wanted;\n",
    "    ulong stage;\n",
    "    ulong operation;\n",
    "    ulong flags;\n",
    "    ulong width;\n",
    "    ulong items;\n",
    "};\n",
    /* marks 0: `values` holds complete records of 24 bytes. */
    "kernel void cint_gpu_fold(constant cint_gpu_fold_p &P [[buffer(0)]], uint gid [[thread_position_in_grid]]) {\n",
    "    if ((ulong)gid >= P.items) return;\n",
    "    bool sum = P.operation == 1, maximum = P.operation == 7;\n",
    "    bool sgn = (P.flags & 1) != 0, indexed = (P.flags & 2) != 0;\n",
    "    ulong lo = 0, hi = 0, cnt = 0;\n",
    "    for (ulong i = gid; i < P.length; i += P.items) {\n",
    "        ulong x, y, num;\n",
    "        if (P.marks == 0) {\n",
    "            x = *(device const ulong *)(P.values + i * 24);\n",
    "            y = *(device const ulong *)(P.values + i * 24 + 8);\n",
    "            num = *(device const ulong *)(P.values + i * 24 + 16);\n",
    "        } else {\n",
    "            ulong tag = indexed ? *(device const ulong *)(P.marks + i * 8)\n",
    "                                : (ulong)*(device const uint *)(P.marks + i * 4);\n",
    "            if (tag != P.wanted) continue;\n",
    /* Never read the payload of a skipped contribution. */
    "            x = *(device const ulong *)(P.values + i * 8);\n",
    "            y = sgn && (long)x < 0 ? ~(ulong)0 : 0;\n",
    "            num = 1;\n",
    "        }\n",
    "        if (sum) {\n",
    "            ulong s = lo + x;\n",
    "            hi = hi + y + (s < x ? 1 : 0);\n",
    "            lo = s;\n",
    "        } else {\n",
    "            bool take = (sgn ? (long)x < (long)lo : x < lo) != maximum;\n",
    "            if (num != 0 && (cnt == 0 || take)) {\n",
    "                lo = x;\n",
    "                hi = y;\n",
    "            }\n",
    "        }\n",
    "        cnt += num;\n",
    "    }\n",
    "    device ulong *o = (device ulong *)(P.partials + (ulong)gid * 24);\n",
    "    o[0] = lo;\n",
    "    o[1] = hi;\n",
    "    o[2] = cnt;\n",
    /* This stage stays private until the host checks every full sum. */
    "    if (P.stage == 0 || P.items != 1) return;\n",
    "    if (P.width == 1) *(device uchar *)P.stage = (uchar)lo;\n",
    "    if (P.width == 2) *(device ushort *)P.stage = (ushort)lo;\n",
    "    if (P.width == 4) *(device uint *)P.stage = (uint)lo;\n",
    "    if (P.width == 8) *(device ulong *)P.stage = lo;\n",
    "}\n",
    "",
};

static bool gpu_fold(gpu_state *g, uint64_t values, uint64_t marks, int64_t n, unsigned block,
                     unsigned op, bool is_signed, bool indexed, int64_t nbins, cint_kbin *out,
                     uint64_t device_result, size_t size, uint64_t *scratch_bytes, uint64_t *transfer_bytes)
{
    const cint_cuda_kernel *kernel;
    uint64_t record[3], partials, items;
    uint64_t flags = (is_signed ? 1u : 0u) | (indexed ? 2u : 0u), operation = op, width = size;
    bool ok = true;

    *scratch_bytes = *transfer_bytes = 0u;
    if (block == 0u) block = CINT_CUDA_DEFAULT_BLOCK;
    if (n <= 0 || nbins <= 0 || (device_result != 0u && (!indexed || op != 1u ||
            (size != 1u && size != 2u && size != 4u && size != 8u) ||
            (uint64_t)nbins > (UINT64_MAX - device_result) / size))) return false;
    if ((kernel = entry_of(g, gpu_fold_msl, "cint_gpu_fold")) == NULL) return false;
    items = (uint64_t)n < METAL_FOLD_ITEMS ? (uint64_t)n : METAL_FOLD_ITEMS;
    *scratch_bytes = items * sizeof record;
    if (cint_cuda_alloc(g->cuda, (size_t)*scratch_bytes, &partials) != CINT_OK) return false;
    for (int64_t j = 0; j < nbins && ok; ++j) {
        uint64_t bin = (uint64_t)j + 1u, length = (uint64_t)n, count = items;
        uint64_t dst = device_result == 0u ? 0u : device_result + (uint64_t)j * size;
        uint64_t src = values, tags = marks, stage = items == 1u ? dst : 0u;
        void *params[] = {&src, &tags, &length, &partials, &bin, &stage, &operation, &flags, &width, &count};
        uint32_t groups = (uint32_t)((count + block - 1u) / block);
        ok = cint_cuda_launch_fold(g->cuda, kernel, groups, block, params) == CINT_OK;
        if (ok && items > 1u) {
            src = partials;
            tags = 0u; /* read complete records, in place: one work-item reads them all first */
            length = items;
            stage = dst;
            count = 1u;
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
