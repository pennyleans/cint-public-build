/* cint_wl.c: the `wl/1` Wayland layer-shell service of the runtime's standard service table
 * (SPEC-03 H-7, H-8a, A-10; SPEC-07 SEC-OS-10, SEC-OS-12, SEC-CAP-14, catalog rows `wl.surface`
 * and `wl.input`; ruling OQ-516 B; docs/design/notes/2026-12-14-wakeboard-in-cint.md section 5).
 *
 * rt/cint_rt.c includes this file after rt/cint_console.c, so the code is part of the cint_rt
 * library, counted in its own SPEC-09 4.2 row, and the standard service table at the end of this
 * file (cint_rt_service_find) joins the rows of fs/1, console/1 and wl/1. Every failure of an
 * operation is a value of lib/wl.ci's WlError, in tag order denied 1, unavailable 2, closed 3,
 * busy 4; a contract violation (a handle other than 0, a layer outside 0..3, a rectangle outside
 * px, or a view of another type, permission or stride) is CINT_REFUSED, the boundary fault
 * host.error.<name> (A-6).
 */

#define WL_DENIED 1
#define WL_UNAVAILABLE 2
#define WL_CLOSED 3
#define WL_BUSY 4

#if defined(__linux__) && !defined(CINT_WL_NO_HEADER) && defined(__has_include)
#if __has_include(<wayland-client.h>)
#define CINT_WL_LINUX 1
#endif
#endif

#if defined(CINT_WL_LINUX)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

extern CINT_RT_INTERNAL const char cint_rt_wl_tag[16];
CINT_RT_INTERNAL const char cint_rt_wl_tag[16] = "CINT_WL_READY_1";

#pragma weak wl_buffer_interface
#pragma weak wl_callback_interface
#pragma weak wl_compositor_interface
#pragma weak wl_display_cancel_read
#pragma weak wl_display_connect
#pragma weak wl_display_disconnect
#pragma weak wl_display_dispatch_pending
#pragma weak wl_display_flush
#pragma weak wl_display_get_error
#pragma weak wl_display_get_fd
#pragma weak wl_display_prepare_read
#pragma weak wl_display_read_events
#pragma weak wl_display_roundtrip
#pragma weak wl_output_interface
#pragma weak wl_pointer_interface
#pragma weak wl_proxy_add_listener
#pragma weak wl_proxy_destroy
#pragma weak wl_proxy_get_version
#pragma weak wl_proxy_marshal_flags
#pragma weak wl_registry_interface
#pragma weak wl_seat_interface
#pragma weak wl_shm_interface
#pragma weak wl_shm_pool_interface
#pragma weak wl_surface_interface

#include "wl/xdg-shell-client-protocol.h"
#include "wl/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wl/ext-idle-notify-v1-client-protocol.h"
#include "wl/xdg-shell-protocol.c"
#include "wl/wlr-layer-shell-unstable-v1-protocol.c"
#include "wl/ext-idle-notify-v1-protocol.c"

#define WL_MAX_OUTS 8u
#define WL_Q_CAP 256u

typedef struct wl_ev_row {
    int64_t kind, a, b, c;
} wl_ev_row;

typedef struct wl_out_slot {
    struct wl_output *proxy;
    uint32_t reg_name;
    int32_t scale;
    char name[64];
} wl_out_slot;

typedef struct wl_hypr_mon {
    char name[64];
    int64_t x, y;
} wl_hypr_mon;

typedef struct wl_shm_slot {
    struct wl_buffer *buf;
    uint32_t *map;
    size_t bytes;
    int fd;
    int32_t w, h;
    int busy, valid, stale;
    int32_t sx0, sy0, sx1, sy1;
} wl_shm_slot;

struct cint_rt_wl {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_callback *frame_cb;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct ext_idle_notifier_v1 *idle_notifier;
    struct ext_idle_notification_v1 *idle_note;
    wl_out_slot outs[WL_MAX_OUTS];
    uint32_t nouts;
    struct wl_output *active_out;
    int32_t cfg_w, cfg_h, scale, applied_scale;
    int is_closed, dead, has_ptr_pos;
    int64_t ptr_x, ptr_y;
    int niri_state, niri_fd;
    char niri_path[256];
    int hypr_state, hypr_mons_ok;
    char hypr_path[256];
    wl_hypr_mon hypr_mons[WL_MAX_OUTS];
    uint32_t nhypr_mons;
    uint64_t shm_seq;
    wl_shm_slot bufs[2];
    wl_ev_row q[WL_Q_CAP];
    uint32_t q_head, q_count;
};
static bool wl_linked(void) {
    struct wl_display *(*volatile fn)(const char *) = wl_display_connect;
    return fn != NULL;
}
static int64_t wl_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}
static void wl_push_ev(struct cint_rt_wl *w, int64_t kind, int64_t a, int64_t b, int64_t c) {
    if (w->q_count > 0u) {
        uint32_t last = (w->q_head + w->q_count - 1u) % WL_Q_CAP;
        if ((kind == 1 || kind == 3) && w->q[last].kind == kind) {
            w->q[last].a = a;
            w->q[last].b = b;
            w->q[last].c = c;
            return;
        }
    }
    if (w->q_count == WL_Q_CAP) {
        if (kind == 3) return;
        w->q_head = (w->q_head + 1u) % WL_Q_CAP;
        w->q_count--;
    }
    uint32_t idx = (w->q_head + w->q_count) % WL_Q_CAP;
    w->q[idx] = (wl_ev_row){kind, a, b, c};
    w->q_count++;
}
static wl_out_slot *wl_find_out(struct cint_rt_wl *w, struct wl_output *out) {
    for (uint32_t i = 0u; i < w->nouts; i++) { if (w->outs[i].proxy == out) return &w->outs[i]; }
    return NULL;
}
static const char *wl_active_out_name(const struct cint_rt_wl *w) {
    for (uint32_t i = 0u; i < w->nouts; i++) {
        if (w->outs[i].proxy == w->active_out && w->outs[i].name[0] != '\0') return w->outs[i].name;
    }
    return NULL;
}
static void wl_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp,
                        const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
}
static void wl_out_mode(void *d, struct wl_output *o, uint32_t fl, int32_t width, int32_t height, int32_t rf) {
    (void)d; (void)o; (void)fl; (void)width; (void)height; (void)rf;
}
static void wl_out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void wl_out_desc(void *d, struct wl_output *o, const char *s) { (void)d; (void)o; (void)s; }
static void wl_out_scale(void *d, struct wl_output *o, int32_t factor) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    wl_out_slot *s = wl_find_out(w, o);
    int32_t sc = factor > 1 ? factor : 1;
    if (s != NULL) s->scale = sc;
    if ((w->active_out == o || (w->active_out == NULL && s == &w->outs[0])) && w->scale != sc) {
        w->scale = sc;
        if (w->cfg_w > 0 && w->cfg_h > 0) wl_push_ev(w, 1, w->cfg_w, w->cfg_h, w->scale);
    }
}
static void wl_out_name(void *d, struct wl_output *o, const char *name) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    wl_out_slot *s = wl_find_out(w, o);
    if (s != NULL && name != NULL) {
        size_t n = strlen(name);
        if (n >= sizeof s->name) n = sizeof s->name - 1u;
        memcpy(s->name, name, n);
        s->name[n] = '\0';
    }
}
static const struct wl_output_listener wl_out_listener = {
    .geometry = wl_out_geom, .mode = wl_out_mode, .done = wl_out_done,
    .scale = wl_out_scale, .name = wl_out_name, .description = wl_out_desc,
};
static void wl_surf_enter(void *d, struct wl_surface *surf, struct wl_output *out) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    wl_out_slot *s = wl_find_out(w, out);
    (void)surf;
    w->active_out = out;
    if (s != NULL && s->scale != w->scale) {
        w->scale = s->scale;
        if (w->cfg_w > 0 && w->cfg_h > 0) wl_push_ev(w, 1, w->cfg_w, w->cfg_h, w->scale);
    }
}
static void wl_surf_leave(void *d, struct wl_surface *surf, struct wl_output *out) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    (void)surf;
    if (w->active_out == out) w->active_out = NULL;
}
static const struct wl_surface_listener wl_surf_listener = {.enter = wl_surf_enter, .leave = wl_surf_leave};
static void wl_ptr_enter(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s, wl_fixed_t sx, wl_fixed_t sy) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    (void)p; (void)ser; (void)s;
    w->ptr_x = (int64_t)sx;
    w->ptr_y = (int64_t)sy;
    w->has_ptr_pos = 1;
}
static void wl_ptr_leave(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s) {
    (void)d; (void)p; (void)ser; (void)s;
}
static void wl_ptr_motion(void *d, struct wl_pointer *p, uint32_t tm, wl_fixed_t sx, wl_fixed_t sy) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    (void)p; (void)tm;
    w->ptr_x = (int64_t)sx;
    w->ptr_y = (int64_t)sy;
    w->has_ptr_pos = 1;
    wl_push_ev(w, 3, (int64_t)sx, (int64_t)sy, 0);
}
static void wl_ptr_button(void *d, struct wl_pointer *p, uint32_t ser, uint32_t tm, uint32_t btn, uint32_t st) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    (void)p; (void)ser; (void)tm;
    wl_push_ev(w, 4, (int64_t)btn, st == WL_POINTER_BUTTON_STATE_PRESSED ? 1 : 0, 0);
}
static void wl_ptr_axis(void *d, struct wl_pointer *p, uint32_t tm, uint32_t ax, wl_fixed_t v) {
    (void)d; (void)p; (void)tm; (void)ax; (void)v;
}
static const struct wl_pointer_listener wl_ptr_listener = {
    .enter = wl_ptr_enter, .leave = wl_ptr_leave, .motion = wl_ptr_motion,
    .button = wl_ptr_button, .axis = wl_ptr_axis,
};
static void wl_ptr_destroy_one(struct wl_pointer *p) {
    if (wl_proxy_get_version((struct wl_proxy *)p) >= WL_POINTER_RELEASE_SINCE_VERSION)
        wl_pointer_release(p);
    else
        wl_pointer_destroy(p);
}
static void wl_seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) != 0u && w->pointer == NULL) {
        w->pointer = wl_seat_get_pointer(seat);
        if (w->pointer != NULL) (void)wl_pointer_add_listener(w->pointer, &wl_ptr_listener, w);
    } else if ((caps & WL_SEAT_CAPABILITY_POINTER) == 0u && w->pointer != NULL) {
        wl_ptr_destroy_one(w->pointer);
        w->pointer = NULL;
    }
}
static void wl_seat_name(void *d, struct wl_seat *seat, const char *name) { (void)d; (void)seat; (void)name; }
static const struct wl_seat_listener wl_seat_listener = {.capabilities = wl_seat_caps, .name = wl_seat_name};
static void wl_idle_on(void *d, struct ext_idle_notification_v1 *n) {
    (void)n;
    wl_push_ev((struct cint_rt_wl *)d, 5, 1, 0, 0);
}
static void wl_idle_off(void *d, struct ext_idle_notification_v1 *n) {
    (void)n;
    wl_push_ev((struct cint_rt_wl *)d, 5, 0, 0, 0);
}
static const struct ext_idle_notification_v1_listener wl_idle_listener = {.idled = wl_idle_on, .resumed = wl_idle_off};
static void wl_reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    if (strcmp(iface, "wl_compositor") == 0 && w->compositor == NULL) {
        w->compositor = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4u ? ver : 4u);
    } else if (strcmp(iface, "wl_shm") == 0 && w->shm == NULL) {
        w->shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1u);
    } else if (strcmp(iface, "zwlr_layer_shell_v1") == 0 && w->layer_shell == NULL) {
        w->layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4u ? ver : 4u);
    } else if (strcmp(iface, "wl_seat") == 0 && w->seat == NULL) {
        w->seat = (struct wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, ver < 4u ? ver : 4u);
        if (w->seat != NULL) (void)wl_seat_add_listener(w->seat, &wl_seat_listener, w);
    } else if (strcmp(iface, "ext_idle_notifier_v1") == 0 && w->idle_notifier == NULL) {
        w->idle_notifier = (struct ext_idle_notifier_v1 *)wl_registry_bind(reg, name, &ext_idle_notifier_v1_interface, 1u);
    } else if (strcmp(iface, "wl_output") == 0 && w->nouts < WL_MAX_OUTS) {
        struct wl_output *o = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, ver < 4u ? ver : 4u);
        if (o != NULL) {
            wl_out_slot *s = &w->outs[w->nouts++];
            s->proxy = o;
            s->reg_name = name;
            s->scale = 1;
            s->name[0] = '\0';
            (void)wl_output_add_listener(o, &wl_out_listener, w);
        }
    }
}
static void wl_reg_remove(void *d, struct wl_registry *reg, uint32_t name) { (void)d; (void)reg; (void)name; }
static const struct wl_registry_listener wl_reg_listener = {.global = wl_reg_global, .global_remove = wl_reg_remove};
static void wl_layer_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t width, uint32_t height) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    w->cfg_w = width > 0u ? (int32_t)width : (w->cfg_w > 0 ? w->cfg_w : 1920);
    w->cfg_h = height > 0u ? (int32_t)height : (w->cfg_h > 0 ? w->cfg_h : 1080);
    w->hypr_mons_ok = 0;
    wl_push_ev(w, 1, w->cfg_w, w->cfg_h, w->scale);
}
static void wl_layer_closed(void *d, struct zwlr_layer_surface_v1 *ls) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    (void)ls;
    w->is_closed = 1;
    wl_push_ev(w, 6, 0, 0, 0);
}
static const struct zwlr_layer_surface_v1_listener wl_layer_listener = {
    .configure = wl_layer_configure, .closed = wl_layer_closed,
};
static void wl_frame_done(void *d, struct wl_callback *cb, uint32_t ms) {
    struct cint_rt_wl *w = (struct cint_rt_wl *)d;
    wl_callback_destroy(cb);
    if (w->frame_cb == cb) w->frame_cb = NULL;
    wl_push_ev(w, 2, (int64_t)ms, 0, 0);
}
static const struct wl_callback_listener wl_frame_listener = {.done = wl_frame_done};
static void wl_buf_release(void *d, struct wl_buffer *buf) { (void)buf; ((wl_shm_slot *)d)->busy = 0; }
static const struct wl_buffer_listener wl_buf_listener = {.release = wl_buf_release};
static void wl_slot_free(wl_shm_slot *s) {
    if (s->buf != NULL) wl_buffer_destroy(s->buf);
    if (s->map != NULL && s->map != MAP_FAILED) (void)munmap(s->map, s->bytes);
    if (s->fd >= 0) (void)close(s->fd);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}
static int wl_open_shm(struct cint_rt_wl *w) {
    static const char hex[] = "0123456789abcdef";
    uint64_t seed = (uint64_t)getpid() * UINT64_C(0x9E3779B97F4A7C15), rnd = 0u;
    struct timespec ts;
    int ufd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) { if (read(ufd, &rnd, sizeof rnd) == (ssize_t)sizeof rnd) seed ^= rnd; (void)close(ufd); }
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) seed ^= ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec;
    for (uint32_t a = 0u; a < 32u; a++) {
        char name[32] = "/cint-wl-";
        uint64_t x = seed + (++w->shm_seq) * UINT64_C(0xBF58476D1CE4E5B9) + a;
        for (int i = 0; i < 16; i++) name[9 + i] = hex[(x >> (i * 4)) & 0xFu];
        name[25] = '\0';
        int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) { if (errno == EEXIST) continue; return -1; }
        (void)shm_unlink(name);
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
        return fd;
    }
    return -1;
}
static int wl_slot_init(struct cint_rt_wl *w, wl_shm_slot *s, int32_t bw, int32_t bh) {
    size_t stride = (size_t)bw * 4u, bytes = stride * (size_t)bh;
    int fd = wl_open_shm(w);
    struct wl_shm_pool *pool;
    if (fd < 0) return -1;
    while (ftruncate(fd, (off_t)bytes) != 0) {
        if (errno == EINTR) continue;
        (void)close(fd);
        return -1;
    }
    void *map = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { (void)close(fd); return -1; }
    pool = wl_shm_create_pool(w->shm, fd, (int32_t)bytes);
    if (pool == NULL) {
        (void)munmap(map, bytes);
        (void)close(fd);
        return -1;
    }
    s->buf = wl_shm_pool_create_buffer(pool, 0, bw, bh, (int32_t)stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    if (s->buf == NULL) {
        (void)munmap(map, bytes);
        (void)close(fd);
        return -1;
    }
    s->map = (uint32_t *)map;
    s->bytes = bytes;
    s->fd = fd;
    s->w = bw;
    s->h = bh;
    (void)wl_buffer_add_listener(s->buf, &wl_buf_listener, s);
    return 0;
}
static bool wl_ev_allowed(int64_t kind, bool allow_input) {
    return allow_input || (kind != 3 && kind != 4 && kind != 5);
}
static bool wl_has_ev(struct cint_rt_wl *w, bool allow_input) {
    for (uint32_t i = 0u; i < w->q_count; i++) {
        if (wl_ev_allowed(w->q[(w->q_head + i) % WL_Q_CAP].kind, allow_input)) return true;
    }
    return false;
}
/* Whether a configure row is queued that `wait` has not yet handed to the program. */
static bool wl_cfg_queued(const struct cint_rt_wl *w) {
    for (uint32_t i = 0u; i < w->q_count; i++) {
        if (w->q[(w->q_head + i) % WL_Q_CAP].kind == 1) return true;
    }
    return false;
}
static int64_t wl_drain_ev(struct cint_rt_wl *w, bool allow_input, int64_t *dst, int64_t max_rows) {
    int64_t rows = 0;
    while (w->q_count > 0u && rows < max_rows) {
        wl_ev_row r = w->q[w->q_head];
        w->q_head = (w->q_head + 1u) % WL_Q_CAP;
        w->q_count--;
        if (!wl_ev_allowed(r.kind, allow_input)) continue;
        dst[rows * 4] = r.kind;
        dst[rows * 4 + 1] = r.a;
        dst[rows * 4 + 2] = r.b;
        dst[rows * 4 + 3] = r.c;
        rows++;
    }
    return rows;
}
static void wl_poll_once(struct cint_rt_wl *w, int timeout_ms, bool allow_input, bool stop_if_queued) {
    while (wl_display_prepare_read(w->display) != 0) {
        if (wl_display_dispatch_pending(w->display) < 0) { w->dead = 1; return; }
    }
    if (stop_if_queued && wl_has_ev(w, allow_input)) { wl_display_cancel_read(w->display); return; }
    if (wl_display_flush(w->display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(w->display);
        w->dead = 1;
        return;
    }
    struct pollfd pfd = {.fd = wl_display_get_fd(w->display), .events = POLLIN, .revents = 0};
    int pr = poll(&pfd, 1u, timeout_ms);
    if (pr > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
        if (wl_display_read_events(w->display) < 0 || wl_display_dispatch_pending(w->display) < 0) w->dead = 1;
    } else { wl_display_cancel_read(w->display); if (pr < 0 && errno != EINTR) w->dead = 1; }
}

/* ----------------------------------------------------- integer JSON + niri/Hyprland pointer IPC */

static bool wl_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* Parses an ASCII decimal number `[-]digits[.digits]` into Q24.8 (`wl_fixed`) without floats. */
static bool wl_parse_q24_8(const char *s, size_t n, int64_t *out) {
    size_t i = 0u;
    bool neg = false;
    int64_t whole = 0, frac = 0, div = 1;
    uint32_t idig = 0u, fdig = 0u;
    while (i < n && wl_ws(s[i])) i++;
    while (n > i && wl_ws(s[n - 1u])) n--;
    if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        if (whole > 8388600) return false;
        whole = whole * 10 + (s[i++] - '0');
        idig++;
    }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            if (fdig < 6u) { frac = frac * 10 + (s[i] - '0'); div *= 10; }
            fdig++;
            i++;
        }
    }
    if (i != n || (idig == 0u && fdig == 0u)) return false;
    int64_t mag = whole * 256 + (frac * 256 + div / 2) / div;
    *out = neg ? -mag : mag;
    return true;
}

/* Depth-1 field lookup in a JSON object `[s, s + n)`: sets `[*vs, *ve)` to the raw value slice. */
static bool wl_json_field(const char *s, size_t n, const char *key, const char **vs, const char **ve) {
    size_t klen = strlen(key), i = 0u, start = 0u, val_at = 0u;
    int depth = 0, in_str = 0, have_key = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\') {
                i++;
            } else if (c == '"') {
                in_str = 0;
                if (depth == 1 && !have_key && s[start] == '"') {
                    size_t j = i + 1u;
                    while (j < n && wl_ws(s[j])) j++;
                    if (j < n && s[j] == ':') {
                        have_key = (i - (start + 1u) == klen && memcmp(s + start + 1u, key, klen) == 0) ? 1 : -1;
                        val_at = j + 1u;
                    }
                }
            }
        } else if (c == '"') {
            in_str = 1;
            if (depth == 1 && !have_key) start = i;
        } else if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            if (depth == 0) {
                if (have_key == 1) {
                    *vs = s + val_at;
                    *ve = s + i;
                    return true;
                }
                break;
            }
        } else if (c == ',' && depth == 1 && have_key != 0) {
            if (have_key == 1) {
                *vs = s + val_at;
                *ve = s + i;
                return true;
            }
            have_key = 0;
        }
    }
    return false;
}
static bool wl_json_str(const char *vs, const char *ve, char *dst, size_t cap) {
    while (vs < ve && wl_ws(*vs)) vs++;
    while (ve > vs && wl_ws(ve[-1])) ve--;
    if (ve - vs < 2 || *vs != '"' || ve[-1] != '"') return false;
    vs++;
    ve--;
    size_t out = 0u;
    while (vs < ve && out + 1u < cap) { if (*vs == '\\' && vs + 1 < ve) vs++; dst[out++] = *vs++; }
    dst[out] = '\0';
    return vs == ve;
}
static int wl_unix_connect(const char *path) {
    struct sockaddr_un addr;
    size_t n = path != NULL ? strlen(path) : 0u;
    if (n == 0u || n >= sizeof addr.sun_path) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct timeval tv = {.tv_sec = 0, .tv_usec = 8000};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, n + 1u);
    if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) { (void)close(fd); return -1; }
    return fd;
}
static bool wl_write_all(int fd, const char *buf, size_t n) {
    size_t at = 0u;
    while (at < n) {
        ssize_t w = send(fd, buf + at, n - at, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        at += (size_t)w;
    }
    return true;
}

/* One niri `CursorPosition` request and newline-terminated reply; drops the socket on any short or late read. */
static bool wl_niri_request(struct cint_rt_wl *w, char *line, size_t cap, size_t *out_len) {
    static const char req[] = "\"CursorPosition\"\n";
    if (w->niri_fd < 0) w->niri_fd = wl_unix_connect(w->niri_path);
    if (w->niri_fd < 0) return false;
    if (!wl_write_all(w->niri_fd, req, sizeof req - 1u)) {
        (void)close(w->niri_fd);
        w->niri_fd = -1;
        return false;
    }
    size_t n = 0u;
    while (n + 1u < cap) {
        ssize_t r = read(w->niri_fd, line + n, cap - 1u - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        const char *nl = (const char *)memchr(line + n, '\n', (size_t)r);
        n += (size_t)r;
        if (nl != NULL) { size_t len = (size_t)(nl - line) + 1u; line[len] = '\0'; *out_len = len; return true; }
    }
    (void)close(w->niri_fd);
    w->niri_fd = -1;
    return false;
}

/* Returns: 1 answered `(qx, qy)`, 2 niri live and pointer off output, 0 query failed, -1 niri unavailable. */
static int wl_niri_cursor(struct cint_rt_wl *w, int64_t *qx, int64_t *qy) {
    char line[1024], out[64];
    size_t n = 0u;
    if (w->niri_state < 0) return -1;
    if (w->niri_state == 0) {
        const char *p = getenv("NIRI_SOCKET");
        if (p == NULL || p[0] == '\0' || strlen(p) >= sizeof w->niri_path) { w->niri_state = -1; return -1; }
        memcpy(w->niri_path, p, strlen(p) + 1u);
        if (!wl_niri_request(w, line, sizeof line, &n) || strstr(line, "\"CursorPosition\"") == NULL ||
            strstr(line, "\"Ok\"") == NULL) {
            if (w->niri_fd >= 0) (void)close(w->niri_fd);
            w->niri_fd = -1;
            w->niri_state = -1;
            return -1;
        }
        w->niri_state = 1;
    } else if (!wl_niri_request(w, line, sizeof line, &n) || strstr(line, "\"Ok\"") == NULL) { return 0; }
    const char *cp = strstr(line, "\"CursorPosition\"");
    if (cp == NULL) return 0;
    const char *obj = strchr(cp + 16, '{');
    if (obj == NULL) return strstr(cp + 16, "null") != NULL ? 2 : 0;
    const char *vs, *ve;
    size_t rem = (size_t)((line + n) - obj);
    if (!wl_json_field(obj, rem, "output", &vs, &ve) || !wl_json_str(vs, ve, out, sizeof out)) return 0;
    const char *want = wl_active_out_name(w);
    if (want != NULL && strcmp(want, out) != 0) return 2;
    if (!wl_json_field(obj, rem, "x", &vs, &ve) || !wl_parse_q24_8(vs, (size_t)(ve - vs), qx)) return 0;
    if (!wl_json_field(obj, rem, "y", &vs, &ve) || !wl_parse_q24_8(vs, (size_t)(ve - vs), qy)) return 0;
    return 1;
}
static bool wl_hypr_request(const char *sock, const char *cmd, char *buf, size_t cap, size_t *out_len) {
    int fd = wl_unix_connect(sock);
    if (fd < 0) return false;
    bool ok = wl_write_all(fd, cmd, strlen(cmd));
    size_t n = 0u;
    while (ok && n + 1u < cap) {
        ssize_t r = read(fd, buf + n, cap - 1u - n);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) ok = false;
        if (r <= 0) break;
        n += (size_t)r;
    }
    (void)close(fd);
    if (!ok) return false;
    buf[n] = '\0';
    *out_len = n;
    return true;
}
static void wl_hypr_load_monitors(struct cint_rt_wl *w) {
    char buf[8192];
    size_t n = 0u, start = 0u;
    int depth = 0, in_str = 0;
    w->nhypr_mons = 0u;
    w->hypr_mons_ok = 1;
    if (!wl_hypr_request(w->hypr_path, "j/monitors", buf, sizeof buf, &n)) return;
    for (size_t i = 0u; i < n && w->nhypr_mons < WL_MAX_OUTS; i++) {
        char c = buf[i];
        if (in_str) {
            if (c == '\\') i++;
            else if (c == '"') in_str = 0;
        } else if (c == '"') {
            in_str = 1;
        } else if (c == '{') {
            if (depth == 1) start = i;
            depth++;
        } else if (c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            if (c == '}' && depth == 1) {
                const char *obj = buf + start, *vs, *ve;
                size_t olen = i - start + 1u;
                wl_hypr_mon m;
                if (wl_json_field(obj, olen, "name", &vs, &ve) && wl_json_str(vs, ve, m.name, sizeof m.name) &&
                    wl_json_field(obj, olen, "x", &vs, &ve) && wl_parse_q24_8(vs, (size_t)(ve - vs), &m.x) &&
                    wl_json_field(obj, olen, "y", &vs, &ve) && wl_parse_q24_8(vs, (size_t)(ve - vs), &m.y)) {
                    w->hypr_mons[w->nhypr_mons++] = m;
                }
            }
        }
    }
}

/* Returns: 1 answered `(qx, qy)`, 2 Hyprland live and pointer off output, 0 query failed, -1 unavailable. */
static int wl_hypr_cursor(struct cint_rt_wl *w, int64_t *qx, int64_t *qy) {
    struct stat sb;
    char buf[1024];
    size_t n = 0u;
    if (w->hypr_state < 0) return -1;
    if (w->hypr_state == 0) {
        const char *rt = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
        int k = (rt != NULL && sig != NULL && rt[0] != '\0' && sig[0] != '\0')
                    ? snprintf(w->hypr_path, sizeof w->hypr_path, "%s/hypr/%s/.socket.sock", rt, sig)
                    : -1;
        if (k <= 0 || (size_t)k >= sizeof w->hypr_path || stat(w->hypr_path, &sb) != 0) {
            w->hypr_state = -1;
            return -1;
        }
        w->hypr_state = 1;
    }
    if (!w->hypr_mons_ok) wl_hypr_load_monitors(w);
    if (!wl_hypr_request(w->hypr_path, "j/cursorpos", buf, sizeof buf, &n)) return 0;
    const char *vs, *ve;
    int64_t cx = 0, cy = 0, ox = 0, oy = 0;
    if (!wl_json_field(buf, n, "x", &vs, &ve) || !wl_parse_q24_8(vs, (size_t)(ve - vs), &cx)) return 0;
    if (!wl_json_field(buf, n, "y", &vs, &ve) || !wl_parse_q24_8(vs, (size_t)(ve - vs), &cy)) return 0;
    if (w->nhypr_mons > 0u) {
        const char *want = wl_active_out_name(w);
        const wl_hypr_mon *pick = want == NULL ? &w->hypr_mons[0] : NULL;
        for (uint32_t i = 0u; want != NULL && i < w->nhypr_mons; i++) {
            if (strcmp(w->hypr_mons[i].name, want) == 0) { pick = &w->hypr_mons[i]; break; }
        }
        if (pick == NULL) return 2;
        ox = pick->x;
        oy = pick->y;
    }
    *qx = cx - ox;
    *qy = cy - oy;
    if (*qx < 0 || *qy < 0 || (w->cfg_w > 0 && *qx >= (int64_t)w->cfg_w * 256) ||
        (w->cfg_h > 0 && *qy >= (int64_t)w->cfg_h * 256)) { return 2; }
    return 1;
}
#endif /* CINT_WL_LINUX */

static bool wl_handle_ok(const cint_value *v) {
    return v->kind == CINT_VAL_SCALAR && v->type.code == CINT_TAG_I64 && v->as.i64 == 0;
}
static bool wl_i64_ok(const cint_value *v) {
    return v->kind == CINT_VAL_SCALAR && v->type.code == CINT_TAG_I64;
}
static bool wl_view_ok(const cint_value *v, uint32_t tag, uint32_t perm, int64_t stride) {
    return v->kind == CINT_VAL_VIEW && v->type.code == tag && v->as.view.rank == 1u && v->as.view.perm == perm &&
           (v->as.view.shape[0] <= 0 || v->as.view.byte_stride[0] == stride);
}
static bool wl_rect_ok(int64_t n, int64_t w, int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    if (w < 0 || x0 < 0 || y0 < 0 || x0 > x1 || x1 > w || y0 > y1) return false;
    if (x0 == x1 || y0 == y1) return true;
    if (w == 0 || y1 - 1 > (INT64_MAX - x1) / w) return false;
    return (y1 - 1) * w + x1 <= n;
}
static cint_status wl_done(cint_value *r, int st, int64_t value) {
    if (st != 0) {
        r->is_error = 1u;
        r->error = st;
        return CINT_OK;
    }
    r->as.i64 = value;
    return CINT_OK;
}

void cint_rt_wl_release(cint_ctx *ctx) {
#if defined(CINT_WL_LINUX)
    struct cint_rt_wl *w = ctx->wl;
    if (w == NULL) return;
    ctx->wl = NULL;
    if (w->niri_fd >= 0) (void)close(w->niri_fd);
    if (w->frame_cb != NULL) wl_callback_destroy(w->frame_cb);
    wl_slot_free(&w->bufs[0]);
    wl_slot_free(&w->bufs[1]);
    if (w->idle_note != NULL) ext_idle_notification_v1_destroy(w->idle_note);
    if (w->idle_notifier != NULL) ext_idle_notifier_v1_destroy(w->idle_notifier);
    if (w->pointer != NULL) wl_ptr_destroy_one(w->pointer);
    if (w->seat != NULL) wl_seat_destroy(w->seat);
    for (uint32_t i = 0u; i < w->nouts; i++) {
        if (w->outs[i].proxy != NULL) {
            if (wl_proxy_get_version((struct wl_proxy *)w->outs[i].proxy) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
                wl_output_release(w->outs[i].proxy);
            else
                wl_output_destroy(w->outs[i].proxy);
        }
    }
    if (w->layer_surface != NULL) zwlr_layer_surface_v1_destroy(w->layer_surface);
    if (w->surface != NULL) wl_surface_destroy(w->surface);
    if (w->layer_shell != NULL) zwlr_layer_shell_v1_destroy(w->layer_shell);
    if (w->shm != NULL) wl_shm_destroy(w->shm);
    if (w->compositor != NULL) wl_compositor_destroy(w->compositor);
    if (w->registry != NULL) wl_registry_destroy(w->registry);
    if (w->display != NULL) wl_display_disconnect(w->display);
    fs_release(ctx, w, sizeof *w, _Alignof(struct cint_rt_wl));
#else
    ctx->wl = NULL;
#endif
}

/* `wl/1.open(g, layer)` */
static cint_status wl_call_open(void *user, const cint_value *args, uint32_t nargs, cint_value *result) {
    cint_ctx *ctx = (cint_ctx *)user;
    if (nargs != 2u || !wl_handle_ok(&args[0]) || !wl_i64_ok(&args[1]) || args[1].as.i64 < 0 || args[1].as.i64 > 3) {
        return CINT_REFUSED;
    }
    if ((cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_SURFACE) == 0u) return wl_done(result, WL_DENIED, 0);
#if defined(CINT_WL_LINUX)
    if (ctx->wl != NULL) return wl_done(result, WL_BUSY, 0);
    const char *disp_name = getenv("WAYLAND_DISPLAY");
    if (!wl_linked() || disp_name == NULL || disp_name[0] == '\0') return wl_done(result, WL_UNAVAILABLE, 0);
    struct cint_rt_wl *w = (struct cint_rt_wl *)fs_alloc(ctx, sizeof *w, _Alignof(struct cint_rt_wl));
    if (w == NULL) return CINT_RESOURCE;
    memset(w, 0, sizeof *w);
    w->scale = 1;
    w->niri_fd = -1;
    w->bufs[0].fd = -1;
    w->bufs[1].fd = -1;
    ctx->wl = w;
    w->display = wl_display_connect(disp_name);
    if (w->display == NULL) { cint_rt_wl_release(ctx); return wl_done(result, WL_UNAVAILABLE, 0); }
    w->registry = wl_display_get_registry(w->display);
    if (w->registry == NULL || wl_registry_add_listener(w->registry, &wl_reg_listener, w) != 0 ||
        wl_display_roundtrip(w->display) < 0 || w->compositor == NULL || w->shm == NULL || w->layer_shell == NULL) {
        cint_rt_wl_release(ctx);
        return wl_done(result, WL_UNAVAILABLE, 0);
    }
    if (wl_display_roundtrip(w->display) < 0) {
        cint_rt_wl_release(ctx);
        return wl_done(result, WL_UNAVAILABLE, 0);
    }
    if (w->idle_notifier != NULL && w->seat != NULL) {
        w->idle_note = ext_idle_notifier_v1_get_idle_notification(w->idle_notifier, 300u, w->seat);
        if (w->idle_note != NULL) (void)ext_idle_notification_v1_add_listener(w->idle_note, &wl_idle_listener, w);
    }
    if (w->nouts > 0u) w->scale = w->outs[0].scale;
    w->surface = wl_compositor_create_surface(w->compositor);
    if (w->surface == NULL) { cint_rt_wl_release(ctx); return wl_done(result, WL_UNAVAILABLE, 0); }
    (void)wl_surface_add_listener(w->surface, &wl_surf_listener, w);
    w->layer_surface =
        zwlr_layer_shell_v1_get_layer_surface(w->layer_shell, w->surface, NULL, (uint32_t)args[1].as.i64, "cint");
    if (w->layer_surface == NULL) { cint_rt_wl_release(ctx); return wl_done(result, WL_UNAVAILABLE, 0); }
    zwlr_layer_surface_v1_set_size(w->layer_surface, 0u, 0u);
    zwlr_layer_surface_v1_set_anchor(w->layer_surface,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(w->layer_surface, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(w->layer_surface,
                                                     ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    (void)zwlr_layer_surface_v1_add_listener(w->layer_surface, &wl_layer_listener, w);
    wl_surface_commit(w->surface);
    if ((wl_display_flush(w->display) < 0 && errno != EAGAIN) || wl_display_get_error(w->display) != 0) {
        cint_rt_wl_release(ctx);
        return wl_done(result, WL_UNAVAILABLE, 0);
    }
    return wl_done(result, 0, 0);
#else
    return wl_done(result, WL_UNAVAILABLE, 0);
#endif
}

/* `wl/1.wait(g, wait_ms, ev)` */
static cint_status wl_call_wait(void *user, const cint_value *args, uint32_t nargs, cint_value *result) {
    cint_ctx *ctx = (cint_ctx *)user;
    if (nargs != 3u || !wl_handle_ok(&args[0]) || !wl_i64_ok(&args[1]) ||
        !wl_view_ok(&args[2], CINT_TAG_I64, CINT_VIEW_WRITE, 8)) { return CINT_REFUSED; }
    if ((cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_SURFACE) == 0u) return wl_done(result, WL_DENIED, 0);
#if defined(CINT_WL_LINUX)
    struct cint_rt_wl *w = ctx->wl;
    if (w == NULL) return wl_done(result, WL_UNAVAILABLE, 0);
    int64_t max_rows = args[2].as.view.shape[0] / 4;
    if (max_rows <= 0) return wl_done(result, 0, 0);
    (void)fflush(stdout);
    bool allow_input = (cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_INPUT) != 0u;
    int64_t wait_ms = args[1].as.i64;
    int64_t deadline = wait_ms > 0 ? wl_mono_ms() + wait_ms : 0;

    if (wl_display_dispatch_pending(w->display) < 0) w->dead = 1;
    if (!w->dead) wl_poll_once(w, 0, allow_input, false);

    while (!w->dead && !wl_has_ev(w, allow_input)) {
        if (w->is_closed || wl_display_get_error(w->display) != 0) return wl_done(result, WL_CLOSED, 0);
        if (wait_ms == 0) break;
        int rem = -1;
        if (wait_ms > 0) {
            int64_t left = deadline - wl_mono_ms();
            if (left <= 0) break;
            rem = left > 2147483647 ? 2147483647 : (int)left;
        }
        wl_poll_once(w, rem, allow_input, true);
    }

    int64_t *dst = (int64_t *)args[2].as.view.mem.u.host.ptr;
    int64_t rows = wl_drain_ev(w, allow_input, dst, max_rows);
    if (rows > 0) return wl_done(result, 0, rows);
    if (w->is_closed || w->dead || wl_display_get_error(w->display) != 0) return wl_done(result, WL_CLOSED, 0);
    return wl_done(result, 0, 0);
#else
    return wl_done(result, WL_UNAVAILABLE, 0);
#endif
}

/* `wl/1.present(g, px, w, x0, y0, x1, y1)` */
static cint_status wl_call_present(void *user, const cint_value *args, uint32_t nargs, cint_value *result) {
    cint_ctx *ctx = (cint_ctx *)user;
    if (nargs != 7u || !wl_handle_ok(&args[0]) || !wl_view_ok(&args[1], CINT_TAG_U32, CINT_VIEW_READ, 4)) {
        return CINT_REFUSED;
    }
    for (uint32_t i = 2u; i < 7u; i++) { if (!wl_i64_ok(&args[i])) return CINT_REFUSED; }
    int64_t px_n = args[1].as.view.shape[0], row_w = args[2].as.i64;
    int64_t x0 = args[3].as.i64, y0 = args[4].as.i64, x1 = args[5].as.i64, y1 = args[6].as.i64;
    if (!wl_rect_ok(px_n, row_w, x0, y0, x1, y1)) return CINT_REFUSED;
    if ((cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_SURFACE) == 0u) return wl_done(result, WL_DENIED, 0);
#if defined(CINT_WL_LINUX)
    struct cint_rt_wl *w = ctx->wl;
    if (w == NULL) return wl_done(result, WL_UNAVAILABLE, 0);
    if (w->is_closed || w->dead || wl_display_get_error(w->display) != 0) return wl_done(result, WL_CLOSED, 0);
    if (w->cfg_w <= 0 || w->cfg_h <= 0) return wl_done(result, WL_UNAVAILABLE, 0);

    int32_t sc = w->scale > 1 && row_w == (int64_t)w->cfg_w * w->scale ? w->scale : 1;
    int32_t bw = w->cfg_w * sc, bh = w->cfg_h * sc;
    /* A configure dispatched by `pointer` or `present` after `wait` returned changes the size
     * before the program has seen it: `busy` until `wait` delivers that row, not a fault. */
    if (row_w != bw || x1 > bw || y1 > bh) return wl_cfg_queued(w) ? wl_done(result, WL_BUSY, 0) : CINT_REFUSED;

    bool allow_input = (cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_INPUT) != 0u;
    if (wl_display_dispatch_pending(w->display) < 0) w->dead = 1;
    if (!w->dead) wl_poll_once(w, 0, allow_input, false);
    if (w->is_closed || w->dead || wl_display_get_error(w->display) != 0) return wl_done(result, WL_CLOSED, 0);

    for (int i = 0; i < 2; i++) {
        if (w->bufs[i].buf != NULL && (w->bufs[i].w != bw || w->bufs[i].h != bh)) wl_slot_free(&w->bufs[i]);
    }
    int idx = !w->bufs[0].busy ? 0 : !w->bufs[1].busy ? 1 : -1;
    if (idx < 0) return wl_done(result, WL_BUSY, 0);

    wl_shm_slot *b = &w->bufs[idx], *other = &w->bufs[1 - idx];
    if (b->buf == NULL && wl_slot_init(w, b, bw, bh) != 0) return CINT_RESOURCE;

    const uint32_t *src = (const uint32_t *)args[1].as.view.mem.u.host.ptr;
    if (!b->valid) {
        if (other->valid && other->w == bw && other->h == bh) memcpy(b->map, other->map, b->bytes);
        else memset(b->map, 0, b->bytes);
        b->valid = 1;
        b->stale = 0;
    } else if (b->stale && other->valid && other->w == bw && other->h == bh) {
        size_t cw = (size_t)(b->sx1 - b->sx0) * 4u;
        for (int32_t r = b->sy0; r < b->sy1; r++) {
            size_t off = (size_t)r * (size_t)bw + (size_t)b->sx0;
            memcpy(b->map + off, other->map + off, cw);
        }
        b->stale = 0;
    }

    if (x1 > x0 && y1 > y0 && src != NULL) {
        size_t cw = (size_t)(x1 - x0) * 4u;
        for (int64_t r = y0; r < y1; r++) {
            size_t off = (size_t)r * (size_t)bw + (size_t)x0;
            memcpy(b->map + off, src + off, cw);
        }
        if (other->valid) {
            int32_t rx0 = (int32_t)x0, ry0 = (int32_t)y0, rx1 = (int32_t)x1, ry1 = (int32_t)y1;
            if (!other->stale) {
                other->sx0 = rx0;
                other->sy0 = ry0;
                other->sx1 = rx1;
                other->sy1 = ry1;
                other->stale = 1;
            } else {
                if (rx0 < other->sx0) other->sx0 = rx0;
                if (ry0 < other->sy0) other->sy0 = ry0;
                if (rx1 > other->sx1) other->sx1 = rx1;
                if (ry1 > other->sy1) other->sy1 = ry1;
            }
        }
    }

    uint32_t sver = wl_proxy_get_version((struct wl_proxy *)w->surface);
    if (sver >= 3u && w->applied_scale != sc) {
        wl_surface_set_buffer_scale(w->surface, sc);
        w->applied_scale = sc;
    }
    wl_surface_attach(w->surface, b->buf, 0, 0);
    if (x1 > x0 && y1 > y0) {
        if (sver >= 4u) {
            wl_surface_damage_buffer(w->surface, (int32_t)x0, (int32_t)y0, (int32_t)(x1 - x0), (int32_t)(y1 - y0));
        } else {
            int32_t sx0 = (int32_t)(x0 / sc), sy0 = (int32_t)(y0 / sc);
            wl_surface_damage(w->surface, sx0, sy0, (int32_t)((x1 + sc - 1) / sc) - sx0,
                              (int32_t)((y1 + sc - 1) / sc) - sy0);
        }
    }
    if (w->frame_cb != NULL) { wl_callback_destroy(w->frame_cb); w->frame_cb = NULL; }
    w->frame_cb = wl_surface_frame(w->surface);
    if (w->frame_cb != NULL) (void)wl_callback_add_listener(w->frame_cb, &wl_frame_listener, w);
    b->busy = 1;
    wl_surface_commit(w->surface);
    if ((wl_display_flush(w->display) < 0 && errno != EAGAIN) || wl_display_get_error(w->display) != 0) {
        w->dead = 1;
        return wl_done(result, WL_CLOSED, 0);
    }
    return wl_done(result, 0, 0);
#else
    return wl_done(result, WL_UNAVAILABLE, 0);
#endif
}

/* `wl/1.pointer(g, at)` */
static cint_status wl_call_pointer(void *user, const cint_value *args, uint32_t nargs, cint_value *result) {
    cint_ctx *ctx = (cint_ctx *)user;
    if (nargs != 2u || !wl_handle_ok(&args[0]) || !wl_view_ok(&args[1], CINT_TAG_I64, CINT_VIEW_WRITE, 8) ||
        args[1].as.view.shape[0] < 3) { return CINT_REFUSED; }
    if ((cint_rt_grant_caps(ctx) & CINT_RT_CAP_WL_INPUT) == 0u) return wl_done(result, WL_DENIED, 0);
#if defined(CINT_WL_LINUX)
    struct cint_rt_wl *w = ctx->wl;
    if (w == NULL) return wl_done(result, WL_UNAVAILABLE, 0);
    if (w->is_closed || w->dead) return wl_done(result, WL_CLOSED, 0);
    int64_t *dst = (int64_t *)args[1].as.view.mem.u.host.ptr, qx = 0, qy = 0;
    int nr = wl_niri_cursor(w, &qx, &qy);
    if (nr == 1 || nr == 2) {
        dst[0] = nr == 1 ? qx : 0;
        dst[1] = nr == 1 ? qy : 0;
        dst[2] = nr;
        return wl_done(result, 0, 0);
    }
    if (nr == 0) return wl_done(result, WL_UNAVAILABLE, 0);
    int hr = wl_hypr_cursor(w, &qx, &qy);
    if (hr == 1 || hr == 2) {
        dst[0] = hr == 1 ? qx : 0;
        dst[1] = hr == 1 ? qy : 0;
        dst[2] = hr;
        return wl_done(result, 0, 0);
    }
    if (hr == 0) return wl_done(result, WL_UNAVAILABLE, 0);
    if (wl_display_dispatch_pending(w->display) < 0) w->dead = 1;
    if (!w->dead) wl_poll_once(w, 0, true, false);
    if (!w->has_ptr_pos) return wl_done(result, WL_UNAVAILABLE, 0);
    dst[0] = w->ptr_x;
    dst[1] = w->ptr_y;
    dst[2] = 0;
    return wl_done(result, 0, 0);
#else
    return wl_done(result, WL_UNAVAILABLE, 0);
#endif
}

/* ------------------------------------------------------------------- the rows (A-10, A-20) */

/* The canonical type signature of each extern of lib/wl.ci without its Grants parameter
 * (SPEC-03 A-20; `ref/cint_ref/sig.py` encodes the same bytes), after the domain string and
 * the definition of `wl.WlError`, which the four share. */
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

static const uint8_t wl_sig_open[] = {WL_SIG_HEAD, 0x01, 0x00, 0x00, 0x00, 0x00, 0x14, WL_SIG_UNION, 0x00};
static const uint8_t wl_sig_wait[] = {WL_SIG_HEAD, 0x02, 0x00, 0x00, 0x00, 0x00, 0x14, 0x02, WL_SIG_I64V,
                                      WL_SIG_UNION, 0x14};
static const uint8_t wl_sig_present[] = {WL_SIG_HEAD, 0x06, 0x00, 0x00, 0x00, 0x00, WL_SIG_U32V, 0x00, 0x14, 0x00,
                                         0x14, 0x00, 0x14, 0x00, 0x14, 0x00, 0x14, WL_SIG_UNION, 0x00};
static const uint8_t wl_sig_pointer[] = {WL_SIG_HEAD, 0x01, 0x00, 0x00, 0x00, 0x02, WL_SIG_I64V, WL_SIG_UNION, 0x00};
static const cint_rt_service wl_services[] = {
    {"wl/1.open", 2u, wl_sig_open, sizeof wl_sig_open, wl_call_open},
    {"wl/1.wait", 3u, wl_sig_wait, sizeof wl_sig_wait, wl_call_wait},
    {"wl/1.present", 7u, wl_sig_present, sizeof wl_sig_present, wl_call_present},
    {"wl/1.pointer", 2u, wl_sig_pointer, sizeof wl_sig_pointer, wl_call_pointer},
};
#define WL_SERVICE_COUNT (sizeof wl_services / sizeof wl_services[0])

/* The standard service table: the rows of fs/1 (rt/cint_fs.c), console/1 (rt/cint_console.c), and wl/1. */
static const struct {
    const cint_rt_service *rows;
    size_t count;
} rt_services[] = {{fs_services, FS_SERVICE_COUNT}, {con_services, CON_SERVICE_COUNT}, {wl_services, WL_SERVICE_COUNT}};
#define RT_SERVICE_COUNT (FS_SERVICE_COUNT + CON_SERVICE_COUNT + WL_SERVICE_COUNT)

/* The row's function of the context's service table: a row whose name, class (`observe`),
 * parameter count and signature bytes are a service's; NULL for any other, which refuses
 * creation as a missing host function does (A-10). The functions are the context's own, so
 * that each call reaches its grant set. */
const cint_host_fn *cint_rt_service_find(cint_ctx *ctx, const cint_host_import *r) {
    size_t at = 0u;
    for (size_t t = 0u; t < sizeof rt_services / sizeof rt_services[0]; at += rt_services[t].count, t++) {
        for (size_t i = 0u; i < rt_services[t].count; i++) {
            const cint_rt_service *s = &rt_services[t].rows[i];
            cint_host_fn *f;
            if (strlen(s->name) != r->name.len || memcmp(s->name, r->name.bytes, r->name.len) != 0) continue;
            if (r->effect != CINT_OBSERVE || r->param_count != s->param_count || r->type_signature_len != s->signature_len ||
                memcmp(r->type_signature, s->signature, s->signature_len) != 0) { return NULL; }
            if (ctx->service_fns == NULL) {
                ctx->service_fns =
                    (cint_host_fn *)fs_alloc(ctx, RT_SERVICE_COUNT * sizeof(cint_host_fn), _Alignof(cint_host_fn));
                if (ctx->service_fns == NULL) return NULL;
                memset(ctx->service_fns, 0, RT_SERVICE_COUNT * sizeof(cint_host_fn));
            }
            f = &ctx->service_fns[at + i];
            if (f->call == NULL) {
                f->name = s->name;
                f->effect = CINT_OBSERVE;
                cint_sha256(s->signature, s->signature_len, f->signature);
                f->call = s->call;
                f->user = ctx;
            }
            return f;
        }
    }
    return NULL;
}

void cint_rt_service_release(cint_ctx *ctx) {
    cint_rt_wl_release(ctx);
    cint_rt_console_release(ctx);
    fs_release(ctx, ctx->service_fns, RT_SERVICE_COUNT * sizeof(cint_host_fn), _Alignof(cint_host_fn));
    ctx->service_fns = NULL;
    cint_rt_fs_close(ctx);
}
