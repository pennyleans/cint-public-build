/* test_wl_record.c: the wl/1 service rows of rt/cint_wl.c and the output-only
 * damage-rectangle SHA-256 recording and replay of wl/1.present in
 * rt/cint_rec_host.c (OQ-516 B; SPEC-03 H-7, H-8a, H-17; SPEC-07 SEC-OS-10).
 *
 * Runs display-free on every platform and compiler leg through
 * tests/test_cint_rt_wl.py. Prints the helper mode and check counts, and exits
 * 1 on any failure.
 */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "cint_rt.h"
#include "cint_rt_host.h"
#include "cint_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long s_pass;
static long s_fail;

#define CHECK(cond, what)                                                         \
    do {                                                                          \
        if (cond) {                                                               \
            s_pass++;                                                             \
        } else {                                                                  \
            s_fail++;                                                             \
            if (s_fail <= 40) {                                                   \
                fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (what));  \
            }                                                                     \
        }                                                                         \
    } while (0)

#define WL_SIG_HEAD                                                                                              \
    0x1d, 0x00, 0x00, 0x00, 'c', 'i', 'n', 't', '-', 'c', 'o', 'r', 'e', '-', '1', '/', 't', 'y', 'p', 'e', '-', \
        's', 'i', 'g', 'n', 'a', 't', 'u', 'r', 'e', '/', 'v', '1', 0x01, 0x00, 0x00, 0x00, 0x73, 0x0a, 0x00,    \
        0x00, 0x00, 'w', 'l', '.', 'W', 'l', 'E', 'r', 'r', 'o', 'r', 0x22, 0x00, 0x04, 0x00, 0x00, 0x00, 0x06,  \
        0x00, 0x00, 0x00, 'd', 'e', 'n', 'i', 'e', 'd', 0x0b, 0x00, 0x00, 0x00, 'u', 'n', 'a', 'v', 'a', 'i',    \
        'l', 'a', 'b', 'l', 'e', 0x06, 0x00, 0x00, 0x00, 'c', 'l', 'o', 's', 'e', 'd', 0x04, 0x00, 0x00, 0x00,   \
        'b', 'u', 's', 'y', 0x00, 0x00, 0x00, 0x00
#define WL_SIG_I64V 0x52, 0x14, 0x01, 0x00
#define WL_SIG_U32V 0x52, 0x23, 0x01, 0x00
#define WL_SIG_UNION 0x74, 0x00, 0x00, 0x00, 0x00

static const uint8_t sig_open[] = {WL_SIG_HEAD, 0x01, 0x00, 0x00, 0x00, 0x00, 0x14, WL_SIG_UNION, 0x00};
static const uint8_t sig_wait[] = {WL_SIG_HEAD, 0x02, 0x00, 0x00, 0x00, 0x00, 0x14, 0x02, WL_SIG_I64V, WL_SIG_UNION, 0x14};
static const uint8_t sig_present[] = {WL_SIG_HEAD, 0x06, 0x00, 0x00, 0x00, 0x00, WL_SIG_U32V, 0x00, 0x14, 0x00,
                                      0x14, 0x00, 0x14, 0x00, 0x14, 0x00, 0x14, WL_SIG_UNION, 0x00};
static const uint8_t sig_pointer[] = {WL_SIG_HEAD, 0x01, 0x00, 0x00, 0x00, 0x02, WL_SIG_I64V, WL_SIG_UNION, 0x00};

static const cint_host_import wlt_imports[] = {
    {{"wl/1.open", 9u, 0u}, CINT_OBSERVE, 2u, sig_open, sizeof sig_open},
    {{"wl/1.wait", 9u, 0u}, CINT_OBSERVE, 3u, sig_wait, sizeof sig_wait},
    {{"wl/1.present", 12u, 0u}, CINT_OBSERVE, 7u, sig_present, sizeof sig_present},
    {{"wl/1.pointer", 12u, 0u}, CINT_OBSERVE, 2u, sig_pointer, sizeof sig_pointer},
};
static const cint_host_table wlt_table = {4u, 0u, wlt_imports};
static const cint_host_table *const wlt_tables[1] = {&wlt_table};
static const cint_host_desc wlt_desc = {1u, 0u, wlt_tables};

static const cint_site_info wlt_sites[] = {{0u, 0u, NULL}, {3u, 1u, "fuel.charge"}, {4u, 5u, "host.call"}};
static const cint_module wlt_mod = {"app/wl_probe.ci", 15u, 3u, wlt_sites};
static const cint_module *const wlt_mods[] = {&wlt_mod};
static const uint8_t wlt_rev[32] = {0x57, 0x4c, 0x31, 0x04};
static const cint_program wlt_prog = {1u, 0u, wlt_mods, wlt_rev};
static const cint_site WLT_ENTRY = {0u, 1u};
static const cint_site WLT_CALL = {0u, 2u};
static const char wlt_sir[] = "module app.wl_probe\nsites app/wl_probe.ci\n";
static const cint_state_table wlt_state_empty = {0u, 0u, NULL, NULL};

typedef struct wlt_buf {
    uint8_t *b;
    size_t n;
    size_t cap;
} wlt_buf;

static cint_status wlt_sink_write(void *user, const uint8_t *p, size_t n)
{
    wlt_buf *b = (wlt_buf *)user;
    if (n > b->cap - b->n) {
        size_t next = b->cap == 0u ? 4096u : b->cap * 2u;
        uint8_t *nb;
        while (next - b->n < n) {
            next *= 2u;
        }
        nb = (uint8_t *)realloc(b->b, next);
        if (nb == NULL) {
            return CINT_RESOURCE;
        }
        b->b = nb;
        b->cap = next;
    }
    if (n > 0u) {
        memcpy(b->b + b->n, p, n);
        b->n += n;
    }
    return CINT_OK;
}

static uint32_t g_outside_xor;
static uint32_t g_inside_xor;
static int g_empty_rect;

/* Entry `draw`: calls wl/1.present on an 8x8 frame with damage (2..5, 1..4) (or empty 2..2, 1..4),
 * returning the error tag (2 = unavailable when granted without open, 1 = denied without grant). */
static cint_status f_wlt_draw(cint_ctx *ctx, int64_t fuel, int64_t depth, const uint64_t *args, uint64_t *result)
{
    uint32_t px[64];
    cint_value hv[7], hr;
    cint_status st = cint_rt_entry_begin(ctx, WLT_ENTRY, fuel, depth);
    (void)args;
    if (st != CINT_OK) {
        return st;
    }
    for (uint32_t i = 0u; i < 64u; i++) {
        px[i] = 0xFF000000u | (i * 0x010203u);
    }
    px[0] ^= g_outside_xor;
    px[63] ^= g_outside_xor;
    px[2u * 8u + 3u] ^= g_inside_xor;
    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[1], CINT_TAG_U32, px, 0, 64, 1, CINT_VIEW_READ);
    cint_rt_arg_scalar(&hv[2], CINT_TAG_I64, 8u);
    cint_rt_arg_scalar(&hv[3], CINT_TAG_I64, 2u);
    cint_rt_arg_scalar(&hv[4], CINT_TAG_I64, 1u);
    cint_rt_arg_scalar(&hv[5], CINT_TAG_I64, g_empty_rect ? 2u : 5u);
    cint_rt_arg_scalar(&hv[6], CINT_TAG_I64, 4u);
    cint_rt_result_init(&hr, 0u);
    if (cint_rt_host_call(ctx, WLT_CALL, 2u, hv, 7u, &hr, 4u)) {
        int64_t tag = hr.is_error != 0u ? hr.error : 0;
        memcpy(result, &tag, sizeof *result);
    }
    return cint_rt_entry_end(ctx);
}

static const uint32_t t_i64_0[] = {CINT_TAG_I64, 0u};
static const cint_observer_entry wlt_entries[] = {{0u, 4u, "draw", t_i64_0, f_wlt_draw}};
static const cint_observer wlt_obs = {1u, 0u, &wlt_prog, wlt_entries};

static cint_ctx *make_ctx(const char *grants, size_t grants_len)
{
    cint_ctx_config cfg;
    cint_ctx *ctx = NULL;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.program = &wlt_prog;
    cfg.frame_arena_bytes = 4096;
    cfg.imports = &wlt_desc;
    cfg.grants = (const uint8_t *)grants;
    cfg.grants_length = grants_len;
    if (cint_ctx_create(&cfg, &ctx) != CINT_OK) {
        return NULL;
    }
    if (cint_ctx_bind_state(ctx, &wlt_state_empty) != CINT_OK) {
        cint_ctx_destroy(ctx);
        return NULL;
    }
    return ctx;
}

static void test_service_rows_and_contracts(void)
{
    cint_ctx *ctx;
    cint_value hv[7], hr;
    int64_t ev[3] = {0, 0, 0}, bad_ev[2] = {0, 0};
    uint32_t px[16] = {0};

    /* Bad effect class (CINT_PURE) on a wl/1 row is refused at context creation. */
    {
        cint_host_import bad_imp = {{"wl/1.open", 9u, 0u}, CINT_PURE, 2u, sig_open, sizeof sig_open};
        cint_host_table bad_tab = {1u, 0u, &bad_imp};
        const cint_host_table *const bad_tabs[1] = {&bad_tab};
        cint_host_desc bad_desc = {1u, 0u, bad_tabs};
        cint_ctx_config cfg;
        cint_ctx *bad_ctx = NULL;
        memset(&cfg, 0, sizeof cfg);
        cfg.size = (uint32_t)sizeof cfg;
        cfg.program = &wlt_prog;
        cfg.imports = &bad_desc;
        CHECK(cint_ctx_create(&cfg, &bad_ctx) == CINT_REFUSED && bad_ctx == NULL, "pure wl/1.open refused");
    }

    /* Without grants: open, wait, present, pointer all return WlError.denied (tag 1). */
    ctx = make_ctx(NULL, 0u);
    CHECK(ctx != NULL, "the four wl/1 rows resolve without grants");
    if (ctx == NULL) {
        return;
    }
    CHECK(cint_rt_entry_begin(ctx, WLT_ENTRY, 100, 8) == CINT_OK, "entry open");
    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[1], CINT_TAG_I64, 0u);
    cint_rt_result_init(&hr, 0u);
    CHECK(cint_rt_host_call(ctx, WLT_CALL, 0u, hv, 2u, &hr, 4u) && hr.is_error == 1u && hr.error == 1,
          "wl/1.open without wl.surface returns denied (tag 1)");

    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[1], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[2], CINT_TAG_I64, ev, 0, 3, 1, CINT_VIEW_WRITE);
    cint_rt_result_init(&hr, CINT_TAG_I64);
    CHECK(cint_rt_host_call(ctx, WLT_CALL, 1u, hv, 3u, &hr, 4u) && hr.is_error == 1u && hr.error == 1,
          "wl/1.wait without wl.surface returns denied (tag 1)");

    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[1], CINT_TAG_U32, px, 0, 16, 1, CINT_VIEW_READ);
    cint_rt_arg_scalar(&hv[2], CINT_TAG_I64, 4u);
    cint_rt_arg_scalar(&hv[3], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[4], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[5], CINT_TAG_I64, 4u);
    cint_rt_arg_scalar(&hv[6], CINT_TAG_I64, 4u);
    cint_rt_result_init(&hr, 0u);
    CHECK(cint_rt_host_call(ctx, WLT_CALL, 2u, hv, 7u, &hr, 4u) && hr.is_error == 1u && hr.error == 1,
          "wl/1.present without wl.surface returns denied (tag 1)");

    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[1], CINT_TAG_I64, ev, 0, 3, 1, CINT_VIEW_WRITE);
    cint_rt_result_init(&hr, 0u);
    CHECK(cint_rt_host_call(ctx, WLT_CALL, 3u, hv, 2u, &hr, 4u) && hr.is_error == 1u && hr.error == 1,
          "wl/1.pointer without wl.input returns denied (tag 1)");
    CHECK(cint_rt_entry_end(ctx) == CINT_OK, "entry end");

    /* Contract violations fault the boundary (CINT_REFUSED -> E_UNSUPPORTED). */
    CHECK(cint_rt_entry_begin(ctx, WLT_ENTRY, 100, 8) == CINT_OK, "entry open for layer refusal");
    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[1], CINT_TAG_I64, 4u);
    cint_rt_result_init(&hr, 0u);
    CHECK(!cint_rt_host_call(ctx, WLT_CALL, 0u, hv, 2u, &hr, 4u) && cint_rt_entry_end(ctx) == CINT_FAULT &&
              cint_ctx_clear_fault(ctx) == CINT_OK,
          "layer 4 on wl/1.open faults boundary");

    CHECK(cint_rt_entry_begin(ctx, WLT_ENTRY, 100, 8) == CINT_OK, "entry open for short ev refusal");
    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[1], CINT_TAG_I64, bad_ev, 0, 2, 1, CINT_VIEW_WRITE);
    cint_rt_result_init(&hr, 0u);
    CHECK(!cint_rt_host_call(ctx, WLT_CALL, 3u, hv, 2u, &hr, 4u) && cint_rt_entry_end(ctx) == CINT_FAULT &&
              cint_ctx_clear_fault(ctx) == CINT_OK,
          "out I64[2] on wl/1.pointer faults boundary");

    CHECK(cint_rt_entry_begin(ctx, WLT_ENTRY, 100, 8) == CINT_OK, "entry open for out-of-bounds rect refusal");
    cint_rt_arg_scalar(&hv[0], CINT_TAG_I64, 0u);
    cint_rt_arg_view(&hv[1], CINT_TAG_U32, px, 0, 16, 1, CINT_VIEW_READ);
    cint_rt_arg_scalar(&hv[2], CINT_TAG_I64, 4u);
    cint_rt_arg_scalar(&hv[3], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[4], CINT_TAG_I64, 0u);
    cint_rt_arg_scalar(&hv[5], CINT_TAG_I64, 5u);
    cint_rt_arg_scalar(&hv[6], CINT_TAG_I64, 4u);
    cint_rt_result_init(&hr, 0u);
    CHECK(!cint_rt_host_call(ctx, WLT_CALL, 2u, hv, 7u, &hr, 4u) && cint_rt_entry_end(ctx) == CINT_FAULT &&
              cint_ctx_clear_fault(ctx) == CINT_OK,
          "x1 > row_w on wl/1.present faults boundary");
    cint_ctx_destroy(ctx);
}

static void test_wl_present_recording(void)
{
    static const cint_code_module code = {
        {"app/wl_probe.ci", 15u, 0u}, (const uint8_t *)wlt_sir, sizeof wlt_sir - 1u, NULL, 0u};
    static const char grant_surface[] = "wl.surface";
    static const uint8_t empty_byte[1] = {0};
    wlt_buf rec = {NULL, 0u, 0u};
    cint_sink sink = {wlt_sink_write, &rec};
    cint_recorder *r = NULL;
    cint_recording_info info;
    cint_recording_event ev;
    cint_replay_config cfg;
    cint_replay_report rep;
    cint_ctx *ctx, *fresh;
    uint8_t rect_bytes[36], digest_want[32];
    uint64_t res = 0u;
    size_t off = 0u;

    memset(&cfg, 0, sizeof cfg);
    cfg.size = (uint32_t)sizeof cfg;
    cfg.entries = &wlt_obs;

    for (uint32_t y = 1u; y < 4u; y++) {
        for (uint32_t x = 2u; x < 5u; x++) {
            uint32_t pix = 0xFF000000u | ((y * 8u + x) * 0x010203u);
            rect_bytes[off++] = (uint8_t)(pix & 0xFFu);
            rect_bytes[off++] = (uint8_t)((pix >> 8) & 0xFFu);
            rect_bytes[off++] = (uint8_t)((pix >> 16) & 0xFFu);
            rect_bytes[off++] = (uint8_t)((pix >> 24) & 0xFFu);
        }
    }
    cint_sha256(rect_bytes, sizeof rect_bytes, digest_want);

    /* Full mode: recorded with wl.surface granted (returns unavailable = 2 because open was not called).
     * Request block is 101 bytes holding the 32-byte damage-rectangle SHA-256 rather than 64*4 pixel bytes. */
    g_outside_xor = 0u;
    g_inside_xor = 0u;
    g_empty_rect = 0;
    ctx = make_ctx(grant_surface, sizeof grant_surface - 1u);
    CHECK(ctx != NULL && cint_rec_begin(ctx, &wlt_obs, &code, 1u, CINT_RECORD_FULL, &sink, &r) == CINT_OK &&
              cint_rec_entry(r, 0u, NULL, 50, 8, &res) == CINT_OK && res == 2u && cint_rec_end(r) == CINT_OK,
          "wl/1.present recorded in full mode");
    cint_ctx_destroy(ctx);

    CHECK(cint_recording_decode(rec.b, rec.n, &info) == CINT_OK, "full recording decodes");
    memset(&ev, 0, sizeof ev);
    while (cint_recording_next(&info, &ev) == CINT_OK && ev.kind != CINT_EVENT_EFFECT) {
    }
    CHECK(ev.kind == CINT_EVENT_EFFECT && ev.name.len == 12u && memcmp(ev.name.bytes, "wl/1.present", 12u) == 0 &&
              ev.data_len == 101u && memcmp(ev.data + 24u, digest_want, 32u) == 0 && ev.response_len == 9u,
          "request block stores 32-byte damage-rectangle SHA-256 (101 bytes total)");

    /* Replay on a context WITHOUT wl.surface grant and with mutated outside pixels:
     * if wl/1.present were called live, it would return denied (tag 1) and diverge from unavailable (tag 2). */
    g_outside_xor = 0x00ABCDEFu;
    fresh = make_ctx(NULL, 0u);
    CHECK(fresh != NULL && cint_replay(fresh, &info, &cfg, &rep) == CINT_OK && rep.status == CINT_OK &&
              rep.boundaries == 1u,
          "full replay ignores pixels outside damage and does not call wl/1.present live");
    cint_ctx_destroy(fresh);
    g_outside_xor = 0u;

    /* Mutating 1 pixel inside (2..5, 1..4) diverges at the effect. */
    g_inside_xor = 1u;
    fresh = make_ctx(NULL, 0u);
    CHECK(fresh != NULL && cint_replay(fresh, &info, &cfg, &rep) == CINT_OK && rep.status == CINT_DIVERGED &&
              rep.what == CINT_REPLAY_EFFECT,
          "full replay diverges when a pixel inside the damage rectangle differs");
    cint_ctx_destroy(fresh);
    g_inside_xor = 0u;

    /* Digest mode: replay STILL does not re-perform output-only wl/1.present (SPEC-03 H-7, H-17).
     * Replaying on a grantless context proves no live call is made (live would return tag 1 != tag 2). */
    rec.n = 0u;
    ctx = make_ctx(grant_surface, sizeof grant_surface - 1u);
    CHECK(ctx != NULL && cint_rec_begin(ctx, &wlt_obs, &code, 1u, CINT_RECORD_DIGEST, &sink, &r) == CINT_OK &&
              cint_rec_entry(r, 0u, NULL, 50, 8, &res) == CINT_OK && res == 2u && cint_rec_end(r) == CINT_OK,
          "wl/1.present recorded in digest mode");
    cint_ctx_destroy(ctx);
    CHECK(cint_recording_decode(rec.b, rec.n, &info) == CINT_OK && info.mode == CINT_RECORD_DIGEST,
          "digest recording decodes");
    fresh = make_ctx(NULL, 0u);
    CHECK(fresh != NULL && cint_replay(fresh, &info, &cfg, &rep) == CINT_OK && rep.status == CINT_OK &&
              rep.boundaries == 1u,
          "digest replay does not re-perform output-only wl/1.present either");
    cint_ctx_destroy(fresh);

    /* Empty damage rectangle (2..2, 1..4) hashes 0 bytes cleanly. */
    rec.n = 0u;
    g_empty_rect = 1;
    cint_sha256(empty_byte, 0u, digest_want);
    ctx = make_ctx(grant_surface, sizeof grant_surface - 1u);
    CHECK(ctx != NULL && cint_rec_begin(ctx, &wlt_obs, &code, 1u, CINT_RECORD_FULL, &sink, &r) == CINT_OK &&
              cint_rec_entry(r, 0u, NULL, 50, 8, &res) == CINT_OK && cint_rec_end(r) == CINT_OK,
          "empty damage rectangle recorded");
    cint_ctx_destroy(ctx);
    CHECK(cint_recording_decode(rec.b, rec.n, &info) == CINT_OK, "empty damage recording decodes");
    memset(&ev, 0, sizeof ev);
    while (cint_recording_next(&info, &ev) == CINT_OK && ev.kind != CINT_EVENT_EFFECT) {
    }
    CHECK(ev.kind == CINT_EVENT_EFFECT && ev.data_len == 101u && memcmp(ev.data + 24u, digest_want, 32u) == 0,
          "empty damage rectangle carries SHA-256 of empty byte string");
    fresh = make_ctx(NULL, 0u);
    CHECK(fresh != NULL && cint_replay(fresh, &info, &cfg, &rep) == CINT_OK && rep.status == CINT_OK,
          "empty damage rectangle replays cleanly");
    cint_ctx_destroy(fresh);
    g_empty_rect = 0;

    free(rec.b);
}

int main(void)
{
#if defined(CINT_RT_HELPERS_BUILTIN)
    const char *mode = "builtin";
#else
    const char *mode = "portable";
#endif
    test_service_rows_and_contracts();
    test_wl_present_recording();
    printf("helper mode: %s | wl checks: passed %ld, failed %ld\n", mode, s_pass, s_fail);
    return s_fail == 0 ? 0 : 1;
}
