/* cint_metal_bridge.m: the Metal bridge (rt/cint_metal.h) on Metal.framework, for gpu-metal
 * builds on macOS with an Apple9 GPU or later (unit GT2, module GT2-6; SPEC-02 B-17).
 *
 * Build with -fobjc-arc and link Metal and Foundation. Every buffer is shared storage, and
 * the device address is its gpuAddress: module text reads and writes memory through
 * integer addresses (compiler/back_metal.ci), so every live buffer is made resident with
 * useResources for every dispatch. A dispatch commits one command buffer and waits for it. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "cint_metal.h"

#include <stdio.h>
#include <string.h>

struct cint_mtl {
    void *device;  /* id<MTLDevice>, retained */
    void *queue;   /* id<MTLCommandQueue>, retained */
    void *live;    /* NSMutableArray of the live buffers, retained */
};

static int fail(char *why, size_t cap, const char *a, NSString *b)
{
    snprintf(why, cap, "%s%s", a, b != nil ? [b UTF8String] : "");
    return 1;
}

int cint_mtl_open(cint_mtl **out, char *name, size_t name_cap, char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        cint_mtl *m;
        if (d == nil) return fail(why, cap, "no Metal device", nil);
        if (![d supportsFamily:MTLGPUFamilyApple9]) return fail(why, cap, "the GPU is below Apple9: ", [d name]);
        if ((m = (cint_mtl *)calloc(1u, sizeof *m)) == NULL) return fail(why, cap, "out of memory", nil);
        m->device = (__bridge_retained void *)d;
        m->queue = (__bridge_retained void *)[d newCommandQueue];
        m->live = (__bridge_retained void *)[NSMutableArray array];
        snprintf(name, name_cap, "%s", [[d name] UTF8String]);
        *out = m;
        return 0;
    }
}

void cint_mtl_close(cint_mtl *m)
{
    if (m == NULL) return;
    (void)(__bridge_transfer NSMutableArray *)m->live;
    (void)(__bridge_transfer id<MTLCommandQueue>)m->queue;
    (void)(__bridge_transfer id<MTLDevice>)m->device;
    free(m);
}

static int keep(cint_mtl *m, id<MTLBuffer> b, cint_mtl_buf *out, char *why, size_t cap)
{
    if (b == nil) return fail(why, cap, "the device refused the buffer", nil);
    [(__bridge NSMutableArray *)m->live addObject:b];
    out->handle = (__bridge void *)b;
    out->host = [b contents];
    out->device = [b gpuAddress];
    out->bytes = [b length];
    return 0;
}

int cint_mtl_buffer(cint_mtl *m, size_t bytes, cint_mtl_buf *out, char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = (__bridge id<MTLDevice>)m->device;
        id<MTLBuffer> b = [d newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        if (b != nil) memset([b contents], 0, bytes);
        return keep(m, b, out, why, cap);
    }
}

int cint_mtl_wrap(cint_mtl *m, void *host, size_t bytes, cint_mtl_buf *out, char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = (__bridge id<MTLDevice>)m->device;
        id<MTLBuffer> b = [d newBufferWithBytesNoCopy:host length:bytes options:MTLResourceStorageModeShared
                                          deallocator:nil];
        return keep(m, b, out, why, cap);
    }
}

void cint_mtl_release(cint_mtl *m, cint_mtl_buf *b)
{
    if (m != NULL && b->handle != NULL) [(__bridge NSMutableArray *)m->live removeObjectIdenticalTo:(__bridge id)b->handle];
    memset(b, 0, sizeof *b);
}

int cint_mtl_library(cint_mtl *m, const char *source, void **lib, char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = (__bridge id<MTLDevice>)m->device;
        MTLCompileOptions *o = [MTLCompileOptions new];
        NSError *e = nil;
        id<MTLLibrary> l;
        o.languageVersion = MTLLanguageVersion3_1;
        l = [d newLibraryWithSource:[NSString stringWithUTF8String:source] options:o error:&e];
        if (l == nil) return fail(why, cap, "", [e localizedDescription]);
        *lib = (__bridge_retained void *)l;
        return 0;
    }
}

int cint_mtl_pipeline(cint_mtl *m, void *lib, const char *name, void **pipe, uint32_t *max_threads,
                      uint32_t *sizes, uint32_t *count, uint32_t max, char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = (__bridge id<MTLDevice>)m->device;
        id<MTLFunction> f = [(__bridge id<MTLLibrary>)lib newFunctionWithName:[NSString stringWithUTF8String:name]];
        MTLAutoreleasedComputePipelineReflection refl = nil;
        NSError *e = nil;
        id<MTLComputePipelineState> p;
        *count = 0u;
        if (f == nil) return fail(why, cap, "no kernel named ", [NSString stringWithUTF8String:name]);
        p = [d newComputePipelineStateWithFunction:f options:MTLPipelineOptionBindingInfo reflection:&refl error:&e];
        if (p == nil) return fail(why, cap, "", [e localizedDescription]);
        for (id<MTLBinding> b in refl.bindings) {
            if (b.type != MTLBindingTypeBuffer || b.index != 0u) continue;
            NSArray<MTLStructMember *> *members = ((id<MTLBufferBinding>)b).bufferStructType.members;
            for (NSUInteger i = 0; i < members.count; i++) {
                NSUInteger next = i + 1 < members.count ? members[i + 1].offset : ((id<MTLBufferBinding>)b).bufferDataSize;
                if (*count == max) return fail(why, cap, "too many parameters", nil);
                sizes[(*count)++] = (uint32_t)(next - members[i].offset);
            }
        }
        *max_threads = (uint32_t)p.maxTotalThreadsPerThreadgroup;
        *pipe = (__bridge_retained void *)p;
        return 0;
    }
}

void cint_mtl_drop(void *object)
{
    if (object != NULL) (void)(__bridge_transfer id)object;
}

int cint_mtl_dispatch(cint_mtl *m, void *pipe, const void *args, size_t bytes, uint32_t threads, uint32_t group,
                      char *why, size_t cap)
{
    @autoreleasepool {
        id<MTLDevice> d = (__bridge id<MTLDevice>)m->device;
        NSMutableArray *live = (__bridge NSMutableArray *)m->live;
        id<MTLComputePipelineState> p = (__bridge id<MTLComputePipelineState>)pipe;
        id<MTLCommandBuffer> cb = [(__bridge id<MTLCommandQueue>)m->queue commandBuffer];
        id<MTLComputeCommandEncoder> en = [cb computeCommandEncoder];
        id<MTLBuffer> block = [d newBufferWithBytes:args length:bytes options:MTLResourceStorageModeShared];
        __unsafe_unretained id<MTLResource> res[1024];
        NSUInteger n = 0;
        if (block == nil) return fail(why, cap, "the device refused the parameter block", nil);
        [en setComputePipelineState:p];
        [en setBuffer:block offset:0 atIndex:0];
        for (id<MTLBuffer> b in live) {
            res[n++] = b;
            if (n == 1024) {
                [en useResources:res count:n usage:MTLResourceUsageRead | MTLResourceUsageWrite];
                n = 0;
            }
        }
        if (n > 0) [en useResources:res count:n usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [en dispatchThreads:MTLSizeMake(threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
        [en endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return fail(why, cap, "", [cb.error localizedDescription]);
        return 0;
    }
}
