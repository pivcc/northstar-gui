/* Northstar GUI — minimal GTK-free shell: one SDL3 window (minimal static
 * video+events+IME+dialog build), no browser chrome, the page fills the client area.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include <glib.h>
#include <glib/gstdio.h>
#include <cairo.h>

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED 1
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#endif

#ifdef NS_HAVE_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

#include "config.h"
#include "i18n.h"
#include "lite_host.h"
#include "lite_view.h"
#include "net.h"
#include "northstar_gui_sdk.h"
#include "platform/ns_platform.h"
#include "proc_limits.h"
#include "security.h"
#include "version.h"

#define NS_GUI_HOME_FILE "index.html"

#define NS_GUI_UA \
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " \
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"

#define NS_GUI_DEFAULT_W 1280
#define NS_GUI_DEFAULT_H 800

typedef struct {
    gint               refcount;
    NsGuiCmdHandlerFn handler;
    void              *user_data;
    NsGuiDestroyFn    destroy_fn;
} BoundEntry;

typedef struct {
    gint                  refcount;
    NsGuiAssetHandlerFn  cb;
    void                 *user_data;
    NsGuiDestroyFn       destroy_fn;
} AssetEntry;

typedef struct {
    gint                 refcount;
    NsGuiHttpHandlerFn  cb;
    void                *user_data;
    NsGuiDestroyFn      destroy_fn;
} HttpEntry;

static HttpEntry *
http_entry_ref(HttpEntry *e)
{
    if (e) g_atomic_int_inc(&e->refcount);
    return e;
}

static void
http_entry_unref(HttpEntry *e)
{
    if (!e) return;
    if (g_atomic_int_dec_and_test(&e->refcount)) {
        if (e->destroy_fn)
            e->destroy_fn(e->user_data);
        g_free(e);
    }
}

static AssetEntry *
asset_entry_ref(AssetEntry *e)
{
    if (e) g_atomic_int_inc(&e->refcount);
    return e;
}

static void
asset_entry_unref(AssetEntry *e)
{
    if (!e) return;
    if (g_atomic_int_dec_and_test(&e->refcount)) {
        if (e->destroy_fn)
            e->destroy_fn(e->user_data);
        g_free(e);
    }
}

static BoundEntry *
bound_entry_ref(BoundEntry *e)
{
    if (e)
        g_atomic_int_inc(&e->refcount);
    return e;
}

static void
bound_entry_unref(gpointer ptr)
{
    BoundEntry *e = (BoundEntry *)ptr;
    if (!e)
        return;
    if (g_atomic_int_dec_and_test(&e->refcount)) {
        if (e->destroy_fn)
            e->destroy_fn(e->user_data);
        g_free(e);
    }
}

typedef struct NsGuiApp {
    /* Owned configuration snapshot from ns_gui_app_create() */
    char        *cfg_title;
    char        *cfg_url;
    char        *cfg_html;
    char        *cfg_user_agent;
    char        *cfg_shot_path;
    char        *cfg_cursor_path;
    int          cfg_width;
    int          cfg_height;
    double       cfg_scale;
    int          cfg_frameless;
    int          cfg_no_round;
    int          cfg_drag_height;
    int          cfg_drag_right_inset;
    int          cfg_enable_js;
    int          cfg_allow_launch;
    int          cfg_shot_ms;
    int          cfg_selftest;

    /* Thread-safe guard for `host` pointer and `bindings` table */
    GMutex       lock;
    GHashTable  *bindings; /* cmd (char*) -> BoundEntry* */

    SDL_Window  *win;
#ifdef _WIN32
    HWND         hwnd;
    HCURSOR      custom_cursor;
    WNDPROC      orig_wndproc;
    int          use_custom_cursor;
#endif
    gint         wake_event;   /* SDL user event type, or -1 when inactive */
    gint         wake_pending;
    gint         running;

    SDL_Cursor  *cur_arrow;
    SDL_Cursor  *cur_hand;
    SDL_Cursor  *cur_ibeam;
    SDL_Cursor  *cur_wait;

    LiteView    *view;
    LiteHost    *host;
    LiteFrame    frame;
    int          frame_sb_drawn;
    int          last_view_w;
    int          last_view_h;
    double       last_view_scale;
    double       forced_scale;
    int          frameless;
    int          drag_height;
    int          drag_right_inset;
    int          win_shown;
    int          mouse_down;
    int          drag_moved;
    int          press_x, press_y;
    char        *title;
    char        *doc_title;
    char        *cursor;
    int          need_blit;
    int          presented_ever;
    int          presented_w;
    int          presented_h;
    int          prev_sb_valid;
    SDL_Rect     prev_sb_rect;
    unsigned char *icon_rgba;
    int          icon_w;
    int          icon_h;
#ifndef _WIN32
    int          win_drag_active;
    float        win_drag_start_gx;
    float        win_drag_start_gy;
    int          win_drag_start_wx;
    int          win_drag_start_wy;
    int          win_drag_wayland_warned;
    int          ctx_open;
    int          ctx_x, ctx_y, ctx_w, ctx_h;
    int          ctx_hover;
#endif

    /* Legacy catch-all SDK JS -> Native handler */
    NsGuiHostCallFn custom_host_call;
    void            *custom_user_data;

    /* Stage 1 & 2 SDK state */
    GString               *init_scripts;
    int                    has_caps;
    NsGuiCapabilities     caps;
    char                  *caps_fetch_hosts;
    char                  *caps_allowed_origins;
    int                    allow_file_drop;
    NsGuiCloseRequestedFn close_cb;
    void                  *close_ud;
    NsGuiDestroyFn        close_destroy;
    NsGuiFileDropFn       drop_cb;
    void                  *drop_ud;
    NsGuiDestroyFn        drop_destroy;
    NsGuiConsoleFn        console_cb;
    void                  *console_ud;
    NsGuiDestroyFn        console_destroy;
    int                    watch_enabled;
    char                  *watch_path;
    gint64                 watch_last_check_us;
    gint64                 watch_last_sig;
    int                    dev_enabled;
    char                  *cli_dump_kind;
    char                  *cli_eval_js;
    int                    cli_repl;
    int                    cli_action_done;
    int                    cli_action_inflight;
    GQueue                *repl_queue;
    int                    repl_inflight;
    AssetEntry            *asset_entry;
    HttpEntry             *http_entry;
    int                    closing_guard;
    int                    mem_html_seq;

    /* Self-drawn scrollbar. The engine knows how to hit-test one but never
     * paints it, so the shell draws the thumb over the frame and drives scrolling. */
    int          sb_hover;
    int          sb_drag;        /* 1 while dragging the thumb */
    int          sb_grab;        /* pointer offset inside the thumb */
    int          sb_track_y, sb_track_h, sb_thumb_h;
    int          sb_scroll_max;  /* CSS pixels */
    int          sb_sent;        /* last absolute target handed to the view */

    /* Active IME composition state driven by SDL_TEXTEDITING[_EXT] / SDL_TEXTINPUT. */
    int          ime_composing;
    int          last_ime_x, last_ime_y, last_ime_h;

    /* Small FIFO of printable SDL_KEYDOWN events awaiting their paired
     * SDL_TEXTINPUT so rapid bursts and cross-tick splits pair cleanly. */
    struct {
        char         code[24];
        int          legacy;
        int          mods;
        gint64       ts_us;
    }            pending_keys[8];
    int          pending_head;
    int          pending_count;
    int          suppress_text_input;
    SDL_Scancode suppressed_shortcut_sc;
} App;

/* Vertical scrollbar geometry in device pixels; valid = 0 when the page fits. */
typedef struct {
    int valid;
    int x, w, y, h;
    int thumb_y, thumb_h;
    int scroll_max;   /* CSS pixels */
} SbGeom;

#if defined(NS_OFFLINE)
typedef void (*NsOfflineFreeFn)(void *ctx);
typedef int  (*NsOfflineAssetCb)(const char *url, const char *method,
                                 int *out_status, const char **out_content_type,
                                 const void **out_body, size_t *out_body_len,
                                 NsOfflineFreeFn *out_free_fn, void **out_free_ctx,
                                 void *user_data);
extern void ns_offline_set_mem_html(const char *url, const char *html, size_t len);
extern void ns_offline_clear_mem_html(void);
extern void ns_offline_set_asset_handler(NsOfflineAssetCb cb, void *user_data);
extern int  ns_offline_map_folder(const char *host, const char *dir);
extern void ns_offline_clear_virtual_maps(void);
#endif

/* Path of this executable, used by about: pages and the data-directory lookup. */
static char *g_self_exe;

const char *
ns_app_self_exe(void)
{
    return g_self_exe;
}

/* ------------------------------------------------------------------ */
/* Wakeup helper (engine/host worker threads -> SDL main loop)         */

static void
wake_event_cb(gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app)
        return;
    gint ev_type = g_atomic_int_get(&app->wake_event);
    if (ev_type < 0)
        return;
    if (g_atomic_int_compare_and_exchange(&app->wake_pending, 0, 1)) {
        SDL_Event ev;
        SDL_zero(ev);
        ev.type = (Uint32)ev_type;
        if (!SDL_PushEvent(&ev))
            g_atomic_int_set(&app->wake_pending, 0);
    }
}

static void
pending_keys_clear(App *app)
{
    app->pending_head = 0;
    app->pending_count = 0;
}

static void
pending_keys_push(App *app, const char *code, int legacy, int mods)
{
    if (app->pending_count >= (int)G_N_ELEMENTS(app->pending_keys)) {
        app->pending_head = (app->pending_head + 1) % (int)G_N_ELEMENTS(app->pending_keys);
        app->pending_count--;
    }
    int slot = (app->pending_head + app->pending_count) % (int)G_N_ELEMENTS(app->pending_keys);
    g_strlcpy(app->pending_keys[slot].code, code ? code : "",
              sizeof app->pending_keys[slot].code);
    app->pending_keys[slot].legacy = legacy;
    app->pending_keys[slot].mods = mods;
    app->pending_keys[slot].ts_us = g_get_monotonic_time();
    app->pending_count++;
}

static int
pending_keys_pop(App *app, char *out_code, size_t code_sz, int *out_legacy, int *out_mods)
{
    gint64 now = g_get_monotonic_time();
    while (app->pending_count > 0) {
        int slot = app->pending_head;
        app->pending_head = (app->pending_head + 1) % (int)G_N_ELEMENTS(app->pending_keys);
        app->pending_count--;
        /* Drop stale entries (e.g. dead keys that never produced SDL_TEXTINPUT). */
        if (now - app->pending_keys[slot].ts_us > 80000)
            continue;
        g_strlcpy(out_code, app->pending_keys[slot].code, code_sz);
        *out_legacy = app->pending_keys[slot].legacy;
        *out_mods = app->pending_keys[slot].mods;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Platform helpers (Win32 console, mitigations, DPI, DWM, icon)       */

#ifdef _WIN32
static void
attach_parent_console_if_needed(void)
{
    HANDLE out_h = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE err_h = GetStdHandle(STD_ERROR_HANDLE);
    int out_valid = (out_h && out_h != INVALID_HANDLE_VALUE &&
                     GetFileType(out_h) != FILE_TYPE_UNKNOWN);
    int err_valid = (err_h && err_h != INVALID_HANDLE_VALUE &&
                     GetFileType(err_h) != FILE_TYPE_UNKNOWN);
    if (out_valid && err_valid)
        return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        if (!out_valid)
            (void)freopen("CONOUT$", "w", stdout);
        if (!err_valid)
            (void)freopen("CONOUT$", "w", stderr);
    }
}

static void
apply_lite_win32_mitigations(int block_child_processes)
{
    if (block_child_processes) {
        ns_security_win32_mitigations_init(TRUE);
        return;
    }
    if (g_getenv("NS_NO_WIN32_MITIGATIONS"))
        return;
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    if (!k)
        return;
    typedef BOOL (WINAPI *pfn_SetProcessMitigationPolicy)(
        PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);
    pfn_SetProcessMitigationPolicy fn =
        (pfn_SetProcessMitigationPolicy)(void *)GetProcAddress(
            k, "SetProcessMitigationPolicy");
    if (!fn)
        return;

    /* Interactive desktop apps load third-party IMEs, AV hooks and Shell
     * extensions (via ShellExecuteW). Keep ASLR hardening without policies
     * that conflict with user-machine hooks. */
    DWORD flags = 0x0003u; /* ForceRelocateImages | BottomUpRandomization */
    fn(ProcessASLRPolicy, &flags, sizeof flags);
}

static void
get_active_monitor_workarea(RECT *out_wa)
{
    RECT wa = { 0, 0, 1920, 1080 };
    int got_wa = 0;
    POINT cursor_pt;
    if (GetCursorPos(&cursor_pt)) {
        HMONITOR mon = MonitorFromPoint(cursor_pt, MONITOR_DEFAULTTONEAREST);
        if (mon) {
            MONITORINFO mi;
            memset(&mi, 0, sizeof mi);
            mi.cbSize = sizeof mi;
            if (GetMonitorInfoW(mon, &mi)) {
                wa = mi.rcWork;
                got_wa = 1;
            }
        }
    }
    if (!got_wa)
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (out_wa)
        *out_wa = wa;
}

static void
center_position_for_size(int w, int h, int border_l, int border_t,
                         int border_r, int border_b, int *out_x, int *out_y)
{
    RECT wa;
    get_active_monitor_workarea(&wa);
    int outer_w = w + border_l + border_r;
    int outer_h = h + border_t + border_b;
    int ww = wa.right - wa.left;
    int wh = wa.bottom - wa.top;
    int ox = wa.left + (ww - outer_w) / 2;
    int oy = wa.top + (wh - outer_h) / 2;
    if (ox < wa.left) ox = wa.left;
    if (oy < wa.top)  oy = wa.top;
    if (out_x) *out_x = ox + border_l;
    if (out_y) *out_y = oy + border_t;
}

static HWND
get_window_hwnd(SDL_Window *win)
{
    if (!win)
        return NULL;
    SDL_PropertiesID props = SDL_GetWindowProperties(win);
    return (HWND)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}

#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif

static void
apply_frameless_dwm_style(HWND hwnd, int rounded)
{
    if (!hwnd)
        return;
    HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", NULL,
                                 LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dwm)
        return;

    typedef HRESULT (WINAPI *pfn_DwmSetWindowAttribute)(
        HWND, DWORD, LPCVOID, DWORD);
    typedef struct { int left, right, top, bottom; } NS_DWM_MARGINS;
    typedef HRESULT (WINAPI *pfn_DwmExtendFrameIntoClientArea)(
        HWND, const NS_DWM_MARGINS *);

    pfn_DwmSetWindowAttribute set_attr =
        (pfn_DwmSetWindowAttribute)(void *)GetProcAddress(
            dwm, "DwmSetWindowAttribute");
    if (set_attr) {
        /* DWMWA_WINDOW_CORNER_PREFERENCE = 33; DWMWCP_ROUND = 2, DWMWCP_DONOTROUND = 1 */
        DWORD pref = rounded ? 2u : 1u;
        set_attr(hwnd, 33u, &pref, sizeof pref);
    }

    pfn_DwmExtendFrameIntoClientArea extend_frame =
        (pfn_DwmExtendFrameIntoClientArea)(void *)GetProcAddress(
            dwm, "DwmExtendFrameIntoClientArea");
    if (extend_frame) {
        NS_DWM_MARGINS margins = { 0, 0, 0, 1 };
        extend_frame(hwnd, &margins);
    }

    FreeLibrary(dwm);
}

static void
apply_exe_icon_to_hwnd(HWND hwnd)
{
    if (!hwnd)
        return;
    HINSTANCE hinst = GetModuleHandleW(NULL);
    if (!hinst)
        return;
    HICON big_ico = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                      GetSystemMetrics(SM_CXICON),
                                      GetSystemMetrics(SM_CYICON),
                                      LR_SHARED);
    HICON sm_ico = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                     GetSystemMetrics(SM_CXSMICON),
                                     GetSystemMetrics(SM_CYSMICON),
                                     LR_SHARED);
    if (big_ico)
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big_ico);
    if (sm_ico)
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sm_ico);
}

static const wchar_t kLiteAppPropName[] = L"NS_GUI_APP_PTR";

static LRESULT CALLBACK
lite_cursor_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    App *app = (App *)GetPropW(hwnd, kLiteAppPropName);
    if (msg == WM_SETCURSOR && app && app->custom_cursor && app->use_custom_cursor) {
        WORD hit = LOWORD(lParam);
        if (hit == HTCLIENT || (app->frameless && hit == HTCAPTION)) {
            SetCursor(app->custom_cursor);
            return TRUE;
        }
    }
    WNDPROC orig = app ? app->orig_wndproc : NULL;
    if (msg == WM_NCDESTROY) {
        RemovePropW(hwnd, kLiteAppPropName);
        if (app) {
            app->orig_wndproc = NULL;
            app->hwnd = NULL;
        }
    }
    if (orig)
        return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void
apply_custom_cursor_to_hwnd(App *app)
{
    if (!app || !app->hwnd || !app->cfg_cursor_path || !*app->cfg_cursor_path)
        return;
    gunichar2 *wpath = g_utf8_to_utf16(app->cfg_cursor_path, -1, NULL, NULL, NULL);
    if (!wpath)
        return;
    HCURSOR hc = LoadCursorFromFileW((LPCWSTR)wpath);
    g_free(wpath);
    if (!hc)
        return;
    app->custom_cursor = hc;
    app->use_custom_cursor = 1;
    SetPropW(app->hwnd, kLiteAppPropName, (HANDLE)app);
    app->orig_wndproc = (WNDPROC)SetWindowLongPtrW(
        app->hwnd, GWLP_WNDPROC, (LONG_PTR)lite_cursor_wndproc);
}

static void
detach_custom_cursor_from_hwnd(App *app)
{
    if (!app)
        return;
    if (app->hwnd && app->orig_wndproc) {
        if ((WNDPROC)GetWindowLongPtrW(app->hwnd, GWLP_WNDPROC) == lite_cursor_wndproc)
            SetWindowLongPtrW(app->hwnd, GWLP_WNDPROC, (LONG_PTR)app->orig_wndproc);
        RemovePropW(app->hwnd, kLiteAppPropName);
        app->orig_wndproc = NULL;
    }
    if (app->custom_cursor) {
        if (GetCursor() == app->custom_cursor)
            SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(32512))); /* IDC_ARROW */
        DestroyCursor(app->custom_cursor);
        app->custom_cursor = NULL;
    }
    app->use_custom_cursor = 0;
}

static char *
self_exe_dir(void)
{
    wchar_t buf[4096];
    DWORD n = GetModuleFileNameW(NULL, buf, (DWORD)G_N_ELEMENTS(buf));
    if (n == 0 || n >= G_N_ELEMENTS(buf))
        return NULL;
    char *utf8 = g_utf16_to_utf8((const gunichar2 *)buf, -1, NULL, NULL, NULL);
    if (!utf8)
        return NULL;
    char *dir = g_path_get_dirname(utf8);
    g_free(utf8);
    return dir;
}

static void
anchor_data_dir(void)
{
    char *dir = self_exe_dir();
#ifdef NS_HAVE_FONTCONFIG
    if (dir && !g_getenv("FONTCONFIG_FILE")) {
        char *conf = g_build_filename(dir, "etc", "fonts", "fonts.conf", NULL);
        if (g_file_test(conf, G_FILE_TEST_EXISTS))
            g_setenv("FONTCONFIG_FILE", conf, TRUE);
        g_free(conf);
    }
    if (dir && !g_getenv("FONTCONFIG_PATH")) {
        char *fonts = g_build_filename(dir, "etc", "fonts", NULL);
        if (g_file_test(fonts, G_FILE_TEST_IS_DIR))
            g_setenv("FONTCONFIG_PATH", fonts, TRUE);
        g_free(fonts);
    }
    if (!g_getenv("PANGOCAIRO_BACKEND"))
        g_setenv("PANGOCAIRO_BACKEND", "fc", TRUE);
    if (!g_getenv("NS_PANGOCAIRO_BACKEND"))
        g_setenv("NS_PANGOCAIRO_BACKEND", "fc", TRUE);
    FcInit();
#endif
    if (dir) {
        char *ca = g_build_filename(dir, "etc", "ssl", "certs",
                                    "ca-bundle.crt", NULL);
        if (g_file_test(ca, G_FILE_TEST_EXISTS)) {
            if (!g_getenv("CURL_CA_BUNDLE")) g_setenv("CURL_CA_BUNDLE", ca, TRUE);
            if (!g_getenv("SSL_CERT_FILE"))  g_setenv("SSL_CERT_FILE", ca, TRUE);
        }
        g_free(ca);
    }
    g_free(dir);
}

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((HANDLE)-4)
#endif

static void
dpi_awareness_enable(void)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        BOOL (WINAPI *set_ctx)(HANDLE) = (BOOL (WINAPI *)(HANDLE))(void *)
            GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (set_ctx && set_ctx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            return;
    }
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        HRESULT (WINAPI *set_aware)(int) = (HRESULT (WINAPI *)(int))(void *)
            GetProcAddress(shcore, "SetProcessDpiAwareness");
        if (set_aware) {
            HRESULT hr = set_aware(2); /* PROCESS_PER_MONITOR_DPI_AWARE */
            FreeLibrary(shcore);
            if (hr == 0)
                return;
        } else {
            FreeLibrary(shcore);
        }
    }
    SetProcessDPIAware(); /* Windows 7 */
}

static double
window_scale(App *app)
{
    if (!app || !app->hwnd)
        return 1.0;
    double dpi = 0.0;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        UINT (WINAPI *get_dpi)(HWND) = (UINT (WINAPI *)(HWND))(void *)
            GetProcAddress(user32, "GetDpiForWindow");
        if (get_dpi)
            dpi = (double)get_dpi(app->hwnd);
    }
    if (dpi <= 0.0) {
        HDC dc = GetDC(app->hwnd);
        if (dc) {
            dpi = (double)GetDeviceCaps(dc, LOGPIXELSX);
            ReleaseDC(app->hwnd, dc);
        }
    }
    if (dpi < 96.0)
        dpi = 96.0;
    return dpi / 96.0;
}
#else
static void anchor_data_dir(void) {}
static char *self_exe_dir(void) { return NULL; }
static double window_scale(App *app)
{
    if (!app || !app->win)
        return 1.0;
    float sc = SDL_GetWindowDisplayScale(app->win);
    return (sc >= 0.5f && sc <= 4.0f) ? (double)sc : 1.0;
}
#endif

/* Pushes the window's current device size and DPI ratio into the view when changed. */
static void
app_sync_metrics(App *app)
{
    if (!app || !app->win)
        return;
    int pw = 0, ph = 0;
#ifdef _WIN32
    RECT cr;
    if (app->hwnd && GetClientRect(app->hwnd, &cr)) {
        pw = (int)(cr.right - cr.left);
        ph = (int)(cr.bottom - cr.top);
    } else {
        SDL_GetWindowSize(app->win, &pw, &ph);
    }
#else
    SDL_GetWindowSize(app->win, &pw, &ph);
#endif
    if (app->view) {
        if (pw > 1 && ph > 1 && (pw != app->last_view_w || ph != app->last_view_h)) {
            app->last_view_w = pw;
            app->last_view_h = ph;
            lite_view_resize(app->view, pw, ph);
        }
        double sc = app->forced_scale > 0.0 ? app->forced_scale : window_scale(app);
        if (fabs(sc - app->last_view_scale) > 1e-6) {
            app->last_view_scale = sc;
            lite_view_set_scale(app->view, sc);
        }
    }
    app->need_blit = 1;
}

/* Native SDL3 hit-test for frameless titlebar drag (replaces WM_NCHITTEST subclass). */
static SDL_HitTestResult SDLCALL
sdl_hit_test(SDL_Window *win, const SDL_Point *area, void *data)
{
    App *app = (App *)data;
    if (!app || !app->frameless || app->drag_height <= 0 || !area)
        return SDL_HITTEST_NORMAL;
    int cw = 0, ch = 0;
    SDL_GetWindowSize(win, &cw, &ch);
    double sc = app->view ? lite_view_scale(app->view) : 1.0;
    if (!(sc > 0.0)) sc = 1.0;
    int drag_h = (int)(app->drag_height * sc);
    int right_inset = (int)(app->drag_right_inset * sc);
    if (area->y >= 0 && area->y < drag_h &&
        area->x >= 0 && area->x < (cw - right_inset))
        return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

/* ------------------------------------------------------------------ */
/* Key mapping: SDL3 Scancode/Keysym -> DOM KeyboardEvent              */

static const char *
sdl_key_name(SDL_Scancode sc, int shift, int caps, int np_digit,
             char *buf, size_t bufsz)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        int upper = (shift != 0) ^ (caps != 0);
        char ch = (char)((upper ? 'A' : 'a') + (sc - SDL_SCANCODE_A));
        g_snprintf(buf, bufsz, "%c", ch);
        return buf;
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
        static const char unshifted[11] = "1234567890";
        static const char shifted[11]   = "!@#$%^&*()";
        int idx = (int)(sc - SDL_SCANCODE_1);
        g_snprintf(buf, bufsz, "%c", shift ? shifted[idx] : unshifted[idx]);
        return buf;
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        g_snprintf(buf, bufsz, "F%d", 1 + (int)(sc - SDL_SCANCODE_F1));
        return buf;
    }
    switch (sc) {
    case SDL_SCANCODE_SPACE:        return " ";
    case SDL_SCANCODE_GRAVE:        return shift ? "~" : "`";
    case SDL_SCANCODE_MINUS:        return shift ? "_" : "-";
    case SDL_SCANCODE_EQUALS:       return shift ? "+" : "=";
    case SDL_SCANCODE_PERIOD:       return shift ? ">" : ".";
    case SDL_SCANCODE_COMMA:        return shift ? "<" : ",";
    case SDL_SCANCODE_SLASH:        return shift ? "?" : "/";
    case SDL_SCANCODE_SEMICOLON:    return shift ? ":" : ";";
    case SDL_SCANCODE_APOSTROPHE:   return shift ? "\"" : "'";
    case SDL_SCANCODE_LEFTBRACKET:  return shift ? "{" : "[";
    case SDL_SCANCODE_RIGHTBRACKET: return shift ? "}" : "]";
    case SDL_SCANCODE_BACKSLASH:
    case SDL_SCANCODE_NONUSBACKSLASH:
                                    return shift ? "|" : "\\";
    case SDL_SCANCODE_KP_0:         return np_digit ? "0" : "Insert";
    case SDL_SCANCODE_KP_1:         return np_digit ? "1" : "End";
    case SDL_SCANCODE_KP_2:         return np_digit ? "2" : "ArrowDown";
    case SDL_SCANCODE_KP_3:         return np_digit ? "3" : "PageDown";
    case SDL_SCANCODE_KP_4:         return np_digit ? "4" : "ArrowLeft";
    case SDL_SCANCODE_KP_5:         return np_digit ? "5" : "Clear";
    case SDL_SCANCODE_KP_6:         return np_digit ? "6" : "ArrowRight";
    case SDL_SCANCODE_KP_7:         return np_digit ? "7" : "Home";
    case SDL_SCANCODE_KP_8:         return np_digit ? "8" : "ArrowUp";
    case SDL_SCANCODE_KP_9:         return np_digit ? "9" : "PageUp";
    case SDL_SCANCODE_KP_PERIOD:    return np_digit ? "." : "Delete";
    case SDL_SCANCODE_KP_PLUS:      return "+";
    case SDL_SCANCODE_KP_MINUS:     return "-";
    case SDL_SCANCODE_KP_MULTIPLY:  return "*";
    case SDL_SCANCODE_KP_DIVIDE:    return "/";
    case SDL_SCANCODE_KP_EQUALS:    return "=";
    case SDL_SCANCODE_UP:           return "ArrowUp";
    case SDL_SCANCODE_DOWN:         return "ArrowDown";
    case SDL_SCANCODE_LEFT:         return "ArrowLeft";
    case SDL_SCANCODE_RIGHT:        return "ArrowRight";
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:     return "Enter";
    case SDL_SCANCODE_ESCAPE:       return "Escape";
    case SDL_SCANCODE_BACKSPACE:    return "Backspace";
    case SDL_SCANCODE_TAB:          return "Tab";
    case SDL_SCANCODE_DELETE:       return "Delete";
    case SDL_SCANCODE_INSERT:       return "Insert";
    case SDL_SCANCODE_HOME:         return "Home";
    case SDL_SCANCODE_END:          return "End";
    case SDL_SCANCODE_PAGEUP:       return "PageUp";
    case SDL_SCANCODE_PAGEDOWN:     return "PageDown";
    case SDL_SCANCODE_LSHIFT:
    case SDL_SCANCODE_RSHIFT:       return "Shift";
    case SDL_SCANCODE_LCTRL:
    case SDL_SCANCODE_RCTRL:        return "Control";
    case SDL_SCANCODE_LALT:
    case SDL_SCANCODE_RALT:         return "Alt";
    case SDL_SCANCODE_LGUI:
    case SDL_SCANCODE_RGUI:         return "Meta";
    default:                        return "";
    }
}

static const char *
sdl_key_code(SDL_Scancode sc, char *buf, size_t bufsz)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        g_snprintf(buf, bufsz, "Key%c", 'A' + (int)(sc - SDL_SCANCODE_A));
        return buf;
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
        static const char digits[11] = "1234567890";
        g_snprintf(buf, bufsz, "Digit%c", digits[sc - SDL_SCANCODE_1]);
        return buf;
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        g_snprintf(buf, bufsz, "F%d", 1 + (int)(sc - SDL_SCANCODE_F1));
        return buf;
    }
    switch (sc) {
    case SDL_SCANCODE_UP:           return "ArrowUp";
    case SDL_SCANCODE_DOWN:         return "ArrowDown";
    case SDL_SCANCODE_LEFT:         return "ArrowLeft";
    case SDL_SCANCODE_RIGHT:        return "ArrowRight";
    case SDL_SCANCODE_RETURN:       return "Enter";
    case SDL_SCANCODE_KP_ENTER:     return "NumpadEnter";
    case SDL_SCANCODE_ESCAPE:       return "Escape";
    case SDL_SCANCODE_BACKSPACE:    return "Backspace";
    case SDL_SCANCODE_TAB:          return "Tab";
    case SDL_SCANCODE_DELETE:       return "Delete";
    case SDL_SCANCODE_INSERT:       return "Insert";
    case SDL_SCANCODE_HOME:         return "Home";
    case SDL_SCANCODE_END:          return "End";
    case SDL_SCANCODE_PAGEUP:       return "PageUp";
    case SDL_SCANCODE_PAGEDOWN:     return "PageDown";
    case SDL_SCANCODE_SPACE:        return "Space";
    case SDL_SCANCODE_GRAVE:        return "Backquote";
    case SDL_SCANCODE_MINUS:        return "Minus";
    case SDL_SCANCODE_EQUALS:       return "Equal";
    case SDL_SCANCODE_PERIOD:       return "Period";
    case SDL_SCANCODE_COMMA:        return "Comma";
    case SDL_SCANCODE_SLASH:        return "Slash";
    case SDL_SCANCODE_SEMICOLON:    return "Semicolon";
    case SDL_SCANCODE_APOSTROPHE:   return "Quote";
    case SDL_SCANCODE_LEFTBRACKET:  return "BracketLeft";
    case SDL_SCANCODE_RIGHTBRACKET: return "BracketRight";
    case SDL_SCANCODE_BACKSLASH:    return "Backslash";
    case SDL_SCANCODE_NONUSBACKSLASH: return "IntlBackslash";
    case SDL_SCANCODE_KP_0:         return "Numpad0";
    case SDL_SCANCODE_KP_1:         return "Numpad1";
    case SDL_SCANCODE_KP_2:         return "Numpad2";
    case SDL_SCANCODE_KP_3:         return "Numpad3";
    case SDL_SCANCODE_KP_4:         return "Numpad4";
    case SDL_SCANCODE_KP_5:         return "Numpad5";
    case SDL_SCANCODE_KP_6:         return "Numpad6";
    case SDL_SCANCODE_KP_7:         return "Numpad7";
    case SDL_SCANCODE_KP_8:         return "Numpad8";
    case SDL_SCANCODE_KP_9:         return "Numpad9";
    case SDL_SCANCODE_KP_PERIOD:    return "NumpadDecimal";
    case SDL_SCANCODE_KP_PLUS:      return "NumpadAdd";
    case SDL_SCANCODE_KP_MINUS:     return "NumpadSubtract";
    case SDL_SCANCODE_KP_MULTIPLY:  return "NumpadMultiply";
    case SDL_SCANCODE_KP_DIVIDE:    return "NumpadDivide";
    case SDL_SCANCODE_KP_EQUALS:    return "NumpadEqual";
    case SDL_SCANCODE_LSHIFT:       return "ShiftLeft";
    case SDL_SCANCODE_RSHIFT:       return "ShiftRight";
    case SDL_SCANCODE_LCTRL:        return "ControlLeft";
    case SDL_SCANCODE_RCTRL:        return "ControlRight";
    case SDL_SCANCODE_LALT:         return "AltLeft";
    case SDL_SCANCODE_RALT:         return "AltRight";
    case SDL_SCANCODE_LGUI:         return "MetaLeft";
    case SDL_SCANCODE_RGUI:         return "MetaRight";
    default:                        return "";
    }
}

static int
sdl_key_legacy(SDL_Scancode sc, int np_digit)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
        return 65 + (int)(sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
        return 49 + (int)(sc - SDL_SCANCODE_1);
    if (sc == SDL_SCANCODE_0)
        return 48;
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
        return 112 + (int)(sc - SDL_SCANCODE_F1);
    switch (sc) {
    case SDL_SCANCODE_BACKSPACE:    return 8;
    case SDL_SCANCODE_TAB:          return 9;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:     return 13;
    case SDL_SCANCODE_ESCAPE:       return 27;
    case SDL_SCANCODE_SPACE:        return 32;
    case SDL_SCANCODE_PAGEUP:       return 33;
    case SDL_SCANCODE_PAGEDOWN:     return 34;
    case SDL_SCANCODE_END:          return 35;
    case SDL_SCANCODE_HOME:         return 36;
    case SDL_SCANCODE_LEFT:         return 37;
    case SDL_SCANCODE_UP:           return 38;
    case SDL_SCANCODE_RIGHT:        return 39;
    case SDL_SCANCODE_DOWN:         return 40;
    case SDL_SCANCODE_INSERT:       return 45;
    case SDL_SCANCODE_DELETE:       return 46;
    case SDL_SCANCODE_KP_0:         return np_digit ? 96  : 45;
    case SDL_SCANCODE_KP_1:         return np_digit ? 97  : 35;
    case SDL_SCANCODE_KP_2:         return np_digit ? 98  : 40;
    case SDL_SCANCODE_KP_3:         return np_digit ? 99  : 34;
    case SDL_SCANCODE_KP_4:         return np_digit ? 100 : 37;
    case SDL_SCANCODE_KP_5:         return np_digit ? 101 : 12;
    case SDL_SCANCODE_KP_6:         return np_digit ? 102 : 39;
    case SDL_SCANCODE_KP_7:         return np_digit ? 103 : 36;
    case SDL_SCANCODE_KP_8:         return np_digit ? 104 : 38;
    case SDL_SCANCODE_KP_9:         return np_digit ? 105 : 33;
    case SDL_SCANCODE_KP_MULTIPLY:  return 106;
    case SDL_SCANCODE_KP_PLUS:      return 107;
    case SDL_SCANCODE_KP_MINUS:     return 109;
    case SDL_SCANCODE_KP_PERIOD:    return np_digit ? 110 : 46;
    case SDL_SCANCODE_KP_DIVIDE:    return 111;
    case SDL_SCANCODE_SEMICOLON:    return 186;
    case SDL_SCANCODE_EQUALS:       return 187;
    case SDL_SCANCODE_COMMA:        return 188;
    case SDL_SCANCODE_MINUS:        return 189;
    case SDL_SCANCODE_PERIOD:       return 190;
    case SDL_SCANCODE_SLASH:        return 191;
    case SDL_SCANCODE_GRAVE:        return 192;
    case SDL_SCANCODE_LEFTBRACKET:  return 219;
    case SDL_SCANCODE_BACKSLASH:
    case SDL_SCANCODE_NONUSBACKSLASH:
                                    return 220;
    case SDL_SCANCODE_RIGHTBRACKET: return 221;
    case SDL_SCANCODE_APOSTROPHE:   return 222;
    default:                        return 0;
    }
}

static int
sdl_key_is_printable(SDL_Scancode sc, int ctrl_or_alt, int np_digit)
{
    if (ctrl_or_alt)
        return 0;
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 1;
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) return 1;
    switch (sc) {
    case SDL_SCANCODE_SPACE:
    case SDL_SCANCODE_GRAVE:
    case SDL_SCANCODE_MINUS:
    case SDL_SCANCODE_EQUALS:
    case SDL_SCANCODE_PERIOD:
    case SDL_SCANCODE_COMMA:
    case SDL_SCANCODE_SLASH:
    case SDL_SCANCODE_SEMICOLON:
    case SDL_SCANCODE_APOSTROPHE:
    case SDL_SCANCODE_LEFTBRACKET:
    case SDL_SCANCODE_RIGHTBRACKET:
    case SDL_SCANCODE_BACKSLASH:
    case SDL_SCANCODE_NONUSBACKSLASH:
    case SDL_SCANCODE_KP_PLUS:
    case SDL_SCANCODE_KP_MINUS:
    case SDL_SCANCODE_KP_MULTIPLY:
    case SDL_SCANCODE_KP_DIVIDE:
    case SDL_SCANCODE_KP_EQUALS:
        return 1;
    case SDL_SCANCODE_KP_0:
    case SDL_SCANCODE_KP_1:
    case SDL_SCANCODE_KP_2:
    case SDL_SCANCODE_KP_3:
    case SDL_SCANCODE_KP_4:
    case SDL_SCANCODE_KP_5:
    case SDL_SCANCODE_KP_6:
    case SDL_SCANCODE_KP_7:
    case SDL_SCANCODE_KP_8:
    case SDL_SCANCODE_KP_9:
    case SDL_SCANCODE_KP_PERIOD:
        return np_digit ? 1 : 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Self-drawn scrollbar & SDL3 window surface presentation             */

static SbGeom
sb_geometry(App *app)
{
    SbGeom g;
    memset(&g, 0, sizeof g);
    LiteFrame *fr = &app->frame;
    if (!fr->have || fr->w <= 0 || fr->h <= 0)
        return g;

    double s = lite_view_scale(app->view);
    if (!(s > 0))
        s = 1.0;
    int vh_css = (int)(fr->h / s);
    if (fr->page_h <= vh_css || fr->page_h <= 0)
        return g;

    int inset = (int)(1.0 * s);
    int track_w = (int)(10.0 * s);
    if (track_w < 10)
        track_w = 10;
    g.w = track_w;
    g.x = fr->w - track_w - inset;
    g.y = inset;
    g.h = fr->h - 2 * inset;
    if (g.h < 8 || g.x < 0)
        return g;

    g.thumb_h = (int)((double)g.h * vh_css / fr->page_h);
    int min_thumb = (int)(16.0 * s);
    if (min_thumb < 8)
        min_thumb = 8;
    if (g.thumb_h < min_thumb)
        g.thumb_h = min_thumb;
    if (g.thumb_h > g.h)
        g.thumb_h = g.h;

    g.scroll_max = fr->page_h - vh_css;
    double t = g.scroll_max > 0 ? (double)fr->scroll_y / g.scroll_max : 0.0;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    g.thumb_y = g.y + (int)((g.h - g.thumb_h) * t);
    g.valid = 1;
    return g;
}

static void
rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;
    cairo_new_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

static void
draw_scrollbar(App *app)
{
    SbGeom g = sb_geometry(app);
    if (!g.valid)
        return;
    LiteFrame *fr = &app->frame;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)fr->pixels, CAIRO_FORMAT_ARGB32, fr->w, fr->h,
        fr->w * 4);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }
    cairo_t *cr = cairo_create(surf);

    cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.10);
    rounded_rect(cr, g.x, g.y, g.w, g.h, g.w / 2.0);
    cairo_fill(cr);

    double alpha = app->sb_drag ? 0.70 : 0.52;
    cairo_set_source_rgba(cr, 0.20, 0.20, 0.20, alpha);
    rounded_rect(cr, g.x, g.thumb_y, g.w, g.thumb_h, g.w / 2.0);
    cairo_fill(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
}

static int
sb_hit(App *app, int x, int y, SbGeom *out)
{
    SbGeom g = sb_geometry(app);
    if (!g.valid)
        return 0;
    if (x < g.x - 2 || x > g.x + g.w + 2)
        return 0;
    if (y < g.y || y > g.y + g.h)
        return 0;
    if (out)
        *out = g;
    return 1;
}

static void
sb_drag_to(App *app, int my)
{
    int span = app->sb_track_h - app->sb_thumb_h;
    int ty = my - app->sb_grab;
    if (ty < app->sb_track_y)
        ty = app->sb_track_y;
    if (span > 0 && ty > app->sb_track_y + span)
        ty = app->sb_track_y + span;
    double t = span > 0 ? (double)(ty - app->sb_track_y) / span : 0.0;
    int target = (int)(t * app->sb_scroll_max);
    int dy = target - app->sb_sent;
    if (dy != 0) {
        app->sb_sent = target;
        lite_view_scroll_by(app->view, dy);
    }
}

static int
sb_press(App *app, int x, int y)
{
    SbGeom g;
    if (!sb_hit(app, x, y, &g))
        return 0;
    app->sb_drag = 1;
    app->sb_track_y = g.y;
    app->sb_track_h = g.h;
    app->sb_thumb_h = g.thumb_h;
    app->sb_scroll_max = g.scroll_max;
    app->sb_grab = (y >= g.thumb_y && y <= g.thumb_y + g.thumb_h)
                       ? y - g.thumb_y
                       : g.thumb_h / 2;
    app->sb_sent = app->frame.scroll_y;
    sb_drag_to(app, y);
    return 1;
}

static int
clamp_rect_to_bounds(SDL_Rect *r, int cw, int ch)
{
    int x0 = r->x, y0 = r->y;
    int x1 = x0 + r->w, y1 = y0 + r->h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > cw) x1 = cw;
    if (y1 > ch) y1 = ch;
    if (x1 <= x0 || y1 <= y0)
        return 0;
    r->x = x0;
    r->y = y0;
    r->w = x1 - x0;
    r->h = y1 - y0;
    return 1;
}

#ifndef _WIN32
#define NS_CTX_ITEM_COUNT 4
#define NS_CTX_ITEM_H     28
#define NS_CTX_PAD_Y       6
#define NS_CTX_MENU_W    168

static void
draw_linux_context_menu(App *app, SDL_Surface *wsurf)
{
    if (!app || !app->ctx_open || !wsurf || !wsurf->pixels)
        return;
    const SDL_PixelFormatDetails *fmt = SDL_GetPixelFormatDetails(wsurf->format);
    if (!fmt ||
        fmt->bytes_per_pixel != 4 ||
        fmt->Rmask != 0x00FF0000u ||
        fmt->Gmask != 0x0000FF00u ||
        fmt->Bmask != 0x000000FFu)
        return;
    static const char *const labels[NS_CTX_ITEM_COUNT] = {
        "Copy", "Select All", "Paste", "Reload"
    };
    static const char *const hints[NS_CTX_ITEM_COUNT] = {
        "Ctrl+C", "Ctrl+A", "Ctrl+V", "Ctrl+R"
    };
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)wsurf->pixels, CAIRO_FORMAT_ARGB32,
        wsurf->w, wsurf->h, wsurf->pitch);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }
    cairo_t *cr = cairo_create(surf);
    double x = app->ctx_x, y = app->ctx_y;
    double w = app->ctx_w, h = app->ctx_h;

    /* Subtle drop shadow */
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.14);
    rounded_rect(cr, x + 2, y + 3, w, h, 8.0);
    cairo_fill(cr);

    /* Card background + border */
    cairo_set_source_rgba(cr, 0.985, 0.988, 0.992, 0.98);
    rounded_rect(cr, x, y, w, h, 7.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.72, 0.75, 0.80, 0.9);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 12.5);

    for (int i = 0; i < NS_CTX_ITEM_COUNT; i++) {
        double iy = y + NS_CTX_PAD_Y + i * NS_CTX_ITEM_H;
        if (i == app->ctx_hover) {
            cairo_set_source_rgba(cr, 0.18, 0.45, 0.90, 0.14);
            rounded_rect(cr, x + 4, iy + 1, w - 8, NS_CTX_ITEM_H - 2, 5.0);
            cairo_fill(cr);
        }
        cairo_set_source_rgba(cr, 0.12, 0.14, 0.18, 1.0);
        cairo_move_to(cr, x + 12, iy + 18);
        cairo_show_text(cr, labels[i]);

        cairo_text_extents_t ext;
        cairo_text_extents(cr, hints[i], &ext);
        cairo_set_source_rgba(cr, 0.45, 0.49, 0.56, 1.0);
        cairo_move_to(cr, x + w - 12 - ext.width, iy + 18);
        cairo_show_text(cr, hints[i]);
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
}

static int
apply_default_sdl_icon(SDL_Window *win)
{
    if (!win)
        return 0;
    const int sz = 32;
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
    if (cairo_surface_status(cs) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(cs);
        return 0;
    }
    cairo_t *cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Rounded slate-indigo badge */
    cairo_set_source_rgba(cr, 0.16, 0.24, 0.44, 1.0);
    rounded_rect(cr, 1, 1, sz - 2, sz - 2, 7.0);
    cairo_fill(cr);

    /* 4-point Northstar emblem */
    double cx = sz / 2.0, cy = sz / 2.0;
    cairo_set_source_rgba(cr, 0.96, 0.98, 1.0, 1.0);
    cairo_new_path(cr);
    cairo_move_to(cr, cx, 5.0);
    cairo_line_to(cr, cx + 2.8, cy - 2.8);
    cairo_line_to(cr, sz - 5.0, cy);
    cairo_line_to(cr, cx + 2.8, cy + 2.8);
    cairo_line_to(cr, cx, sz - 5.0);
    cairo_line_to(cr, cx - 2.8, cy + 2.8);
    cairo_line_to(cr, 5.0, cy);
    cairo_line_to(cr, cx - 2.8, cy - 2.8);
    cairo_close_path(cr);
    cairo_fill(cr);

    cairo_surface_flush(cs);
    cairo_destroy(cr);

    SDL_Surface *icon = SDL_CreateSurfaceFrom(
        sz, sz, SDL_PIXELFORMAT_ARGB8888,
        cairo_image_surface_get_data(cs),
        cairo_image_surface_get_stride(cs));
    int ok = 0;
    if (icon) {
        ok = SDL_SetWindowIcon(win, icon) ? 1 : 0;
        SDL_DestroySurface(icon);
    }
    cairo_surface_destroy(cs);
    return ok;
}
#endif

static int
apply_rgba_icon_to_window(SDL_Window *win, const unsigned char *rgba, int w, int h)
{
    if (!win || !rgba || w <= 0 || h <= 0 || w > 512 || h > 512)
        return 0;
    SDL_Surface *icon = SDL_CreateSurfaceFrom(
        w, h, SDL_PIXELFORMAT_RGBA32, (void *)rgba, w * 4);
    if (!icon)
        return 0;
    int ok = SDL_SetWindowIcon(win, icon) ? 1 : 0;
    SDL_DestroySurface(icon);
    return ok;
}

static void
blit(App *app, LiteFrame *fr, int present, int allow_partial)
{
    if (!fr || !fr->pixels || fr->w <= 0 || fr->h <= 0)
        return;
    SbGeom sbg = sb_geometry(app);
    int cur_sb_valid = sbg.valid ? 1 : 0;
    SDL_Rect cur_sb_rect = { sbg.x - 2, sbg.y - 2, sbg.w + 4, sbg.h + 4 };
    if (!app->frame_sb_drawn) {
        draw_scrollbar(app);
        app->frame_sb_drawn = 1;
    }
    if (!present || !app->win) {
        app->prev_sb_valid = cur_sb_valid;
        app->prev_sb_rect = cur_sb_rect;
        return;
    }

    SDL_Surface *wsurf = SDL_GetWindowSurface(app->win);
    if (!wsurf || wsurf->w <= 0 || wsurf->h <= 0 || !wsurf->pixels)
        return;

    int cw = fr->w < wsurf->w ? fr->w : wsurf->w;
    int ch = fr->h < wsurf->h ? fr->h : wsurf->h;
    if (cw <= 0 || ch <= 0)
        return;

    const char *partial_env = g_getenv("NS_PARTIAL_BLIT");
    int partial_disabled = (partial_env && strcmp(partial_env, "0") == 0);
#ifndef _WIN32
    if (app->ctx_open)
        allow_partial = 0;
#endif
    int do_partial = allow_partial &&
                     !partial_disabled &&
                     app->presented_ever &&
                     cw == app->presented_w &&
                     ch == app->presented_h &&
                     !fr->full_damage &&
                     fr->n_damage > 0 &&
                     fr->damage_rects != NULL;

    SDL_Rect rects[LITE_MAX_DAMAGE_RECTS + 2];
    int n_rects = 0;
    if (do_partial) {
        for (int i = 0; i < fr->n_damage && n_rects < LITE_MAX_DAMAGE_RECTS; i++) {
            SDL_Rect r = {
                fr->damage_rects[i].x, fr->damage_rects[i].y,
                fr->damage_rects[i].w, fr->damage_rects[i].h
            };
            if (clamp_rect_to_bounds(&r, cw, ch))
                rects[n_rects++] = r;
        }
        if (app->prev_sb_valid) {
            SDL_Rect r = app->prev_sb_rect;
            if (clamp_rect_to_bounds(&r, cw, ch))
                rects[n_rects++] = r;
        }
        if (cur_sb_valid) {
            SDL_Rect r = cur_sb_rect;
            if (clamp_rect_to_bounds(&r, cw, ch))
                rects[n_rects++] = r;
        }
        if (n_rects == 0)
            do_partial = 0;
    }

    const SDL_PixelFormatDetails *fmt = SDL_GetPixelFormatDetails(wsurf->format);
    if (fmt &&
        fmt->bytes_per_pixel == 4 &&
        fmt->Rmask == 0x00FF0000u &&
        fmt->Gmask == 0x0000FF00u &&
        fmt->Bmask == 0x000000FFu) {
        if (SDL_MUSTLOCK(wsurf) && !SDL_LockSurface(wsurf))
            return;
        size_t src_pitch = (size_t)fr->w * 4u;
        size_t dst_pitch = (size_t)wsurf->pitch;
        if (do_partial) {
            for (int i = 0; i < n_rects; i++) {
                const SDL_Rect *r = &rects[i];
                const unsigned char *src_row =
                    (const unsigned char *)fr->pixels + (size_t)r->y * src_pitch + (size_t)r->x * 4u;
                unsigned char *dst_row =
                    (unsigned char *)wsurf->pixels + (size_t)r->y * dst_pitch + (size_t)r->x * 4u;
                size_t copy_bytes = (size_t)r->w * 4u;
                for (int y = 0; y < r->h; y++) {
                    memcpy(dst_row, src_row, copy_bytes);
                    src_row += src_pitch;
                    dst_row += dst_pitch;
                }
            }
        } else {
            const unsigned char *src_row = (const unsigned char *)fr->pixels;
            unsigned char *dst_row = (unsigned char *)wsurf->pixels;
            size_t copy_bytes = (size_t)cw * 4u;
            for (int y = 0; y < ch; y++) {
                memcpy(dst_row, src_row, copy_bytes);
                src_row += src_pitch;
                dst_row += dst_pitch;
            }
        }
        if (SDL_MUSTLOCK(wsurf))
            SDL_UnlockSurface(wsurf);
    } else {
        SDL_Surface *src = SDL_CreateSurfaceFrom(
            fr->w, fr->h, SDL_PIXELFORMAT_ARGB8888,
            (void *)fr->pixels, fr->w * 4);
        if (!src)
            return;
        SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
        if (do_partial) {
            for (int i = 0; i < n_rects; i++)
                SDL_BlitSurface(src, &rects[i], wsurf, &rects[i]);
        } else {
            SDL_Rect sr = { 0, 0, cw, ch };
            SDL_Rect dr = { 0, 0, cw, ch };
            SDL_BlitSurface(src, &sr, wsurf, &dr);
        }
        SDL_DestroySurface(src);
    }

#ifndef _WIN32
    if (app->ctx_open)
        draw_linux_context_menu(app, wsurf);
#endif

    if (do_partial)
        SDL_UpdateWindowSurfaceRects(app->win, rects, n_rects);
    else
        SDL_UpdateWindowSurface(app->win);

    app->presented_ever = 1;
    app->presented_w = cw;
    app->presented_h = ch;
    app->prev_sb_valid = cur_sb_valid;
    app->prev_sb_rect = cur_sb_rect;
}

static void
set_cursor(App *app, const char *name)
{
    if (!name) name = "";
    if (app->cursor && strcmp(app->cursor, name) == 0)
        return;
    g_free(app->cursor);
    app->cursor = g_strdup(name);

#ifdef _WIN32
    if (app->custom_cursor) {
        if (strstr(name, "text")) {
            app->use_custom_cursor = 0;
            if (!app->cur_ibeam)
                app->cur_ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
            if (app->cur_ibeam)
                SDL_SetCursor(app->cur_ibeam);
            return;
        }
        if (strstr(name, "wait") || strstr(name, "progress")) {
            app->use_custom_cursor = 0;
            if (!app->cur_wait)
                app->cur_wait = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_PROGRESS);
            if (app->cur_wait)
                SDL_SetCursor(app->cur_wait);
            return;
        }
        app->use_custom_cursor = 1;
        if (app->win && SDL_GetMouseFocus() == app->win)
            SetCursor(app->custom_cursor);
        return;
    }
#endif

    SDL_Cursor *cur = app->cur_arrow;
    if (strstr(name, "pointer") || strstr(name, "hand")) {
        if (!app->cur_hand)
            app->cur_hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
        cur = app->cur_hand;
    } else if (strstr(name, "text")) {
        if (!app->cur_ibeam)
            app->cur_ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
        cur = app->cur_ibeam;
    } else if (strstr(name, "wait") || strstr(name, "progress")) {
        if (!app->cur_wait)
            app->cur_wait = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_PROGRESS);
        cur = app->cur_wait;
    } else {
        if (!app->cur_arrow)
            app->cur_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
        cur = app->cur_arrow;
    }
    if (cur)
        SDL_SetCursor(cur);
}

static cairo_status_t
png_write_cb(void *closure, const unsigned char *data, unsigned int length)
{
    FILE *f = (FILE *)closure;
    return (fwrite(data, 1, length, f) == length)
               ? CAIRO_STATUS_SUCCESS
               : CAIRO_STATUS_WRITE_ERROR;
}

static int
write_png(const char *path, const unsigned char *pixels, int w, int h)
{
    if (!path || !pixels || w <= 0 || h <= 0)
        return 0;
    FILE *f = g_fopen(path, "wb");
    if (!f) {
        g_printerr("[lite] png open failed: %s\n", path);
        return 0;
    }
    cairo_surface_t *s = cairo_image_surface_create_for_data(
        (unsigned char *)pixels, CAIRO_FORMAT_ARGB32, w, h, w * 4);
    cairo_status_t st = cairo_surface_write_to_png_stream(s, png_write_cb, f);
    cairo_surface_destroy(s);
    fclose(f);
    if (st == CAIRO_STATUS_SUCCESS) {
        g_printerr("[lite] wrote %s (%dx%d)\n", path, w, h);
        return 1;
    }
    g_printerr("[lite] png write failed: %s\n", cairo_status_to_string(st));
    return 0;
}

static void
host_act_minimize(gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app || !app->win)
        return;
    SDL_MinimizeWindow(app->win);
}

static int
request_app_close(App *app)
{
    if (!app)
        return 1;
    g_mutex_lock(&app->lock);
    NsGuiCloseRequestedFn cb = app->close_cb;
    void *ud = app->close_ud;
    int already_guard = app->closing_guard;
    if (cb && !already_guard)
        app->closing_guard = 1;
    g_mutex_unlock(&app->lock);

    int allow = 1;
    if (cb && !already_guard) {
        allow = cb(app, ud) ? 1 : 0;
        g_mutex_lock(&app->lock);
        app->closing_guard = 0;
        g_mutex_unlock(&app->lock);
    }
    if (allow) {
        g_atomic_int_set(&app->running, 0);
        wake_event_cb(app);
    }
    return allow;
}

static void
host_act_close(gpointer user_data)
{
    (void)request_app_close((App *)user_data);
}

static void
host_act_start_drag(gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app || !app->win)
        return;
    if (app->mouse_down)
        SDL_CaptureMouse(false);
    if (app->mouse_down && app->view)
        lite_view_mouse_up(app->view, app->press_x, app->press_y);
    app->mouse_down = 0;
    app->drag_moved = 0;
#ifdef _WIN32
    int primary_vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    if (!app->hwnd || !(GetAsyncKeyState(primary_vk) & 0x8000))
        return;
    POINT pt = { 0, 0 };
    GetCursorPos(&pt);
    ReleaseCapture();
    PostMessageW(app->hwnd, WM_NCLBUTTONDOWN, HTCAPTION,
                 (LPARAM)(((DWORD)(WORD)pt.y << 16) | (WORD)pt.x));
#else
    const char *drv = SDL_GetCurrentVideoDriver();
    if (drv && strcmp(drv, "wayland") == 0) {
        if (!app->win_drag_wayland_warned) {
            app->win_drag_wayland_warned = 1;
            g_printerr("[lite] window.host.startDrag() is unsupported on Wayland; "
                       "use --drag-height for compositor hit-test drag\n");
        }
        return;
    }
    float gx = 0.0f, gy = 0.0f;
    SDL_MouseButtonFlags btns = SDL_GetGlobalMouseState(&gx, &gy);
    if (!(btns & SDL_BUTTON_LMASK))
        return;
    int wx = 0, wy = 0;
    if (!SDL_GetWindowPosition(app->win, &wx, &wy))
        return;
    app->win_drag_active = 1;
    app->win_drag_start_gx = gx;
    app->win_drag_start_gy = gy;
    app->win_drag_start_wx = wx;
    app->win_drag_start_wy = wy;
    SDL_CaptureMouse(true);
#endif
}

/* ------------------------------------------------------------------ */
/* Context menu & keyboard/IME event handlers                          */

static void
paste_from_clipboard(App *app)
{
    if (!app || !app->view)
        return;
    char *txt = SDL_GetClipboardText();
    if (txt && *txt)
        lite_view_text(app->view, txt);
    if (txt)
        SDL_free(txt);
}

#ifdef _WIN32
enum {
    CTX_COPY = 1,
    CTX_SELECT_ALL,
    CTX_PASTE,
    CTX_RELOAD,
};

static void
show_context_menu(App *app, int x, int y)
{
    if (!app || !app->hwnd || !app->view)
        return;

    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING, CTX_COPY, L"复制\tCtrl+C");
    AppendMenuW(menu, MF_STRING, CTX_SELECT_ALL, L"全选\tCtrl+A");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, CTX_PASTE, L"粘贴\tCtrl+V");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, CTX_RELOAD, L"重新加载\tCtrl+R");

    POINT pt = { x, y };
    ClientToScreen(app->hwnd, &pt);
    SetForegroundWindow(app->hwnd);
    int cmd = TrackPopupMenu(menu,
                             TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                             pt.x, pt.y, 0, app->hwnd, NULL);
    PostMessageW(app->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case CTX_COPY:
        lite_view_copy(app->view);
        break;
    case CTX_SELECT_ALL:
        lite_view_key(app->view, 0, "a", "KeyA", 65, 2);
        break;
    case CTX_PASTE:
        paste_from_clipboard(app);
        break;
    case CTX_RELOAD:
        lite_view_reload(app->view);
        break;
    default:
        break;
    }
}
#else
static void
show_context_menu(App *app, int x, int y)
{
    if (!app || !app->win || !app->view)
        return;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(app->win, &ww, &wh);
    int mw = NS_CTX_MENU_W;
    int mh = NS_CTX_PAD_Y * 2 + NS_CTX_ITEM_COUNT * NS_CTX_ITEM_H;
    if (ww > 0 && x + mw > ww - 4) x = ww - mw - 4;
    if (wh > 0 && y + mh > wh - 4) y = wh - mh - 4;
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    app->ctx_open = 1;
    app->ctx_x = x;
    app->ctx_y = y;
    app->ctx_w = mw;
    app->ctx_h = mh;
    app->ctx_hover = -1;
    app->need_blit = 1;
}

static int
ctx_hit_item(const App *app, int mx, int my)
{
    if (!app || !app->ctx_open)
        return -1;
    if (mx < app->ctx_x || mx >= app->ctx_x + app->ctx_w ||
        my < app->ctx_y + NS_CTX_PAD_Y ||
        my >= app->ctx_y + NS_CTX_PAD_Y + NS_CTX_ITEM_COUNT * NS_CTX_ITEM_H)
        return -1;
    return (my - (app->ctx_y + NS_CTX_PAD_Y)) / NS_CTX_ITEM_H;
}

static void
ctx_exec_item(App *app, int idx)
{
    if (!app || !app->view)
        return;
    switch (idx) {
    case 0:
        lite_view_copy(app->view);
        break;
    case 1:
        lite_view_key(app->view, 0, "a", "KeyA", 65, 2);
        break;
    case 2:
        paste_from_clipboard(app);
        break;
    case 3:
        lite_view_reload(app->view);
        break;
    default:
        break;
    }
}
#endif

static void
dev_stderr_dump_cb(NsGuiApp *app, const char *text, void *ud)
{
    (void)app;
    (void)ud;
    if (text && *text)
        g_printerr("[dev]\n%s\n", text);
    else
        g_printerr("[dev] (empty)\n");
}

static void
handle_sdl_keydown(App *app, const SDL_KeyboardEvent *kev)
{
    SDL_Scancode sc = kev->scancode;
    SDL_Keymod mod = kev->mod;
    int shift   = (mod & SDL_KMOD_SHIFT) != 0;
    int ctrl    = (mod & SDL_KMOD_CTRL) != 0;
    int alt     = (mod & SDL_KMOD_ALT) != 0;
    int meta    = (mod & SDL_KMOD_GUI) != 0;
    int caps    = (mod & SDL_KMOD_CAPS) != 0;
    int numlock = (mod & SDL_KMOD_NUM) != 0;
    int mods    = (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0) | (meta ? 8 : 0);
    char nbuf[8] = {0}, cbuf[24] = {0};

    app->suppress_text_input = 0;

    /* While an IME composition string is active, SDL_EVENT_TEXT_EDITING / TEXT_INPUT
     * owns the keystrokes. */
    if (app->ime_composing)
        return;

    if (ctrl && !shift && !alt && !meta) {
        if (kev->key == SDLK_C) {
            pending_keys_clear(app);
            lite_view_copy(app->view);
            app->suppress_text_input = 1;
            app->suppressed_shortcut_sc = sc;
            return;
        }
        if (kev->key == SDLK_V) {
            pending_keys_clear(app);
            paste_from_clipboard(app);
            app->suppress_text_input = 1;
            app->suppressed_shortcut_sc = sc;
            return;
        }
        if (kev->key == SDLK_A) {
            pending_keys_clear(app);
            lite_view_key(app->view, 0, "a", "KeyA", 65, 2);
            app->suppress_text_input = 1;
            return;
        }
        if (kev->key == SDLK_R) {
            pending_keys_clear(app);
            lite_view_reload(app->view);
            app->suppress_text_input = 1;
            app->suppressed_shortcut_sc = sc;
            return;
        }
    }
    if (app->dev_enabled) {
        if (sc == SDL_SCANCODE_F5) {
            pending_keys_clear(app);
            lite_view_reload(app->view);
            return;
        }
        if (ctrl && shift && !alt && !meta && kev->key == SDLK_D) {
            pending_keys_clear(app);
            ns_gui_dump(app, "layout", dev_stderr_dump_cb, NULL, NULL);
            ns_gui_dump(app, "performance", dev_stderr_dump_cb, NULL, NULL);
            app->suppress_text_input = 1;
            return;
        }
    }

    int np_digit = numlock && !shift;
    const char *name = sdl_key_name(sc, shift, caps, np_digit, nbuf, sizeof nbuf);
    const char *code = sdl_key_code(sc, cbuf, sizeof cbuf);
    if (!*name)
        return;

    if (sdl_key_is_printable(sc, ctrl || alt || meta, np_digit)) {
        /* Northstar's kind=3 dispatches keydown + keypress + inserts character.
         * Queue printable keys for their paired SDL_TEXTINPUT so we emit one
         * kind=3 with the OS-translated character instead of double-inserting. */
        pending_keys_push(app, code, sdl_key_legacy(sc, np_digit), mods);
        return;
    }

    pending_keys_clear(app);
    if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) {
        lite_view_key(app->view, (ctrl || alt || meta) ? 0 : 3,
                      name, code, 13, mods);
        return;
    }

    lite_view_key(app->view, 0, name, code, sdl_key_legacy(sc, np_digit), mods);
}

static void
handle_sdl_keyup(App *app, const SDL_KeyboardEvent *kev)
{
    if (app->ime_composing)
        return;
    SDL_Scancode sc = kev->scancode;
    if (app->suppressed_shortcut_sc != SDL_SCANCODE_UNKNOWN &&
        sc == app->suppressed_shortcut_sc) {
        app->suppressed_shortcut_sc = SDL_SCANCODE_UNKNOWN;
        return;
    }
    SDL_Keymod mod = kev->mod;
    int shift   = (mod & SDL_KMOD_SHIFT) != 0;
    int ctrl    = (mod & SDL_KMOD_CTRL) != 0;
    int alt     = (mod & SDL_KMOD_ALT) != 0;
    int meta    = (mod & SDL_KMOD_GUI) != 0;
    int caps    = (mod & SDL_KMOD_CAPS) != 0;
    int numlock = (mod & SDL_KMOD_NUM) != 0;
    int mods    = (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0) | (meta ? 8 : 0);
    int np_digit = numlock && !shift;
    char nbuf[8] = {0}, cbuf[24] = {0};

    const char *name = sdl_key_name(sc, shift, caps, np_digit, nbuf, sizeof nbuf);
    const char *code = sdl_key_code(sc, cbuf, sizeof cbuf);
    if (*name)
        lite_view_key(app->view, 1, name, code, sdl_key_legacy(sc, np_digit), mods);
}

static void
handle_sdl_event(App *app, const SDL_Event *ev)
{
    gint wake_ev = g_atomic_int_get(&app->wake_event);
    if (wake_ev >= 0 && ev->type == (Uint32)wake_ev)
        return;

    switch (ev->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        (void)request_app_close(app);
        break;

    case SDL_EVENT_DROP_FILE: {
        const char *path = ev->drop.data;
        if (path && *path) {
            g_mutex_lock(&app->lock);
            int allowed = app->allow_file_drop;
            NsGuiFileDropFn cb = app->drop_cb;
            void *ud = app->drop_ud;
            g_mutex_unlock(&app->lock);
            if (allowed && cb)
                cb(app, path, ud);
        }
        break;
    }

    case SDL_EVENT_WINDOW_EXPOSED:
        app->need_blit = 1;
        break;

    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_RESTORED:
#ifndef _WIN32
        app->ctx_open = 0;
#endif
        app_sync_metrics(app);
        break;

    case SDL_EVENT_WINDOW_FOCUS_LOST:
        app->ime_composing = 0;
        pending_keys_clear(app);
        app->suppress_text_input = 0;
        app->suppressed_shortcut_sc = SDL_SCANCODE_UNKNOWN;
#ifndef _WIN32
        if (app->ctx_open) {
            app->ctx_open = 0;
            app->need_blit = 1;
        }
        if (app->win_drag_active) {
            app->win_drag_active = 0;
            SDL_CaptureMouse(false);
        }
#endif
        if (app->mouse_down || app->sb_drag)
            SDL_CaptureMouse(false);
        if (app->mouse_down && app->view)
            lite_view_mouse_up(app->view, app->press_x, app->press_y);
        app->mouse_down = 0;
        app->drag_moved = 0;
        if (app->sb_drag) {
            app->sb_drag = 0;
            lite_view_scroll_by(app->view, 0);
        }
        break;

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        app->ime_composing = 0;
        pending_keys_clear(app);
        app->suppress_text_input = 0;
#ifndef _WIN32
        if (app->ctx_open) {
            int mx = (int)lroundf(ev->button.x);
            int my = (int)lroundf(ev->button.y);
            int item = ctx_hit_item(app, mx, my);
            app->ctx_open = 0;
            app->ctx_hover = -1;
            app->need_blit = 1;
            if (ev->button.button == SDL_BUTTON_LEFT && item >= 0) {
                ctx_exec_item(app, item);
                break;
            }
            if (mx >= app->ctx_x && mx < app->ctx_x + app->ctx_w &&
                my >= app->ctx_y && my < app->ctx_y + app->ctx_h)
                break;
        }
#endif
        if (ev->button.button == SDL_BUTTON_LEFT) {
            int mx = (int)lroundf(ev->button.x);
            int my = (int)lroundf(ev->button.y);
            if (sb_press(app, mx, my)) {
                SDL_CaptureMouse(true);
                break;
            }
            app->mouse_down = 1;
            app->drag_moved = 0;
            app->press_x = mx;
            app->press_y = my;
            SDL_CaptureMouse(true);
            double sc = app->view ? lite_view_scale(app->view) : 1.0;
            if (!(sc > 0.0)) sc = 1.0;
            int ih = (int)(20.0 * sc);
            SDL_Rect ime_rect = { mx, my, 2, ih };
            SDL_SetTextInputArea(app->win, &ime_rect, 0);
            app->last_ime_x = mx;
            app->last_ime_y = my;
            app->last_ime_h = ih;
            int mods = (SDL_GetModState() & SDL_KMOD_SHIFT) ? 1 : 0;
            int clicks = ev->button.clicks > 0 ? (int)ev->button.clicks : 1;
            lite_view_mouse_down(app->view, mx, my, 0, mods, clicks);
        } else if (ev->button.button == SDL_BUTTON_RIGHT) {
            int mx = (int)lroundf(ev->button.x);
            int my = (int)lroundf(ev->button.y);
            if (app->mouse_down || app->sb_drag) {
                SDL_CaptureMouse(false);
                if (app->mouse_down && app->view)
                    lite_view_mouse_up(app->view, mx, my);
                app->mouse_down = 0;
                app->drag_moved = 0;
                if (app->sb_drag) {
                    app->sb_drag = 0;
                    lite_view_scroll_by(app->view, 0);
                }
            }
            show_context_menu(app, mx, my);
        }
        break;

    case SDL_EVENT_MOUSE_BUTTON_UP:
#ifndef _WIN32
        if (ev->button.button == SDL_BUTTON_LEFT && app->win_drag_active) {
            app->win_drag_active = 0;
            SDL_CaptureMouse(false);
            break;
        }
#endif
        if (ev->button.button == SDL_BUTTON_LEFT && app->sb_drag) {
            app->sb_drag = 0;
            SDL_CaptureMouse(false);
            lite_view_scroll_by(app->view, 0);
            break;
        }
        if (ev->button.button == SDL_BUTTON_LEFT && app->mouse_down) {
            app->mouse_down = 0;
            app->drag_moved = 0;
            SDL_CaptureMouse(false);
            lite_view_mouse_up(app->view, (int)lroundf(ev->button.x), (int)lroundf(ev->button.y));
        }
        break;

    case SDL_EVENT_MOUSE_MOTION: {
        int mx = (int)lroundf(ev->motion.x);
        int my = (int)lroundf(ev->motion.y);
#ifndef _WIN32
        if (app->win_drag_active) {
            float gx = 0.0f, gy = 0.0f;
            SDL_MouseButtonFlags btns = SDL_GetGlobalMouseState(&gx, &gy);
            if (!(btns & SDL_BUTTON_LMASK)) {
                app->win_drag_active = 0;
                SDL_CaptureMouse(false);
            } else if (app->win) {
                int nx = app->win_drag_start_wx + (int)lroundf(gx - app->win_drag_start_gx);
                int ny = app->win_drag_start_wy + (int)lroundf(gy - app->win_drag_start_gy);
                SDL_SetWindowPosition(app->win, nx, ny);
            }
            break;
        }
        if (app->ctx_open) {
            int hov = ctx_hit_item(app, mx, my);
            if (hov != app->ctx_hover) {
                app->ctx_hover = hov;
                app->need_blit = 1;
            }
            break;
        }
#endif
        if (app->sb_drag) {
            sb_drag_to(app, my);
            break;
        }
        if (!app->mouse_down && sb_hit(app, mx, my, NULL)) {
            if (!app->sb_hover) {
                app->sb_hover = 1;
                set_cursor(app, "");
            }
            break;
        }
        app->sb_hover = 0;
        if (app->mouse_down &&
            (abs(mx - app->press_x) > 3 || abs(my - app->press_y) > 3))
            app->drag_moved = 1;
        if (app->drag_moved)
            lite_view_mouse_drag(app->view, mx, my);
        else
            lite_view_mouse_move(app->view, mx, my);
        break;
    }

    case SDL_EVENT_MOUSE_WHEEL: {
        double wx = (double)ev->wheel.x;
        double wy = (double)ev->wheel.y;
        if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
            wx = -wx;
            wy = -wy;
        }
        float fx = 0, fy = 0;
        SDL_GetMouseState(&fx, &fy);
        lite_view_wheel(app->view, (int)lroundf(fx), (int)lroundf(fy), wx, -wy);
        break;
    }

    case SDL_EVENT_KEY_DOWN:
#ifndef _WIN32
        if (app->ctx_open && ev->key.scancode == SDL_SCANCODE_ESCAPE) {
            app->ctx_open = 0;
            app->ctx_hover = -1;
            app->need_blit = 1;
            break;
        }
#endif
        handle_sdl_keydown(app, &ev->key);
        break;

    case SDL_EVENT_KEY_UP:
        handle_sdl_keyup(app, &ev->key);
        break;

    case SDL_EVENT_TEXT_EDITING:
        app->ime_composing = (ev->edit.text && ev->edit.text[0] != '\0') ? 1 : 0;
        pending_keys_clear(app);
        break;

    case SDL_EVENT_TEXT_INPUT:
        app->ime_composing = 0;
        if (app->suppress_text_input) {
            app->suppress_text_input = 0;
            pending_keys_clear(app);
            break;
        }
        if (ev->text.text && ev->text.text[0] != '\0' && g_utf8_validate(ev->text.text, -1, NULL)) {
            char pk_code[24] = {0};
            int pk_legacy = 0, pk_mods = 0;
            if (g_utf8_strlen(ev->text.text, -1) == 1 &&
                pending_keys_pop(app, pk_code, sizeof pk_code, &pk_legacy, &pk_mods)) {
                lite_view_key(app->view, 3, ev->text.text,
                              pk_code, pk_legacy, pk_mods);
            } else {
                pending_keys_clear(app);
                lite_view_text(app->view, ev->text.text);
            }
        } else {
            pending_keys_clear(app);
        }
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* SDK host binding & public C API                                     */

static int
host_act_bound_call(const char *cmd, NsGuiRequest *req, gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app || !cmd || !*cmd)
        return 0;
    BoundEntry *entry = NULL;
    g_mutex_lock(&app->lock);
    if (app->bindings) {
        BoundEntry *found = (BoundEntry *)g_hash_table_lookup(app->bindings, cmd);
        if (found)
            entry = bound_entry_ref(found);
    }
    g_mutex_unlock(&app->lock);
    if (!entry || !entry->handler) {
        bound_entry_unref(entry);
        return 0;
    }
    entry->handler(app, req, entry->user_data);
    bound_entry_unref(entry);
    return 1;
}

static char *
host_act_custom_call(const char *cmd, const char *payload_json,
                     int *out_handled, char **out_error, gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app || !app->custom_host_call)
        return NULL;
    return app->custom_host_call(app, cmd, payload_json, out_handled,
                                 out_error, app->custom_user_data);
}

void
ns_gui_config_init(NsGuiConfig *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof *cfg);
    cfg->struct_size = (uint32_t)sizeof(NsGuiConfig);
    cfg->title = "Northstar GUI";
    cfg->width = NS_GUI_DEFAULT_W;
    cfg->height = NS_GUI_DEFAULT_H;
    cfg->drag_right_inset = 260;
    cfg->enable_js = 1;
    cfg->shot_ms = 4000;
}

void
ns_gui_capabilities_init(NsGuiCapabilities *caps)
{
    if (!caps)
        return;
    memset(caps, 0, sizeof *caps);
    caps->allow_external = 1;
    caps->allow_launch = 0;
    caps->allow_fetch = 1;
    caps->allow_file_drop = 1;
    caps->allowed_fetch_hosts = NULL;
}

NsGuiApp *
ns_gui_app_create(const NsGuiConfig *user_cfg)
{
    NsGuiConfig def;
    ns_gui_config_init(&def);
    if (user_cfg) {
        size_t copy_sz = user_cfg->struct_size ? (size_t)user_cfg->struct_size : sizeof(NsGuiConfig);
        if (copy_sz > sizeof(NsGuiConfig))
            copy_sz = sizeof(NsGuiConfig);
        memcpy(&def, user_cfg, copy_sz);
        def.struct_size = (uint32_t)sizeof(NsGuiConfig);
    }
    const NsGuiConfig *cfg = &def;

    App *app = g_new0(App, 1);
    g_mutex_init(&app->lock);
    app->bindings = g_hash_table_new_full(g_str_hash, g_str_equal,
                                          g_free, bound_entry_unref);
    g_atomic_int_set(&app->wake_event, -1);
    app->cfg_title = g_strdup((cfg->title && *cfg->title) ? cfg->title : "Northstar GUI");
    app->cfg_url = (cfg->url && *cfg->url) ? g_strdup(cfg->url) : NULL;
    app->cfg_html = (cfg->html && *cfg->html) ? g_strdup(cfg->html) : NULL;
    app->cfg_user_agent = g_strdup((cfg->user_agent && *cfg->user_agent) ? cfg->user_agent : NS_GUI_UA);
    app->cfg_shot_path = (cfg->shot_path && *cfg->shot_path) ? g_strdup(cfg->shot_path) : NULL;
    app->cfg_cursor_path = (cfg->cursor_path && *cfg->cursor_path) ? g_strdup(cfg->cursor_path) : NULL;
    app->cfg_width = cfg->width > 1 ? cfg->width : NS_GUI_DEFAULT_W;
    app->cfg_height = cfg->height > 1 ? cfg->height : NS_GUI_DEFAULT_H;
    app->cfg_scale = cfg->scale;
    app->cfg_frameless = cfg->frameless ? 1 : 0;
    app->cfg_no_round = cfg->no_round ? 1 : 0;
    app->cfg_drag_height = cfg->drag_height;
    app->cfg_drag_right_inset = cfg->drag_right_inset;
    app->cfg_enable_js = cfg->enable_js ? 1 : 0;
    app->cfg_allow_launch = cfg->allow_launch ? 1 : 0;
    app->cfg_shot_ms = cfg->shot_ms;
    app->cfg_selftest = (cfg->selftest >= 0 && cfg->selftest <= 2) ? cfg->selftest : 0;
    app->custom_host_call = cfg->on_host_call;
    app->custom_user_data = cfg->user_data;
    ns_gui_capabilities_init(&app->caps);
    app->caps.allow_launch = app->cfg_allow_launch;
    app->allow_file_drop = 1;
    return app;
}

void
ns_gui_app_set_capabilities(NsGuiApp *app, const NsGuiCapabilities *caps)
{
    if (!app || !caps)
        return;
    LiteHost *h = NULL;
    NsGuiCapabilities copy = *caps;
    char *hosts_copy = (caps->allowed_fetch_hosts && *caps->allowed_fetch_hosts)
                           ? g_strdup(caps->allowed_fetch_hosts)
                           : NULL;
    char *orig_copy = (caps->allowed_origins && *caps->allowed_origins)
                          ? g_strdup(caps->allowed_origins)
                          : NULL;
    char *hosts_for_host = hosts_copy ? g_strdup(hosts_copy) : NULL;
    char *orig_for_host = orig_copy ? g_strdup(orig_copy) : NULL;
    copy.allowed_fetch_hosts = hosts_for_host;
    copy.allowed_origins = orig_for_host;
    g_mutex_lock(&app->lock);
    app->has_caps = 1;
    app->caps = copy;
    g_free(app->caps_fetch_hosts);
    app->caps_fetch_hosts = hosts_copy;
    g_free(app->caps_allowed_origins);
    app->caps_allowed_origins = orig_copy;
    app->caps.allowed_fetch_hosts = app->caps_fetch_hosts;
    app->caps.allowed_origins = app->caps_allowed_origins;
    app->allow_file_drop = copy.allow_file_drop ? 1 : 0;
    app->cfg_allow_launch = copy.allow_launch ? 1 : 0;
    if (app->host)
        h = lite_host_ref(app->host);
    g_mutex_unlock(&app->lock);
    if (h) {
        lite_host_set_capabilities(h, &copy);
        lite_host_unref(h);
    }
    g_free(hosts_for_host);
    g_free(orig_for_host);
}

void
ns_gui_app_add_init_script(NsGuiApp *app, const char *js)
{
    if (!app || !js || !*js)
        return;
    g_mutex_lock(&app->lock);
    if (!app->init_scripts)
        app->init_scripts = g_string_new(NULL);
    else if (app->init_scripts->len > 0)
        g_string_append_c(app->init_scripts, '\n');
    g_string_append(app->init_scripts, js);
    char *full = g_strdup(app->init_scripts->str);
    LiteView *v = app->view;
    g_mutex_unlock(&app->lock);
    if (v)
        lite_view_set_init_script(v, full);
    g_free(full);
}

#if defined(NS_OFFLINE)
static int
asset_bridge_cb(const char *url, const char *method,
                int *out_status, const char **out_content_type,
                const void **out_body, size_t *out_body_len,
                NsOfflineFreeFn *out_free_fn, void **out_free_ctx,
                void *user_data)
{
    App *app = (App *)user_data;
    if (!app)
        return 0;
    g_mutex_lock(&app->lock);
    AssetEntry *e = asset_entry_ref(app->asset_entry);
    g_mutex_unlock(&app->lock);
    if (!e || !e->cb) {
        asset_entry_unref(e);
        return 0;
    }
    int rc = e->cb(url, method, out_status, out_content_type,
                   out_body, out_body_len, out_free_fn, out_free_ctx,
                   e->user_data);
    asset_entry_unref(e);
    return rc;
}
#endif

void
ns_gui_app_set_asset_handler(NsGuiApp            *app,
                              NsGuiAssetHandlerFn  cb,
                              void                 *user_data,
                              NsGuiDestroyFn       destroy_user_data)
{
    if (!app) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    AssetEntry *ne = NULL;
    if (cb) {
        ne = g_new0(AssetEntry, 1);
        ne->refcount = 1;
        ne->cb = cb;
        ne->user_data = user_data;
        ne->destroy_fn = destroy_user_data;
    } else if (destroy_user_data) {
        destroy_user_data(user_data);
    }
    g_mutex_lock(&app->lock);
    AssetEntry *old = app->asset_entry;
    app->asset_entry = ne;
    g_mutex_unlock(&app->lock);
#if defined(NS_OFFLINE)
    ns_offline_set_asset_handler(ne ? asset_bridge_cb : NULL, ne ? app : NULL);
#endif
    asset_entry_unref(old);
}

static int
host_act_http_fetch(const NsGuiHttpRequest *req, NsGuiRequest *handle,
                    gpointer user_data)
{
    App *app = (App *)user_data;
    if (!app)
        return 0;
    g_mutex_lock(&app->lock);
    HttpEntry *e = http_entry_ref(app->http_entry);
    g_mutex_unlock(&app->lock);
    if (!e || !e->cb) {
        http_entry_unref(e);
        return 0;
    }
    int handled = e->cb(app, req, handle, e->user_data) ? 1 : 0;
    http_entry_unref(e);
    return handled;
}

void
ns_gui_app_set_http_handler(NsGuiApp           *app,
                             NsGuiHttpHandlerFn  cb,
                             void                *user_data,
                             NsGuiDestroyFn      destroy_user_data)
{
    if (!app) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    HttpEntry *ne = NULL;
    if (cb) {
        ne = g_new0(HttpEntry, 1);
        ne->refcount = 1;
        ne->cb = cb;
        ne->user_data = user_data;
        ne->destroy_fn = destroy_user_data;
    } else if (destroy_user_data) {
        destroy_user_data(user_data);
    }
    g_mutex_lock(&app->lock);
    HttpEntry *old = app->http_entry;
    app->http_entry = ne;
    g_mutex_unlock(&app->lock);
    http_entry_unref(old);
}

int
ns_gui_app_map_folder(NsGuiApp *app, const char *host, const char *utf8_dir)
{
    if (!app || !host || !*host || !utf8_dir || !*utf8_dir)
        return -1;
#if defined(NS_OFFLINE)
    return ns_offline_map_folder(host, utf8_dir);
#else
    return -1;
#endif
}

void
ns_gui_app_on_close_requested(NsGuiApp              *app,
                               NsGuiCloseRequestedFn  cb,
                               void                   *user_data,
                               NsGuiDestroyFn         destroy_user_data)
{
    if (!app) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    g_mutex_lock(&app->lock);
    NsGuiDestroyFn old_d = app->close_destroy;
    void *old_u = app->close_ud;
    app->close_cb = cb;
    app->close_ud = cb ? user_data : NULL;
    app->close_destroy = cb ? destroy_user_data : NULL;
    g_mutex_unlock(&app->lock);
    if (!cb && destroy_user_data)
        destroy_user_data(user_data);
    if (old_d)
        old_d(old_u);
}

void
ns_gui_app_on_file_drop(NsGuiApp        *app,
                         NsGuiFileDropFn  cb,
                         void             *user_data,
                         NsGuiDestroyFn   destroy_user_data)
{
    if (!app) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    g_mutex_lock(&app->lock);
    NsGuiDestroyFn old_d = app->drop_destroy;
    void *old_u = app->drop_ud;
    app->drop_cb = cb;
    app->drop_ud = cb ? user_data : NULL;
    app->drop_destroy = cb ? destroy_user_data : NULL;
    g_mutex_unlock(&app->lock);
    if (!cb && destroy_user_data)
        destroy_user_data(user_data);
    if (old_d)
        old_d(old_u);
}

void
ns_gui_app_bind_ex(NsGuiApp          *app,
                    const char         *cmd,
                    NsGuiCmdHandlerFn  handler,
                    void               *user_data,
                    NsGuiDestroyFn     destroy_user_data)
{
    if (!app || !cmd || !*cmd) {
        if (destroy_user_data)
            destroy_user_data(user_data);
        return;
    }
    if (!handler) {
        if (destroy_user_data)
            destroy_user_data(user_data);
        ns_gui_app_unbind(app, cmd);
        return;
    }
    BoundEntry *e = g_new0(BoundEntry, 1);
    e->refcount = 1;
    e->handler = handler;
    e->user_data = user_data;
    e->destroy_fn = destroy_user_data;

    g_mutex_lock(&app->lock);
    if (app->bindings)
        g_hash_table_replace(app->bindings, g_strdup(cmd), e);
    else
        bound_entry_unref(e);
    g_mutex_unlock(&app->lock);
}

void
ns_gui_app_bind(NsGuiApp          *app,
                 const char         *cmd,
                 NsGuiCmdHandlerFn  handler,
                 void               *user_data)
{
    ns_gui_app_bind_ex(app, cmd, handler, user_data, NULL);
}

void
ns_gui_app_unbind(NsGuiApp *app, const char *cmd)
{
    if (!app || !cmd || !*cmd)
        return;
    g_mutex_lock(&app->lock);
    if (app->bindings)
        g_hash_table_remove(app->bindings, cmd);
    g_mutex_unlock(&app->lock);
}

void
ns_gui_app_on_console(NsGuiApp       *app,
                       NsGuiConsoleFn  cb,
                       void            *user_data,
                       NsGuiDestroyFn  destroy_user_data)
{
    if (!app) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    g_mutex_lock(&app->lock);
    NsGuiDestroyFn old_d = app->console_destroy;
    void *old_u = app->console_ud;
    app->console_cb = cb;
    app->console_ud = cb ? user_data : NULL;
    app->console_destroy = cb ? destroy_user_data : NULL;
    g_mutex_unlock(&app->lock);
    if (!cb && destroy_user_data)
        destroy_user_data(user_data);
    if (old_d)
        old_d(old_u);
}

static gint64
watch_compute_sig(const char *path)
{
    if (!path || !*path)
        return 0;
    GStatBuf st;
    gint64 sig = 0;
    if (g_stat(path, &st) == 0) {
        sig ^= (gint64)st.st_mtime * 1315423911LL;
        sig ^= (gint64)st.st_size * 2654435761LL;
    }
    char *dir = g_path_get_dirname(path);
    if (dir) {
        GDir *gd = g_dir_open(dir, 0, NULL);
        if (gd) {
            const char *name;
            int count = 0;
            while ((name = g_dir_read_name(gd)) != NULL && count < 64) {
                if (g_str_has_suffix(name, ".html") || g_str_has_suffix(name, ".htm") ||
                    g_str_has_suffix(name, ".css") || g_str_has_suffix(name, ".js")) {
                    char *fp = g_build_filename(dir, name, NULL);
                    if (g_stat(fp, &st) == 0) {
                        sig ^= ((gint64)st.st_mtime << 7) ^ (gint64)st.st_size ^ (gint64)g_str_hash(name);
                    }
                    g_free(fp);
                    count++;
                }
            }
            g_dir_close(gd);
        }
        g_free(dir);
    }
    return sig;
}

static char *
watch_url_to_local_path(const char *url)
{
    if (!url || !*url)
        return NULL;
    if (g_str_has_prefix(url, "file://"))
        return g_filename_from_uri(url, NULL, NULL);
    if (g_file_test(url, G_FILE_TEST_IS_REGULAR))
        return g_strdup(url);
    return NULL;
}

typedef struct {
    App            *app;
    NsGuiTextCb    cb;
    void           *user_data;
    NsGuiDestroyFn destroy_fn;
} TextCallCtx;

static void
text_call_destroy(gpointer ptr)
{
    TextCallCtx *c = (TextCallCtx *)ptr;
    if (!c) return;
    if (c->destroy_fn)
        c->destroy_fn(c->user_data);
    g_free(c);
}

static void
text_call_fire(const char *text, gpointer ptr)
{
    TextCallCtx *c = (TextCallCtx *)ptr;
    if (c && c->cb)
        c->cb(c->app, text, c->user_data);
}

void
ns_gui_eval_result(NsGuiApp *app, const char *js,
                    NsGuiTextCb cb, void *user_data,
                    NsGuiDestroyFn destroy_user_data)
{
    if (!app || !app->view || !js || !*js || !cb) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    TextCallCtx *c = g_new0(TextCallCtx, 1);
    c->app = app;
    c->cb = cb;
    c->user_data = user_data;
    c->destroy_fn = destroy_user_data;
    lite_view_eval_result(app->view, js, text_call_fire, c, text_call_destroy);
}

void
ns_gui_dump(NsGuiApp *app, const char *kind,
             NsGuiTextCb cb, void *user_data,
             NsGuiDestroyFn destroy_user_data)
{
    if (!app || !app->view || !kind || !*kind || !cb) {
        if (destroy_user_data) destroy_user_data(user_data);
        return;
    }
    TextCallCtx *c = g_new0(TextCallCtx, 1);
    c->app = app;
    c->cb = cb;
    c->user_data = user_data;
    c->destroy_fn = destroy_user_data;
    lite_view_dump(app->view, kind, text_call_fire, c, text_call_destroy);
}

void
ns_gui_app_enable_dev(NsGuiApp *app, int enabled)
{
    if (!app)
        return;
    app->dev_enabled = enabled ? 1 : 0;
}

void ns_gui_set_cli_dev_opts(NsGuiApp *app, const char *dump_kind,
                              const char *eval_js, int repl);
void
ns_gui_set_cli_dev_opts(NsGuiApp *app, const char *dump_kind,
                         const char *eval_js, int repl)
{
    if (!app) return;
    g_free(app->cli_dump_kind);
    g_free(app->cli_eval_js);
    if (app->repl_queue) {
        g_queue_free_full(app->repl_queue, g_free);
        app->repl_queue = NULL;
    }
    app->cli_dump_kind = (dump_kind && *dump_kind) ? g_strdup(dump_kind) : NULL;
    app->cli_eval_js = (eval_js && *eval_js) ? g_strdup(eval_js) : NULL;
    app->cli_repl = repl ? 1 : 0;
}

static void
cli_stdout_text_cb(NsGuiApp *app, const char *text, void *ud)
{
    int exit_after = (ud != NULL);
    if (text && *text)
        g_print("%s\n", text);
    fflush(stdout);
    if (exit_after && app) {
        app->cli_action_done = 1;
        wake_event_cb(app);
    }
}

static void
repl_text_cb(NsGuiApp *app, const char *text, void *ud)
{
    (void)ud;
    if (text && *text)
        g_print("%s\n", text);
    fflush(stdout);
    if (app) {
        app->repl_inflight = 0;
        wake_event_cb(app);
    }
}

static void
repl_dispatch_line(NsGuiApp *app, void *ud)
{
    char *line = (char *)ud;
    if (!app || !line)
        return;
    g_strstrip(line);
    if (!*line)
        return;
    if (!app->repl_queue)
        app->repl_queue = g_queue_new();
    g_queue_push_tail(app->repl_queue, g_strdup(line));
}

static void
app_pump_repl(App *app)
{
    if (!app || !app->repl_queue || g_queue_is_empty(app->repl_queue))
        return;
    while (!g_queue_is_empty(app->repl_queue) && !app->repl_inflight) {
        const char *head = (const char *)g_queue_peek_head(app->repl_queue);
        int is_help = (head && strcmp(head, ".help") == 0);
        if (!is_help && !app->frame.have)
            return;
        char *line = (char *)g_queue_pop_head(app->repl_queue);
        if (strcmp(line, ".quit") == 0 || strcmp(line, ".exit") == 0) {
            g_atomic_int_set(&app->running, 0);
            wake_event_cb(app);
            g_free(line);
            return;
        } else if (strcmp(line, ".reload") == 0) {
            ns_gui_reload(app);
        } else if (strcmp(line, ".dom") == 0) {
            app->repl_inflight = 1;
            ns_gui_dump(app, "dom", repl_text_cb, NULL, NULL);
        } else if (strcmp(line, ".layout") == 0) {
            app->repl_inflight = 1;
            ns_gui_dump(app, "layout", repl_text_cb, NULL, NULL);
        } else if (strcmp(line, ".text") == 0) {
            app->repl_inflight = 1;
            ns_gui_dump(app, "text", repl_text_cb, NULL, NULL);
        } else if (strcmp(line, ".perf") == 0) {
            app->repl_inflight = 1;
            ns_gui_dump(app, "performance", repl_text_cb, NULL, NULL);
        } else if (strcmp(line, ".net") == 0) {
            app->repl_inflight = 1;
            ns_gui_dump(app, "network", repl_text_cb, NULL, NULL);
        } else if (strcmp(line, ".help") == 0) {
            g_print("Commands: .dom .layout .text .perf .net .reload .quit | <js expression>\n");
            fflush(stdout);
        } else {
            app->repl_inflight = 1;
            ns_gui_eval_result(app, line, repl_text_cb, NULL, NULL);
        }
        g_free(line);
    }
}

typedef struct {
    gint      refcount;
    gint      active;
    LiteHost *host;
    App      *app;
} ReplCtx;

static ReplCtx *
repl_ctx_new(LiteHost *host, App *app)
{
    ReplCtx *ctx = g_new0(ReplCtx, 1);
    ctx->refcount = 2; /* main loop + stdin reader thread */
    ctx->active = 1;
    ctx->host = lite_host_ref(host);
    ctx->app = app;
    return ctx;
}

static void
repl_ctx_unref(ReplCtx *ctx)
{
    if (!ctx)
        return;
    if (!g_atomic_int_dec_and_test(&ctx->refcount))
        return;
    lite_host_unref(ctx->host);
    g_free(ctx);
}

static gpointer
repl_stdin_thread(gpointer ud)
{
    ReplCtx *ctx = (ReplCtx *)ud;
    char buf[4096];
    g_print("[dev-repl] ready (.help for commands)\n");
    fflush(stdout);
    while (g_atomic_int_get(&ctx->active) && fgets(buf, (int)sizeof buf, stdin)) {
        if (!g_atomic_int_get(&ctx->active))
            break;
        char *copy = g_strdup(buf);
        if (!lite_host_post_dispatch(ctx->host, ctx->app,
                                     repl_dispatch_line, copy, g_free))
            break;
    }
    repl_ctx_unref(ctx);
    return NULL;
}

void
ns_gui_app_enable_watch(NsGuiApp *app, int enabled)
{
    if (!app)
        return;
    g_mutex_lock(&app->lock);
    app->watch_enabled = enabled ? 1 : 0;
    app->watch_last_check_us = 0;
    g_free(app->watch_path);
    app->watch_path = NULL;
    app->watch_last_sig = 0;
    g_mutex_unlock(&app->lock);
}

static void
app_poll_watch(App *app)
{
    if (!app || !app->view || !app->watch_enabled)
        return;
    gint64 now = g_get_monotonic_time();
    if (app->watch_last_check_us > 0 && (now - app->watch_last_check_us) < 500000)
        return;
    app->watch_last_check_us = now;

    const char *cur_url = lite_view_url(app->view);
    char *local = watch_url_to_local_path(cur_url);
    if (!local)
        return;
    if (!app->watch_path || strcmp(app->watch_path, local) != 0) {
        g_free(app->watch_path);
        app->watch_path = local;
        app->watch_last_sig = watch_compute_sig(app->watch_path);
        return;
    }
    g_free(local);
    gint64 sig = watch_compute_sig(app->watch_path);
    if (sig != 0 && app->watch_last_sig != 0 && sig != app->watch_last_sig) {
        app->watch_last_sig = sig;
        lite_view_reload(app->view);
    } else if (app->watch_last_sig == 0) {
        app->watch_last_sig = sig;
    }
}

void
ns_gui_app_destroy(NsGuiApp *app)
{
    if (!app)
        return;
    GHashTable *table = NULL;
    NsGuiDestroyFn close_d = NULL, drop_d = NULL, con_d = NULL;
    void *close_u = NULL, *drop_u = NULL, *con_u = NULL;
    AssetEntry *ae = NULL;
    HttpEntry *he = NULL;
    g_mutex_lock(&app->lock);
    table = app->bindings;
    app->bindings = NULL;
    close_d = app->close_destroy; close_u = app->close_ud;
    app->close_cb = NULL; app->close_ud = NULL; app->close_destroy = NULL;
    drop_d = app->drop_destroy; drop_u = app->drop_ud;
    app->drop_cb = NULL; app->drop_ud = NULL; app->drop_destroy = NULL;
    con_d = app->console_destroy; con_u = app->console_ud;
    app->console_cb = NULL; app->console_ud = NULL; app->console_destroy = NULL;
    ae = app->asset_entry;
    app->asset_entry = NULL;
    he = app->http_entry;
    app->http_entry = NULL;
    g_mutex_unlock(&app->lock);
    if (table)
        g_hash_table_destroy(table);
    if (close_d) close_d(close_u);
    if (drop_d) drop_d(drop_u);
    if (con_d) con_d(con_u);
    asset_entry_unref(ae);
    http_entry_unref(he);
    if (app->init_scripts)
        g_string_free(app->init_scripts, TRUE);
    g_free(app->caps_fetch_hosts);
    g_free(app->caps_allowed_origins);
    g_free(app->watch_path);
    g_free(app->cli_dump_kind);
    g_free(app->cli_eval_js);
    if (app->repl_queue) {
        g_queue_free_full(app->repl_queue, g_free);
        app->repl_queue = NULL;
    }
    g_mutex_clear(&app->lock);
    g_free(app->cfg_title);
    g_free(app->cfg_url);
    g_free(app->cfg_html);
    g_free(app->cfg_user_agent);
    g_free(app->cfg_shot_path);
    g_free(app->cfg_cursor_path);
    g_free(app->icon_rgba);
    g_free(app);
}

int
ns_gui_dispatch(NsGuiApp *app, NsGuiDispatchFn fn,
                 void *user_data, NsGuiDestroyFn destroy_user_data)
{
    if (!app || !fn) {
        if (destroy_user_data) destroy_user_data(user_data);
        return 0;
    }
    LiteHost *h = NULL;
    g_mutex_lock(&app->lock);
    if (app->host)
        h = lite_host_ref(app->host);
    g_mutex_unlock(&app->lock);
    if (!h) {
        if (destroy_user_data) destroy_user_data(user_data);
        return 0;
    }
    int ok = lite_host_post_dispatch(h, app, fn, user_data, destroy_user_data);
    lite_host_unref(h);
    return ok;
}

NsGuiChannel *
ns_gui_channel_create(NsGuiApp *app)
{
    if (!app)
        return NULL;
    LiteHost *h = NULL;
    int gen = 0;
    g_mutex_lock(&app->lock);
    if (app->host)
        h = lite_host_ref(app->host);
    gen = app->view ? lite_view_generation(app->view) : 0;
    g_mutex_unlock(&app->lock);
    if (!h)
        return NULL;
    NsGuiChannel *ch = lite_host_create_channel(h, gen);
    lite_host_unref(h);
    return ch;
}

void
ns_gui_emit(NsGuiApp *app, const char *event_name, const char *data_json)
{
    if (!app || !event_name || !*event_name)
        return;
    LiteHost *h = NULL;
    g_mutex_lock(&app->lock);
    if (app->host)
        h = lite_host_ref(app->host);
    g_mutex_unlock(&app->lock);
    if (h) {
        lite_host_emit(h, event_name, data_json);
        lite_host_unref(h);
    }
}

void
ns_gui_post_eval(NsGuiApp *app, const char *js)
{
    if (!app || !js || !*js)
        return;
    LiteHost *h = NULL;
    g_mutex_lock(&app->lock);
    if (app->host)
        h = lite_host_ref(app->host);
    g_mutex_unlock(&app->lock);
    if (h) {
        lite_host_post_eval(h, js);
        lite_host_unref(h);
    }
}

void
ns_gui_eval(NsGuiApp *app, const char *js)
{
    if (app && app->view && js && *js)
        lite_view_eval(app->view, js);
}

void
ns_gui_minimize(NsGuiApp *app)
{
    host_act_minimize(app);
}

void
ns_gui_maximize(NsGuiApp *app)
{
    if (app && app->win)
        SDL_MaximizeWindow(app->win);
}

void
ns_gui_restore(NsGuiApp *app)
{
    if (app && app->win)
        SDL_RestoreWindow(app->win);
}

void
ns_gui_close(NsGuiApp *app)
{
    host_act_close(app);
}

void
ns_gui_show(NsGuiApp *app)
{
    if (app && app->win) {
        app->win_shown = 1;
        SDL_ShowWindow(app->win);
    }
}

void
ns_gui_hide(NsGuiApp *app)
{
    if (app && app->win)
        SDL_HideWindow(app->win);
}

void
ns_gui_focus(NsGuiApp *app)
{
    if (app && app->win)
        SDL_RaiseWindow(app->win);
}

void
ns_gui_center(NsGuiApp *app)
{
    if (!app || !app->win)
        return;
    SDL_SetWindowPosition(app->win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

void
ns_gui_set_title(NsGuiApp *app, const char *utf8_title)
{
    if (!app || !utf8_title)
        return;
    g_free(app->title);
    app->title = g_strdup(utf8_title);
    if (app->win)
        SDL_SetWindowTitle(app->win, utf8_title);
}

void
ns_gui_set_size(NsGuiApp *app, int width, int height)
{
    if (!app || !app->win || width < 1 || height < 1)
        return;
    SDL_SetWindowSize(app->win, width, height);
    app_sync_metrics(app);
}

void
ns_gui_get_size(NsGuiApp *app, int *out_width, int *out_height)
{
    int w = 0, h = 0;
    if (app && app->win)
        SDL_GetWindowSize(app->win, &w, &h);
    if (out_width) *out_width = w;
    if (out_height) *out_height = h;
}

void
ns_gui_set_min_size(NsGuiApp *app, int min_w, int min_h)
{
    if (app && app->win)
        SDL_SetWindowMinimumSize(app->win, min_w > 0 ? min_w : 0, min_h > 0 ? min_h : 0);
}

void
ns_gui_set_max_size(NsGuiApp *app, int max_w, int max_h)
{
    if (app && app->win)
        SDL_SetWindowMaximumSize(app->win, max_w > 0 ? max_w : 0, max_h > 0 ? max_h : 0);
}

void
ns_gui_set_position(NsGuiApp *app, int x, int y)
{
    if (app && app->win)
        SDL_SetWindowPosition(app->win, x, y);
}

void
ns_gui_get_position(NsGuiApp *app, int *out_x, int *out_y)
{
    int x = 0, y = 0;
    if (app && app->win)
        SDL_GetWindowPosition(app->win, &x, &y);
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
}

void
ns_gui_set_fullscreen(NsGuiApp *app, int fullscreen)
{
    if (app && app->win) {
        SDL_SetWindowFullscreen(app->win, fullscreen ? true : false);
        app_sync_metrics(app);
    }
}

void
ns_gui_set_topmost(NsGuiApp *app, int topmost)
{
    if (app && app->win)
        SDL_SetWindowAlwaysOnTop(app->win, topmost ? true : false);
}

void
ns_gui_set_resizable(NsGuiApp *app, int resizable)
{
    if (app && app->win)
        SDL_SetWindowResizable(app->win, resizable ? true : false);
}

int
ns_gui_set_icon_rgba(NsGuiApp *app, const unsigned char *rgba, int width, int height)
{
    if (!app || !rgba || width <= 0 || height <= 0 || width > 512 || height > 512)
        return 0;
    size_t sz = (size_t)width * (size_t)height * 4u;
    unsigned char *copy = (unsigned char *)g_try_malloc(sz);
    if (!copy)
        return 0;
    memcpy(copy, rgba, sz);
    g_free(app->icon_rgba);
    app->icon_rgba = copy;
    app->icon_w = width;
    app->icon_h = height;
    if (app->win)
        return apply_rgba_icon_to_window(app->win, app->icon_rgba, app->icon_w, app->icon_h);
    return 1;
}

double
ns_gui_get_scale(NsGuiApp *app)
{
    if (!app) return 1.0;
    if (app->view) return lite_view_scale(app->view);
    return app->forced_scale > 0.0 ? app->forced_scale : window_scale(app);
}

void
ns_gui_navigate(NsGuiApp *app, const char *url)
{
    if (!app || !app->view || !url || !*url)
        return;
    lite_view_load(app->view, url);
}

void
ns_gui_set_html(NsGuiApp *app, const char *utf8_html)
{
    if (!app || !app->view || !utf8_html)
        return;
#if defined(NS_OFFLINE)
    char *mem_url = g_strdup_printf("http://northstar.local/page-%d.html", ++app->mem_html_seq);
    ns_offline_set_mem_html(mem_url, utf8_html, strlen(utf8_html));
    lite_view_load(app->view, mem_url);
    g_free(mem_url);
#else
    gchar *b64 = g_base64_encode((const guchar *)utf8_html, strlen(utf8_html));
    char *uri = g_strconcat("data:text/html;charset=utf-8;base64,", b64, NULL);
    g_free(b64);
    lite_view_load(app->view, uri);
    g_free(uri);
#endif
}

void
ns_gui_reload(NsGuiApp *app)
{
    if (app && app->view)
        lite_view_reload(app->view);
}

void
ns_gui_set_zoom(NsGuiApp *app, double scale)
{
    if (!app)
        return;
    if (scale >= 0.5 && scale <= 4.0) {
        app->forced_scale = scale;
        app_sync_metrics(app);
    }
}

char *
ns_gui_clipboard_get_text(NsGuiApp *app)
{
    (void)app;
    char *t = SDL_GetClipboardText();
    if (!t)
        return NULL;
    char *copy = g_strdup(t);
    SDL_free(t);
    return copy;
}

int
ns_gui_clipboard_set_text(NsGuiApp *app, const char *utf8_text)
{
    (void)app;
    return SDL_SetClipboardText(utf8_text ? utf8_text : "") ? 1 : 0;
}

typedef struct {
    App                  *app;
    LiteHost             *host;
    SDL_DialogFileFilter *filters;
    int                   n_filters;
    char                **filter_strs;
    int                   n_filter_strs;
    NsGuiDialogCb        cb;
    void                 *user_data;
    NsGuiDestroyFn       destroy_fn;
} DialogReqCtx;

typedef struct {
    char          **paths;
    int             count;
    NsGuiDialogCb  cb;
    void           *user_data;
    NsGuiDestroyFn destroy_fn;
} DialogDoneCtx;

static void
dialog_done_free(void *ptr)
{
    DialogDoneCtx *d = (DialogDoneCtx *)ptr;
    if (!d) return;
    if (d->destroy_fn)
        d->destroy_fn(d->user_data);
    for (int i = 0; i < d->count; i++)
        g_free(d->paths[i]);
    g_free(d->paths);
    g_free(d);
}

static void
dialog_done_ui(NsGuiApp *app, void *ptr)
{
    DialogDoneCtx *d = (DialogDoneCtx *)ptr;
    if (d && d->cb)
        d->cb(app, (const char *const *)d->paths, d->count, d->user_data);
}

static void SDLCALL
sdl_dialog_cb(void *userdata, const char *const *filelist, int filter)
{
    (void)filter;
    DialogReqCtx *ctx = (DialogReqCtx *)userdata;
    if (!ctx) return;

    DialogDoneCtx *done = g_new0(DialogDoneCtx, 1);
    done->cb = ctx->cb;
    done->user_data = ctx->user_data;
    done->destroy_fn = ctx->destroy_fn;
    if (filelist) {
        int n = 0;
        while (filelist[n]) n++;
        if (n > 0) {
            done->paths = g_new0(char *, n);
            for (int i = 0; i < n; i++)
                done->paths[i] = g_strdup(filelist[i]);
            done->count = n;
        }
    }

    LiteHost *h = ctx->host;
    App *app = ctx->app;
    for (int i = 0; i < ctx->n_filter_strs; i++)
        g_free(ctx->filter_strs[i]);
    g_free(ctx->filter_strs);
    g_free(ctx->filters);
    g_free(ctx);

    (void)lite_host_post_dispatch(h, app, dialog_done_ui, done, dialog_done_free);
    lite_host_unref(h);
}

static DialogReqCtx *
dialog_ctx_new(App *app, const NsGuiFileFilter *filters, int n_filters,
               NsGuiDialogCb cb, void *user_data, NsGuiDestroyFn destroy_fn)
{
    if (!app || !cb) {
        if (destroy_fn) destroy_fn(user_data);
        return NULL;
    }
    LiteHost *h = NULL;
    g_mutex_lock(&app->lock);
    if (app->host)
        h = lite_host_ref(app->host);
    g_mutex_unlock(&app->lock);
    if (!h) {
        if (destroy_fn) destroy_fn(user_data);
        return NULL;
    }
    DialogReqCtx *ctx = g_new0(DialogReqCtx, 1);
    ctx->app = app;
    ctx->host = h;
    ctx->cb = cb;
    ctx->user_data = user_data;
    ctx->destroy_fn = destroy_fn;
    if (filters && n_filters > 0) {
        if (n_filters > 1024) n_filters = 1024;
        ctx->filters = g_new0(SDL_DialogFileFilter, n_filters);
        ctx->n_filters = n_filters;
        ctx->filter_strs = g_new0(char *, n_filters * 2);
        ctx->n_filter_strs = n_filters * 2;
        for (int i = 0; i < n_filters; i++) {
            char *nm = g_strdup(filters[i].name ? filters[i].name : "Files");
            char *pt = g_strdup(filters[i].pattern ? filters[i].pattern : "*");
            ctx->filter_strs[i * 2 + 0] = nm;
            ctx->filter_strs[i * 2 + 1] = pt;
            ctx->filters[i].name = nm;
            ctx->filters[i].pattern = pt;
        }
    }
    return ctx;
}

void
ns_gui_dialog_open_file(NsGuiApp *app, const NsGuiFileFilter *filters, int n_filters,
                         const char *default_location, int allow_many,
                         NsGuiDialogCb cb, void *user_data, NsGuiDestroyFn destroy_user_data)
{
    DialogReqCtx *ctx = dialog_ctx_new(app, filters, n_filters, cb, user_data, destroy_user_data);
    if (!ctx) return;
    SDL_ShowOpenFileDialog(sdl_dialog_cb, ctx, app->win,
                           ctx->filters, ctx->filters ? ctx->n_filters : 0,
                           default_location, allow_many ? true : false);
}

void
ns_gui_dialog_save_file(NsGuiApp *app, const NsGuiFileFilter *filters, int n_filters,
                         const char *default_location,
                         NsGuiDialogCb cb, void *user_data, NsGuiDestroyFn destroy_user_data)
{
    DialogReqCtx *ctx = dialog_ctx_new(app, filters, n_filters, cb, user_data, destroy_user_data);
    if (!ctx) return;
    SDL_ShowSaveFileDialog(sdl_dialog_cb, ctx, app->win,
                           ctx->filters, ctx->filters ? ctx->n_filters : 0,
                           default_location);
}

void
ns_gui_dialog_open_folder(NsGuiApp *app, const char *default_location, int allow_many,
                           NsGuiDialogCb cb, void *user_data, NsGuiDestroyFn destroy_user_data)
{
    DialogReqCtx *ctx = dialog_ctx_new(app, NULL, 0, cb, user_data, destroy_user_data);
    if (!ctx) return;
    SDL_ShowOpenFolderDialog(sdl_dialog_cb, ctx, app->win,
                             default_location, allow_many ? true : false);
}

static SDL_MessageBoxFlags
msgbox_flags_for_kind(NsGuiMsgBoxKind kind)
{
    switch (kind) {
    case NS_GUI_MSG_WARNING: return SDL_MESSAGEBOX_WARNING;
    case NS_GUI_MSG_ERROR:   return SDL_MESSAGEBOX_ERROR;
    default:                  return SDL_MESSAGEBOX_INFORMATION;
    }
}

int
ns_gui_dialog_message(NsGuiApp *app, NsGuiMsgBoxKind kind,
                       const char *title, const char *message)
{
    return SDL_ShowSimpleMessageBox(
        msgbox_flags_for_kind(kind),
        title ? title : "Northstar GUI",
        message ? message : "",
        app ? app->win : NULL) ? 1 : 0;
}

int
ns_gui_dialog_message_ex(NsGuiApp *app, NsGuiMsgBoxKind kind,
                          const char *title, const char *message,
                          const NsGuiMsgButton *buttons, int n_buttons,
                          int default_id, int cancel_id)
{
    if (!buttons || n_buttons <= 0)
        return ns_gui_dialog_message(app, kind, title, message) ? default_id : cancel_id;
    if (n_buttons > 16) n_buttons = 16;
    SDL_MessageBoxButtonData bdata[16];
    for (int i = 0; i < n_buttons; i++) {
        memset(&bdata[i], 0, sizeof bdata[i]);
        bdata[i].buttonID = buttons[i].id;
        bdata[i].text = buttons[i].text ? buttons[i].text : "OK";
        if (buttons[i].id == default_id)
            bdata[i].flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        if (buttons[i].id == cancel_id)
            bdata[i].flags |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
    }
    SDL_MessageBoxData md;
    memset(&md, 0, sizeof md);
    md.flags = msgbox_flags_for_kind(kind);
    md.window = app ? app->win : NULL;
    md.title = title ? title : "Northstar GUI";
    md.message = message ? message : "";
    md.numbuttons = n_buttons;
    md.buttons = bdata;
    int clicked = cancel_id;
    if (!SDL_ShowMessageBox(&md, &clicked))
        return cancel_id;
    return clicked;
}

typedef struct {
    App              *app;
    NsGuiTrayMenuCb  cb;
    void             *user_data;
    NsGuiDestroyFn   destroy_fn;
} TrayItemCtx;

static void
tray_item_free(gpointer ptr)
{
    TrayItemCtx *it = (TrayItemCtx *)ptr;
    if (!it) return;
    if (it->destroy_fn)
        it->destroy_fn(it->user_data);
    g_free(it);
}

static void SDLCALL
sdl_tray_item_cb(void *userdata, SDL_TrayEntry *entry)
{
    (void)entry;
    TrayItemCtx *it = (TrayItemCtx *)userdata;
    if (it && it->cb)
        it->cb(it->app, it->user_data);
}

struct NsGuiTray {
    App          *app;
    SDL_Tray     *tray;
    SDL_TrayMenu *menu;
    GPtrArray    *items; /* owned TrayItemCtx* */
};

NsGuiTray *
ns_gui_tray_create(NsGuiApp *app, const char *tooltip)
{
    if (!app)
        return NULL;
    SDL_Tray *t = SDL_CreateTray(NULL, tooltip ? tooltip : "");
    if (!t)
        return NULL;
    SDL_TrayMenu *m = SDL_CreateTrayMenu(t);
    NsGuiTray *tray = g_new0(NsGuiTray, 1);
    tray->app = app;
    tray->tray = t;
    tray->menu = m;
    tray->items = g_ptr_array_new_with_free_func(tray_item_free);
    return tray;
}

void
ns_gui_tray_set_tooltip(NsGuiTray *tray, const char *tooltip)
{
    if (tray && tray->tray)
        SDL_SetTrayTooltip(tray->tray, tooltip ? tooltip : "");
}

int
ns_gui_tray_add_item(NsGuiTray *tray, const char *label,
                      NsGuiTrayMenuCb cb, void *user_data,
                      NsGuiDestroyFn destroy_user_data)
{
    if (!tray || !tray->menu || !label || !*label) {
        if (destroy_user_data) destroy_user_data(user_data);
        return -1;
    }
    SDL_TrayEntry *entry = SDL_InsertTrayEntryAt(tray->menu, -1, label, SDL_TRAYENTRY_BUTTON);
    if (!entry) {
        if (destroy_user_data) destroy_user_data(user_data);
        return -1;
    }
    if (cb) {
        TrayItemCtx *it = g_new0(TrayItemCtx, 1);
        it->app = tray->app;
        it->cb = cb;
        it->user_data = user_data;
        it->destroy_fn = destroy_user_data;
        g_ptr_array_add(tray->items, it);
        SDL_SetTrayEntryCallback(entry, sdl_tray_item_cb, it);
    } else if (destroy_user_data) {
        destroy_user_data(user_data);
    }
    return 0;
}

void
ns_gui_tray_add_separator(NsGuiTray *tray)
{
    if (tray && tray->menu)
        (void)SDL_InsertTrayEntryAt(tray->menu, -1, NULL, 0);
}

void
ns_gui_tray_destroy(NsGuiTray *tray)
{
    if (!tray)
        return;
    if (tray->tray) {
        SDL_DestroyTray(tray->tray);
        tray->tray = NULL;
        tray->menu = NULL;
    }
    if (tray->items) {
        g_ptr_array_free(tray->items, TRUE);
        tray->items = NULL;
    }
    g_free(tray);
}

char *
ns_gui_strdup(const char *s)
{
    return g_strdup(s);
}

const char *
ns_gui_version(void)
{
    return NS_VERSION;
}

void
ns_gui_attach_console(void)
{
#ifdef _WIN32
    attach_parent_console_if_needed();
#endif
}

/* ------------------------------------------------------------------ */
/* Main run loop                                                       */

int
ns_gui_app_run(NsGuiApp *app)
{
    if (!app)
        return 1;

    const char *start_url = app->cfg_url;
    char *default_url = NULL;
    const char *shot_path = app->cfg_shot_path;
    const char *user_agent = app->cfg_user_agent ? app->cfg_user_agent : NS_GUI_UA;
    const char *init_title = app->cfg_title ? app->cfg_title : "Northstar GUI";
    int js_on = app->cfg_enable_js ? 1 : 0;
    int frameless = app->cfg_frameless ? 1 : 0;
    int no_round = app->cfg_no_round ? 1 : 0;
    int drag_height = app->cfg_drag_height;
    int drag_right_inset = app->cfg_drag_right_inset;
    int allow_launch = app->cfg_allow_launch ? 1 : 0;
    int width = app->cfg_width > 1 ? app->cfg_width : NS_GUI_DEFAULT_W;
    int height = app->cfg_height > 1 ? app->cfg_height : NS_GUI_DEFAULT_H;
    int shot_ms = app->cfg_shot_ms;
    int selftest = app->cfg_selftest;
    int exit_code = 0;

    if (drag_height < 0) drag_height = 0;
    if (drag_height > 200) drag_height = 200;
    if (drag_right_inset < 0) drag_right_inset = 0;
    if (drag_right_inset > 1000) drag_right_inset = 1000;
    if (width > NS_PROC_MAX_WIDTH) width = NS_PROC_MAX_WIDTH;
    if (height > NS_PROC_MAX_HEIGHT) height = NS_PROC_MAX_HEIGHT;
    if (shot_ms < 0) shot_ms = 0;
    app->forced_scale = (app->cfg_scale >= 0.5 && app->cfg_scale <= 4.0) ? app->cfg_scale : 0.0;

    ns_plat_process_init();
    anchor_data_dir();
    g_clear_pointer(&g_self_exe, g_free);
    g_self_exe = ns_plat_self_exe_path();
    ns_i18n_init(g_self_exe);
    ns_config_init();
    g_free(ns_config_mut()->user_agent);
    ns_config_mut()->user_agent = g_strdup(user_agent);
    ns_config_mut()->javascript_enabled = js_on ? TRUE : FALSE;
#ifdef _WIN32
    apply_lite_win32_mitigations(shot_path != NULL && !allow_launch);
    dpi_awareness_enable();
#else
    ns_security_win32_mitigations_init(TRUE);
#endif

    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "none");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    SDL_SetHint(SDL_HINT_APP_NAME, init_title);

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        g_printerr("[lite] SDL_Init failed: %s\n", SDL_GetError());
        g_clear_pointer(&g_self_exe, g_free);
        return 1;
    }

    int win_x = SDL_WINDOWPOS_CENTERED;
    int win_y = SDL_WINDOWPOS_CENTERED;
#ifdef _WIN32
    center_position_for_size(width, height, 0, 0, 0, 0, &win_x, &win_y);
#endif
    SDL_WindowFlags win_flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (frameless)
        win_flags |= SDL_WINDOW_BORDERLESS;
    else
        win_flags |= SDL_WINDOW_RESIZABLE;

    SDL_Window *win = SDL_CreateWindow(init_title, width, height, win_flags);
    if (!win) {
        g_printerr("[lite] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        g_clear_pointer(&g_self_exe, g_free);
        return 1;
    }
#ifdef _WIN32
    if (!frameless) {
        int bt = 0, bl = 0, bb = 0, br = 0;
        if (SDL_GetWindowBordersSize(win, &bt, &bl, &bb, &br) &&
            (bt > 0 || bl > 0 || bb > 0 || br > 0)) {
            center_position_for_size(width, height, bl, bt, br, bb, &win_x, &win_y);
        }
    }
    SDL_SetWindowPosition(win, win_x, win_y);
#endif

    app->win = win;
#ifdef _WIN32
    app->hwnd = get_window_hwnd(win);
#endif
    {
        Uint32 reg = SDL_RegisterEvents(1);
        g_atomic_int_set(&app->wake_event, (reg != (Uint32)-1) ? (gint)reg : -1);
    }
    g_atomic_int_set(&app->wake_pending, 0);
    g_atomic_int_set(&app->running, 1);
    memset(&app->frame, 0, sizeof app->frame);
    app->frame_sb_drawn = 0;
    app->last_view_w = width;
    app->last_view_h = height;
    app->last_view_scale = 0.0;
    app->frameless = frameless;
    app->drag_height = drag_height;
    app->drag_right_inset = drag_right_inset;
    app->win_shown = 0;
    app->mouse_down = 0;
    app->drag_moved = 0;
    app->need_blit = 0;
    app->presented_ever = 0;
    app->presented_w = 0;
    app->presented_h = 0;
    app->prev_sb_valid = 0;
    app->sb_hover = 0;
    app->sb_drag = 0;
    app->ime_composing = 0;
    app->last_ime_x = -1;
    app->last_ime_y = -1;
    app->last_ime_h = -1;
    pending_keys_clear(app);
    app->suppress_text_input = 0;
    app->suppressed_shortcut_sc = SDL_SCANCODE_UNKNOWN;

    if (frameless && drag_height > 0)
        SDL_SetWindowHitTest(win, sdl_hit_test, app);

#ifdef _WIN32
    if (app->hwnd) {
        if (app->icon_rgba && app->icon_w > 0 && app->icon_h > 0)
            (void)apply_rgba_icon_to_window(win, app->icon_rgba, app->icon_w, app->icon_h);
        else
            apply_exe_icon_to_hwnd(app->hwnd);
        apply_custom_cursor_to_hwnd(app);
        if (frameless) {
            LONG_PTR st = GetWindowLongPtrW(app->hwnd, GWL_STYLE);
            st &= ~(WS_CAPTION | WS_THICKFRAME);
            st |= WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
            SetWindowLongPtrW(app->hwnd, GWL_STYLE, st);
            SetWindowPos(app->hwnd, NULL, win_x, win_y, width, height,
                         SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
            apply_frameless_dwm_style(app->hwnd, !no_round);
        }
    }
#else
    if (app->icon_rgba && app->icon_w > 0 && app->icon_h > 0)
        (void)apply_rgba_icon_to_window(win, app->icon_rgba, app->icon_w, app->icon_h);
    else
        (void)apply_default_sdl_icon(win);
#endif

    SDL_StartTextInput(win);

    app->view = lite_view_new(width, height);
    LiteHostActions host_actions = {
        host_act_minimize,
        host_act_close,
        host_act_start_drag,
        host_act_bound_call,
        host_act_http_fetch,
        app->custom_host_call ? host_act_custom_call : NULL,
        app,
    };
    LiteHost *host = lite_host_new(&host_actions, allow_launch, frameless);
    g_mutex_lock(&app->lock);
    app->host = host;
    if (app->has_caps)
        lite_host_set_capabilities(host, &app->caps);
    if (app->init_scripts && app->init_scripts->len > 0)
        lite_view_set_init_script(app->view, app->init_scripts->str);
    g_mutex_unlock(&app->lock);

    lite_view_set_wake_cb(app->view, wake_event_cb, app);
    lite_host_set_wake_cb(host, wake_event_cb, app);

    app_sync_metrics(app);

    if (!start_url && app->cfg_html && *app->cfg_html) {
#if defined(NS_OFFLINE)
        static const char kMemUrl[] = "http://northstar.local/index.html";
        ns_offline_set_mem_html(kMemUrl, app->cfg_html, strlen(app->cfg_html));
        default_url = g_strdup(kMemUrl);
        start_url = default_url;
#else
        gchar *b64 = g_base64_encode((const guchar *)app->cfg_html, strlen(app->cfg_html));
        default_url = g_strconcat("data:text/html;charset=utf-8;base64,", b64, NULL);
        g_free(b64);
        start_url = default_url;
#endif
    }
    if (!start_url) {
        static const char *const kRelCandidates[] = {
            "web" G_DIR_SEPARATOR_S NS_GUI_HOME_FILE,
            NS_GUI_HOME_FILE,
            "hello-ui" G_DIR_SEPARATOR_S NS_GUI_HOME_FILE,
        };
        char *exe_dir = self_exe_dir();
        char *cwd = g_get_current_dir();
        const char *roots[2] = { exe_dir, cwd };
        for (size_t r = 0; r < G_N_ELEMENTS(roots) && !start_url; r++) {
            if (!roots[r]) continue;
            for (size_t c = 0; c < G_N_ELEMENTS(kRelCandidates); c++) {
                char *cand = g_build_filename(roots[r], kRelCandidates[c], NULL);
                if (cand && g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                    default_url = ns_url_from_local_path(cand);
                    start_url = default_url;
                    g_free(cand);
                    break;
                }
                g_free(cand);
            }
        }
        g_free(cwd);
        g_free(exe_dir);
    }
    if (!start_url) {
        static const char kWelcomeHtml[] =
            "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
            "<title>Northstar GUI</title>"
            "<style>*{box-sizing:border-box}body{margin:0;padding:40px;background:#0f141d;"
            "color:#e6edf3;font-family:'Microsoft YaHei','Noto Sans CJK SC','Segoe UI',sans-serif}"
            ".card{max-width:680px;margin:48px auto;padding:28px 32px;background:#161d29;"
            "border:1px solid #2b3648;border-radius:12px}"
            "h1{margin:0 0 10px;font-size:24px;color:#f8fafc}"
            "p,li{color:#94a3b8;line-height:1.7;font-size:14px}"
            "code{background:#0b1018;color:#7ee787;padding:2px 6px;border-radius:4px;"
            "font-family:Consolas,'Noto Sans Mono CJK SC',monospace}</style></head>"
            "<body><div class='card'><h1>Northstar GUI</h1>"
            "<p>No <code>index.html</code> was found next to the executable or in the current directory.</p>"
            "<ul><li>Place <code>index.html</code> (or <code>web/index.html</code>) beside <code>northstar-gui</code> and relaunch.</li>"
            "<li>Or run <code>northstar-gui path/to/index.html --dev</code> for live reload &amp; console logs.</li>"
            "<li>Engine version: <code>" NS_VERSION "</code></li></ul></div></body></html>";
#if defined(NS_OFFLINE)
        static const char kWelcomeUrl[] = "http://northstar.local/welcome.html";
        ns_offline_set_mem_html(kWelcomeUrl, kWelcomeHtml, sizeof(kWelcomeHtml) - 1);
        default_url = g_strdup(kWelcomeUrl);
        start_url = default_url;
#else
        gchar *b64 = g_base64_encode((const guchar *)kWelcomeHtml, sizeof(kWelcomeHtml) - 1);
        default_url = g_strconcat("data:text/html;charset=utf-8;base64,", b64, NULL);
        g_free(b64);
        start_url = default_url;
#endif
    }

    lite_view_load(app->view, start_url);

    gint64 t0 = g_get_monotonic_time();
    gint64 st_step_t0 = 0;
    int shot_done = 0;
    int st_step = 0;
    int st_c1_valid = 0, st_c1_x = 0, st_c1_y = 0, st_c1_h = 0;
    int st_c2_valid = 0, st_c2_x = 0, st_c2_y = 0, st_c2_h = 0;
    int st_c3_valid = 0, st_c3_x = 0, st_c3_y = 0, st_c3_h = 0;
    int have_pending_ev = 0;
    SDL_Event pending_ev;

    int cli_headless = (app->cli_dump_kind != NULL || app->cli_eval_js != NULL) && !shot_path;
    int hide_win = (shot_path != NULL || cli_headless);
    ReplCtx *repl_ctx = NULL;
    GThread *repl_thread = NULL;
    if (app->cli_repl) {
        repl_ctx = repl_ctx_new(host, app);
        repl_thread = g_thread_new("ns-dev-repl", repl_stdin_thread, repl_ctx);
    }

    while (g_atomic_int_get(&app->running)) {
        SDL_Event ev;
        if (have_pending_ev) {
            have_pending_ev = 0;
            handle_sdl_event(app, &pending_ev);
        }
        while (SDL_PollEvent(&ev))
            handle_sdl_event(app, &ev);

        if (!g_atomic_int_get(&app->running))
            break;

        app->suppress_text_input = 0;

        /* Reset coalescing flag BEFORE draining engine/host state so any new
         * worker notification arriving during drain will wake the next wait. */
        g_atomic_int_set(&app->wake_pending, 0);

        while (g_main_context_iteration(NULL, FALSE))
            ;

        {
            int cx = 0, cy = 0, ch = 0;
            if (lite_view_caret_rect(app->view, &cx, &cy, &ch) &&
                (cx != app->last_ime_x || cy != app->last_ime_y || ch != app->last_ime_h)) {
                app->last_ime_x = cx;
                app->last_ime_y = cy;
                app->last_ime_h = ch;
                SDL_Rect ime_rect = { cx, cy, 2, ch };
                SDL_SetTextInputArea(win, &ime_rect, 0);
            }
        }

        {
            char *hmsg;
            while ((hmsg = lite_view_take_host_message(app->view)) != NULL) {
                lite_host_dispatch(host, app->view, hmsg);
                g_free(hmsg);
            }
            char *cmsg;
            while ((cmsg = lite_view_take_console_message(app->view)) != NULL) {
                g_mutex_lock(&app->lock);
                NsGuiConsoleFn ccb = app->console_cb;
                void *cud = app->console_ud;
                g_mutex_unlock(&app->lock);
                if (ccb)
                    ccb(app, cmsg, cud);
                g_free(cmsg);
            }
            lite_host_drain_dispatch(host);
            lite_host_pump(host, app->view);
            app_poll_watch(app);
            app_pump_repl(app);
        }

        if (cli_headless && app->cli_action_done) {
            g_atomic_int_set(&app->running, 0);
            break;
        }

        int is_iconic = 0;
        if (!shot_path && !selftest && win)
            is_iconic = (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) != 0;

        if (lite_view_take_frame(app->view, &app->frame)) {
            app->frame_sb_drawn = 0;
            if (!is_iconic) {
                int force_full = app->need_blit;
                app->need_blit = 0;
                blit(app, &app->frame, !hide_win, !force_full);
                if (!hide_win && !app->win_shown) {
                    app->win_shown = 1;
                    SDL_ShowWindow(win);
                }
            } else {
                app->need_blit = 1;
            }
        } else if (!is_iconic && app->need_blit && app->frame.have) {
            app->need_blit = 0;
            blit(app, &app->frame, !hide_win, 0);
        }

        if (!is_iconic)
            (void)lite_view_wants_tick(app->view, g_get_monotonic_time());
        lite_view_pump(app->view);

        const char *title = lite_view_title(app->view);
        if (title && *title && (!app->doc_title || strcmp(app->doc_title, title) != 0)) {
            g_free(app->doc_title);
            app->doc_title = g_strdup(title);
            g_free(app->title);
            app->title = g_strdup(title);
            SDL_SetWindowTitle(win, title);
        }
        if (!shot_path)
            set_cursor(app, lite_view_cursor(app->view));

        char *clip = lite_view_take_clipboard(app->view);
        if (clip) {
            SDL_SetClipboardText(clip);
            g_free(clip);
        }

        if (!shot_path && !selftest && lite_view_open_failed(app->view) && !app->win_shown) {
            g_printerr("[lite] open failed: %s\n", start_url);
            exit_code = 2;
            g_atomic_int_set(&app->running, 0);
        }

        if (cli_headless && !app->cli_action_inflight && !app->cli_action_done) {
            gint64 el_ms = (g_get_monotonic_time() - t0) / 1000;
            gint64 wait_target = (shot_ms == 4000) ? 500 : (gint64)shot_ms;
            if (lite_view_open_failed(app->view)) {
                g_printerr("[lite] open failed: %s\n", start_url);
                exit_code = 2;
                app->cli_action_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (app->frame.have && el_ms >= wait_target) {
                app->cli_action_inflight = 1;
                if (app->cli_eval_js && app->cli_dump_kind) {
                    ns_gui_eval_result(app, app->cli_eval_js, cli_stdout_text_cb, NULL, NULL);
                    ns_gui_dump(app, app->cli_dump_kind, cli_stdout_text_cb, app, NULL);
                } else if (app->cli_eval_js) {
                    ns_gui_eval_result(app, app->cli_eval_js, cli_stdout_text_cb, app, NULL);
                } else {
                    ns_gui_dump(app, app->cli_dump_kind, cli_stdout_text_cb, app, NULL);
                }
            } else if (!app->frame.have && el_ms > wait_target + 8000) {
                g_printerr("[lite] timed out waiting for first frame: %s\n", start_url);
                exit_code = 3;
                app->cli_action_done = 1;
                g_atomic_int_set(&app->running, 0);
            }
        }

        if (shot_path && !selftest && !shot_done) {
            gint64 el_ms = (g_get_monotonic_time() - t0) / 1000;
            if (lite_view_open_failed(app->view)) {
                g_printerr("[lite] open failed for --shot: %s\n", start_url);
                exit_code = 2;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (app->frame.have && el_ms >= (gint64)shot_ms) {
                if (!write_png(shot_path, app->frame.pixels, app->frame.w, app->frame.h))
                    exit_code = 4;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (!app->frame.have && el_ms > (gint64)shot_ms + 8000) {
                g_printerr("[lite] timed out waiting for first frame (--shot): %s\n",
                           start_url);
                exit_code = 3;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            }
        }

        if (selftest == 1 && !shot_done) {
            gint64 el = (g_get_monotonic_time() - t0) / 1000;
            if (lite_view_open_failed(app->view)) {
                g_printerr("[selftest] open failed: %s\n", start_url);
                exit_code = 2;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (!app->frame.have && el > 15000) {
                g_printerr("[selftest] timed out waiting for first frame\n");
                exit_code = 3;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (app->frame.have) {
                if (st_step == 0 && el >= 1500) {
                    int hit = sb_press(app, width - 6, 40);
                    g_print("[selftest] press (%d,40) -> %d (1 = on scrollbar)\n",
                            width - 6, hit);
                    st_step = 1;
                } else if (st_step == 1 && el >= 1900) {
                    sb_drag_to(app, 300);
                    g_print("[selftest] dragged to y=300, target scroll=%d\n",
                            app->sb_sent);
                    st_step = 2;
                } else if (st_step == 2 && el >= 2400) {
                    app->sb_drag = 0;
                    lite_view_scroll_by(app->view, 0);
                    g_print("[selftest] released\n");
                    st_step = 3;
                } else if (st_step == 3 && el >= 3200) {
                    int sx = 0, sy = 0, pw = 0, ph = 0;
                    lite_view_scroll_pos(app->view, &sx, &sy);
                    lite_view_page_size(app->view, &pw, &ph);
                    g_print("[selftest] scroll=(%d,%d) page=%dx%d\n", sx, sy, pw, ph);
                    if (shot_path) {
                        if (!write_png(shot_path, app->frame.pixels, app->frame.w,
                                       app->frame.h))
                            exit_code = 4;
                    }
                    st_step = 4;
                    shot_done = 1;
                    g_atomic_int_set(&app->running, 0);
                }
            }
        } else if (selftest == 2 && !shot_done) {
            /* Deterministic interactive regression test (per-step deadlines
             * anchored to first frame / previous step so cold starts cannot
             * collapse multiple steps together):
             *   1. Click input #1 -> verify IME caret rect valid
             *   2. Type ASCII + Backspace + CJK UTF-8 -> verify caret advances right
             *   3. Press Tab -> verify IME caret jumps down to input #2
             *   4. Insert CJK + Enter + native ns_gui_emit -> verify JS PASS title */
            gint64 now_us = g_get_monotonic_time();
            gint64 el = (now_us - t0) / 1000;
            if (lite_view_open_failed(app->view)) {
                g_printerr("[selftest-interactive] open failed: %s\n", start_url);
                exit_code = 2;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (!app->frame.have && el > 12000) {
                g_printerr("[selftest-interactive] timed out waiting for first frame\n");
                exit_code = 3;
                shot_done = 1;
                g_atomic_int_set(&app->running, 0);
            } else if (app->frame.have) {
                if (st_step_t0 == 0)
                    st_step_t0 = now_us;
                gint64 step_el = (now_us - st_step_t0) / 1000;
                if (st_step == 0 && step_el >= 250) {
                    lite_view_mouse_down(app->view, 120, 42, 0, 0, 1);
                    lite_view_mouse_up(app->view, 120, 42);
                    st_step = 1;
                    st_step_t0 = now_us;
                } else if (st_step == 1 && step_el >= 350) {
                    st_c1_valid = lite_view_caret_rect(app->view, &st_c1_x, &st_c1_y, &st_c1_h);
                    lite_view_key(app->view, 3, "a", "KeyA", 65, 0);
                    lite_view_key(app->view, 3, "b", "KeyB", 66, 0);
                    lite_view_key(app->view, 3, "c", "KeyC", 67, 0);
                    lite_view_key(app->view, 0, "Backspace", "Backspace", 8, 0);
                    lite_view_text(app->view, "\xe6\xb5\x8b\xe8\xaf\x95"); /* 测试 */
                    st_step = 2;
                    st_step_t0 = now_us;
                } else if (st_step == 2 && step_el >= 400) {
                    st_c2_valid = lite_view_caret_rect(app->view, &st_c2_x, &st_c2_y, &st_c2_h);
                    lite_view_key(app->view, 0, "Tab", "Tab", 9, 0);
                    st_step = 3;
                    st_step_t0 = now_us;
                } else if (st_step == 3 && step_el >= 350) {
                    st_c3_valid = lite_view_caret_rect(app->view, &st_c3_x, &st_c3_y, &st_c3_h);
                    lite_view_text(app->view, "\xe7\xac\xac\xe4\xba\x8c\xe6\xa1\x86"); /* 第二框 */
                    lite_view_key(app->view, 3, "Enter", "Enter", 13, 0);
                    ns_gui_emit(app, "st_ping", "{\"ok\":true,\"tag\":\"sdl3\"}");
                    st_step = 4;
                    st_step_t0 = now_us;
                } else if (st_step == 4 && step_el >= 350) {
                    /* Drag-select part of input #2 ("第二框") to verify both
                     * mouse hit-testing and NS_PANGO_ATTR_BACKGROUND rendering. */
                    int dy = st_c3_y + (st_c3_h > 4 ? st_c3_h / 2 : 8);
                    int x0 = st_c3_x + 2;
                    int x1 = st_c3_x + 32;
                    lite_view_mouse_down(app->view, x0, dy, 0, 0, 1);
                    lite_view_mouse_drag(app->view, x1, dy);
                    lite_view_mouse_up(app->view, x1, dy);
                    st_step = 5;
                    st_step_t0 = now_us;
                } else if (st_step == 5 && step_el >= 350) {
                    const char *t = lite_view_title(app->view);
                    int caret_ok = (st_c1_valid && st_c2_valid && st_c3_valid &&
                                    st_c2_x > st_c1_x + 15 &&
                                    st_c3_y > st_c2_y + 25);
                    int js_ok = (t && strncmp(t, "PASS:", 5) == 0);
                    int sel_px = 0;
                    if (app->frame.pixels && app->frame.w > 0 && app->frame.h > 0) {
                        int total = app->frame.w * app->frame.h;
                        const unsigned char *p = app->frame.pixels;
                        for (int i = 0; i < total; i++, p += 4) {
                            /* CAIRO_FORMAT_ARGB32 little-endian: B, G, R, A */
                            int b = p[0], g = p[1], r = p[2];
                            if (abs(r - 0xb4) <= 12 && abs(g - 0xd5) <= 12 &&
                                abs(b - 0xfe) <= 12)
                                sel_px++;
                        }
                    }
                    int sel_ok = (sel_px >= 100);
                    g_print("[selftest-interactive] caret1=(%d:%d,%d,%d) caret2=(%d:%d,%d,%d) "
                            "caret3=(%d:%d,%d,%d) sel_px=%d title=%s\n",
                            st_c1_valid, st_c1_x, st_c1_y, st_c1_h,
                            st_c2_valid, st_c2_x, st_c2_y, st_c2_h,
                            st_c3_valid, st_c3_x, st_c3_y, st_c3_h,
                            sel_px, t ? t : "(null)");
                    if (shot_path) {
                        if (!write_png(shot_path, app->frame.pixels, app->frame.w,
                                       app->frame.h))
                            exit_code = 4;
                    }
                    if (!caret_ok || !js_ok || !sel_ok) {
                        g_printerr("[selftest-interactive] FAILED (caret_ok=%d js_ok=%d sel_ok=%d sel_px=%d)\n",
                                   caret_ok, js_ok, sel_ok, sel_px);
                        if (exit_code == 0)
                            exit_code = 5;
                    }
                    st_step = 6;
                    shot_done = 1;
                    g_atomic_int_set(&app->running, 0);
                }
            }
        }

        if (!g_atomic_int_get(&app->running))
            break;

        int wait_ms = 250;
        if (g_atomic_int_get(&app->wake_pending))
            wait_ms = 0;
        else if (shot_path || selftest)
            wait_ms = 16;
        else if (!is_iconic && (!lite_view_is_idle(app->view) || app->need_blit))
            wait_ms = 8;

        if (wait_ms > 0) {
            if (SDL_WaitEventTimeout(&pending_ev, wait_ms))
                have_pending_ev = 1;
        }
    }

    if (repl_ctx) {
        g_atomic_int_set(&repl_ctx->active, 0);
        repl_ctx_unref(repl_ctx);
        repl_ctx = NULL;
    }
    g_mutex_lock(&app->lock);
    app->host = NULL;
    g_mutex_unlock(&app->lock);
    lite_host_shutdown(host);
    lite_host_unref(host);
    if (repl_thread) {
        g_thread_unref(repl_thread);
        repl_thread = NULL;
    }

    lite_view_free(app->view);
    app->view = NULL;
#if defined(NS_OFFLINE)
    ns_offline_set_asset_handler(NULL, NULL);
    ns_offline_clear_virtual_maps();
    ns_offline_clear_mem_html();
#endif

    /* Invalidate wake_event BEFORE tearing down SDL so late ns_gui_close()
     * calls cannot invoke SDL_PushEvent() after SDL_Quit(). */
    g_atomic_int_set(&app->wake_event, -1);

    SDL_StopTextInput(win);
    if (app->cur_arrow) { SDL_DestroyCursor(app->cur_arrow); app->cur_arrow = NULL; }
    if (app->cur_hand)  { SDL_DestroyCursor(app->cur_hand);  app->cur_hand = NULL; }
    if (app->cur_ibeam) { SDL_DestroyCursor(app->cur_ibeam); app->cur_ibeam = NULL; }
    if (app->cur_wait)  { SDL_DestroyCursor(app->cur_wait);  app->cur_wait = NULL; }
#ifdef _WIN32
    detach_custom_cursor_from_hwnd(app);
#endif

    SDL_DestroyWindow(win);
    app->win = NULL;
#ifdef _WIN32
    app->hwnd = NULL;
#endif
    SDL_Quit();

    g_clear_pointer(&app->title, g_free);
    g_clear_pointer(&app->doc_title, g_free);
    g_clear_pointer(&app->cursor, g_free);
    g_free(default_url);
    g_clear_pointer(&g_self_exe, g_free);
    fflush(NULL);
    return exit_code;
}

int
ns_gui_run(const NsGuiConfig *user_cfg)
{
    NsGuiApp *app = ns_gui_app_create(user_cfg);
    if (!app)
        return 1;
    int rc = ns_gui_app_run(app);
    ns_gui_app_destroy(app);
    return rc;
}
