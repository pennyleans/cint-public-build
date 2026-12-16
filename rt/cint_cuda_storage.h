/* Device-resident buffers and publication, SPEC-02 B-20 and B-20a. */
#ifndef CINT_CUDA_STORAGE_H
#define CINT_CUDA_STORAGE_H

#include "cint_rt.h"

/* cint_buffer_create with device 1 creates zeroed I8..U64 storage in a CUDA
 * context. No address escapes. Views and cint_buffer_release use the ordinary
 * registry. Transfers are synchronous, for exactly the buffer's byte count. */
CINT_RT_API cint_status cint_cuda_buffer_write(cint_ctx *ctx, cint_buffer_id id, uint64_t generation,
                                              const void *src, size_t bytes);
CINT_RT_API cint_status cint_cuda_buffer_read(cint_ctx *ctx, cint_buffer_id id, uint64_t generation,
                                             void *dst, size_t bytes);

/* Successful device publications in the last entry, in program order.
 * dispatch is zero-based. swap 0 means Copy-out. Query the count with NULL,
 * capacity 0, then supply room for at least that many records. */
typedef struct cint_cuda_publication {
    int64_t dispatch;
    cint_buffer_id buffer;
    int64_t elements;
    uint32_t tag;
    uint32_t swap;
} cint_cuda_publication;

CINT_RT_API cint_status cint_cuda_publications(cint_ctx *ctx, cint_cuda_publication *rows,
                                              size_t capacity, size_t *count);
/* Views copied for fault replay, in dispatch argument order. swap is zero. */
CINT_RT_API cint_status cint_cuda_readbacks(cint_ctx *ctx, cint_cuda_publication *rows,
                                           size_t capacity, size_t *count);

/* Registry hooks, called under the context busy flag. */
#define CINT_CUDA_STORAGE 2u
CINT_RT_INTERNAL bool cint_cuda_storage_create(cint_ctx *ctx, size_t bytes, void **base);
CINT_RT_INTERNAL void cint_cuda_storage_release(cint_ctx *ctx, void *base);
CINT_RT_INTERNAL void cint_cuda_storage_reset(cint_ctx *ctx);

#endif
