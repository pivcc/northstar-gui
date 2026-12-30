/* Northstar GUI SDK — standalone single-header C/C++ API for embedding the
 * offline HTML/CSS/JS desktop shell into your own executable.
 *
 * Exposes zero GLib/Cairo/SDL3 headers; link against libnorthstar_gui_sdk.a
 * plus standard OS system libraries (Windows: 0 third-party DLL imports).
 *
 * For C++17 projects, see the companion header-only wrapper:
 *   #include "northstar_gui_sdk.hpp"
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NORTHSTAR_GUI_SDK_H
#define NORTHSTAR_GUI_SDK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NS_GUI_SDK_VERSION_MAJOR 1
#define NS_GUI_SDK_VERSION_MINOR 3
#define NS_GUI_SDK_VERSION_PATCH 0
#define NS_GUI_SDK_VERSION_NUM \
    ((NS_GUI_SDK_VERSION_MAJOR << 16) | \
     (NS_GUI_SDK_VERSION_MINOR << 8)  | \
     (NS_GUI_SDK_VERSION_PATCH))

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

typedef struct NsGuiApp     NsGuiApp;
typedef struct NsGuiRequest NsGuiRequest;
typedef struct NsGuiChannel NsGuiChannel;
typedef struct NsGuiTray    NsGuiTray;

/* Optional cleanup callback invoked when a bound command/callback is replaced,
 * unbound, discarded on shutdown, or when NsGuiApp is destroyed. */
typedef void (*NsGuiDestroyFn)(void *user_data);

/* Arbitrary callback scheduled onto the main UI thread via ns_gui_dispatch(). */
typedef void (*NsGuiDispatchFn)(NsGuiApp *app, void *user_data);

/* Bound JS -> Native command handler registered via ns_gui_app_bind(_ex).
 * Invoked on the main UI thread when page JS calls window.host.call(cmd, obj).
 *
 * Ownership rule:
 *   The handler takes ownership of `req` and MUST complete it exactly once
 *   by calling ns_gui_req_resolve(), ns_gui_req_resolve_string(), or
 *   ns_gui_req_reject() — either synchronously inside this callback OR
 *   asynchronously from any background worker thread.
 */
typedef void (*NsGuiCmdHandlerFn)(NsGuiApp     *app,
                                   NsGuiRequest *req,
                                   void          *user_data);

/* Legacy catch-all JS -> Native handler (still supported for simple C apps).
 * Set *out_handled = 1 and return ns_gui_strdup(raw_json) to resolve, or
 * return NULL with *out_error = ns_gui_strdup(msg) to reject. */
typedef char *(*NsGuiHostCallFn)(NsGuiApp  *app,
                                  const char *cmd,
                                  const char *payload_json,
                                  int        *out_handled,
                                  char      **out_error,
                                  void       *user_data);

/* Window close interceptor. Return 0 to cancel closing, non-zero to allow. */
typedef int (*NsGuiCloseRequestedFn)(NsGuiApp *app, void *user_data);

/* OS file drag-and-drop callback (invoked on the main UI thread). */
typedef void (*NsGuiFileDropFn)(NsGuiApp  *app,
                                 const char *utf8_path,
                                 void       *user_data);

/* Native file/folder dialog filter entry (e.g. {"PNG images", "png"}). */
typedef struct {
    const char *name;
    const char *pattern;
} NsGuiFileFilter;

/* Native dialog completion callback (always invoked on the main UI thread).
 * `count == 0` indicates user cancellation or dialog error. */
typedef void (*NsGuiDialogCb)(NsGuiApp          *app,
                               const char *const  *paths,
                               int                 count,
                               void               *user_data);

/* Custom asset response free hook (optional). */
typedef void (*NsGuiAssetFreeFn)(void *ctx);

/* Custom virtual resource handler invoked synchronously on the engine thread.
 * Return 1 if handled (filling out_* fields); return 0 to fall through to
 * map_folder / default handling. Must NOT block on the main UI thread. */
typedef int (*NsGuiAssetHandlerFn)(const char        *url,
                                    const char        *method,
                                    int               *out_status,
                                    const char       **out_content_type,
                                    const void       **out_body,
                                    size_t            *out_body_len,
                                    NsGuiAssetFreeFn *out_free,
                                    void             **out_free_ctx,
                                    void              *user_data);

/* Callback delivering async text results from ns_gui_eval_result / ns_gui_dump. */
typedef void (*NsGuiTextCb)(NsGuiApp  *app,
                             const char *text,
                             void       *user_data);

/* Page JS console output callback (invoked on the main UI thread). */
typedef void (*NsGuiConsoleFn)(NsGuiApp  *app,
                                const char *line,
                                void       *user_data);

/* Native message box severity. */
typedef enum {
    NS_GUI_MSG_INFO    = 0,
    NS_GUI_MSG_WARNING = 1,
    NS_GUI_MSG_ERROR   = 2
} NsGuiMsgBoxKind;

/* Custom button descriptor for ns_gui_dialog_message_ex(). */
typedef struct {
    int         id;
    const char *text;
} NsGuiMsgButton;

/* System tray menu item callback (invoked on the main UI thread via dispatch). */
typedef void (*NsGuiTrayMenuCb)(NsGuiApp *app, void *user_data);

/* Host-provided async HTTP request descriptor passed to NsGuiHttpHandlerFn
 * when page JS calls window.host.fetch() (after capability & URL checks pass). */
typedef struct {
    const char        *url;
    const char        *method;
    const char        *body;
    size_t             body_len;
    const char *const *header_keys;
    const char *const *header_vals;
    size_t             n_headers;
} NsGuiHttpRequest;

/* Optional custom HTTP handler for window.host.fetch().
 * Invoked on the main UI thread AFTER Capabilities / URL / host / method checks.
 * Return 1 if handled: you take ownership of `handle` and MUST complete it
 * exactly once via ns_gui_req_resolve_http() or ns_gui_req_reject()
 * (synchronously OR asynchronously from any background socket thread).
 * Return 0 to leave ownership with the framework and fall back to built-in
 * system HTTP (or reject if built with -Dhttp_backend=none). */
typedef int (*NsGuiHttpHandlerFn)(NsGuiApp               *app,
                                   const NsGuiHttpRequest *req,
                                   NsGuiRequest           *handle,
                                   void                    *user_data);

/* Host capability policy for built-in JS bridge actions and OS drop events. */
typedef struct {
    int         allow_external;      /* 1 = allow host.openExternal() (default 1) */
    int         allow_launch;        /* 1 = allow host.launch() (default 0) */
    int         allow_fetch;         /* 1 = allow host.fetch() (default 1) */
    int         allow_file_drop;     /* 1 = deliver OS drop events (default 1) */
    const char *allowed_fetch_hosts; /* optional CSV allowlist (e.g. "api.example.com,.cdn.example.com"); NULL/empty = allow all http(s) hosts */
    const char *allowed_origins;     /* optional CSV origin/prefix allowlist for privileged built-ins (openExternal/launch/fetch); NULL/empty = allow all */
} NsGuiCapabilities;

typedef struct {
    uint32_t    struct_size;      /* set to sizeof(NsGuiConfig) by ns_gui_config_init() */
    const char *title;            /* initial window title (UTF-8) */
    const char *url;              /* local path, file://, http(s):// (virtual), data:, or NULL for index.html */
    const char *html;             /* optional inline UTF-8 HTML (used when url == NULL) */
    const char *user_agent;       /* optional custom User-Agent (NULL = default Chrome UA) */
    int         width;            /* initial window width in pixels (default 1280) */
    int         height;           /* initial window height in pixels (default 800) */
    double      scale;            /* 0 = auto monitor DPI, or forced 0.5..4.0 */
    int         frameless;        /* 1 = borderless + Win11 rounded corners + DWM shadow */
    int         no_round;         /* 1 = disable Win11 rounded corners in frameless mode */
    int         drag_height;      /* top drag strip height in CSS px (default 0) */
    int         drag_right_inset; /* right button area excluded from drag strip (default 260) */
    int         enable_js;        /* 1 = enable JS (default), 0 = disable JS */
    int         allow_launch;     /* 1 = allow window.host.launch(), 0 = block (default) */
    const char *shot_path;        /* optional offscreen PNG screenshot output path (UTF-8) */
    int         shot_ms;          /* delay before screenshot in ms (default 4000) */
    int         selftest;         /* internal scrollbar self-test mode (default 0) */

    NsGuiHostCallFn on_host_call;
    void            *user_data;
    const char      *cursor_path; /* optional Win32 .cur/.ani cursor path (UTF-8) */
} NsGuiConfig;

/* Populates cfg with sensible defaults (1280x800, JS enabled, auto DPI). */
NS_GUI_API void        ns_gui_config_init(NsGuiConfig *cfg);

/* Populates caps with defaults (external=1, fetch=1, drop=1, launch=0). */
NS_GUI_API void        ns_gui_capabilities_init(NsGuiCapabilities *caps);

/* --- App lifecycle & command routing (recommended API) --- */

/* Creates an app instance from cfg (strings in cfg are copied internally).
 * Bind commands via ns_gui_app_bind() before calling ns_gui_app_run(). */
NS_GUI_API NsGuiApp  *ns_gui_app_create(const NsGuiConfig *cfg);

/* Updates capability policy (can be called before or during run()). */
NS_GUI_API void        ns_gui_app_set_capabilities(NsGuiApp                *app,
                                                     const NsGuiCapabilities *caps);

/* Binds a JS command name (`window.host.call(cmd, payload)`) to a handler.
 * Re-binding an existing command name replaces the previous binding. */
NS_GUI_API void        ns_gui_app_bind(NsGuiApp          *app,
                                         const char         *cmd,
                                         NsGuiCmdHandlerFn  handler,
                                         void               *user_data);

NS_GUI_API void        ns_gui_app_bind_ex(NsGuiApp          *app,
                                            const char         *cmd,
                                            NsGuiCmdHandlerFn  handler,
                                            void               *user_data,
                                            NsGuiDestroyFn     destroy_user_data);

/* Removes a bound command (subsequent calls fall through to on_host_call /
 * built-in commands). */
NS_GUI_API void        ns_gui_app_unbind(NsGuiApp *app, const char *cmd);

/* Registers a JS snippet executed before inline <script> tags on every navigation.
 * Multiple calls concatenate scripts in registration order. */
NS_GUI_API void        ns_gui_app_add_init_script(NsGuiApp *app, const char *js);

/* Registers a custom asset handler invoked on the engine thread for virtual
 * http(s):// requests in offline builds (pass NULL to clear). */
NS_GUI_API void        ns_gui_app_set_asset_handler(NsGuiApp            *app,
                                                      NsGuiAssetHandlerFn  cb,
                                                      void                 *user_data,
                                                      NsGuiDestroyFn       destroy_user_data);

/* Registers a custom HTTP provider for window.host.fetch() (pass NULL to clear).
 * Works with both -Dhttp_backend=system (override/fallback) and =none. */
NS_GUI_API void        ns_gui_app_set_http_handler(NsGuiApp           *app,
                                                     NsGuiHttpHandlerFn  cb,
                                                     void                *user_data,
                                                     NsGuiDestroyFn      destroy_user_data);

/* Maps a virtual hostname (e.g. "appassets") to a local directory with strict
 * path traversal containment. Returns 0 on success, -1 on invalid dir/host. */
NS_GUI_API int         ns_gui_app_map_folder(NsGuiApp  *app,
                                               const char *host,
                                               const char *utf8_dir);

/* Lifecycle & file drag-and-drop callbacks. */
NS_GUI_API void        ns_gui_app_on_close_requested(NsGuiApp              *app,
                                                       NsGuiCloseRequestedFn  cb,
                                                       void                   *user_data,
                                                       NsGuiDestroyFn         destroy_user_data);

NS_GUI_API void        ns_gui_app_on_file_drop(NsGuiApp        *app,
                                                 NsGuiFileDropFn  cb,
                                                 void             *user_data,
                                                 NsGuiDestroyFn   destroy_user_data);

/* Forwards non-bridge JS console.* output lines to `cb` on the main UI thread. */
NS_GUI_API void        ns_gui_app_on_console(NsGuiApp       *app,
                                               NsGuiConsoleFn  cb,
                                               void            *user_data,
                                               NsGuiDestroyFn  destroy_user_data);

/* Enables lightweight local file polling live-reload (~500ms) for file:// URLs. */
NS_GUI_API void        ns_gui_app_enable_watch(NsGuiApp *app, int enabled);

/* Runs the desktop application window & event loop until closed.
 * Returns 0 on normal exit, or a non-zero exit code on open/render error. */
NS_GUI_API int         ns_gui_app_run(NsGuiApp *app);

/* Destroys an app created with ns_gui_app_create() (after ns_gui_app_run()
 * returns) and invokes any registered destroy_user_data callbacks. */
NS_GUI_API void        ns_gui_app_destroy(NsGuiApp *app);

/* Convenience one-shot helper: create + run + destroy. */
NS_GUI_API int         ns_gui_run(const NsGuiConfig *cfg);

/* --- Thread-safe UI-thread dispatch --- */

/* Enqueues `fn(app, user_data)` to execute on the main UI thread.
 * Returns 1 if queued, or 0 if `app` is shutting down/not running (in which
 * case `destroy_user_data(user_data)` is still called before returning). */
NS_GUI_API int         ns_gui_dispatch(NsGuiApp        *app,
                                         NsGuiDispatchFn  fn,
                                         void             *user_data,
                                         NsGuiDestroyFn   destroy_user_data);

/* --- Async request inspection, progress push & reply (thread-safe!) --- */

NS_GUI_API const char *ns_gui_req_cmd(const NsGuiRequest *req);
NS_GUI_API const char *ns_gui_req_payload(const NsGuiRequest *req);

NS_GUI_API void        ns_gui_req_emit(NsGuiRequest *req,
                                         const char    *event_name,
                                         const char    *data_json);

NS_GUI_API void        ns_gui_req_resolve(NsGuiRequest *req, const char *raw_json);
NS_GUI_API void        ns_gui_req_resolve_string(NsGuiRequest *req, const char *utf8_str);
/* Thread-safe: resolves a window.host.fetch() handle using the same payload
 * format as the built-in system HTTP backend ({status, ok, body[, contentType]}).
 * Rejects automatically if `body_len` exceeds the 8 MiB response cap. */
NS_GUI_API void        ns_gui_req_resolve_http(NsGuiRequest *req,
                                                 int            status,
                                                 const char    *content_type,
                                                 const void    *body,
                                                 size_t         body_len);
/* Thread-safe: base64-encodes raw bytes as {"encoding":"base64","mime":"...","size":N,"data":"..."}. */
NS_GUI_API void        ns_gui_req_resolve_binary(NsGuiRequest *req,
                                                   const char    *mime,
                                                   const void    *data,
                                                   size_t         len);
NS_GUI_API void        ns_gui_req_emit_binary(NsGuiRequest *req,
                                                const char    *event_name,
                                                const char    *mime,
                                                const void    *data,
                                                size_t         len);
NS_GUI_API void        ns_gui_req_reject(NsGuiRequest *req, const char *err_msg);

/* --- Ordered streaming channel (thread-safe, refcounted) --- */

/* Creates a unique streaming channel bound to `app`'s current host handle,
 * or to `req`'s refcounted host handle (safe across detached worker threads).
 * JS listens via window.host.onChannel(channelId, onData, onClose). */
NS_GUI_API NsGuiChannel *ns_gui_channel_create(NsGuiApp *app);
NS_GUI_API NsGuiChannel *ns_gui_req_create_channel(NsGuiRequest *req);
NS_GUI_API uint64_t       ns_gui_channel_id(const NsGuiChannel *ch);
NS_GUI_API int            ns_gui_channel_send(NsGuiChannel *ch, const char *data_json);
NS_GUI_API void           ns_gui_channel_close(NsGuiChannel *ch);
NS_GUI_API void           ns_gui_channel_unref(NsGuiChannel *ch);

/* --- Native -> JS evaluation & event push --- */

NS_GUI_API void        ns_gui_emit(NsGuiApp  *app,
                                     const char *event_name,
                                     const char *data_json);

NS_GUI_API void        ns_gui_post_eval(NsGuiApp *app, const char *js);
NS_GUI_API void        ns_gui_eval(NsGuiApp *app, const char *js);

/* Async JS eval returning result string on the main UI thread. */
NS_GUI_API void        ns_gui_eval_result(NsGuiApp       *app,
                                            const char      *js,
                                            NsGuiTextCb     cb,
                                            void            *user_data,
                                            NsGuiDestroyFn  destroy_user_data);

/* Async engine diagnostic dump on the main UI thread.
 * Supported kinds: "dom", "layout", "text", "performance", "network". */
NS_GUI_API void        ns_gui_dump(NsGuiApp       *app,
                                     const char      *kind,
                                     NsGuiTextCb     cb,
                                     void            *user_data,
                                     NsGuiDestroyFn  destroy_user_data);

/* Enables developer hotkeys (F5 reload, Ctrl+Shift+D dump layout/perf to stderr). */
NS_GUI_API void        ns_gui_app_enable_dev(NsGuiApp *app, int enabled);

/* --- Navigation (main UI thread) --- */

NS_GUI_API void        ns_gui_navigate(NsGuiApp *app, const char *url);
NS_GUI_API void        ns_gui_set_html(NsGuiApp *app, const char *utf8_html);
NS_GUI_API void        ns_gui_reload(NsGuiApp *app);
NS_GUI_API void        ns_gui_set_zoom(NsGuiApp *app, double scale);

/* --- Window controls & queries (main UI thread) --- */

NS_GUI_API void        ns_gui_minimize(NsGuiApp *app);
NS_GUI_API void        ns_gui_maximize(NsGuiApp *app);
NS_GUI_API void        ns_gui_restore(NsGuiApp *app);
NS_GUI_API void        ns_gui_close(NsGuiApp *app);
NS_GUI_API void        ns_gui_show(NsGuiApp *app);
NS_GUI_API void        ns_gui_hide(NsGuiApp *app);
NS_GUI_API void        ns_gui_focus(NsGuiApp *app);
NS_GUI_API void        ns_gui_center(NsGuiApp *app);
NS_GUI_API void        ns_gui_set_title(NsGuiApp *app, const char *utf8_title);
NS_GUI_API void        ns_gui_set_size(NsGuiApp *app, int width, int height);
NS_GUI_API void        ns_gui_get_size(NsGuiApp *app, int *out_width, int *out_height);
NS_GUI_API void        ns_gui_set_min_size(NsGuiApp *app, int min_w, int min_h);
NS_GUI_API void        ns_gui_set_max_size(NsGuiApp *app, int max_w, int max_h);
NS_GUI_API void        ns_gui_set_position(NsGuiApp *app, int x, int y);
NS_GUI_API void        ns_gui_get_position(NsGuiApp *app, int *out_x, int *out_y);
NS_GUI_API void        ns_gui_set_fullscreen(NsGuiApp *app, int fullscreen);
NS_GUI_API void        ns_gui_set_topmost(NsGuiApp *app, int topmost);
NS_GUI_API void        ns_gui_set_resizable(NsGuiApp *app, int resizable);
/* Sets window icon from tightly packed RGBA8 pixels (row stride = width * 4).
 * Can be called before or after ns_gui_app_run(). Returns 1 on success. */
NS_GUI_API int         ns_gui_set_icon_rgba(NsGuiApp           *app,
                                              const unsigned char *rgba,
                                              int                  width,
                                              int                  height);
NS_GUI_API double      ns_gui_get_scale(NsGuiApp *app);

/* --- Clipboard (main UI thread) --- */

NS_GUI_API char       *ns_gui_clipboard_get_text(NsGuiApp *app);
NS_GUI_API int         ns_gui_clipboard_set_text(NsGuiApp *app, const char *utf8_text);

/* --- Native SDL3 dialogs (call on main UI thread; callback runs on UI thread) --- */

NS_GUI_API void        ns_gui_dialog_open_file(NsGuiApp              *app,
                                                 const NsGuiFileFilter *filters,
                                                 int                     n_filters,
                                                 const char             *default_location,
                                                 int                     allow_many,
                                                 NsGuiDialogCb          cb,
                                                 void                   *user_data,
                                                 NsGuiDestroyFn         destroy_user_data);

NS_GUI_API void        ns_gui_dialog_save_file(NsGuiApp              *app,
                                                 const NsGuiFileFilter *filters,
                                                 int                     n_filters,
                                                 const char             *default_location,
                                                 NsGuiDialogCb          cb,
                                                 void                   *user_data,
                                                 NsGuiDestroyFn         destroy_user_data);

NS_GUI_API void        ns_gui_dialog_open_folder(NsGuiApp       *app,
                                                   const char      *default_location,
                                                   int              allow_many,
                                                   NsGuiDialogCb   cb,
                                                   void            *user_data,
                                                   NsGuiDestroyFn  destroy_user_data);

/* Native message boxes (main UI thread, modal to app window). */
NS_GUI_API int         ns_gui_dialog_message(NsGuiApp        *app,
                                               NsGuiMsgBoxKind  kind,
                                               const char       *title,
                                               const char       *message);

/* Returns clicked button `id`, or `cancel_id` on dismiss/error. */
NS_GUI_API int         ns_gui_dialog_message_ex(NsGuiApp             *app,
                                                  NsGuiMsgBoxKind       kind,
                                                  const char            *title,
                                                  const char            *message,
                                                  const NsGuiMsgButton *buttons,
                                                  int                    n_buttons,
                                                  int                    default_id,
                                                  int                    cancel_id);

/* --- System Tray (SDL3 tray; call on main UI thread during app_run) --- */

NS_GUI_API NsGuiTray *ns_gui_tray_create(NsGuiApp *app, const char *tooltip);
NS_GUI_API void        ns_gui_tray_set_tooltip(NsGuiTray *tray, const char *tooltip);
NS_GUI_API int         ns_gui_tray_add_item(NsGuiTray       *tray,
                                              const char       *label,
                                              NsGuiTrayMenuCb  cb,
                                              void             *user_data,
                                              NsGuiDestroyFn   destroy_user_data);
NS_GUI_API void        ns_gui_tray_add_separator(NsGuiTray *tray);
NS_GUI_API void        ns_gui_tray_destroy(NsGuiTray *tray);

/* --- Lightweight JSON payload helpers & memory utilities --- */

NS_GUI_API char       *ns_gui_json_get_string(const char *json, const char *key);
NS_GUI_API int         ns_gui_json_get_int(const char *json, const char *key, int fallback);
NS_GUI_API int         ns_gui_json_get_bool(const char *json, const char *key, int fallback);
NS_GUI_API double      ns_gui_json_get_double(const char *json, const char *key, double fallback);

NS_GUI_API char       *ns_gui_strdup(const char *s);
NS_GUI_API void        ns_gui_free(void *ptr);

/* Returns the underlying Northstar engine version string (e.g. "1.0.35-dev"). */
NS_GUI_API const char *ns_gui_version(void);

/* On Windows GUI executables, attaches to a parent terminal console when
 * stdout/stderr are not already redirected to pipes/files. */
NS_GUI_API void        ns_gui_attach_console(void);

#ifdef __cplusplus
}
#endif

#endif /* NORTHSTAR_GUI_SDK_H */
