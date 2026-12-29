/* Northstar GUI Headless SDK — zero-SDL3 offscreen HTML/CSS/JS engine API.
 *
 * Embed Northstar directly into game engines (D3D11/Vulkan/OpenGL/Sokol),
 * video compositors, or CI snapshot tools without creating any OS window or
 * linking SDL3.
 *
 * Exposes zero GLib/Cairo/SDL3 headers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NORTHSTAR_GUI_HEADLESS_H
#define NORTHSTAR_GUI_HEADLESS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NS_GUI_API
#  if defined(_WIN32) && defined(NS_GUI_BUILD_SHARED)
#    define NS_GUI_API __declspec(dllexport)
#  elif defined(_WIN32) && defined(NS_GUI_USE_SHARED)
#    define NS_GUI_API __declspec(dllimport)
#  elif defined(__GNUC__) && __GNUC__ >= 4
#    define NS_GUI_API __attribute__((visibility("default")))
#  else
#    define NS_GUI_API
#  endif
#endif

typedef struct NsGuiHeadless NsGuiHeadless;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} NsGuiDamageRect;

typedef struct {
    const uint8_t          *pixels;       /* BGRA8888 (CAIRO_FORMAT_ARGB32 LE) */
    int                     width;
    int                     height;
    int                     stride;       /* bytes per row */
    uint64_t                generation;   /* monotonically increasing frame id */
    int                     full_damage;  /* 1 if entire frame changed */
    int                     n_damage;     /* count of valid entries in damage_rects */
    const NsGuiDamageRect *damage_rects; /* merged rects since previous take */
} NsGuiHeadlessFrame;

NS_GUI_API NsGuiHeadless *ns_gui_headless_create(int width, int height, double scale);
NS_GUI_API void            ns_gui_headless_free(NsGuiHeadless *hl);

NS_GUI_API int  ns_gui_headless_load_url(NsGuiHeadless *hl, const char *url);
NS_GUI_API int  ns_gui_headless_set_html(NsGuiHeadless *hl, const char *html);
NS_GUI_API void ns_gui_headless_set_init_script(NsGuiHeadless *hl, const char *js);
NS_GUI_API int  ns_gui_headless_map_folder(NsGuiHeadless *hl, const char *host, const char *utf8_dir);
NS_GUI_API void ns_gui_headless_resize(NsGuiHeadless *hl, int width, int height);
NS_GUI_API void ns_gui_headless_set_scale(NsGuiHeadless *hl, double scale);

/* Pump GLib default context & pending engine deliveries. */
NS_GUI_API void ns_gui_headless_pump(NsGuiHeadless *hl);

/* Wait up to `wait_ms` for a rendered frame. Returns 1 if a new frame was
 * written to *out_frame, 0 on timeout (or unchanged), < 0 on open failure. */
NS_GUI_API int  ns_gui_headless_render(NsGuiHeadless *hl,
                                         NsGuiHeadlessFrame *out_frame,
                                         int wait_ms);

/* Wait for load + `settle_ms` and write current frame as UTF-8 PNG.
 * Returns 0 on success, non-zero on open/timeout/write error. */
NS_GUI_API int  ns_gui_headless_snapshot_png(NsGuiHeadless *hl,
                                               const char *utf8_path,
                                               int settle_ms);

/* Synthetic input injection (device pixels, zero OS focus required). */
NS_GUI_API void ns_gui_headless_inject_mouse_move(NsGuiHeadless *hl, int x, int y);
NS_GUI_API void ns_gui_headless_inject_mouse_down(NsGuiHeadless *hl, int x, int y,
                                                    int button, int mods, int clicks);
NS_GUI_API void ns_gui_headless_inject_mouse_up(NsGuiHeadless *hl, int x, int y);
NS_GUI_API void ns_gui_headless_inject_mouse_drag(NsGuiHeadless *hl, int x, int y);
NS_GUI_API void ns_gui_headless_inject_wheel(NsGuiHeadless *hl, int x, int y,
                                               double dx, double dy);
NS_GUI_API void ns_gui_headless_inject_key(NsGuiHeadless *hl, int kind,
                                             const char *key, const char *code,
                                             int keycode, int mods);
NS_GUI_API void ns_gui_headless_inject_text(NsGuiHeadless *hl, const char *utf8);

/* Same-process probes (no JS roundtrip). */
NS_GUI_API void        ns_gui_headless_eval(NsGuiHeadless *hl, const char *js);
/* Evaluates JS on the engine thread and returns result (free with ns_gui_headless_free_string). */
NS_GUI_API char       *ns_gui_headless_eval_result(NsGuiHeadless *hl, const char *js, int timeout_ms);
/* Diagnostic dump: "dom", "layout", "text", "performance", "network". */
NS_GUI_API char       *ns_gui_headless_dump(NsGuiHeadless *hl, const char *kind, int timeout_ms);
NS_GUI_API void        ns_gui_headless_free_string(char *s);
NS_GUI_API int         ns_gui_headless_get_caret_rect(NsGuiHeadless *hl,
                                                        int *out_x, int *out_y,
                                                        int *out_h, int *out_secret);
NS_GUI_API void        ns_gui_headless_get_scroll_state(NsGuiHeadless *hl,
                                                          int *out_sx, int *out_sy,
                                                          int *out_pw, int *out_ph);
NS_GUI_API const char *ns_gui_headless_get_cursor_name(NsGuiHeadless *hl);
NS_GUI_API const char *ns_gui_headless_get_title(NsGuiHeadless *hl);
NS_GUI_API int         ns_gui_headless_is_idle(NsGuiHeadless *hl);
NS_GUI_API int         ns_gui_headless_open_failed(NsGuiHeadless *hl);

#ifdef __cplusplus
}
#endif

#endif /* NORTHSTAR_GUI_HEADLESS_H */
