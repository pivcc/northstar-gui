/* Northstar GUI Headless SDK implementation (zero SDL3 dependency).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "northstar_gui_headless.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <glib/gstdio.h>
#include <cairo.h>

#include "config.h"
#include "i18n.h"
#include "lite_view.h"
#include "platform/ns_platform.h"
#include "version.h"

#if defined(NS_OFFLINE)
extern void ns_offline_set_mem_html(const char *url, const char *html, size_t len);
extern void ns_offline_remove_mem_html(const char *url);
extern int  ns_offline_map_folder(const char *host, const char *dir);
#endif

struct NsGuiHeadless {
    LiteView        *view;
    LiteFrame        frame;
    uint64_t         gen;
    int              w, h;
    double           scale;
    char             mem_url[80];
    NsGuiDamageRect rects[LITE_MAX_DAMAGE_RECTS];
};

static gsize g_hl_init_once = 0;
static gint  g_hl_next_id = 0;
static char *g_hl_self_exe = NULL;

const char *
ns_app_self_exe(void)
{
    return g_hl_self_exe;
}

static void
hl_global_init(void)
{
    if (g_once_init_enter(&g_hl_init_once)) {
        ns_plat_process_init();
        g_hl_self_exe = ns_plat_self_exe_path();
        ns_i18n_init(g_hl_self_exe);
        ns_config_init();
        ns_config_mut()->javascript_enabled = TRUE;
        g_once_init_leave(&g_hl_init_once, 1);
    }
}

NsGuiHeadless *
ns_gui_headless_create(int width, int height, double scale)
{
    hl_global_init();
    if (width < 1) width = 1280;
    if (height < 1) height = 800;
    if (!(scale >= 0.5 && scale <= 4.0)) scale = 1.0;

    NsGuiHeadless *hl = g_new0(NsGuiHeadless, 1);
    gint id = g_atomic_int_add(&g_hl_next_id, 1) + 1;
    g_snprintf(hl->mem_url, sizeof hl->mem_url, "http://northstar.local/headless-%d.html", (int)id);
    hl->w = width;
    hl->h = height;
    hl->scale = scale;
    hl->view = lite_view_new(width, height);
    lite_view_set_scale(hl->view, scale);
    return hl;
}

void
ns_gui_headless_free(NsGuiHeadless *hl)
{
    if (!hl)
        return;
    if (hl->view) {
        lite_view_free(hl->view);
        hl->view = NULL;
    }
#if defined(NS_OFFLINE)
    if (hl->mem_url[0])
        ns_offline_remove_mem_html(hl->mem_url);
#endif
    g_free(hl);
}

int
ns_gui_headless_load_url(NsGuiHeadless *hl, const char *url)
{
    if (!hl || !hl->view || !url || !*url)
        return -1;
    lite_view_load(hl->view, url);
    return 0;
}

int
ns_gui_headless_set_html(NsGuiHeadless *hl, const char *html)
{
    if (!hl || !hl->view || !html)
        return -1;
#if defined(NS_OFFLINE)
    ns_offline_set_mem_html(hl->mem_url, html, strlen(html));
    lite_view_load(hl->view, hl->mem_url);
    return 0;
#else
    char *enc = g_uri_escape_string(html, NULL, TRUE);
    char *uri = g_strconcat("data:text/html;charset=utf-8,", enc ? enc : "", NULL);
    lite_view_load(hl->view, uri);
    g_free(uri);
    g_free(enc);
    return 0;
#endif
}

void
ns_gui_headless_set_init_script(NsGuiHeadless *hl, const char *js)
{
    if (hl && hl->view)
        lite_view_set_init_script(hl->view, js);
}

int
ns_gui_headless_map_folder(NsGuiHeadless *hl, const char *host, const char *utf8_dir)
{
    if (!hl || !host || !*host || !utf8_dir || !*utf8_dir)
        return -1;
#if defined(NS_OFFLINE)
    return ns_offline_map_folder(host, utf8_dir);
#else
    return -1;
#endif
}

void
ns_gui_headless_resize(NsGuiHeadless *hl, int width, int height)
{
    if (!hl || !hl->view || width < 1 || height < 1)
        return;
    hl->w = width;
    hl->h = height;
    lite_view_resize(hl->view, width, height);
}

void
ns_gui_headless_set_scale(NsGuiHeadless *hl, double scale)
{
    if (!hl || !hl->view || !(scale >= 0.5 && scale <= 4.0))
        return;
    hl->scale = scale;
    lite_view_set_scale(hl->view, scale);
}

void
ns_gui_headless_pump(NsGuiHeadless *hl)
{
    if (!hl || !hl->view)
        return;
    while (g_main_context_iteration(NULL, FALSE))
        ;
    (void)lite_view_wants_tick(hl->view, g_get_monotonic_time());
    lite_view_pump(hl->view);
}

int
ns_gui_headless_render(NsGuiHeadless *hl, NsGuiHeadlessFrame *out_frame, int wait_ms)
{
    if (!hl || !hl->view)
        return -1;
    gint64 deadline = g_get_monotonic_time() + (gint64)(wait_ms > 0 ? wait_ms : 0) * 1000;
    for (;;) {
        ns_gui_headless_pump(hl);
        if (lite_view_open_failed(hl->view))
            return -1;
        if (lite_view_take_frame(hl->view, &hl->frame)) {
            hl->gen++;
            if (out_frame) {
                int nd = hl->frame.n_damage;
                if (nd > LITE_MAX_DAMAGE_RECTS) nd = LITE_MAX_DAMAGE_RECTS;
                for (int i = 0; i < nd; i++) {
                    hl->rects[i].x = hl->frame.damage_rects[i].x;
                    hl->rects[i].y = hl->frame.damage_rects[i].y;
                    hl->rects[i].w = hl->frame.damage_rects[i].w;
                    hl->rects[i].h = hl->frame.damage_rects[i].h;
                }
                out_frame->pixels = hl->frame.pixels;
                out_frame->width = hl->frame.w;
                out_frame->height = hl->frame.h;
                out_frame->stride = hl->frame.w * 4;
                out_frame->generation = hl->gen;
                out_frame->full_damage = hl->frame.full_damage;
                out_frame->n_damage = nd;
                out_frame->damage_rects = nd > 0 ? hl->rects : NULL;
            }
            return 1;
        }
        if (wait_ms <= 0 || g_get_monotonic_time() >= deadline)
            return 0;
        g_usleep(4000);
    }
}

static cairo_status_t
hl_png_write_cb(void *closure, const unsigned char *data, unsigned int length)
{
    FILE *f = (FILE *)closure;
    return (fwrite(data, 1, length, f) == length)
               ? CAIRO_STATUS_SUCCESS
               : CAIRO_STATUS_WRITE_ERROR;
}

int
ns_gui_headless_snapshot_png(NsGuiHeadless *hl, const char *utf8_path, int settle_ms)
{
    if (!hl || !hl->view || !utf8_path || !*utf8_path)
        return 1;
    if (settle_ms < 0) settle_ms = 0;
    gint64 t0 = g_get_monotonic_time();
    gint64 timeout = (gint64)(settle_ms + 8000) * 1000;
    for (;;) {
        ns_gui_headless_pump(hl);
        if (lite_view_open_failed(hl->view))
            return 2;
        (void)lite_view_take_frame(hl->view, &hl->frame);
        gint64 el = g_get_monotonic_time() - t0;
        if (hl->frame.have && el >= (gint64)settle_ms * 1000)
            break;
        if (!hl->frame.have && el > timeout)
            return 3;
        g_usleep(4000);
    }
    FILE *f = g_fopen(utf8_path, "wb");
    if (!f)
        return 4;
    cairo_surface_t *s = cairo_image_surface_create_for_data(
        (unsigned char *)hl->frame.pixels, CAIRO_FORMAT_ARGB32,
        hl->frame.w, hl->frame.h, hl->frame.w * 4);
    cairo_status_t st = cairo_surface_write_to_png_stream(s, hl_png_write_cb, f);
    cairo_surface_destroy(s);
    fclose(f);
    return (st == CAIRO_STATUS_SUCCESS) ? 0 : 4;
}

void ns_gui_headless_inject_mouse_move(NsGuiHeadless *hl, int x, int y)
{ if (hl && hl->view) lite_view_mouse_move(hl->view, x, y); }

void ns_gui_headless_inject_mouse_down(NsGuiHeadless *hl, int x, int y, int button, int mods, int clicks)
{ if (hl && hl->view) lite_view_mouse_down(hl->view, x, y, button, mods, clicks); }

void ns_gui_headless_inject_mouse_up(NsGuiHeadless *hl, int x, int y)
{ if (hl && hl->view) lite_view_mouse_up(hl->view, x, y); }

void ns_gui_headless_inject_mouse_drag(NsGuiHeadless *hl, int x, int y)
{ if (hl && hl->view) lite_view_mouse_drag(hl->view, x, y); }

void ns_gui_headless_inject_wheel(NsGuiHeadless *hl, int x, int y, double dx, double dy)
{ if (hl && hl->view) lite_view_wheel(hl->view, x, y, dx, dy); }

void ns_gui_headless_inject_key(NsGuiHeadless *hl, int kind, const char *key, const char *code, int keycode, int mods)
{ if (hl && hl->view) lite_view_key(hl->view, kind, key, code, keycode, mods); }

void ns_gui_headless_inject_text(NsGuiHeadless *hl, const char *utf8)
{ if (hl && hl->view && utf8) lite_view_text(hl->view, utf8); }

void ns_gui_headless_eval(NsGuiHeadless *hl, const char *js)
{ if (hl && hl->view && js && *js) lite_view_eval(hl->view, js); }

char *ns_gui_headless_eval_result(NsGuiHeadless *hl, const char *js, int timeout_ms)
{ return (hl && hl->view && js && *js) ? lite_view_eval_sync(hl->view, js, timeout_ms) : NULL; }

char *ns_gui_headless_dump(NsGuiHeadless *hl, const char *kind, int timeout_ms)
{ return (hl && hl->view && kind && *kind) ? lite_view_dump_sync(hl->view, kind, timeout_ms) : NULL; }

void ns_gui_headless_free_string(char *s)
{ g_free(s); }

int ns_gui_headless_get_caret_rect(NsGuiHeadless *hl, int *x, int *y, int *h, int *secret)
{ return (hl && hl->view) ? lite_view_caret_info(hl->view, x, y, h, secret) : 0; }

void ns_gui_headless_get_scroll_state(NsGuiHeadless *hl, int *sx, int *sy, int *pw, int *ph)
{
    if (!hl || !hl->view) return;
    lite_view_scroll_pos(hl->view, sx, sy);
    lite_view_page_size(hl->view, pw, ph);
}

const char *ns_gui_headless_get_cursor_name(NsGuiHeadless *hl)
{ return (hl && hl->view) ? lite_view_cursor(hl->view) : ""; }

const char *ns_gui_headless_get_title(NsGuiHeadless *hl)
{ return (hl && hl->view) ? lite_view_title(hl->view) : ""; }

int ns_gui_headless_is_idle(NsGuiHeadless *hl)
{ return (hl && hl->view) ? lite_view_is_idle(hl->view) : 1; }

int ns_gui_headless_open_failed(NsGuiHeadless *hl)
{ return (hl && hl->view) ? lite_view_open_failed(hl->view) : 0; }
