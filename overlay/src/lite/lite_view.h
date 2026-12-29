/* Northstar GUI — GTK-free page view: one ns_page_session on the engine
 * thread, frames delivered as a plain BGRA buffer to the window layer.
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NS_GUI_VIEW_H
#define NS_GUI_VIEW_H

#include <glib.h>

typedef struct LiteView LiteView;
typedef void (*LiteWakeCb)(gpointer user_data);

#define LITE_MAX_DAMAGE_RECTS 32

typedef struct {
    int x, y, w, h;
} LiteDamageRect;

/* Frame handed to the presenter. pixels is valid until the next call that
 * blits or until the next lite_view_take_frame(). */
typedef struct {
    int                  have;
    int                  w, h;
    const unsigned char *pixels; /* BGRA, stride = w * 4 */
    int                  page_w, page_h;
    int                  scroll_x, scroll_y;
    int                  full_damage;
    int                  n_damage;
    const LiteDamageRect *damage_rects;
} LiteFrame;

LiteView *lite_view_new(int width, int height);
void      lite_view_free(LiteView *v);

/* Registers a thread-safe wakeup callback invoked whenever the engine thread
 * posts a result or an async JS timer/animation wakes the session. */
void lite_view_set_wake_cb(LiteView *v, LiteWakeCb cb, gpointer user_data);

/* Device pixel ratio (1.0 = 96 dpi, 1.5 = 150%). Frames are rendered at
 * width * scale device pixels while the page still lays out in CSS pixels, so
 * text stays sharp on HiDPI displays. Input coordinates stay in window pixels
 * and are converted here. */
void lite_view_set_scale(LiteView *v, double scale);
double lite_view_scale(LiteView *v);

/* Requests a page load; viewport size is the current window size. */
void lite_view_load(LiteView *v, const char *url);
void lite_view_reload(LiteView *v);

/* Window size changed; triggers a viewport update and a re-render. */
void lite_view_resize(LiteView *v, int width, int height);

/* Pointer and wheel input, in window pixels. */
void lite_view_mouse_move(LiteView *v, int x, int y);
void lite_view_mouse_down(LiteView *v, int x, int y, int button, int mods,
                          int clicks);
void lite_view_mouse_up(LiteView *v, int x, int y);
void lite_view_mouse_drag(LiteView *v, int x, int y);
void lite_view_wheel(LiteView *v, int x, int y, double dx, double dy);

/* Scrollbar drag, in window pixels (the engine hit-tests it against the
 * viewport, so no scroll offset is added). kind: 0 = press, 1 = drag,
 * 2 = release. Returns TRUE when a scrollbar was hit and the event consumed. */
int  lite_view_scrollbar(LiteView *v, int kind, int x, int y);

/* Scrolls the document by dy CSS pixels (positive = down). Used by the
 * self-drawn scrollbar thumb, which computes an absolute target and converts
 * it to a delta. */
void lite_view_scroll_by(LiteView *v, int dy);

/* Keyboard: kind 0 = keydown, 1 = keyup, 2 = committed text, 3 = keypress. */
void lite_view_key(LiteView *v, int kind, const char *key, const char *code,
                   int keycode, int mods);
void lite_view_text(LiteView *v, const char *utf8);

/* Evaluates a JavaScript snippet on the engine thread (used by the host bridge
 * to resolve async Promises or dispatch events). Triggers a repaint if mutated. */
void lite_view_eval(LiteView *v, const char *js);

/* Async JS eval / engine dump returning owned UTF-8 text via callback on the
 * main loop (destroy_fn invoked even if view closes before completion). */
typedef void (*LiteTextCb)(const char *text, gpointer user_data);
typedef void (*LiteTextDestroyFn)(gpointer user_data);
void lite_view_eval_result(LiteView *v, const char *js,
                           LiteTextCb cb, gpointer user_data,
                           LiteTextDestroyFn destroy_fn);
void lite_view_dump(LiteView *v, const char *kind,
                    LiteTextCb cb, gpointer user_data,
                    LiteTextDestroyFn destroy_fn);

/* Synchronous engine-thread eval/dump helpers for headless mode (caller frees
 * returned string with g_free). */
char *lite_view_eval_sync(LiteView *v, const char *js, int timeout_ms);
char *lite_view_dump_sync(LiteView *v, const char *kind, int timeout_ms);

/* Copies the pending frame if one is newer than the last take. Returns 1 when
 * a frame was copied into out. */
int  lite_view_take_frame(LiteView *v, LiteFrame *out);

/* TRUE when the page asked for another frame soon (animation or caret blink). */
int  lite_view_wants_tick(LiteView *v, gint64 now_us);

const char *lite_view_title(LiteView *v);
const char *lite_view_url(LiteView *v);
const char *lite_view_cursor(LiteView *v);
int         lite_view_loading(LiteView *v);
int         lite_view_open_failed(LiteView *v);
int         lite_view_is_idle(LiteView *v);
int         lite_view_generation(LiteView *v);

/* Current scroll offset and page size, both in CSS pixels. */
void        lite_view_scroll_pos(LiteView *v, int *x, int *y);
void        lite_view_page_size(LiteView *v, int *w, int *h);

/* Returns 1 when an editable element is focused and fills its caret anchor
 * rect in window device pixels (x, y, height). Updated after open/click/key. */
/* Registers a JS snippet executed before document inline <script> tags run
 * on every navigation (thread-safe; pass NULL to clear). */
void lite_view_set_init_script(LiteView *v, const char *js);

/* Focused editable caret rect (device px) and password-field flag. */
int  lite_view_caret_rect(LiteView *v, int *x, int *y, int *h);
int  lite_view_caret_info(LiteView *v, int *x, int *y, int *h, int *secret);

/* Asks the engine to copy the current selection (Ctrl+C). */
void lite_view_copy(LiteView *v);

/* Takes the clipboard text the page asked to copy (caller frees), or NULL. */
char *lite_view_take_clipboard(LiteView *v);

/* Takes the next JSON host-bridge message sent by JS via window.host (caller
 * frees with g_free), or NULL when the queue is empty. */
char *lite_view_take_host_message(LiteView *v);

/* Takes the next non-bridge JS console line (caller frees with g_free), or
 * NULL when empty. */
char *lite_view_take_console_message(LiteView *v);

/* Schedules pending renders and absorbs async session wakes. */
void lite_view_pump(LiteView *v);

#endif
