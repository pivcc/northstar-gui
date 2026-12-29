/* Northstar GUI — zero-hook JS <-> Native host bridge & WinHTTP client.
 *
 * Consumes NDJSON messages queued by window.host in lite_view.c and resolves
 * async Promises back via lite_view_eval(). WinHTTP is loaded dynamically via
 * LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32) so northstar-gui.exe
 * keeps 0 extra DLL imports.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NS_GUI_HOST_H
#define NS_GUI_HOST_H

#include <glib.h>
#include "lite_view.h"
#include "northstar_gui_sdk.h"

typedef struct LiteHost LiteHost;

typedef struct {
    void  (*minimize)(gpointer user_data);
    void  (*close)(gpointer user_data);
    void  (*start_drag)(gpointer user_data);
    /* Returns 1 if `cmd` matched a bound handler (which takes ownership of
     * `req`), or 0 to fall through to custom_call / built-in commands. */
    int   (*bound_call)(const char *cmd, NsGuiRequest *req, gpointer user_data);
    /* Returns 1 if the host handled `window.host.fetch()` (taking ownership of
     * `handle`), or 0 to fall back to the built-in system HTTP backend. */
    int   (*http_fetch)(const NsGuiHttpRequest *req, NsGuiRequest *handle,
                        gpointer user_data);
    char *(*custom_call)(const char *cmd, const char *payload_json,
                         int *out_handled, char **out_error,
                         gpointer user_data);
    gpointer user_data;
} LiteHostActions;

LiteHost *lite_host_new(const LiteHostActions *actions, int allow_launch,
                        int frameless);
LiteHost *lite_host_ref(LiteHost *h);
void      lite_host_set_wake_cb(LiteHost *h, LiteWakeCb cb, gpointer user_data);
void      lite_host_set_capabilities(LiteHost *h, const NsGuiCapabilities *caps);

/* Thread-safe Native -> JS helpers (safe from any thread; dropped cleanly
 * after lite_host_shutdown()). */
void      lite_host_post_eval(LiteHost *h, const char *js);
void      lite_host_emit(LiteHost *h, const char *event_name,
                         const char *data_json);

/* Thread-safe UI-thread C callback queue. Returns 1 if queued, 0 if cancelled
 * (in which case destroy_fn(user_data) is invoked immediately). */
int       lite_host_post_dispatch(LiteHost *h, NsGuiApp *app,
                                  NsGuiDispatchFn fn, void *user_data,
                                  NsGuiDestroyFn destroy_fn);
int       lite_host_drain_dispatch(LiteHost *h);

/* Creates a thread-safe, refcounted streaming channel bound to `h`. */
NsGuiChannel *lite_host_create_channel(LiteHost *h, int gen);

/* Dispatches one JSON line produced by window.host. */
void      lite_host_dispatch(LiteHost *h, LiteView *view, const char *json_line);

/* Delivers any completed async JS callbacks (e.g. WinHTTP fetch responses,
 * async SDK replies, emitted events, channel frames) to the page view. */
int       lite_host_pump(LiteHost *h, LiteView *view);

/* Marks host shutting down (suppresses future callbacks/wakes, frees pending
 * dispatch tasks invoking their destroy hooks) and releases references. */
void      lite_host_shutdown(LiteHost *h);
void      lite_host_unref(LiteHost *h);

#endif
