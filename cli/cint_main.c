/* cint_main.c: the `cint` command: `cint run` (slice 2 task 2.12), `cint build` and `cint test`
 * (task 2.15), `cint emit-c` (task 2.12a), and `cint <name>`, which runs `cint-<name>` from this
 * executable's directory (SPEC-06 3.1, BX13-15; handoff below).
 *
 *   cint run [--json] [--receipt PATH | --width-report PATH] [--rebuild] [--root DIR] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--grant LINE]... FILE.ci
 *   cint build [--json] [--receipt PATH | --width-report] [--root DIR] [--out DIR] [--lib | --app] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--frame-arena N] [FILE.ci | DIR]
 *   cint test [--json] [--receipt PATH] [--root DIR] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--grant LINE]... [FILE.ci | DIR]
 *
 * Each reads FILE.ci through the bridge reader (rt/cint_bridge.h; the identity comes from the
 * reading handle) and, breadth first, every module its imports name (SPEC-06 3.3): an import
 * `a.b` names a/b.ci under the source root, and a path no file answers is kept as an absent
 * lookup (SPEC-09 RCPT-07), for the compiler to report. The modules go to the compiler linked
 * into this executable (B1, compiler/main.ci built from S1) in dependency order, the root last,
 * through plan, compile, measure and emit per module (cint_build; SPEC-09 CINTC-05, decision
 * patch D-13), which commits the generated source to a cache directory; the host C compiler
 * builds it with the EMIT-26 flags. `cint run` runs it with the SPEC-06 1.4 defaults for
 * `cint run` (unbounded fuel, depth 256, frame arena 16 MiB: the generated main calls
 * cint_program_run) and maps its outcome to an exit status (SPEC-06 3.2, 3.4a; D-19, decision 23):
 *
 *   0 completed; 1 runtime fault; 2 compile error; 4 usage error; 5 environment failure
 *   (no host C compiler, an unreadable or refused input, output not writable); 6 `main` left
 *   with an error result (rt/OPEN.md RT-OQ-33); 7 internal error (a fault inside cintc, the
 *   host C compiler rejecting or warning on generated source, a program that ends without a
 *   CINT status, an unreadable fault, error or fuel record). 3 comes only from `cint <name>`.
 *
 * `cint build` writes the program to --out DIR (default: build under the project directory) as
 * the root module's name without .ci, and runs nothing. `cint test` runs every test block of the
 * build (SPEC-04 LS-232 to LS-240, SPEC-06 3.5): modules in path byte order, tests in source
 * order, each in its own process with a fresh context and module state and fuel 1,000,000,000
 * (SPEC-06 1.4), through a driver that calls the compiler's cg<P>_test<j> entries; it prints one
 * line per test and `<k> of <n> tests passed` on stdout (under --json, one CINT-TEST-1 object per
 * test) and exits 3 when a test fails, an error that leaves a test included (LS-315). A DIR
 * target is a project directory: its main.ci, under DIR/src when that is a directory (SPEC-06
 * 3.3, Proposed layout).
 *
 * Channels (SPEC-06 3.4a). stdout carries only the program's bytes, in binary mode,
 * flushed before a fault is reported and before exit. stderr carries the diagnostics in
 * SPEC-04 LS-276 form, the fault in SPEC-06 8.4 form, the error result of `main` as one line
 * `error: <set>.<value> (tag <n>)`, and this tool's own errors; with --json every stderr line is
 * one canonical JSON object: CINT-DIAG-1, CINT-FAULT-1, CINT-ERROR-1, or CINT-TOOL-1
 * (SPEC-06 15). The host C compiler's output goes to a log in the cache directory: --cache DIR, else
 * CINT_CACHE, else the platform cache directory, never the toolchain's tree (cli/cint_cache.c). A receipt
 * (kind `run`, `build` or `test`, D-16) is written only to --receipt PATH, followed by the line
 * `receipt: PATH` on stderr unless --json is given.
 *
 * Without --root, FILE's directory is the project root and its name the module path; with
 * --root DIR, FILE is the module path under DIR (CINTC-12). The toolchain file (default:
 * cint.toolchain beside this executable, symlinks resolved) is written by tools/cint_bootstrap.py.
 * An import of one segment (`import fs;`) whose path is absent under the source root is probed
 * under the standard library root, --stdlib DIR or by default `lib` beside this executable,
 * where tools/cint_bootstrap.py copies the repository's lib/ (SPEC-07 SEC-CAP-13, ruling
 * OQ-303; rt/OPEN.md RT-OQ-71). A project module of that name shadows it. The receipt records
 * both probes (SPEC-09 RCPT-07): `identity.lookups` holds `<path>: false` beside
 * `stdlib:<path>: true` and `identity.source.files` the module under `stdlib:<path>`, so a
 * receipt identity names no host directory. Multi-segment imports and the root module never
 * probe it; without a standard library root each import probes one path, as before.
 * `cint emit-c [--json] --root DIR --out DIR [--toolchain FILE] MODULE.ci...` (task 2.12a) builds
 * the modules, given in dependency order (D-13; the root last), with each project module they
 * import that the list leaves out read from --root and placed before its first importer as
 * `cint build` finds it (issue #511), through cint_build and commits the output set (C per
 * module, the D-2 program file, MANIFEST) to the stage directory <out>.stage-<N> beside DIR,
 * which <out>/MANIFEST.ref names (SPEC-09 CINTC-06); N changes from build to build, so a reader
 * takes the set from MANIFEST.ref.
 * No stdout; each diagnostic names its module. Exit 0, 2, 4, 5 or 7 as above. `cint --version`
 * prints the tool version, the compiler source identity and the runtime contract (issue #503).
 *
 * --width-report (games G3, rt/OPEN.md RT-OQ-64) compiles the program's C with CINT_WIDTH_REPORT
 * and cint_program_run_args renamed (rt/cint_wide.h section 2), so that the program writes its
 * CINT-WIDTH-1 report (rt/cint_wide.h section 2) to stderr when it ends; `run` moves it to PATH.
 * It takes no --receipt or --lib.
 *
 * --grant LINE (SPEC-06 3.2, ruling OQ-300; I/O services lane U5, rt/OPEN.md RT-OQ-74), on run
 * and test, repeated for each grant: the canonical capability text of SPEC-07 SEC-CAP-6 and,
 * for a path capability, `=` and the host directory its root maps to (`fs.read:/data=/tmp/d`).
 * Each is passed to the program (or the test driver) as `--grant LINE` after its record
 * destinations, and the runtime grants it at context creation; a line the runtime refuses ends
 * the program with exit status 4. When a line names `console.input`, the program inherits this
 * process's stdin in place of the null device. A built executable takes the same arguments.
 *
 * A run with no --receipt and no --width-report reuses the program an earlier run compiled from
 * the same modules, cint and toolchain, and compiles nothing (OQ-313; cli/cint_cache.c);
 * --rebuild compiles anyway and replaces the kept program.
 *
 * Receipt and JSON writing live in cli/cint_receipt.c, module discovery (the import scan, the
 * standard library root, the source snapshot) in cli/cint_discover.c, the toolchain file and the
 * run cache in cli/cint_cache.c, the message and note of a compile diagnostic in cli/cint_diag.c,
 * and the state all five share in cli/cint_receipt.h (decision 26; SPEC-09 4.2 rows). */
#define _CRT_SECURE_NO_WARNINGS 1
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cint_bridge.h"
#include "cint_proc.h"
#include "cint_receipt.h"

extern const cint_module_info cm_4_main;
cint_status cx_4_main_6_digest(cint_ctx *ctx, int64_t fuel, cint_view p_data, cint_view p_hash, int64_t *result);

int json_mode;

/* ------------------------------------------------------------------------- */
/* State.                                                                     */

cli_state g;

cint_compiler_diag g_diag[CINT_BRIDGE_DIAG_ROWS];
static uint8_t g_faults[CINT_BRIDGE_FAULT_BYTES];
static char *g_diag_paths[CINT_BRIDGE_DIAG_ROWS];

static bool keep_diag_path(void *user, int64_t row, const uint8_t *bytes, size_t len)
{
    char **paths = user;
    if (row < 1 || row >= CINT_BRIDGE_DIAG_ROWS || len == SIZE_MAX || memchr(bytes, 0, len) != NULL) return false;
    char *copy = malloc(len + 1);
    if (copy == NULL) return false;
    memcpy(copy, bytes, len);
    copy[len] = '\0';
    free(paths[row]);
    paths[row] = copy;
    return true;
}

static void free_diag_paths(void)
{
    for (int i = 0; i < CINT_BRIDGE_DIAG_ROWS; i++) {
        free(g_diag_paths[i]);
        g_diag_paths[i] = NULL;
    }
}

static const char USAGE[] =
    "usage: cint [--json] run [--receipt PATH | --width-report PATH] [--rebuild] [--root DIR] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--grant LINE]... [--frame-arena N] FILE.ci [-- ARG...]\n"
    "       cint [--json] build [--receipt PATH | --width-report] [--root DIR] [--out DIR] [--lib | --app] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--frame-arena N] [FILE.ci | DIR]\n"
    "       cint [--json] test [--receipt PATH] [--root DIR] [--stdlib DIR] [--toolchain FILE] [--simd BODY] [--cache DIR] [--grant LINE]... [FILE.ci | DIR]\n"
    "       cint [--json] emit-c|emit-qbe --root DIR --out DIR [--stdlib DIR] [--toolchain FILE] [--backend cpu-c17-spec] MODULE.ci...\n"
    "       cint [--json] NAME [ARG...]: runs cint-NAME from cint's directory, as cint debug or cint workbench\n"
    "       cint [--json] --version | --help\n"
    "--simd requires the body selected by tools/cint_bootstrap.py --simd BODY.\n";

static int usage(const char *why)
{
    if (!json_mode) fputs(USAGE, stderr);
    return tool_error(CINT_EXIT_USAGE, NULL, 0, NULL, "%s", why);
}

/* `--frame-arena N` (SPEC-06 3.4; OQ-308, rt/OPEN.md RT-OQ-78): digits with no sign or leading zero, 1 to 2^50 - 1,
 * as rt/cint_program.c frame_arena_value reads them, so the receipt's frame_arena_bytes is an exact JSON number. */
static int64_t arena_count(const char *text)
{
    int64_t v = text[0] >= '1' && text[0] <= '9' ? 0 : -1;
    for (; v >= 0 && *text != '\0'; text++)
        v = *text >= '0' && *text <= '9' && v <= ((((int64_t)1 << 50) - 1) - (*text - '0')) / 10 ? v * 10 + (*text - '0') : -1;
    return v > 0 ? v : 0;   /* 0: not a count */
}

int read_file(const char *path, uint8_t **bytes, size_t *len)
{
    FILE *f = cli_fopen(path, "rb");
    sbuf b = {0};
    char buf[65536];
    size_t got;
    if (f == NULL) return -1;
    sb_put(&b, "", 0u);
    while ((got = fread(buf, 1, sizeof buf, f)) > 0u) sb_put(&b, buf, got);
    int failed = ferror(f);
    fclose(f);
    if (failed) { free(b.p); return -1; }
    *bytes = (uint8_t *)b.p;
    *len = b.n;
    return 0;
}

char *dup_s(const char *s)
{
    size_t n = strlen(s) + 1u;
    char *d = malloc(n);
    return d != NULL ? memcpy(d, s, n) : NULL;
}

char *join(const char *a, const char *b)
{
    sbuf s = {0};
    sb_s(&s, a);
    sb_s(&s, SEP);
    sb_s(&s, b);
    return s.p;
}

const char *basename_utf8(const char *path)
{
    const char *name = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\') name = p + 1;
    }
    return name;
}

/* ------------------------------------------------------------------------- */
/* Digests: the `digest` export of compiler/main.ci (compiler/sha256.ci).     */

static cint_view u8_view(void *p, int64_t n, uint8_t perm)
{
    cint_view v;
    memset(&v, 0, sizeof v);
    if (cint_buffer_register_bytes(g.ctx, n > 0 ? p : NULL, n, perm, &v.buffer) != CINT_OK) v.buffer = 0u;
    v.generation = CINT_BUFFER_GENERATION_FIRST;
    v.type.code = CINT_TAG_U8;
    v.rank = 1u;
    v.perm = perm;
    v.shape[0] = n;
    v.stride[0] = 1;
    return v;
}

int digest(const uint8_t *data, size_t n, char hex[65])
{
    uint8_t hash[32];
    int64_t result = -1;
    cint_view vd = u8_view((void *)(uintptr_t)data, (int64_t)n, CINT_VIEW_READ);
    cint_view vh = u8_view(hash, 32, CINT_VIEW_WRITE);
    cint_status st = cx_4_main_6_digest(g.ctx, CINT_FUEL_UNBOUNDED, vd, vh, &result);
    (void)cint_buffer_release(g.ctx, vd.buffer);
    (void)cint_buffer_release(g.ctx, vh.buffer);
    if (st != CINT_OK || result != 0) return -1;
    for (int i = 0; i < 32; i++) (void)snprintf(hex + 2 * i, 3, "%02x", (unsigned)hash[i]);
    return 0;
}

/* A file is hashed with the runtime's SHA-256, as the bridge hashes MANIFEST: through the
 * `digest` export, the check of this executable in ready() took 3.4 s of every command. */
int digest_file(const char *path, char hex[65])
{
    uint8_t *bytes, hash[32];
    size_t len;
    if (read_file(path, &bytes, &len) != 0) return -1;
    cint_sha256(bytes, len, hash);
    free(bytes);
    for (int i = 0; i < 32; i++) (void)snprintf(hex + 2 * i, 3, "%02x", (unsigned)hash[i]);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Discovery by imports (SPEC-06 3.3, SPEC-09 RCPT-07).                       */

/* Blanks and comments from s[i] (block comments nest, SPEC-04 LS-14). */
size_t blank(const uint8_t *s, size_t n, size_t i)
{
    for (;;) {
        if (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
            i++;
        } else if (i + 1u < n && s[i] == '/' && s[i + 1u] == '/') {
            while (i < n && s[i] != '\n' && s[i] != '\r') i++;
        } else if (i + 1u < n && s[i] == '/' && s[i + 1u] == '*') {
            size_t depth = 0u;
            do {
                if (i + 1u >= n) return n;
                if (s[i] == '/' && s[i + 1u] == '*') { depth++; i += 2u; }
                else if (s[i] == '*' && s[i + 1u] == '/') { depth--; i += 2u; }
                else i++;
            } while (depth > 0u);
        } else {
            return i;
        }
    }
}

/* The length of the ASCII identifier at s[i]; 0 for none, and when a non-ASCII byte continues it. */
size_t ident(const uint8_t *s, size_t n, size_t i)
{
    size_t k = i;
    while (k < n && (s[k] == '_' || ((s[k] | 32u) >= 'a' && (s[k] | 32u) <= 'z') || (k > i && s[k] >= '0' && s[k] <= '9'))) k++;
    return k < n && s[k] >= 0x80u ? 0u : k - i;
}

int word(const uint8_t *s, size_t n, size_t i, const char *w)
{
    return ident(s, n, i) == strlen(w) && memcmp(s + i, w, strlen(w)) == 0;
}

/* ------------------------------------------------------------------------- */
/* Canonical fault records (SPEC-01 IM-149 v2, run-time kind).                */

const char *const CODE_NAMES[14] = {"", "E_OVERFLOW", "E_DIV_ZERO", "E_BOUNDS", "E_SHAPE", "E_SHIFT",
                                    "E_NARROW", "E_ALIAS", "E_STALE_HANDLE", "E_FUEL", "E_UNSUPPORTED",
                                    "E_DOMAIN", "E_DEPTH", "E_ASSERT"};
static const char *const CODE_TEXT[14] = {"", "the exact result is outside the type's range", "division by zero",
                                          "index out of bounds", "shapes do not match", "shift count outside 0..w-1",
                                          "the value does not fit the destination type", "views overlap",
                                          "stale handle", "fuel allowance exhausted",
                                          "not supported by this backend", "operand outside the operation's domain",
                                          "call depth limit exceeded", "assertion failed"};

typedef struct rd {
    const uint8_t *p;
    size_t n, at;
    int bad;
} rd;

static uint64_t rd_u(rd *r, unsigned k)
{
    uint64_t v = 0;
    if (r->bad || r->n - r->at < k) { r->bad = 1; return 0; }
    for (unsigned i = 0; i < k; i++) v |= (uint64_t)r->p[r->at + i] << (8u * i);
    r->at += k;
    return v;
}

static int rd_flag(rd *r)
{
    uint64_t v = rd_u(r, 1);
    if (v > 1u) r->bad = 1;
    return (int)v;
}

static const uint8_t *rd_take(rd *r, uint64_t k)
{
    const uint8_t *p = r->p + r->at;
    if (r->bad || r->n - r->at < k) { r->bad = 1; return NULL; }
    r->at += (size_t)k;
    return p;
}

static void rd_value(rd *r, fvalue *v, unsigned zmax)
{
    size_t start = r->at;
    unsigned tag = (unsigned)rd_u(r, 1);
    if (tag == CINT_TAG_Z) {
        uint64_t n = rd_u(r, 4);
        if (n > zmax) r->bad = 1;
        const uint8_t *p = rd_take(r, n);
        if (p != NULL && ((n == 1u && p[0] == 0u) ||
            (n >= 2u && ((p[n - 1u] == 0u && p[n - 2u] < 0x80u) ||
                        (p[n - 1u] == 0xffu && p[n - 2u] >= 0x80u))))) {
            r->bad = 1;
        }
    } else if (tag == CINT_TAG_BOOL || (tag >= 0x11u && tag <= 0x18u) ||
               (tag >= 0x21u && tag <= 0x28u)) {
        const uint8_t *p = rd_take(r, tag == CINT_TAG_BOOL ? 1u : 1u << ((tag & 0x0Fu) - 1u));
        if (p != NULL && tag == CINT_TAG_BOOL && *p > 1u) r->bad = 1;
    } else if (tag == 0x41u || tag == 0x42u || tag == 0x45u) {   /* T1, T27, T2 (SPEC-05 TR-T27-6): I8, I64, I8 */
        const uint8_t *p = rd_take(r, tag == 0x42u ? 8u : 1u);
        uint64_t bits = 0u, lim = tag == 0x41u ? 1u : tag == 0x45u ? 4u : UINT64_C(3812798742493);
        for (unsigned i = 0u; p != NULL && i < (tag == 0x42u ? 8u : 1u); i++) bits |= (uint64_t)p[i] << (8u * i);
        if (p != NULL && tag != 0x42u && (bits & 0x80u) != 0u) bits |= ~UINT64_C(0xff);
        if (p != NULL && bits + lim > 2u * lim) r->bad = 1;
    } else if (tag == 0x31u) {   /* fixed point (IM-146 tag 31): the storage tag, f as U16, the raw integer */
        unsigned st = (unsigned)rd_u(r, 1), f = (unsigned)rd_u(r, 2);
        if (st < 0x11u || st > 0x15u || f >= 8u << ((st & 0x0Fu) - 1u)) r->bad = 1;
        else (void)rd_take(r, (uint64_t)1u << ((st & 0x0Fu) - 1u));
    } else r->bad = 1;
    if (!r->bad) {
        v->len = (uint16_t)(r->at - start);
        memcpy(v->bytes, r->p + start, r->at - start);
    }
}

static int valid_utf8(const char *s, size_t n)
{
    if (s == NULL) return 0;
    for (size_t i = 0; i < n;) {
        unsigned c = (unsigned char)s[i++], u, k;
        if (c < 0x80u) continue;
        if (c >= 0xc2u && c <= 0xdfu) { k = 1u; u = c & 0x1fu; }
        else if (c >= 0xe0u && c <= 0xefu) { k = 2u; u = c & 0x0fu; }
        else if (c >= 0xf0u && c <= 0xf4u) { k = 3u; u = c & 7u; }
        else return 0;
        if (n - i < k) return 0;
        for (unsigned j = 0; j < k; j++) {
            unsigned d = (unsigned char)s[i++];
            if ((d & 0xc0u) != 0x80u) return 0;
            u = (u << 6) | (d & 0x3fu);
        }
        if ((k == 2u && u < 0x800u) || (k == 3u && u < 0x10000u) ||
            (u >= 0xd800u && u <= 0xdfffu) || u > 0x10ffffu) return 0;
    }
    return 1;
}

static void rd_pos(rd *r, fpos *p)
{
    p->path_len = (uint32_t)rd_u(r, 4);
    if (p->path_len == 0u || p->path_len > CINT_FAULT_MAX_PATH) r->bad = 1;
    p->path = (const char *)rd_take(r, p->path_len);
    if (!valid_utf8(p->path, p->path_len)) r->bad = 1;
    p->line = (uint32_t)rd_u(r, 4);
    p->column = (uint32_t)rd_u(r, 4);
    if (p->line == 0u || p->column == 0u) r->bad = 1;
}

/* The version a run-time record of `op` is written in: 3 for dot.checked.i1024.<R>, 2 for any
 * other (SPEC-01 IM-149; BX15-07 C). It is spelled out, as pin 1's cint_rt.h has no
 * cint_fault_version; the CLI builds against pin 1's header (cint-stage floor). */
static unsigned fault_version(const char *op, size_t len)
{
    static const char dot[] = "dot.checked.i1024.";
    return len > sizeof dot - 1u && memcmp(op, dot, sizeof dot - 1u) == 0 ? 3u : 2u;
}

/* Trailing bytes are allowed only in a compile-time slot of the faults table. A record
 * is of version 2, or of version 3 when it is a run-time record of dot.checked.i1024.<R>,
 * whose Z holds up to 264 bytes rather than 257 (SPEC-01 IM-108, IM-148, IM-149). */
int decode_fault(const uint8_t *data, size_t n, frec *f, int trailing)
{
    static const char v2[] = "cint-core-1/fault/v2", v3[] = "cint-core-1/fault/v3";
    rd r = {data, n, 0, 0};
    uint64_t len;
    const uint8_t *s;
    unsigned version, zmax;
    memset(f, 0, sizeof *f);
    len = rd_u(&r, 4);
    s = rd_take(&r, len);
    if (s == NULL || len != sizeof v2 - 1u) return -1;
    version = memcmp(s, v2, sizeof v2 - 1u) == 0 ? 2u : memcmp(s, v3, sizeof v3 - 1u) == 0 ? 3u : 0u;
    if (version == 0u || (version == 3u && trailing)) return -1;
    zmax = version == 3u ? 264u : 257u;
    f->code = (unsigned)rd_u(&r, 2);
    len = rd_u(&r, 4);
    s = rd_take(&r, len);
    if (f->code == 0u || f->code > 13u || s == NULL || len == 0u || len > 64u) return -1;
    memcpy(f->op, s, (size_t)len);
    for (size_t i = 0; i < len; i++) {
        unsigned c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_')) return -1;
    }
    if (!trailing && fault_version(f->op, (size_t)len) != version) return -1;
    if ((f->nop = (uint32_t)rd_u(&r, 4)) > CINT_FAULT_MAX_OPERANDS) return -1;
    for (uint32_t i = 0; i < f->nop; i++) rd_value(&r, &f->opnd[i], trailing ? 513u : zmax);
    if ((f->has_exact = rd_flag(&r)) != 0) {
        rd_value(&r, &f->exact, trailing ? 528u : zmax);
        if (f->exact.bytes[0] != CINT_TAG_Z) r.bad = 1;
    }
    if ((f->has_limit = rd_flag(&r)) != 0) rd_value(&r, &f->limit, zmax);
    rd_pos(&r, &f->pos);
    if ((f->has_rev = rd_flag(&r)) != 0 && (s = rd_take(&r, 32)) != NULL) memcpy(f->rev, s, 32);
    if ((f->has_map = rd_flag(&r)) != 0 && (s = rd_take(&r, 32)) != NULL) memcpy(f->map, s, 32);
    if ((f->has_addr = rd_flag(&r)) != 0) {
        f->kernel_len = (uint32_t)rd_u(&r, 4);
        f->kernel = (const char *)rd_take(&r, f->kernel_len);
        if (!valid_utf8(f->kernel, f->kernel_len)) r.bad = 1;
        uint64_t u = rd_u(&r, 8);
        memcpy(&f->dispatch, &u, sizeof u);
        f->phase = (uint32_t)rd_u(&r, 1);
        if (f->phase > 2u) r.bad = 1;
        if ((f->has_item = rd_flag(&r)) != 0) {
            if (f->phase != 1u) r.bad = 1;
            u = rd_u(&r, 8);
            memcpy(&f->item, &u, sizeof u);
            u = rd_u(&r, 8);
            memcpy(&f->step, &u, sizeof u);
        }
    }
    if ((f->nstack = (uint32_t)rd_u(&r, 4)) > CINT_RT_MAX_DEPTH) return -1;
    for (uint32_t i = 0; i < f->nstack; i++) rd_pos(&r, &f->stack[i]);
    return r.bad || (r.at != r.n && !trailing) ? -1 : 0;
}

/* "I64 42" -> {"t":"I64","v":"42"} */
size_t value_text(const fvalue *v, char text[1700], int with_type)
{
    unsigned tag = v->bytes[0];
    size_t n = v->len - 1u, off = 1u, at = 0u, nd = 0u;
    uint8_t mag[528];
    char digits[1600];
    int negative;
    if (tag == CINT_TAG_BOOL) {
        (void)snprintf(text, 1700, "%s%s", with_type ? "Bool " : "", v->bytes[1] ? "true" : "false");
        return strlen(text);
    }
    if (tag == CINT_TAG_Z) {
        n = v->len - 5u;
        off = 5u;
        if (with_type) {
            memcpy(text, "Z ", 2u);
            at = 2u;
        }
    } else if (tag == 0x31u) {   /* "Q16.16 raw 98304" (BX15-03 A): the raw integer of the storage */
        unsigned f = (unsigned)v->bytes[2] | (unsigned)v->bytes[3] << 8;
        n = v->len - 4u;
        off = 4u;
        if (with_type) at = (size_t)snprintf(text, 1700, "Q%u.%u ", (unsigned)(8u * n) - f, f);
        memcpy(text + at, "raw ", 4u);
        at += 4u;
    } else if (tag == 0x41u || tag == 0x42u || tag == 0x45u) {   /* "T27 3812798742493": the carrier's value */
        if (with_type) at = (size_t)snprintf(text, 1700, "%s ", tag == 0x41u ? "T1" : tag == 0x45u ? "T2" : "T27");
    } else if (with_type) {
        int k = snprintf(text, 1700, "%c%u ", tag < 0x20u ? 'I' : 'U', 8u << ((tag & 15u) - 1u));
        at = (size_t)k;
    }
    negative = n > 0u && (tag == CINT_TAG_Z || tag < 0x20u || tag == 0x31u || (tag & 0xf0u) == 0x40u) &&
               (v->bytes[off + n - 1u] & 0x80u) != 0u;
    memcpy(mag, v->bytes + off, n);
    for (unsigned i = 0, carry = 1u; negative && i < n; i++) {   /* the magnitude of a negative value */
        unsigned u = (unsigned)(uint8_t)~mag[i] + carry;
        mag[i] = (uint8_t)u;
        carry = u >> 8;
    }
    if (negative) text[at++] = '-';
    for (int more = 1; more;) {
        unsigned rem = 0u;
        more = 0;
        for (size_t i = n; i > 0u; i--) {
            unsigned u = rem * 256u + mag[i - 1u];
            mag[i - 1u] = (uint8_t)(u / 10u);
            rem = u % 10u;
            more = more || mag[i - 1u] != 0u;
        }
        digits[nd++] = (char)('0' + rem);
    }
    while (nd > 0u) text[at++] = digits[--nd];
    text[at] = '\0';
    return at;
}

/* ------------------------------------------------------------------------- */
/* Human forms (SPEC-04 LS-276, SPEC-06 8.4).                                 */

/* The source excerpt of LS-276 when `path` is a module read: the line, then carets
 * under the column (tabs kept, so they align at any tab width), then `label`. */
static void excerpt(sbuf *b, const char *path, size_t path_len, uint32_t line, uint32_t column, const char *label)
{
    const cli_module *m = NULL;
    for (int i = 0; i < g.nmods; i++) {
        if (g.mods[i].src != NULL && strlen(g.mods[i].rel) == path_len && memcmp(g.mods[i].rel, path, path_len) == 0) m = &g.mods[i];
    }
    if (m == NULL || line == 0u) return;
    const char *s = (const char *)m->src, *end = s + m->len, *e;
    uint32_t k = 1, col = 1;
    int w = line >= 100000u ? 6 : line >= 10000u ? 5 : line >= 1000u ? 4 : line >= 100u ? 3 : 2;
    while (s < end && k < line) k += *s++ == '\n';
    if (k != line || s > end) return;
    for (e = s; e < end && *e != '\n' && *e != '\r'; e++) {}
    sb_f(b, "%*s |\n%*u | ", w, "", w, (unsigned)line);
    sb_put(b, s, (size_t)(e - s));
    sb_f(b, "\n%*s | ", w, "");
    for (; s < e && col < column; s++) {
        if (((unsigned char)*s & 0xC0u) == 0x80u) continue;  /* a continuation byte: columns count scalar values (DIAG-01) */
        sb_s(b, *s == '\t' ? "\t" : " ");
        col++;
    }
    sb_f(b, "^%s%s\n%*s |\n", label[0] != '\0' ? " " : "", label, w, "");
}

static void human_fault(sbuf *b, const frec *f, int64_t fuel)
{
    char text[1700];
    sb_f(b, "fault[%s]: %s\n  --> ", CODE_NAMES[f->code], CODE_TEXT[f->code]);
    sb_put(b, f->pos.path, f->pos.path_len);
    sb_f(b, ":%u:%u\n", (unsigned)f->pos.line, (unsigned)f->pos.column);
    excerpt(b, f->pos.path, f->pos.path_len, f->pos.line, f->pos.column, f->op);
    sb_f(b, "   = operation: %s\n", f->op);
    sb_f(b, "   = operand-count: %u\n", (unsigned)f->nop);
    for (uint32_t i = 0; i < f->nop; i++) {
        (void)value_text(&f->opnd[i], text, 1);
        sb_f(b, "   = operand: %s\n", text);
    }
    if (f->has_exact) (void)value_text(&f->exact, text, 0);
    sb_f(b, "   = exact:   %s\n", f->has_exact ? text : "none");
    if (f->has_limit) (void)value_text(&f->limit, text, 1);
    sb_f(b, "   = limit:   %s\n   = revision: ", f->has_limit ? text : "none");
    if (f->has_rev) sb_hex(b, f->rev, 32);
    else sb_s(b, "none");
    sb_s(b, "\n   = source-map: ");
    if (f->has_map) sb_hex(b, f->map, 32);
    else sb_s(b, "none");
    sb_s(b, "\n   = address: ");
    if (f->has_addr) {
        sb_put(b, f->kernel, f->kernel_len);
        sb_f(b, ", dispatch %lld, phase %u", (long long)f->dispatch, (unsigned)f->phase);
        if (f->has_item) sb_f(b, ", work-item %lld, step %lld", (long long)f->item, (long long)f->step);
        else sb_s(b, ", work-item none, step none");
    } else sb_s(b, "none");
    sb_f(b, "\n   = stack-depth: %u\n", (unsigned)f->nstack);
    for (uint32_t i = 0; i < f->nstack; i++) {
        sb_s(b, "   = called from: ");
        sb_put(b, f->stack[i].path, f->stack[i].path_len);
        sb_f(b, ":%u:%u\n", (unsigned)f->stack[i].line, (unsigned)f->stack[i].column);
    }
    if (fuel >= 0) sb_f(b, "   = fuel-consumed: %lld (not part of the fault record)\n", (long long)fuel);
    sb_s(b, g.mode == MODE_TEST ? "   = state: the test stopped; its output is not shown\n"
                                : "   = state: the program stopped; stdout holds what it wrote before the fault\n");
}

/* The module a diagnostic belongs to: its reported path, else its module in the build manifest
 * (g.order: emit-c's manifest, or the dependency order), else the root module. */
#define dfile(d) (g_diag_paths[(d) - g_diag] != NULL ? g_diag_paths[(d) - g_diag] : \
    (d)->module >= 0 && (d)->module < g.norder ? g.order[(d)->module] : g.rel)

/* Compile diagnostics in LS-282 order (the compiler retains them sorted). */
void report_diags(sbuf *receipt)
{
    int64_t count = g_diag[0].detail[0], rest = g_diag[0].detail[1];
    sbuf b = {0};
    char note[1400], text[200];
    for (int64_t k = 1; k <= count && k < CINT_BRIDGE_DIAG_ROWS; k++) {
        const cint_compiler_diag *d = &g_diag[k];
        /* C6001 and C6002 carry their compile-time fault in a faults-table slot (CINTC-14). */
        frec f;
        int fault = (d->code == 6001 || d->code == 6002) && d->detail[2] >= 0 &&
                    d->detail[2] <= CINT_BRIDGE_FAULT_BYTES - 2372 &&
                    decode_fault(g_faults + d->detail[2], 2372u, &f, 1) == 0;
        sbuf *o = receipt != NULL ? receipt : &b;
        if (receipt != NULL || json_mode) {
            if (receipt != NULL && k > 1) sb_s(o, ",");
            sb_jdiag(o, d, fault ? &f : NULL, dfile(d), receipt != NULL ? NULL : diag_text(d, dfile(d), text, sizeof text),
                     receipt == NULL && diag_note(d, dfile(d), note, sizeof note) ? note : NULL);
            continue;
        }
        sb_f(&b, "error[C%04lld]: %s\n  --> %s:%lld:%lld\n", (long long)d->code, diag_text(d, dfile(d), text, sizeof text), dfile(d),
             (long long)d->line, (long long)d->column);
        excerpt(&b, dfile(d), strlen(dfile(d)), (uint32_t)d->line, (uint32_t)d->column, "");
        if (fault) human_fault(&b, &f, -1);
        if (diag_note(d, dfile(d), note, sizeof note)) sb_f(&b, "   = note: %s\n", note);
    }
    if (receipt == NULL) {
        if (rest > 0 && !json_mode) sb_f(&b, "%lld more errors not shown (SPEC-04 LS-282)\n", (long long)rest);
        if (b.p != NULL) fputs(b.p, stderr);
        fflush(stderr);
    }
    free(b.p);
}

/* ------------------------------------------------------------------------- */
/* The run.                                                                   */

static int relay(void *user, const uint8_t *bytes, size_t len)
{
    run_out *o = user;
    if (fwrite(bytes, 1, len, stdout) != len || fflush(stdout) != 0) { o->failed = 1; return 1; }
    if (o->keep) sb_put(&o->bytes, bytes, len);
    return 0;
}

int64_t now_ns(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return 0;
    return (int64_t)ts.tv_sec * 1000000000 + (int64_t)ts.tv_nsec;
}

static int read_outset(const char *out, outset *o)
{
    uint8_t *ref, *man;
    size_t len, mlen;
    char *mpath, *line, *next;
    char *ref_path = join(out, "MANIFEST.ref");
    memset(o, 0, sizeof *o);
    int bad = read_file(ref_path, &ref, &len) != 0 || len == 0u || len >= 256u || strchr((char *)ref, ' ') == NULL;
    free(ref_path);
    if (bad) return -1;
    *strchr((char *)ref, ' ') = '\0';
    (void)snprintf(o->stage, sizeof o->stage, "%s" SEP "..%s%s", out, SEP, (char *)ref);
    free(ref);
    mpath = join(o->stage, "MANIFEST");
    bad = read_file(mpath, &man, &mlen) != 0 || digest(man, mlen, o->manifest_hex) != 0;
    free(mpath);
    if (bad) return -1;
    for (line = strchr((char *)man, '\n'); line != NULL; line = next) {
        char *sp, **rel;
        if ((next = strchr(++line, '\n')) != NULL) *next = '\0';
        if ((sp = strrchr(line, ' ')) != NULL && sp[1] != '\0' &&
            (rel = realloc(o->rel, (o->n + 1u) * sizeof *rel)) != NULL) {
            o->rel = rel;
            o->rel[o->n++] = dup_s(sp + 1);
        }
    }
    free(man);
    return o->n > 0u ? 0 : -1;
}

/* The program's or test's records and stderr, in the run directory. */
static char *fpath, *epath, *upath;

/* The fuel record at upath (rt/cint_rt.h CINT_FUEL_RECORD_DOMAIN): the domain string, U32
 * length first, then fuel consumed as a non-negative I64, little-endian. 1, with *fuel, when
 * it reads; 0 otherwise. */
static int read_fuel(int64_t *fuel)
{
    static const char domain[] = "cint-core-1/fuel-consumed/v1";
    const size_t d = sizeof domain - 1u;
    uint8_t *data = NULL;
    size_t n = 0u;
    uint64_t v = 0u;
    int ok = read_file(upath, &data, &n) == 0 && n == 4u + d + 8u && data[0] == (uint8_t)d && data[1] == 0u &&
             data[2] == 0u && data[3] == 0u && memcmp(data + 4, domain, d) == 0;
    for (size_t i = 0; ok && i < 8u; i++) v |= (uint64_t)data[4u + d + i] << (8u * i);
    free(data);
    if (!ok || v > (uint64_t)INT64_MAX) return 0;
    *fuel = (int64_t)v;
    return 1;
}

/* A U32 length and a name of SPEC-09 CONF-11 rule 12: identifiers joined by at most `dots` dots. */
static const char *rd_name(rd *r, int *len, unsigned dots)
{
    uint64_t k = rd_u(r, 4);
    const char *s = (const char *)rd_take(r, k);
    int start = 1;
    *len = s != NULL && k <= INT32_MAX ? (int)k : 0;
    for (int i = 0; i < *len; i++) {
        int c = (unsigned char)s[i], letter = ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_';
        if (c == '.' ? start || dots-- == 0u : !letter && (start || c < '0' || c > '9')) r->bad = 1;
        start = c == '.';
    }
    if (start) r->bad = 1;
    return s;
}

/* The program's error record (rt/OPEN.md RT-OQ-33; its domain is spelled out, as pin 1's cint_rt.h has no
 * CINT_ERROR_RECORD_DOMAIN): the domain, the set's and the value's names, the tag code of U8 to U64 and a
 * tag of that type other than 0, nothing after. The CLI builds against pin 1's header (cint-stage floor). */
static int decode_error(const uint8_t *data, size_t n, cli_error *e)
{
    static const char domain[] = "cint-core-1/error-result/v1", *const types[4] = {"U8", "U16", "U32", "U64"};
    rd r = {data, n, 0u, 0};
    const uint8_t *d = rd_u(&r, 4) == sizeof domain - 1u ? rd_take(&r, sizeof domain - 1u) : NULL;
    e->set = rd_name(&r, &e->set_len, ~0u);
    e->value = rd_name(&r, &e->value_len, 1u);
    uint64_t k = rd_u(&r, 4) - (uint64_t)CINT_TAG_U8;
    e->tag = rd_u(&r, 8);
    if (d == NULL || memcmp(d, domain, sizeof domain - 1u) != 0 || r.bad || r.at != n || k > 3u || e->tag == 0u ||
        (k < 3u && e->tag >> (8u << k) != 0u)) return -1;
    e->type = types[k];
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Tests (SPEC-04 LS-232 to LS-240, SPEC-06 3.5).                             */

/* The bytes of a string literal's body; the compiler has checked its escapes (SPEC-04 3.8). */
size_t unescape(const uint8_t *s, size_t n, char *out)
{
    static const unsigned lead[4] = {0x00u, 0xC0u, 0xE0u, 0xF0u};
    size_t o = 0u;
    for (size_t i = 0u; i < n; i++) {
        unsigned c = s[i], v = 0u, k = 0u;
        if (c != '\\' || i + 1u >= n) {
            out[o++] = (char)c;
            continue;
        }
        c = s[++i];
        if (c != 'x' && c != 'u') {
            out[o++] = (char)(c == 'n' ? 10u : c == 'r' ? 13u : c == 't' ? 9u : c == '0' ? 0u : c);
            continue;
        }
        for (i += c == 'u' ? 2u : 1u; i < n && s[i] != '}' && (c == 'u' || k < 2u); i++, k++) {
            v = v * 16u + (s[i] <= '9' ? s[i] - 48u : (s[i] | 32u) - 87u);
        }
        i -= c == 'x' ? 1u : 0u;
        k = v < 0x80u ? 0u : v < 0x800u ? 1u : v < 0x10000u ? 2u : 3u;
        out[o++] = (char)(lead[k] | (v >> (6u * k)));
        while (k-- > 0u) out[o++] = (char)(0x80u | ((v >> (6u * k)) & 0x3Fu));
    }
    return o;
}

/* Reads the header of the test whose `test` token is at s[i]: its name, and expect_fault with
 * an optional `at N` (SPEC-04 LS-236, LS-240). The compiler has accepted it. Zero on success. */
static int test_header(const uint8_t *s, size_t n, size_t i, cli_test *t)
{
    if (!word(s, n, i, "test") || (i = blank(s, n, i + 4u)) >= n || s[i] != '"') return -1;
    t->spelling = s + i;
    for (i++; i < n && s[i] != '"'; i++) i += (size_t)(s[i] == '\\');
    t->spelling_len = (size_t)(s + i + 1 - t->spelling);
    i = blank(s, n, i + 1u);
    t->at = -1;
    if (word(s, n, i, "expect_fault")) {
        i = blank(s, n, i + 12u);
        size_t k = ident(s, n, i);
        for (unsigned c = 1u; c < 14u; c++) {
            if (strlen(CODE_NAMES[c]) == k && memcmp(s + i, CODE_NAMES[c], k) == 0) t->expect = c;
        }
        i = blank(s, n, i + k);
        if (word(s, n, i, "at")) {
            for (i = blank(s, n, i + 2u), t->at = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) {
                t->at = t->at > INT32_MAX ? t->at : t->at * 10 + (s[i] - '0');
            }
        }
        return t->expect != 0u ? 0 : -1;
    }
    return 0;
}

/* The tests of module m in source order, from its SIR text (output 1, <P>.sites): each
 * `test @<module> <j> {` line is followed by the entry's fuel charge at the `test` token,
 * `... @<path>:<line>:<column>`, where the module's source gives the header. The driver calls
 * test j as <prefix>_test<j>, the prefix of the module descriptor in <P>.c (EMIT-22;
 * compiler/OPEN.md CINTC-OQ-56). Zero on success. */
static int read_tests(const outset *set, cli_module *m, sbuf *decl, sbuf *table)
{
    uint8_t *text[2] = {NULL, NULL};
    size_t len, n = strlen(m->rel) - 3u;
    for (int f = 0; f < 2; f++) {
        sbuf name = {0};
        sb_put(&name, m->rel, n);
        sb_s(&name, f == 0 ? ".sites" : ".c");
        char *path = join(set->stage, name.p);
        int bad = read_file(path, &text[f], &len) != 0;
        free(path);
        free(name.p);
        if (bad) return -1;
    }
    char *prefix = strstr((char *)text[1], "const cint_module "), *end = prefix != NULL ? strstr(prefix, "_module = {") : NULL;
    int j = 0;
    for (char *t = strstr((char *)text[0], "\ntest @"); t != NULL; t = strstr(t + 1, "\ntest @"), j++) {
        char *at = strchr(t + 1, '\n'), *eol = at != NULL ? strchr(at + 1, '\n') : NULL, *c = eol;
        uint32_t pos[2] = {0u, 0u};
        cli_test *tests = realloc(g.tests, (size_t)(g.ntests + 1) * sizeof *tests);
        if (end == NULL || eol == NULL || tests == NULL) return -1;
        g.tests = tests;
        cli_test *x = memset(&tests[g.ntests++], 0, sizeof *tests);
        for (int k = 1; k >= 0; k--) {
            char *d = c;
            while (d > at && d[-1] >= '0' && d[-1] <= '9') d--;
            for (char *q = d; q < c && pos[k] < 100000000u; q++) pos[k] = pos[k] * 10u + (uint32_t)(*q - '0');
            c = d > at && d[-1] == ':' ? d - 1 : at;
        }
        size_t i = 0u;
        for (uint32_t l = 1u; l < pos[0] && i < m->len; i++) l += m->src[i] == '\n';
        for (uint32_t col = 1u; col < pos[1] && i < m->len; col++) {
            for (i++; i < m->len && (m->src[i] & 0xC0u) == 0x80u; i++) {
            }
        }
        x->file = m->rel;
        x->line = pos[0];
        if (pos[0] == 0u || test_header(m->src, m->len, i, x) != 0) return -1;
        sb_s(decl, "CINT_RT_INTERNAL cint_status ");
        sb_put(decl, prefix + 18, (size_t)(end - prefix - 18));
        sb_f(decl, "_test%d(cint_ctx *ctx, int64_t fuel);\n", j);
        sb_s(table, g.ntests > 1 ? ", " : "");
        sb_put(table, prefix + 18, (size_t)(end - prefix - 18));
        sb_f(table, "_test%d", j);
    }
    free(text[0]);
    free(text[1]);
    return 0;
}

/* The driver, compiled in place of the program file, which it includes with its C main renamed. cint-test.c: a main
 * that runs test argv[1] through cint_program_run_args with fuel 1,000,000,000 (SPEC-06 1.4), the fault and fuel
 * destinations and the `--grant` lines that follow (RT-OQ-74) and the program's host import tables. cint-main.c
 * (`cint build --frame-arena N`, `--app`): a main that puts `--frame-arena N`, so that a later one replaces it
 * (SPEC-03 5.3; RT-OQ-78), then with --app `--` (OQ-318), before the executable's own arguments, so that every one
 * is a program argument. NULL when a test cannot be read or the file cannot be written. */
static char *write_driver(const outset *set, const char *cache)
{
    sbuf decl = {0}, table = {0}, d = {0};
    int count = 0, test = g.mode == MODE_TEST;
    cli_module **sorted = test ? sorted_modules(0, &count) : NULL;
    for (int k = 0; sorted != NULL && k < count; k++) {
        if (read_tests(set, sorted[k], &decl, &table) != 0) count = -1;
    }
    free(sorted);
    if ((test && sorted == NULL) || count < 0) return NULL;
    sb_s(&d, test ? "/* cint-test.c: the tests of this build, written by `cint test` (SPEC-06 3.5). */\n"
                  : "/* cint-main.c: written by `cint build --frame-arena` or `--app` (SPEC-06 3.4). */\n#include <stdlib.h>\n");
    sb_s(&d, "#define main cint_program_main\nint cint_program_main(int argc, char **argv);\n"
             "#include \"cint-program.c\"\n#undef main\n");
    if (test) {
        sb_put(&d, decl.p, decl.n);
        sb_f(&d, "static const cint_main_fn cint_tests[%d] = {%s};\n\nint main(int argc, char **argv)\n{\n"
                 "    unsigned long k = 0u;\n    if (argc < 2) return CINT_EXIT_USAGE;\n"
                 "    for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++) k = k * 10u + (unsigned long)(*p - '0');\n"
                 "    return k < %du ? cint_program_run_args(&cg_program, cint_tests[k], INT64_C(1000000000), argc - 1, argv + 1,\n"
                 "                                          &cint_imports_desc, NULL)\n"
                 "                  : CINT_EXIT_USAGE;\n}\n", g.ntests, table.p, g.ntests);
    } else {
        sb_s(&d, "\nint main(int argc, char **argv)\n{\n");
        if (g.arena != NULL) sb_f(&d, "    static char flag[] = \"--frame-arena\", count[] = \"%s\";\n", g.arena);
        if (g.app) sb_s(&d, "    static char tail[] = \"--\";\n");
        sb_f(&d, "    static char *const head[] = {%s};\n    const int k = (int)(sizeof head / sizeof head[0]);\n"
                 "    char **v = argc < 1 ? NULL : (char **)malloc(((size_t)argc + 4u) * sizeof *v);\n"
                 "    if (v == NULL) return argc < 1 ? cint_program_main(argc, argv) : CINT_EXIT_ENVIRONMENT;\n"
                 "    v[0] = argv[0];\n    for (int i = 0; i < k; i++) v[i + 1] = head[i];\n"
                 "    for (int i = 1; i <= argc; i++) v[i + k] = argv[i];   /* argv[argc] is NULL */\n"
                 "    return cint_program_main(argc + k, v);\n}\n",
             g.arena == NULL ? "tail" : g.app ? "flag, count, tail" : "flag, count");
    }
    char *path = join(cache, test ? "cint-test.c" : "cint-main.c");
    int ok = d.p != NULL && cint_commit_output(path, (const uint8_t *)d.p, d.n, (size_t)1 << 30);
    free(decl.p);
    free(table.p);
    free(d.p);
    return ok ? path : NULL;
}

/* Runs the program or a test: stdin is the null device (this process's stdin when a grant names
 * console.input, or when a run with no --grant, receipt or width report may take console.input
 * from the program's manifest, RT-OQ-80), stdout goes to `sink` (NULL: drained), and the fault or error record and the
 * fuel record go through inherited handles (SPEC-06 3.4a). Zero with *st its exit status, or a
 * tool error's status: `what` (the program, the test program) could not start, or wrote to
 * stderr. */
/* argv for the program or the test driver: `head` (NULL-terminated), then `--grant LINE` for each grant (SPEC-06
 * 3.2), `--frame-arena N` when given (SPEC-06 3.4; RT-OQ-78) and `--arg ARG` for each program argument after `--`
 * (SPEC-06 3.1; cint_program_run_argv, OQ-306); the record destinations follow, appended by cli_proc_run. The
 * array is static: one child runs at a time. */
static const char **child_argv(const char *const *head)
{
    static const char **argv;
    size_t n = 0, nhead = 0;
    while (head[nhead] != NULL) nhead++;
    free((void *)argv);
    argv = malloc((nhead + 2u * (size_t)g.ngrants + 2u * (size_t)g.nargs + 3u) * sizeof *argv);
    if (argv == NULL) abort();
    while (n < nhead) { argv[n] = head[n]; n++; }
    for (int k = 0; k < g.ngrants; k++) {
        argv[n++] = "--grant";
        argv[n++] = g.grants[k];
    }
    if (g.arena != NULL && g.mode == MODE_RUN) argv[n++] = "--frame-arena", argv[n++] = g.arena;
    for (int k = 0; k < g.nargs; k++) {
        argv[n++] = "--arg";
        argv[n++] = g.args[k];
    }
    argv[n] = NULL;
    return argv;
}

static int start_child(const char *what, const char *const *argv, cli_sink sink, void *user, int *st)
{
    cli_proc pr = {.argv = argv, .err_path = epath, .fault_path = fpath, .fuel_path = upath, .sink = sink, .user = user,
                   .inherit_stdin = g.stdin_inherit || (g.ngrants == 0 && run_cacheable())};
    uint8_t *bytes = NULL;
    size_t len = 0u;
    if (cli_proc_run(&pr, st) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot start %s %s", what, argv[0]);
    int unread = read_file(epath, &bytes, &len) != 0, bad = unread || len != 0u;
    if (!unread && g.width != NULL) {   /* stderr holds the width report alone, which goes to PATH */
        bad = len < 17u || memcmp(bytes, "CINT-WIDTH-1\n", 13u) != 0 || memcmp(bytes + len - 4u, "end\n", 4u) != 0 ||
              memchr(bytes, '\0', len) != NULL;
        if (!bad && !cint_commit_output(g.width, bytes, len, (size_t)1 << 30)) {
            free(bytes);
            return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the width report %s", g.width);
        }
    }
    size_t eol = 0u;   /* the runtime's line naming an extern with no host function (issue #501) */
    if (bad && !unread && *st == CINT_EXIT_USAGE && len > 18u && memcmp(bytes, "usage: the extern `", 19u) == 0)
        while (eol < len && bytes[eol] != '\n') eol++;
    if (eol > 0u) tool_error(CINT_EXIT_USAGE, argv[0], *st, epath, "%s refused to start: %.*s", what, (int)eol - 7, (const char *)bytes + 7);
    free(bytes);
    if (eol > 0u) return CINT_EXIT_USAGE;
    if (!bad) return 0;
    if (*st == CINT_EXIT_USAGE && (g.ngrants > 0 || g.nargs > 0)) {   /* the runtime's one usage line (cint_program_run_args; RT-OQ-74) */
        return tool_error(CINT_EXIT_USAGE, argv[0], *st, epath, g.nargs > 0 && g.ngrants == 0
                          ? "the program's main takes no arguments, so none may follow `--` (SPEC-04 LS-221), or an argument names a file in a directory that cannot be opened; see %s"
                          : "a --grant line is one the runtime does not take, or names a directory it cannot open, or the program's main takes no arguments; see %s", epath);
    }
    return tool_error(CINT_EXIT_INTERNAL, argv[0], *st, epath, g.width != NULL ? "%s wrote no width report, or more than one, to stderr; see %s"
                      : "%s wrote to stderr (a sanitizer or runtime report); see %s", what, epath);
}

/* The fault record (exit 1) or the error record (exit 6) at fpath. A decoded record points into
 * its bytes, which stay allocated. Zero on success. */
static int read_record(int st, frec **fault, cli_error **error)
{
    uint8_t *bytes = NULL;
    size_t len = 0u;
    if (read_file(fpath, &bytes, &len) != 0) return -1;
    if (st == CINT_EXIT_FAULT) return (*fault = malloc(sizeof **fault)) != NULL && decode_fault(bytes, len, *fault, 0) == 0 ? 0 : -1;
    return (*error = malloc(sizeof **error)) != NULL && decode_error(bytes, len, *error) == 0 ? 0 : -1;
}

/* One test's result: a line on stdout (a CINT-TEST-1 object under --json); for a failure,
 * what was expected on stdout and the fault on stderr in the SPEC-06 8.4 form, or the error
 * that left the test in the 3.4a form (SPEC-06 3.5, BX12-13). */
static void report_test(const cli_test *t)
{
    sbuf b = {0}, e = {0};
    if (json_mode) {
        sb_jtest(&b, t, 1);
    } else {
        sb_f(&b, "test %s:%u ", t->file, (unsigned)t->line);
        sb_put(&b, t->spelling, t->spelling_len);
        sb_s(&b, t->passed ? " ... ok\n" : " ... FAILED\n");
        if (!t->passed && t->expect != 0u) {
            sb_f(&b, "  expected fault %s", CODE_NAMES[t->expect]);
            if (t->at >= 0) sb_f(&b, " at line %lld", (long long)t->at);
            sb_s(&b, t->fault != NULL ? "\n" : t->error != NULL ? "; an error left the test\n" : "; the test completed\n");
        }
        if (!t->passed && t->fault != NULL) human_fault(&e, t->fault, t->fuel);
        if (t->error != NULL) { sb_error(&e, t->error, 0); sb_s(&e, "\n"); }
    }
    fwrite(b.p, 1, b.n, stdout);
    fflush(stdout);
    if (e.p != NULL) fputs(e.p, stderr);
    fflush(stderr);
    free(b.p);
    free(e.p);
}

/* Runs each test in its own process (exit 0: completed; 1: faulted, with a fault record; 6: an
 * error left it, with an error record) and gives the verdict of SPEC-04 LS-235, LS-236, LS-240
 * and LS-315, as cint_ref's test_verdict does. */
static int run_tests(outcome *oc, const char *exe, const char *src_hex)
{
    int passed = 0;
    for (int k = 0; k < g.ntests; k++) {
        cli_test *t = &g.tests[k];
        char index[24];
        const char *head[3] = {exe, index, NULL};
        int st = 0, ok;
        (void)snprintf(index, sizeof index, "%d", k);
        if ((ok = start_child("the test program", child_argv(head), NULL, NULL, &st)) != 0) return ok;
        if (st != CINT_EXIT_OK && st != CINT_EXIT_FAULT && st != CINT_EXIT_ERROR_VALUE) {
            return tool_error(st == CINT_EXIT_ENVIRONMENT ? st : CINT_EXIT_INTERNAL, exe, st, NULL,
                              "test %d ended without a CINT status (exit status %d)", k, st);
        }
        if (!(ok = read_fuel(&t->fuel)) || (st != CINT_EXIT_OK && read_record(st, &t->fault, &t->error) != 0)) {
            return tool_error(CINT_EXIT_INTERNAL, exe, st, ok ? fpath : upath, "the record %s of test %d is unreadable",
                              ok ? fpath : upath, k);
        }
        t->passed = t->expect == 0u ? st == CINT_EXIT_OK
                    : st == CINT_EXIT_FAULT && t->fault->code == t->expect && (t->at < 0 || t->fault->pos.line == t->at);
        passed += t->passed;
        report_test(t);
    }
    if (!json_mode) printf("%d of %d tests passed\n", passed, g.ntests);
    fflush(stdout);
    oc->status = passed == g.ntests ? CINT_EXIT_OK : CINT_EXIT_CHECK;
    oc->kind = passed == g.ntests ? "pass" : "fail";
    return finish(oc, src_hex);
}

/* Variables the host C compiler or linker reads as extra options (MSVC CL, _CL_, LINK, _LINK_;
 * clang CCC_OVERRIDE_OPTIONS). They are removed before the compiler starts, so the flags the
 * receipt records are the flags in effect. */
static const char *const cc_overrides[] = {"CL", "_CL_", "LINK", "_LINK_", "CCC_OVERRIDE_OPTIONS"};

/* After "warning": a colon (GCC, Clang), or a code such as C4100, D9025, or LNK4044 and then a
 * colon, with optional blanks before either colon (MSVC compiler, command line, and linker). */
static int warning_tail(const uint8_t *t, size_t len)
{
    size_t i = 0u, letters = 0u, digits = 0u;
    while (i < len && (t[i] == ' ' || t[i] == '\t')) i++;
    if (i < len && t[i] == ':') return 1;
    while (i < len && t[i] >= 'A' && t[i] <= 'Z') { i++; letters++; }
    while (i < len && t[i] >= '0' && t[i] <= '9') { i++; digits++; }
    while (i < len && (t[i] == ' ' || t[i] == '\t')) i++;
    return letters > 0u && digits > 0u && i < len && t[i] == ':';
}

typedef struct git_capture {
    char text[128];
    size_t n;
    int any, oversized;
} git_capture;

static int capture_git(void *user, const uint8_t *bytes, size_t len)
{
    git_capture *out = user;
    size_t room = sizeof out->text - 1u - out->n, take = len < room ? len : room;
    if (len > 0u) out->any = 1;
    if (take < len) out->oversized = 1;
    memcpy(out->text + out->n, bytes, take);
    out->n += take;
    out->text[out->n] = '\0';
    return 0;
}

static int git_query(const char *gitdir, const char *worktree, int status_query, git_capture *out)
{
    const char **args = malloc((16u + (size_t)g.nmods) * sizeof *args);
    size_t n = 0u;
    if (args == NULL) return -1;
    int status = -1;
    char *err = join(g.cachedir, "git.stderr");
    args[n++] = "git";
    args[n++] = "--no-optional-locks";
    args[n++] = "--literal-pathspecs";
    args[n++] = "-C";
    args[n++] = g.dir;
    if (gitdir != NULL) {
        args[n++] = "--git-dir"; args[n++] = gitdir;
        args[n++] = "--work-tree"; args[n++] = worktree;
    }
    args[n++] = status_query ? "status" : "rev-parse";
    args[n++] = status_query ? "--porcelain=v1" : "--verify";
    args[n++] = status_query ? "--untracked-files=normal" : "HEAD";
    if (status_query) {
        /* dirty covers the compiled inputs only, whose bytes source.files hashes (D-19 as amended
         * by the M1 review): a receipt written into the tree, or any unrelated file, leaves it unchanged. */
        args[n++] = "--";
        for (int k = 0; k < g.nmods; k++) {
            if (g.mods[k].src != NULL && g.mods[k].where != 2) args[n++] = g.mods[k].rel;
        }
    }
    args[n] = NULL;
    memset(out, 0, sizeof *out);
    cli_proc p = {.argv = args, .err_path = err, .sink = capture_git, .user = out};
    int started = cli_proc_run(&p, &status);
    free(err);
    free(args);
    return started == 0 ? status : -1;
}

static void source_metadata(void)
{
    static const char *const routing[] = {"GIT_DIR", "GIT_WORK_TREE", "GIT_COMMON_DIR", "GIT_INDEX_FILE", "GIT_NAMESPACE"};
    git_capture head, status;
    char *gitdir = NULL, *worktree = NULL;
    g.source_dirty = -1;
    g.source_revision[0] = '\0';
    for (size_t i = 0; i < sizeof routing / sizeof routing[0]; i++) {
        if (cli_unsetenv(routing[i]) != 0) {
            g.git_limit = "Git environment preparation failed; source revision and dirty state are unavailable.";
            return;
        }
    }
    int head_status = git_query(NULL, NULL, 0, &head);
    if (head_status < 0) {
        g.git_limit = "Git could not be started; source revision and dirty state are unavailable.";
        return;
    }
    if (head_status != 0 && cli_git_worktree(g.dir, &gitdir, &worktree)) {
        head_status = git_query(gitdir, worktree, 0, &head);
    }
    while (head.n > 0u && (head.text[head.n - 1u] == '\n' || head.text[head.n - 1u] == '\r')) head.text[--head.n] = '\0';
    int valid_head = head_status == 0 && !head.oversized && (head.n == 40u || head.n == 64u);
    for (size_t i = 0; valid_head && i < head.n; i++) {
        char c = head.text[i];
        valid_head = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    }
    if (valid_head) memcpy(g.source_revision, head.text, head.n + 1u);
    int status_result = git_query(gitdir, worktree, 1, &status);
    if (status_result == 0) g.source_dirty = status.any;
    if (!valid_head && status_result != 0) {
        g.git_limit = "The source project has no readable Git HEAD or status; source revision and dirty state are unavailable.";
    } else if (!valid_head) {
        g.git_limit = "The source project has no readable Git HEAD; source revision is unavailable.";
    } else if (status_result != 0) {
        g.git_limit = "Git status failed for the source project; source dirty state is unavailable.";
    }
    free(gitdir);
    free(worktree);
}

/* Splits FILE into the project root and the module path (CINTC-12). A build or test target
 * that does not end in .ci is a project directory: main.ci under DIR/src when that is a
 * directory, else under DIR (SPEC-06 3.3, Proposed layout). --out defaults to DIR/build. */
static int locate(void)
{
    const char *f = g.file, *slash = NULL;
    size_t n = strlen(f);
    cint_bridge_root *src = NULL;
    if (g.mode != MODE_RUN && (n < 3u || strcmp(f + n - 3u, ".ci") != 0)) {
        char *s = join(f, "src");
        int layout = g.root == NULL && n < sizeof g.dir - 4u && cint_bridge_root_open(s, &src);
        cint_bridge_root_close(src);
        (void)snprintf(g.dir, sizeof g.dir, "%s", layout ? s : f);
        (void)snprintf(g.rel, sizeof g.rel, "main.ci");
        free(s);
        if (g.out == NULL) g.out = join(f, "build");
        return g.root != NULL || n >= sizeof g.dir - 4u ? -1 : 0;
    }
    if (g.root != NULL) {
        if (strlen(f) >= sizeof g.rel) return -1;
        (void)snprintf(g.dir, sizeof g.dir, "%s", g.root);
        (void)snprintf(g.rel, sizeof g.rel, "%s", f);
        for (char *c = g.rel; *c; c++) *c = *c == '\\' ? '/' : *c;
    } else {
        for (const char *c = f; *c; c++) slash = *c == '/' || *c == '\\' ? c : slash;
        if (slash == NULL) {
            (void)snprintf(g.dir, sizeof g.dir, ".");
        } else {
            n = (size_t)(slash - f);
            if (n == 0u || (n == 2u && f[1] == ':')) n++;
            if (n >= sizeof g.dir) return -1;
            (void)snprintf(g.dir, sizeof g.dir, "%.*s", (int)n, f);
        }
        if (strlen(slash != NULL ? slash + 1 : f) >= sizeof g.rel) return -1;
        (void)snprintf(g.rel, sizeof g.rel, "%s", slash != NULL ? slash + 1 : f);
    }
    if (g.out == NULL) g.out = join(g.dir, "build");
    return 0;
}

/* The toolchain file, the compiler's context, and the identity of this executable. */
static int ready(void)
{
    cint_ctx_config cfg;
    char *self = NULL, *tcpath, compiler_hex[65];
    if (g.toolchain != NULL) {
        tcpath = dup_s(g.toolchain);
    } else if ((self = cli_self_dir()) == NULL || (tcpath = join(self, "cint.toolchain")) == NULL) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot locate the cint executable's directory");
    }
    if (load_toolchain(tcpath) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL,
                          "no host C compiler: the toolchain file %s is missing or incomplete (run tools/cint_bootstrap.py)", tcpath);
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = cm_4_main.program;
    int st = simd_require_runtime();
    if (st != 0) return st;
    cint_status created = cint_ctx_create(&cfg, &g.ctx);
    if (created == CINT_REFUSED && g.tc.simd != NULL)
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "E_UNSUPPORTED: %s", g.tc.simd);
    if (created != CINT_OK) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot create the compiler's context");
    }
    if (strlen(CINT_COMPILER_SOURCE_IDENTITY) != 64u || digest_file(g.tc.compiler_sources, compiler_hex) != 0 ||
        strcmp(compiler_hex, CINT_COMPILER_SOURCE_IDENTITY) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL,
                          "the toolchain compiler source identity does not match this cint executable; run tools/cint_bootstrap.py");
    }
    char *executable_path = cli_self_path();
    int matches = executable_path != NULL && digest_file(executable_path, compiler_hex) == 0 &&
                  strcmp(compiler_hex, g.tc.executable_sha256) == 0;
    free(executable_path);
    return matches ? 0 : tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL,
                                    "the toolchain executable digest does not match this cint executable; run tools/cint_bootstrap.py");
}

/* Copies every module discovery read into `dir`, so the source digests name the bytes the
 * build reads, and opens it as the build's root. Zero on success. */
/* The host C compiler, with the EMIT-26 flags (SPEC-09 7.7); its output goes to the log. A
 * test build or a --frame-arena build compiles the driver (write_driver) in the program file's place. */
static int compile_c(outcome *oc, const outset *set, const char *driver, const char *bin, const char *log)
{
    if (qbe_backend()) return compile_qbe(set, bin, oc->exe, log);
    const char **argv = malloc((g.tc.nflags + set->n + 19u) * sizeof *argv);
    sbuf inc = {0}, stage = {0}, fe = {0}, fo = {0}, install = {0};
    int msvc = strcmp(g.tc.leg, "msvc") == 0, st = 0;
    size_t na = 0u;
    FILE *lf = cli_fopen(log, "wb");
    if (argv == NULL || lf == NULL) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the log %s", log);
    }
    fclose(lf);
    argv[na++] = g.tc.cc;
    if (g.lib) argv[na++] = msvc ? "/LD" : "-shared";   /* one shared library (SPEC-06 3.1) */
    if (g.lib && strcmp(CLI_LIB_SUFFIX, ".dylib") == 0) {   /* the published name, not the run directory's path, so one source gives one LC_UUID */
        sb_f(&install, "-Wl,-install_name,@rpath/" CLI_LIB_PREFIX "%.*s" CLI_LIB_SUFFIX, (int)strlen(basename_utf8(g.rel)) - 3, basename_utf8(g.rel));
        argv[na++] = install.p;
    }
    for (size_t i = 0; i < g.tc.nflags; i++) argv[na++] = g.tc.flags[i];
    if (g.width != NULL) {   /* the width report's hooks and its program run (RT-OQ-64) */
        argv[na++] = msvc ? "/DCINT_WIDTH_REPORT" : "-DCINT_WIDTH_REPORT";
        argv[na++] = msvc ? "/Dcint_program_run_args=cint_program_run_width_args" : "-Dcint_program_run_args=cint_program_run_width_args";
        argv[na++] = msvc ? "/Dcint_program_run_argv=cint_program_run_width_argv" : "-Dcint_program_run_argv=cint_program_run_width_argv";
    }
    sb_s(&inc, msvc ? "/I" : "-I");
    sb_s(&inc, g.tc.include);
    argv[na++] = inc.p;
    if (driver != NULL) {   /* before the sources: cl warns of an option after them (D9026) */
        sb_s(&stage, msvc ? "/I" : "-I");
        sb_s(&stage, set->stage);
        argv[na++] = stage.p;
    }
    for (size_t i = 0; i < set->n; i++) {
        size_t n = strlen(set->rel[i]);
        if (n > 2u && strcmp(set->rel[i] + n - 2u, ".c") == 0 && (driver == NULL || strcmp(set->rel[i], "cint-program.c") != 0)) {
            argv[na++] = join(set->stage, set->rel[i]);
        }
    }
    if (driver != NULL) argv[na++] = driver;
    argv[na++] = g.tc.runtime_object;
    if (wl_link()) {
        if ((argv[na++] = write_wl_link(bin)) == NULL) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write %s/cint-wl.c", bin);
        argv[na++] = "-lwayland-client";
    }
    if (msvc) {
        sb_f(&fe, "/Fe%s", oc->exe);
        sb_f(&fo, "/Fo%s" SEP, bin);
        argv[na++] = fe.p;
        argv[na++] = fo.p;
        if (g.lib) { argv[na++] = "/link"; argv[na++] = "/Brepro"; }   /* no link time, so one source gives one DLL */
    } else {
        argv[na++] = "-o";
        argv[na++] = oc->exe;
    }
    argv[na] = NULL;
    for (size_t i = 0; i < sizeof cc_overrides / sizeof cc_overrides[0]; i++) {
        if (getenv(cc_overrides[i]) != NULL && cli_unsetenv(cc_overrides[i]) != 0) {
            return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot remove %s from the host C compiler environment", cc_overrides[i]);
        }
    }
    cli_proc cc = {.argv = argv, .log_path = log};
    uint8_t *text = NULL;
    size_t len = 0u;
    oc->t_cc = now_ns();
    if (cli_proc_run(&cc, &st) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, g.tc.cc, -1, log, "no host C compiler: cannot start %s", g.tc.cc);
    }
    oc->t_cc = now_ns() - oc->t_cc;
    if (st != 0) {
        if (wl_link()) return wl_cc_failed(st, log);
        return tool_error(CINT_EXIT_INTERNAL, g.tc.cc, st, log, "the host C compiler %s rejected the generated source with "
                          "exit status %d; its output is in %s (SPEC-09 EMIT-26)", g.tc.cc, st, log);
    }
    if (read_file(log, &text, &len) == 0) {
        for (size_t i = 0; i + 7u <= len; i++) {
            if (memcmp(text + i, "warning", 7u) == 0 && warning_tail(text + i + 7u, len - i - 7u)) {
                return tool_error(CINT_EXIT_INTERNAL, g.tc.cc, st, log, "the host C compiler %s warned on the generated "
                                  "source; its output is in %s (SPEC-09 EMIT-26)", g.tc.cc, log);
            }
        }
        free(text);
    }
    return 0;
}

/* The export a symbol cx<P><name> or cm<P> names, as `shapes.twice` or `util.math`: each part
 * is `_<n>_` and n bytes, with `_xHH` for a byte that is not a letter or digit (EMIT-22). */
static void export_name(sbuf *b, const char *sym, size_t len)
{
    size_t i = 2u;
    while (i < len && sym[i] == '_') {
        size_t n = 0u, at = ++i;
        while (i < len && sym[i] >= '0' && sym[i] <= '9' && n < len) n = n * 10u + (size_t)(sym[i++] - '0');
        if (i == at || i >= len || sym[i++] != '_' || n > len - i) return;
        if (at > 3u) sb_put(b, ".", 1u);
        for (size_t end = i + n; i < end;) {
            char c = sym[i++];
            if (c == '_' && i + 3u <= end && sym[i] == 'x') {
                char hex[3] = {sym[i + 1], sym[i + 2], '\0'};
                c = (char)strtoul(hex, NULL, 16);
                i += 3u;
            }
            sb_put(b, c == '/' ? "." : &c, 1u);
        }
    }
}

/* `cint build --lib` writes <name>.h beside the library (rt/OPEN.md RT-OQ-65): a declaration of
 * each CINT_RT_EXPORT definition of the output set, the modules' before cint-program.c's, with
 * the export a cx wrapper or cm descriptor names, for a C or C++ host. 0 when written. */
static int lib_header(const outset *set, const char *stem, size_t n)
{
    sbuf h = {0}, guard = {0};
    for (size_t i = 0; i < n; i++) {
        char c = stem[i] >= 'a' && stem[i] <= 'z' ? (char)(stem[i] - 32) : stem[i];
        sb_put(&guard, (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? &c : "_", 1u);
    }
    sb_s(&h, "/* ");
    sb_put(&h, stem, n);
    sb_f(&h, ".h: the exports of the library `cint build --lib` wrote beside it, for a C or C++\n"
             " * host, which puts the directory of rt/cint_rt.h on its include path. cint_rt.h declares the\n"
             " * runtime's host functions; each comment below names the export a symbol enters or describes. */\n"
             "#ifndef CINT_LIB_%s_H\n#define CINT_LIB_%s_H\n\n#include \"cint_rt.h\"\n\n"
             "/* A Windows host imports these from the DLL; define CINT_LIB_IMPORT first to declare them otherwise. */\n"
             "#ifndef CINT_LIB_IMPORT\n#ifdef _WIN32\n#define CINT_LIB_IMPORT __declspec(dllimport)\n#else\n"
             "#define CINT_LIB_IMPORT\n#endif\n#endif\n\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n", guard.p, guard.p);
    free(guard.p);
    for (int last = 0; last < 2; last++) {
        for (size_t f = 0; f < set->n; f++) {
            size_t k = strlen(set->rel[f]);
            uint8_t *text = NULL;
            size_t len;
            if (k < 3u || strcmp(set->rel[f] + k - 2u, ".c") != 0 ||
                (strcmp(set->rel[f], "cint-program.c") == 0) != last) {
                continue;
            }
            char *path = join(set->stage, set->rel[f]);
            int bad = read_file(path, &text, &len);
            free(path);
            if (bad != 0) { free(h.p); return -1; }
            for (char *line = (char *)text, *next; *line != '\0'; line = next) {
                if ((next = strchr(line, '\n')) == NULL) next = line + strlen(line);
                else *next++ = '\0';
                if (strncmp(line, "CINT_RT_EXPORT ", 15u) != 0) continue;
                char *decl = line + 15, *open = strchr(decl, '('), *eq = strstr(decl, " = ");
                int fn = open != NULL && (eq == NULL || open < eq);
                char *end = fn ? open : eq != NULL ? eq : decl + strlen(decl), *sym = end;
                while (sym > decl && sym[-1] != ' ') sym--;
                if (strncmp(sym, "cx_", 3u) == 0 || strncmp(sym, "cm_", 3u) == 0) {
                    sb_s(&h, "/* ");
                    export_name(&h, sym, (size_t)(end - sym));
                    sb_s(&h, " */\n");
                }
                sb_s(&h, fn ? "CINT_LIB_IMPORT " : "extern CINT_LIB_IMPORT ");
                sb_put(&h, decl, fn ? strlen(decl) : (size_t)(end - decl));
                sb_s(&h, ";\n");
            }
            free(text);
        }
    }
    sb_s(&h, "\n#ifdef __cplusplus\n}\n#endif\n\n#endif\n");
    sbuf name = {0};
    sb_put(&name, stem, n);
    sb_s(&name, ".h");
    char *out = join(g.out, name.p);
    int ok = cint_commit_output(out, (const uint8_t *)h.p, h.n, (size_t)1 << 30);
    free(name.p);
    free(out);
    free(h.p);
    return ok ? 0 : -1;
}

/* `cint build`: the program goes to --out as the root module's name without .ci (with --lib, lib<name>.so or <name>.dll,
 * and the header lib_header writes). */
static int publish(outcome *oc, const char *src_hex)
{
    const char *stem = basename_utf8(g.rel);
    sbuf name = {0};
    uint8_t *bytes = NULL;
    size_t len = 0u;
    sb_f(&name, "%s%.*s%s", g.lib ? CLI_LIB_PREFIX : "", (int)strlen(stem) - 3, stem, g.lib ? CLI_LIB_SUFFIX : strcmp(g.tc.leg, "msvc") == 0 ? ".exe" : "");
    char *path = join(g.out, name.p);
    free(name.p);
    if (cli_mkdirs(g.out) != 0 || read_file(oc->exe, &bytes, &len) != 0 ||
        !cint_commit_output(path, bytes, len, (size_t)1 << 31) || cli_executable(path) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the program %s", path);
    }
    if (g.lib && lib_header(oc->set, stem, strlen(stem) - 3u) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the header of the library %s", path);
    }
    free(bytes);
    oc->exe = path;
    oc->kind = "built";
    oc->status = CINT_EXIT_OK;
    if (!json_mode) fprintf(stderr, "built: %s\n", path);
    return finish(oc, src_hex);
}

static int run_exe(outcome *poc, const char *exe, const char *src_hex);

static int run(void)
{
    cint_bridge_root *root = NULL, *snap = NULL;
    outcome oc;
    run_out out;
    outset set;
    char key_hex[65], *src_hex, *cache, *outdir, *bin, *log, *exe, *driver = NULL;
    int st = 0, built, found;
    memset(&oc, 0, sizeof oc);
    oc.fuel = -1;
    memset(&out, 0, sizeof out);
    oc.out = &out;
    oc.t0 = now_ns();
    out.keep = g.receipt != NULL;
    if ((st = ready()) != 0) return st;
    if (qbe_backend() && (g.mode == MODE_TEST || g.lib || g.app || g.arena != NULL || g.width != NULL || g.receipt != NULL)) return usage("cpu-qbe Q0 supports run/build only, without library, app, arena, width, or receipt options");
    if (g.lib && (g.tc.runtime_object = g.tc.runtime_library_object) == NULL) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "the toolchain has no runtime_library_object for --lib");
    if (locate() != 0) return usage(g.root != NULL ? "a project directory takes no --root; give FILE.ci" : "the file path is too long");
    /* The sources, through the bridge reader: identity from the reading handle (D-3). */
    if (!cint_bridge_root_open(g.dir, &root)) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot open the directory %s", g.dir);
    if ((st = open_stdlib()) != 0) return st;
    if ((found = discover(root)) > 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot read %s under %s: it is missing, unreadable, a link, "
                          "larger than 4 MiB, or a path the bridge reader refuses (SPEC-09 CINTC-12)", g.rel, g.dir);
    }
    if (found < 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot record the imports of %s (at most 2048 modules)", g.rel);
    if (wl_link() && (st = wl_require_runtime()) != 0) return st;
    src_hex = g.mods[0].hex;
    sbuf key = {0};
    sb_s(&key, g.rel);
    sb_put(&key, "\n", 1u);
    sb_put(&key, g.src, g.src_len);
    if (digest((const uint8_t *)key.p, key.n, key_hex) != 0) {
        return tool_error(CINT_EXIT_INTERNAL, NULL, 0, NULL, "the digest export of the compiler failed");
    }
    free(key.p);
    char *base = cache_root() != NULL ? join(cache_root(), key_hex) : NULL;   /* issue #503 */
    if (base == NULL || cli_mkdirs(base) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot create the cache directory %s; "
                                                                 "give --cache DIR or set CINT_CACHE", base != NULL ? base : "(no HOME)");
    cache = NULL;
    for (unsigned k = 0; k < 10000u; k++) {
        char name[32];
        (void)snprintf(name, sizeof name, "run-%u", k);
        free(cache);
        cache = join(base, name);
        int created = cli_mkdir_new(cache);
        if (created == 1) break;
        if (created < 0 || k == 9999u) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot create a private run directory under %s", base);
    }
    outdir = join(cache, "out");
    bin = join(cache, "bin");
    log = join(cache, "cc.log");
    fpath = join(cache, "fault.bin");
    epath = join(cache, "program.stderr");
    upath = join(cache, "fuel.bin");
    (void)snprintf(g.cachedir, sizeof g.cachedir, "%s", cache);
    if (cli_mkdirs(bin) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot create the cache directory %s", cache);
    char *hit = run_cacheable() ? run_cache_lookup() : NULL;   /* OQ-313 */
    if (hit != NULL) {
        cint_bridge_root_close(root);
        cint_bridge_root_close(lib_root);
        lib_root = NULL;
        return run_exe(&oc, hit, src_hex);
    }
    char *snapshot = join(cache, "input");
    if (snapshot_inputs(snapshot, &snap) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the source snapshot %s", snapshot);
    if (g.receipt != NULL) source_metadata();
    /* plan, compile, measure, emit per module, then commit the output set (D-13). */
    built = cint_build_with_paths(g.ctx, snap, g.order, g.norder, outdir, g_diag, g_faults, keep_diag_path, g_diag_paths);
    oc.t_build = now_ns() - oc.t0;
    cint_bridge_root_close(snap);
    if (built == CINT_BUILD_FAULT) {
        cint_bridge_root_close(root);
        return internal_compiler_fault(src_hex);
    }
    found = same_inputs(root, lib_root);
    cint_bridge_root_close(root);
    cint_bridge_root_close(lib_root);
    lib_root = NULL;
    if (!found) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "a module under %s changed while it was compiled", g.dir);
    if (built == CINT_BUILD_UNSUPPORTED) return tool_error(CINT_EXIT_COMPILE, NULL, 0, NULL, "E_UNSUPPORTED cpu-qbe capability %s node %lld at %lld:%lld", qbe_capability(g_diag[1].detail[0]), (long long)g_diag[1].detail[1], (long long)g_diag[1].line, (long long)g_diag[1].column);
    if (built == CINT_BUILD_DIAG) {
        oc.status = CINT_EXIT_COMPILE;
        oc.kind = "compile-error";
        report_diags(NULL);
        return finish(&oc, src_hex);
    }
    if (built != CINT_BUILD_OK) {
        return built == CINT_BUILD_REFUSED ? tool_error(CINT_EXIT_INTERNAL, NULL, 0, NULL, "internal compiler error: build result %d", built)
                                           : tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the generated source under %s", outdir);
    }
    if (read_outset(outdir, &set) != 0) {
        return tool_error(CINT_EXIT_INTERNAL, NULL, 0, NULL, "the output set under %s is unreadable", outdir);
    }
    oc.set = &set;
    if (g.mode != MODE_TEST) {
        uint8_t *text = NULL;
        size_t len;
        char *program = join(set.stage, qbe_backend() ? "cint-program.ssa" : "cint-program.c");
        int entry = read_file(program, &text, &len) == 0 && strstr((char *)text, qbe_backend() ? "export function w $main(" : "\nint main(") != NULL;
        free(program);
        free(text);
        if (entry == g.lib) return usage(g.lib ? "--lib builds a library, whose root module has no main and no script statements" : "the root module has no main and no script statements, so there is no program; `cint test` runs its tests");
    }
    if ((g.mode == MODE_TEST || (g.mode == MODE_BUILD && (g.arena != NULL || g.app))) && (driver = write_driver(&set, cache)) == NULL) {
        return g.mode == MODE_TEST ? tool_error(CINT_EXIT_INTERNAL, NULL, 0, NULL, "the tests of the output set under %s are unreadable", set.stage)
                                   : tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write the program driver under %s", cache);
    }
    if (g.mode == MODE_TEST && g.ntests == 0) return run_tests(&oc, NULL, src_hex);
    exe = join(bin, strcmp(g.tc.leg, "msvc") != 0 ? "program" : g.lib ? "program.dll" : "program.exe");
    oc.exe = exe;
    if ((st = compile_c(&oc, &set, driver, bin, log)) != 0) return st;
    if (g.mode == MODE_BUILD) return publish(&oc, src_hex);
    if (g.mode == MODE_TEST) return run_tests(&oc, exe, src_hex);
    char *kept = run_cacheable() ? run_cache_store(exe) : NULL;
    return run_exe(&oc, kept != NULL ? kept : exe, src_hex);
}

/* Runs the program `exe`, with stdout relayed byte for byte, and reports its outcome. */
static int run_exe(outcome *poc, const char *exe, const char *src_hex)
{
    outcome oc = *poc;
    int st = 0, found;
    const char *head[2] = {exe, NULL};
    oc.exe = exe;
    oc.t_run = now_ns();
    if ((found = start_child("the program", child_argv(head), relay, oc.out, &st)) != 0) return found;
    oc.t_run = now_ns() - oc.t_run;
    if (fflush(stdout) != 0 || oc.out->failed) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot write to stdout");
    /* The fuel record, written before exit by the runtime (cint_program_run_args; SPEC-06 3.4a). Without it, a
     * fault or an error is reported after its record, which is checked first. */
    if ((st == CINT_EXIT_OK || st == CINT_EXIT_FAULT || st == CINT_EXIT_ERROR_VALUE) && !read_fuel(&oc.fuel)) oc.fuel = -2;
    if (st == CINT_EXIT_OK && oc.fuel < 0) {
        return tool_error(CINT_EXIT_INTERNAL, exe, st, upath, "the program's fuel record %s is unreadable", upath);
    }
    if (st == CINT_EXIT_OK) {
        oc.kind = "value";
        oc.status = CINT_EXIT_OK;
        return finish(&oc, src_hex);
    }
    if (st == CINT_EXIT_ENVIRONMENT) return tool_error(CINT_EXIT_ENVIRONMENT, exe, st, NULL, "the program could not write its output");
    if (st != CINT_EXIT_FAULT && st != CINT_EXIT_ERROR_VALUE) {
        return tool_error(CINT_EXIT_INTERNAL, exe, st, NULL, "the program ended without a CINT status (exit status %d)", st);
    }
    if (read_record(st, &oc.fault, &oc.error) != 0) {
        return tool_error(CINT_EXIT_INTERNAL, exe, st, fpath, "the program's %s record %s is unreadable",
                          st == CINT_EXIT_FAULT ? "fault" : "error", fpath);
    }
    if (oc.fuel < 0) return tool_error(CINT_EXIT_INTERNAL, exe, st, upath, "the program's fuel record %s is unreadable", upath);
    sbuf b = {0};
    if (oc.error != NULL) sb_error(&b, oc.error, json_mode);   /* one line (SPEC-06 3.4a) */
    else if (json_mode) sb_jfault(&b, oc.fault, oc.fuel);
    else human_fault(&b, oc.fault, oc.fuel);
    if (json_mode || oc.error != NULL) sb_s(&b, "\n");
    fputs(b.p, stderr);
    fflush(stderr);
    free(b.p);
    oc.kind = oc.error != NULL ? "error" : "fault";
    oc.status = st;
    return finish(&oc, src_hex);
}

static int emit_c(void)
{
    cint_bridge_root *root = NULL;
    char src_hex[65] = "";
    int st = ready(), built;
    if (st != 0) return st;
    if (qbe_backend() != (g.mode == 4)) return usage("emit-c requires cpu-c17; emit-qbe requires a cpu-qbe toolchain");
    if (g.root == NULL || g.out == NULL) return usage("emit-c needs --root DIR and --out DIR");
    for (int i = 0; i < g.nfiles; i++)
        for (char *c = g.files[i]; *c; c++) *c = *c == '\\' ? '/' : *c;
    (void)snprintf(g.rel, sizeof g.rel, "%s", g.files[g.nfiles - 1]);
    (void)snprintf(g.cachedir, sizeof g.cachedir, "%s", g.out);
    if (!cint_bridge_root_open(g.root, &root) || cli_mkdirs(g.out) != 0) {
        return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot open %s or create %s", g.root, g.out);
    }
    if ((st = open_stdlib()) != 0) return st;
    int listed[64], nmanifest = 0, n = 0;
    for (int i = 0; i < g.nfiles; i++) {
        if ((listed[i] = module_at(root, g.files[i], 0)) < 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot record %s", g.files[i]);
        if (i == g.nfiles - 1) memcpy(src_hex, g.mods[listed[i]].hex, sizeof src_hex);
    }
    /* The manifest: the standard library modules the program imports, in path byte order (they
     * import nothing of the program), read by the bridge under the chained root; then the listed
     * modules in their order, each after the project modules it imports that the list leaves out
     * (emit_order, issue #511). A path no file answers is the compiler's to report (C3009). */
    for (int m = 0; m < g.nmods; m++) {
        if (g.mods[m].src != NULL && follow_imports(root, m) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot record the imports of %s", g.mods[m].rel);
    }
    const char **manifest = calloc((size_t)(g.nmods + g.nfiles), sizeof *manifest);
    cli_module **v = manifest != NULL ? sorted_modules(0, &nmanifest) : NULL;
    if (v == NULL) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "out of memory");
    for (int k = 0; k < nmanifest; k++) if (v[k]->where == 2) manifest[n++] = v[k]->rel;
    free(v);
    emit_order(listed, g.nfiles, manifest, &n);
    g.order = manifest;   /* the module of each diagnostic (dfile) */
    g.norder = n;
    cint_bridge_root_chain(root, lib_root);
    built = cint_build_with_paths(g.ctx, root, manifest, n, g.out, g_diag, g_faults, keep_diag_path, g_diag_paths);
    cint_bridge_root_close(root);
    cint_bridge_root_close(lib_root);
    lib_root = NULL;
    if (built == CINT_BUILD_FAULT) return internal_compiler_fault(src_hex);
    if (built == CINT_BUILD_UNSUPPORTED) return tool_error(CINT_EXIT_COMPILE, NULL, 0, NULL, "E_UNSUPPORTED cpu-qbe capability %s node %lld at %lld:%lld", qbe_capability(g_diag[1].detail[0]), (long long)g_diag[1].detail[1], (long long)g_diag[1].line, (long long)g_diag[1].column);
    if (built == CINT_BUILD_DIAG) report_diags(NULL);
    return built == CINT_BUILD_OK ? CINT_EXIT_OK : built == CINT_BUILD_DIAG ? CINT_EXIT_COMPILE
         : tool_error(built == CINT_BUILD_IO ? CINT_EXIT_ENVIRONMENT : CINT_EXIT_INTERNAL, NULL, 0, NULL,
                      "cannot build the output set under %s (cint_build result %d)", g.out, built);
}

/* `cint <name>` (SPEC-06 3.1, BX13-15): any other subcommand runs cint-<name> from this
 * executable's directory with every other argument in order, a --json before NAME included,
 * on this process's stdin, stdout and stderr, and exits with its exit status. Each tool finds
 * the `cint` beside it by default, so the handoff adds no --cint. A NAME of other than
 * lowercase letters, digits and '-', or with no executable, is an unknown subcommand. */
static int handoff(int argc, char **argv, int sub)
{
    const char *name = argv[sub];
    size_t n = strlen(name);
    int ok = n > 0 && n <= 64 && name[0] != '-', status = 0, r;
    for (size_t i = 0; ok && i < n; i++) ok = (name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9') || name[i] == '-';
    if (!ok) return usage("unknown subcommand; there are run, build, test and emit-c, and NAME runs cint-NAME");
    char *dir = cli_self_dir();
    if (dir == NULL) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot locate the directory of cint");
    sbuf path = {0};
    sb_f(&path, "%s" SEP "cint-%s" CLI_EXE_SUFFIX, dir, name);
    free(dir);
    const char **args = calloc((size_t)argc, sizeof *args);
    if (args == NULL) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "out of memory");
    args[0] = path.p;
    for (int i = 1, k = 1; i < argc; i++) if (i != sub) args[k++] = argv[i];
    r = cli_handoff(path.p, args, &status);
    if (r == 1 && !json_mode) fputs(USAGE, stderr);
    r = r == 0 ? status : r < 0 ? tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot run %s", path.p)
      : tool_error(CINT_EXIT_USAGE, NULL, 0, NULL, "unknown subcommand %s: there are run, build, test and emit-c, and no cint-%s beside cint", name, name);
    free((void *)args);
    free(path.p);
    return r;
}

int main(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {   /* before cli_init, so its error takes the --json form */
        if (strcmp(argv[i], "--json") == 0) json_mode = 1;
    }
    if (cli_init(&argc, &argv) != 0) return tool_error(CINT_EXIT_ENVIRONMENT, NULL, 0, NULL, "cannot read the command line");
    for (i = 1; i < argc; i++) if (strcmp(argv[i], "--json") == 0) json_mode = 1;   /* Windows re-splits the line */
    /* The subcommand is the first argument other than --json, which may come before it (SPEC-06 3.1). */
    int sub = 1;
    while (sub < argc && strcmp(argv[sub], "--json") == 0) sub++;
    if (sub < argc && (strcmp(argv[sub], "--help") == 0 || strcmp(argv[sub], "help") == 0)) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (sub < argc && strcmp(argv[sub], "--version") == 0) {   /* issue #503; the compiler's identity is the one ready() checks */
        if (json_mode) printf("{\"compiler_source_identity\":\"%s\",\"name\":\"cint\",\"runtime_contract\":\"" RUNTIME_CONTRACT "\",\"version\":\"" TOOL_VERSION "\"}\n", CINT_COMPILER_SOURCE_IDENTITY);
        else printf("cint " TOOL_VERSION "\ncompiler source identity %s\nruntime contract " RUNTIME_CONTRACT "\n", CINT_COMPILER_SOURCE_IDENTITY);
        return 0;
    }
    static const char *const subs[5] = {"run", "build", "test", "emit-c", "emit-qbe"};
    for (g.mode = 0; sub < argc && g.mode < 5 && strcmp(argv[sub], subs[g.mode]) != 0; g.mode++) {
    }
    if (sub >= argc) return usage("no subcommand");
    if (g.mode == 5) return handoff(argc, argv, sub);
    g.emit = g.mode >= 3;
    for (i = sub + 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0 && g.mode == MODE_RUN) {   /* the program arguments of `main` (SPEC-06 3.1; OQ-306) */
            g.args = (const char *const *)argv + i + 1;
            g.nargs = argc - i - 1;
            break;
        }
        const char **slot = strcmp(a, "--receipt") == 0     ? &g.receipt
                            : strcmp(a, "--root") == 0      ? &g.root
                            : strcmp(a, "--toolchain") == 0 ? &g.toolchain
                            : strcmp(a, "--simd") == 0 && !g.emit ? &g.simd
                            : strcmp(a, "--stdlib") == 0    ? &g.stdlib
                            : strcmp(a, "--cache") == 0     ? &g.cache
                            : strcmp(a, "--out") == 0 && (g.emit || g.mode == MODE_BUILD) ? &g.out
                            : strcmp(a, "--width-report") == 0 && g.mode == MODE_RUN ? &g.width
                                                            : NULL;
        if (strcmp(a, "--json") == 0 || (strcmp(a, "--lib") == 0 && g.mode == MODE_BUILD && (g.lib = 1) != 0) ||
            (strcmp(a, "--app") == 0 && g.mode == MODE_BUILD && (g.app = 1) != 0) ||
            (strcmp(a, "--rebuild") == 0 && g.mode == MODE_RUN && (g.rebuild = 1) != 0)) {
            continue;
        }
        if (strcmp(a, "--width-report") == 0 && g.mode == MODE_BUILD) {
            if (g.width != NULL) return usage("an option needs one value and is given at most once");
            g.width = "";
            continue;
        }
        if (strcmp(a, "--backend") == 0 && g.emit) {   /* exact speculation (SPEC-09 BACK-17) */
            if (i + 1 >= argc || cint_build_backend != 0 || strcmp(argv[i + 1], "cpu-c17-spec") != 0)
                return usage("--backend takes cpu-c17-spec, at most once");
            cint_build_backend = 1;
            i++;
            continue;
        }
        if (strcmp(a, "--frame-arena") == 0 && (g.mode == MODE_RUN || g.mode == MODE_BUILD)) {
            if (i + 1 >= argc || g.arena != NULL || (g.arena_elements = arena_count(argv[i + 1])) == 0)
                return usage("--frame-arena takes one count of elements, 1 to 1125899906842623, at most once");
            g.arena = argv[++i];
            continue;
        }
        if (strcmp(a, "--grant") == 0 && (g.mode == MODE_RUN || g.mode == MODE_TEST)) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') return usage("--grant needs a grant line");
            if (g.ngrants == 64) return usage("at most 64 --grant lines");
            g.grants[g.ngrants++] = argv[++i];
            if (strncmp(argv[i], "console.input", 13u) == 0 && (argv[i][13] == '\0' || argv[i][13] == ':' || argv[i][13] == '=')) {
                g.stdin_inherit = 1;
            }
            continue;
        }
        if (slot != NULL) {
            if (i + 1 >= argc || *slot != NULL) return usage("an option needs one value and is given at most once");
            *slot = argv[++i];
        } else if (a[0] == '-' && a[1] != '\0') {
            return usage("unknown option (of the options of cint run, only --receipt is provided yet)");
        } else if ((g.file != NULL && !g.emit) || g.nfiles == 64) {
            return usage(g.mode == MODE_RUN ? "give one FILE.ci; the program's arguments follow `--`" : "give one FILE.ci or project directory");
        } else {
            g.file = a;
            g.files[g.nfiles++] = argv[i];
        }
    }
    if (g.simd != NULL && simd_macro(g.simd) == NULL)
        return usage("--simd takes portable, sse2, ssse3, avx2, neon or wasm128");
    if (g.file == NULL && (g.mode == MODE_BUILD || g.mode == MODE_TEST)) g.file = ".";
    if (g.file == NULL) return usage("no FILE.ci given");
    if (g.receipt != NULL && g.receipt[0] == '\0' && !g.emit) return usage("--receipt needs a path");
    if (g.width != NULL && (g.receipt != NULL || g.lib || (g.mode == MODE_RUN && g.width[0] == '\0'))) {
        return usage("--width-report takes no --receipt or --lib, and on run a path");
    }
    if (g.arena != NULL && g.lib) return usage("--frame-arena sets a program's capacity; a library's host sets cint_ctx_config");
    if (g.app && g.lib) return usage("--app sets how a program reads its command line; a library has none");
    int status = !g.emit ? run() : g.receipt != NULL || g.cache != NULL ? usage("emit-c writes only its output set: it takes no --receipt or --cache") : emit_c();
    free_diag_paths();
    return status;
}
