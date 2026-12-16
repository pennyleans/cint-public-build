/* wl_test_compositor.c: minimal headless Wayland test compositor on libwayland-server for
 * testing the wl/1 service (WL-2 to WL-5: layer-shell configure/ack/close, two-buffered
 * wl_shm XRGB8888 pixel verification with partial damage sync, wl_output name/scale,
 * wl_pointer motion/buttons, and ext_idle_notifier_v1 idled/resumed). Zero floats (EMIT-01).
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include "wl_test_server_proto.h"

struct test_comp {
    struct wl_display *display;
    struct wl_resource *output;
    struct wl_resource *pointer;
    struct wl_resource *idle_note;
    struct wl_resource *surface;
    struct wl_resource *layer_surface;
    struct wl_resource *pending_buf;
    struct wl_resource *held_buf;
    struct wl_resource *frame_cb;
    uint32_t width, height, max_frames, frames_seen;
    uint32_t layer, anchor, kb, acked_serial, cfg_serial;
    int32_t excl, out_scale, dmg_x, dmg_y, dmg_w, dmg_h;
    uint32_t comp_ver;
    int check_gradient, send_input, v3_scale2, resize, has_dmg, configured, done;
};

static uint64_t fnv1a_pixels(const uint32_t *px, size_t count) {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t *b = (const uint8_t *)px;
    for (size_t i = 0u; i < count * 4u; i++) {
        h ^= (uint64_t)b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void res_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void surf_nop1(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) { (void)c; (void)r; (void)o; }
static void surf_nop2(struct wl_client *c, struct wl_resource *r, int32_t a) { (void)c; (void)r; (void)a; }
static void surf_dmg(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c;
    cp->dmg_x = x; cp->dmg_y = y; cp->dmg_w = w; cp->dmg_h = h; cp->has_dmg = 1;
}
static void surf_att(struct wl_client *c, struct wl_resource *r, struct wl_resource *b, int32_t x, int32_t y) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; (void)x; (void)y;
    cp->pending_buf = b;
}
static void surf_frm(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    cp->frame_cb = wl_resource_create(c, &wl_callback_interface, 1, id);
}

static void surf_commit(struct wl_client *c, struct wl_resource *r) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c;
    if (!cp->configured) {
        assert(cp->pending_buf == NULL);
        assert(cp->anchor == 15u && cp->excl == 0 && cp->kb == 0u);
        cp->configured = 1;
        if (cp->output != NULL) wl_surface_send_enter(cp->surface, cp->output);
        cp->cfg_serial = 42u;
        zwlr_layer_surface_v1_send_configure(cp->layer_surface, cp->cfg_serial, cp->width, cp->height);
        if (cp->send_input && cp->pointer != NULL) {
            wl_pointer_send_enter(cp->pointer, 8u, cp->surface, 10 * 256, 20 * 256);
            wl_pointer_send_motion(cp->pointer, 100u, 33 * 256 + 128, 44 * 256 + 64);
            wl_pointer_send_button(cp->pointer, 9u, 101u, 0x110u, WL_POINTER_BUTTON_STATE_PRESSED);
        }
        if (cp->send_input && cp->idle_note != NULL) {
            ext_idle_notification_v1_send_idled(cp->idle_note);
            ext_idle_notification_v1_send_resumed(cp->idle_note);
        }
        return;
    }
    assert(cp->acked_serial == cp->cfg_serial);
    assert(cp->pending_buf != NULL);
    struct wl_shm_buffer *shm = wl_shm_buffer_get(cp->pending_buf);
    assert(shm != NULL);
    uint32_t exp_w = cp->width * (uint32_t)cp->out_scale, exp_h = cp->height * (uint32_t)cp->out_scale;
    assert((uint32_t)wl_shm_buffer_get_width(shm) == exp_w);
    assert((uint32_t)wl_shm_buffer_get_height(shm) == exp_h);
    wl_shm_buffer_begin_access(shm);
    const uint32_t *px = (const uint32_t *)wl_shm_buffer_get_data(shm);
    uint64_t digest = fnv1a_pixels(px, (size_t)exp_w * (size_t)exp_h);
    cp->frames_seen++;
    if (cp->check_gradient) {
        if (cp->frames_seen == 1u) {
            assert(px[0] == 0xFF000000u && px[63] == 0xFFFF0000u);
            assert(px[47 * 64] == 0xFF0000FFu && px[47 * 64 + 63] == 0xFFFF00FFu);
        } else if (cp->frames_seen == 2u) {
            assert(cp->pending_buf != cp->held_buf);
            assert(px[4 * 64 + 8] == 0xFF00FF00u && px[47 * 64 + 63] == 0xFFFF00FFu);
        } else if (cp->frames_seen == 3u) {
            assert(px[4 * 64 + 8] == 0xFF00FF00u && px[16 * 64 + 24] == 0xFFFFAA00u);
            assert(px[47 * 64 + 63] == 0xFFFF00FFu);
        }
    }
    wl_shm_buffer_end_access(shm);
    if (cp->v3_scale2 && cp->has_dmg) {
        printf("DAMAGE %d %d %d %d\n", cp->dmg_x, cp->dmg_y, cp->dmg_w, cp->dmg_h);
    }
    cp->has_dmg = 0;
    printf("FRAME %u %016llx\n", cp->frames_seen, (unsigned long long)digest);
    fflush(stdout);

    if (cp->held_buf != NULL) wl_buffer_send_release(cp->held_buf);
    cp->held_buf = cp->pending_buf;
    cp->pending_buf = NULL;

    if (cp->frame_cb != NULL) {
        wl_callback_send_done(cp->frame_cb, cp->frames_seen * 16u);
        wl_resource_destroy(cp->frame_cb);
        cp->frame_cb = NULL;
    }
    /* resize: a new configure right behind the first frame's done, so a program reading one
     * event row at a time sees `done` while the configure is already dispatched. */
    if (cp->resize && cp->frames_seen == 1u) {
        /* The client frees its old-size buffers on resize: let go of the held one first. */
        if (cp->held_buf != NULL) { wl_buffer_send_release(cp->held_buf); cp->held_buf = NULL; }
        cp->width -= 16u;
        cp->height -= 16u;
        cp->cfg_serial = 43u;
        zwlr_layer_surface_v1_send_configure(cp->layer_surface, cp->cfg_serial, cp->width, cp->height);
    }
    if (cp->frames_seen >= cp->max_frames) {
        if (cp->held_buf != NULL) { wl_buffer_send_release(cp->held_buf); cp->held_buf = NULL; }
        zwlr_layer_surface_v1_send_closed(cp->layer_surface);
        cp->done = 1;
    }
}

static const struct wl_surface_interface surf_impl = {
    .destroy = res_destroy, .attach = surf_att, .damage = surf_dmg, .frame = surf_frm,
    .set_opaque_region = surf_nop1, .set_input_region = surf_nop1, .commit = surf_commit,
    .set_buffer_transform = surf_nop2, .set_buffer_scale = surf_nop2, .damage_buffer = surf_dmg,
};
static void comp_create_surf(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    cp->surface = wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(cp->surface, &surf_impl, cp, NULL);
}
static void comp_create_reg(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static const struct wl_compositor_interface comp_impl = {.create_surface = comp_create_surf, .create_region = comp_create_reg};
static void bind_comp(struct wl_client *c, void *d, uint32_t ver, uint32_t id) {
    struct test_comp *cp = d;
    uint32_t v = ver < cp->comp_ver ? ver : cp->comp_ver;
    struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, (int)v, id);
    wl_resource_set_implementation(r, &comp_impl, d, NULL);
}

static const struct wl_output_interface out_impl = {.release = res_destroy};
static void bind_out(struct wl_client *c, void *d, uint32_t ver, uint32_t id) {
    struct test_comp *cp = d;
    uint32_t v = ver < 4u ? ver : 4u;
    cp->output = wl_resource_create(c, &wl_output_interface, (int)v, id);
    wl_resource_set_implementation(cp->output, &out_impl, cp, NULL);
    if (v >= 2u) wl_output_send_scale(cp->output, cp->out_scale);
    if (v >= 4u) wl_output_send_name(cp->output, "DP-2");
    if (v >= 2u) wl_output_send_done(cp->output);
}

static void ptr_set_cursor(struct wl_client *c, struct wl_resource *r, uint32_t s, struct wl_resource *sf, int32_t x, int32_t y) {
    (void)c; (void)r; (void)s; (void)sf; (void)x; (void)y;
}
static const struct wl_pointer_interface ptr_impl = {.set_cursor = ptr_set_cursor, .release = res_destroy};
static void seat_get_ptr(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    cp->pointer = wl_resource_create(c, &wl_pointer_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(cp->pointer, &ptr_impl, cp, NULL);
}
static void seat_unimp(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static const struct wl_seat_interface seat_impl = {
    .get_pointer = seat_get_ptr, .get_keyboard = seat_unimp, .get_touch = seat_unimp, .release = res_destroy,
};
static void bind_seat(struct wl_client *c, void *d, uint32_t ver, uint32_t id) {
    uint32_t v = ver < 4u ? ver : 4u;
    struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, (int)v, id);
    wl_resource_set_implementation(r, &seat_impl, d, NULL);
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER);
}

static const struct ext_idle_notification_v1_interface idle_note_impl = {.destroy = res_destroy};
static void idle_get(struct wl_client *c, struct wl_resource *r, uint32_t id, uint32_t timeout, struct wl_resource *seat) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)seat;
    assert(timeout == 300u);
    cp->idle_note = wl_resource_create(c, &ext_idle_notification_v1_interface, 1, id);
    wl_resource_set_implementation(cp->idle_note, &idle_note_impl, cp, NULL);
}
static const struct ext_idle_notifier_v1_interface idle_impl = {.destroy = res_destroy, .get_idle_notification = idle_get};
static void bind_idle(struct wl_client *c, void *d, uint32_t ver, uint32_t id) {
    (void)ver;
    struct wl_resource *r = wl_resource_create(c, &ext_idle_notifier_v1_interface, 1, id);
    wl_resource_set_implementation(r, &idle_impl, d, NULL);
}

static void ls_size(struct wl_client *c, struct wl_resource *r, uint32_t w, uint32_t h) {
    (void)c; (void)r; assert(w == 0u && h == 0u);
}
static void ls_anchor(struct wl_client *c, struct wl_resource *r, uint32_t a) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; cp->anchor = a;
}
static void ls_excl(struct wl_client *c, struct wl_resource *r, int32_t z) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; cp->excl = z;
}
static void ls_margin(struct wl_client *c, struct wl_resource *r, int32_t a, int32_t b, int32_t d, int32_t e) {
    (void)c; (void)r; (void)a; (void)b; (void)d; (void)e;
}
static void ls_kb(struct wl_client *c, struct wl_resource *r, uint32_t k) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; cp->kb = k;
}
static void ls_ack(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; cp->acked_serial = serial;
}
static void ls_layer(struct wl_client *c, struct wl_resource *r, uint32_t l) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)c; cp->layer = l;
}
static const struct zwlr_layer_surface_v1_interface ls_impl = {
    .set_size = ls_size, .set_anchor = ls_anchor, .set_exclusive_zone = ls_excl, .set_margin = ls_margin,
    .set_keyboard_interactivity = ls_kb, .get_popup = surf_nop1, .ack_configure = ls_ack,
    .destroy = res_destroy, .set_layer = ls_layer,
};
static void shell_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *s,
                      struct wl_resource *o, uint32_t l, const char *ns) {
    struct test_comp *cp = wl_resource_get_user_data(r);
    (void)s; (void)o; (void)ns;
    cp->layer = l;
    cp->layer_surface = wl_resource_create(c, &zwlr_layer_surface_v1_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(cp->layer_surface, &ls_impl, cp, NULL);
}
static const struct zwlr_layer_shell_v1_interface shell_impl = {.get_layer_surface = shell_get, .destroy = res_destroy};
static void bind_shell(struct wl_client *c, void *d, uint32_t ver, uint32_t id) {
    struct wl_resource *r = wl_resource_create(c, &zwlr_layer_shell_v1_interface, (int)(ver < 4u ? ver : 4u), id);
    wl_resource_set_implementation(r, &shell_impl, d, NULL);
}

/* Usage: wl_test_compositor <sock> <w> <h> <max_frames> <mode: gradient|input|v3scale2|resize|plain> */
int main(int argc, char **argv) {
    assert(argc == 6);
    struct test_comp cp = {0};
    cp.width = (uint32_t)strtoul(argv[2], NULL, 10);
    cp.height = (uint32_t)strtoul(argv[3], NULL, 10);
    cp.max_frames = (uint32_t)strtoul(argv[4], NULL, 10);
    cp.check_gradient = strcmp(argv[5], "gradient") == 0;
    cp.send_input = strcmp(argv[5], "input") == 0;
    cp.v3_scale2 = strcmp(argv[5], "v3scale2") == 0;
    cp.resize = strcmp(argv[5], "resize") == 0;
    cp.out_scale = cp.v3_scale2 ? 2 : 1;
    cp.comp_ver = cp.v3_scale2 ? 3u : 4u;
    cp.display = wl_display_create();
    assert(cp.display != NULL);
    assert(wl_display_add_socket(cp.display, argv[1]) == 0);
    assert(wl_display_init_shm(cp.display) == 0);
    wl_global_create(cp.display, &wl_compositor_interface, (int)cp.comp_ver, &cp, bind_comp);
    wl_global_create(cp.display, &wl_output_interface, 4, &cp, bind_out);
    wl_global_create(cp.display, &wl_seat_interface, 4, &cp, bind_seat);
    wl_global_create(cp.display, &ext_idle_notifier_v1_interface, 1, &cp, bind_idle);
    wl_global_create(cp.display, &zwlr_layer_shell_v1_interface, 4, &cp, bind_shell);
    struct wl_event_loop *loop = wl_display_get_event_loop(cp.display);
    printf("READY\n");
    fflush(stdout);
    for (int i = 0; i < 400 && !cp.done; i++) {
        wl_display_flush_clients(cp.display);
        if (wl_event_loop_dispatch(loop, 20) < 0) break;
    }
    for (int i = 0; i < 10; i++) {
        wl_display_flush_clients(cp.display);
        wl_event_loop_dispatch(loop, 10);
    }
    wl_display_destroy(cp.display);
    assert(cp.done && cp.frames_seen == cp.max_frames);
    return 0;
}
