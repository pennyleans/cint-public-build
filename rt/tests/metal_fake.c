/* metal_fake.c: the stand-in Metal bridge (rt/cint_metal.h) for test builds of gpu-metal.
 *
 * It runs MSL module text on the host: the text is compiled as C++ with the shim directory
 * rt/tests/msl on the include path (`#include <metal_stdlib>` finds rt/tests/msl/metal_stdlib),
 * loaded with dlopen, and each dispatch calls the kernel once per thread, one at a time, in
 * descending thread order unless CINT_FAKE_ORDER is `asc` (as rt/tests/cuda_fake.c orders
 * PTX items). Buffers are host memory whose device address is their host address, so the
 * module's integer addresses are host pointers. CINT_METAL_FAKE_CXX names the C++ compiler
 * (default c++), CINT_METAL_FAKE_INCLUDE the shim directory (required), and CINT_METAL_FAKE_DIR
 * where modules are built (default /tmp). Parameter sizes come from the module's own
 * `struct <kernel>_p` block: `ulong` members are 8 bytes, `long name[11]` views 88. */
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cint_metal.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct cint_mtl {
    unsigned serial;
};

/* Libraries and pipelines start with their kind, so cint_mtl_drop releases either. */
enum { FAKE_LIB = 1, FAKE_PIPE = 2 };

typedef struct fake_lib {
    int kind;
    void *so;
    char *source;
} fake_lib;

typedef struct fake_pipe {
    int kind;
    void (*fn)(const void *, uint32_t);
} fake_pipe;

static int fail(char *why, size_t cap, const char *a, const char *b)
{
    snprintf(why, cap, "%s%s", a, b);
    return 1;
}

int cint_mtl_open(cint_mtl **out, char *name, size_t name_cap, char *why, size_t cap)
{
    if ((*out = (cint_mtl *)calloc(1u, sizeof **out)) == NULL) return fail(why, cap, "out of memory", "");
    snprintf(name, name_cap, "stand-in (rt/tests/metal_fake.c)");
    return 0;
}

void cint_mtl_close(cint_mtl *m)
{
    free(m);
}

int cint_mtl_buffer(cint_mtl *m, size_t bytes, cint_mtl_buf *out, char *why, size_t cap)
{
    void *p = NULL;
    (void)m;
    if (posix_memalign(&p, 64u, bytes) != 0) return fail(why, cap, "out of memory", "");
    memset(p, 0, bytes);
    out->handle = p;
    out->host = p;
    out->device = (uint64_t)(uintptr_t)p;
    out->bytes = bytes;
    return 0;
}

int cint_mtl_wrap(cint_mtl *m, void *host, size_t bytes, cint_mtl_buf *out, char *why, size_t cap)
{
    long page = sysconf(_SC_PAGESIZE);
    (void)m;
    if (page <= 0 || (uintptr_t)host % (uintptr_t)page != 0u || bytes % (size_t)page != 0u) {
        return fail(why, cap, "a wrapped range must be whole pages", "");
    }
    out->handle = NULL;
    out->host = host;
    out->device = (uint64_t)(uintptr_t)host;
    out->bytes = bytes;
    return 0;
}

void cint_mtl_release(cint_mtl *m, cint_mtl_buf *b)
{
    (void)m;
    free(b->handle);
    memset(b, 0, sizeof *b);
}

int cint_mtl_library(cint_mtl *m, const char *source, void **lib, char *why, size_t cap)
{
    const char *cxx = getenv("CINT_METAL_FAKE_CXX");
    const char *inc = getenv("CINT_METAL_FAKE_INCLUDE");
    const char *dir = getenv("CINT_METAL_FAKE_DIR");
    char src[512], so[512], log[512], cmd[2048];
    fake_lib *l;
    FILE *f;
    if (inc == NULL) return fail(why, cap, "CINT_METAL_FAKE_INCLUDE is not set", "");
    if (cxx == NULL) cxx = "c++";
    if (dir == NULL) dir = "/tmp";
    m->serial++;
    snprintf(src, sizeof src, "%s/cint-msl-%ld-%u.cc", dir, (long)getpid(), m->serial);
    snprintf(so, sizeof so, "%s/cint-msl-%ld-%u.so", dir, (long)getpid(), m->serial);
    snprintf(log, sizeof log, "%s/cint-msl-%ld-%u.log", dir, (long)getpid(), m->serial);
    if ((f = fopen(src, "wb")) == NULL) return fail(why, cap, "cannot write ", src);
    fputs(source, f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "%s -std=c++17 -O1 -fPIC -shared -fsigned-char -fwrapv -w -I'%s' -x c++ '%s' -o '%s' > '%s' 2>&1",
             cxx, inc, src, so, log);
    if (system(cmd) != 0) {
        size_t n = 0u;
        if ((f = fopen(log, "rb")) != NULL) {
            n = fread(why, 1u, cap - 1u, f);
            fclose(f);
        }
        why[n] = '\0';
        return 1;
    }
    l = (fake_lib *)calloc(1u, sizeof *l);
    if (l == NULL || (l->so = dlopen(so, RTLD_NOW | RTLD_LOCAL)) == NULL || (l->source = strdup(source)) == NULL) {
        if (l != NULL && l->so != NULL) dlclose(l->so);
        free(l);
        return fail(why, cap, "dlopen failed: ", so);
    }
    remove(src);
    remove(log);
    remove(so);
    l->kind = FAKE_LIB;
    *lib = l;
    return 0;
}

int cint_mtl_pipeline(cint_mtl *m, void *lib, const char *name, void **pipe, uint32_t *max_threads,
                      uint32_t *sizes, uint32_t *count, uint32_t max, char *why, size_t cap)
{
    fake_lib *l = (fake_lib *)lib;
    char head[256];
    const char *at, *end;
    fake_pipe *p;
    void *sym;
    (void)m;
    snprintf(head, sizeof head, "struct %s_p {", name);
    if ((sym = dlsym(l->so, name)) == NULL || (at = strstr(l->source, head)) == NULL ||
        (end = strstr(at, "};")) == NULL) {
        return fail(why, cap, "no kernel or parameter block named ", name);
    }
    *count = 0u;
    for (at = strchr(at, '{') + 1; at < end; at++) {
        if (*at != ';') continue;
        if (*count == max) return fail(why, cap, "too many parameters in ", name);
        sizes[(*count)++] = at[-1] == ']' ? 88u : 8u;
    }
    if ((p = (fake_pipe *)calloc(1u, sizeof *p)) == NULL) return fail(why, cap, "out of memory", "");
    p->kind = FAKE_PIPE;
    memcpy(&p->fn, &sym, sizeof sym);
    *pipe = p;
    *max_threads = 1024u;
    return 0;
}

void cint_mtl_drop(void *object)
{
    if (object == NULL) return;
    if (*(const int *)object == FAKE_LIB) {
        fake_lib *l = (fake_lib *)object;
        dlclose(l->so);
        free(l->source);
    }
    free(object);
}

int cint_mtl_dispatch(cint_mtl *m, void *pipe, const void *args, size_t bytes, uint32_t threads, uint32_t group,
                      char *why, size_t cap)
{
    const fake_pipe *p = (const fake_pipe *)pipe;
    const char *order = getenv("CINT_FAKE_ORDER");
    int asc = order != NULL && strcmp(order, "asc") == 0;
    uint32_t t;
    (void)m;
    (void)bytes;
    if (group == 0u) return fail(why, cap, "empty thread group", "");
    for (t = 0u; t < threads; t++) p->fn(args, asc ? t : threads - 1u - t);
    return 0;
}
