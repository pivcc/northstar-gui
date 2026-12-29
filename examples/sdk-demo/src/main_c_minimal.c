/* Northstar GUI SDK — minimal pure-C11 reference example.
 * Build with: build.bat x64 c   (or build.bat x86 c)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "northstar_gui_sdk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

static char *
wide_to_utf8(const wchar_t *ws)
{
    if (!ws) return NULL;
    int need = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
    if (need <= 0) return NULL;
    char *out = (char *)malloc((size_t)need);
    if (out)
        WideCharToMultiByte(CP_UTF8, 0, ws, -1, out, need, NULL, NULL);
    return out;
}
#endif

typedef struct {
    int click_count;
} DemoState;

static void
cmd_get_app_info(NsGuiApp *app, NsGuiRequest *req, void *user_data)
{
    DemoState *st = (DemoState *)user_data;
    (void)app;
    unsigned long pid = 0;
#ifdef _WIN32
    pid = (unsigned long)GetCurrentProcessId();
#endif
    char buf[256];
    snprintf(buf, sizeof buf,
             "{\"app\":\"NorthstarSdkDemo\",\"lang\":\"C11\",\"arch\":\"%s\","
             "\"engine\":\"%s\",\"pid\":%lu,\"clicks\":%d}",
             sizeof(void *) == 8 ? "x64" : "x86",
             ns_gui_version(), pid, st->click_count);
    ns_gui_req_resolve(req, buf);
}

static void
cmd_run_action(NsGuiApp *app, NsGuiRequest *req, void *user_data)
{
    DemoState *st = (DemoState *)user_data;
    (void)app;
    st->click_count++;
    char *target = ns_gui_json_get_string(ns_gui_req_payload(req), "target");
    char *mode = ns_gui_json_get_string(ns_gui_req_payload(req), "mode");
    char buf[512];
    snprintf(buf, sizeof buf,
             "{\"ok\":true,\"clicks\":%d,\"target\":\"%s\",\"mode\":\"%s\"}",
             st->click_count,
             target ? target : "default",
             mode ? mode : "standard");
    ns_gui_free(target);
    ns_gui_free(mode);
    ns_gui_req_resolve(req, buf);
}

static void
cmd_check_update(NsGuiApp *app, NsGuiRequest *req, void *user_data)
{
    (void)app;
    (void)user_data;
    ns_gui_req_emit(req, "taskProgress", "{\"pct\":100,\"msg\":\"Check complete (C11)\"}");
    ns_gui_req_resolve(req, "{\"upToDate\":true,\"version\":\"1.0.0\",\"checkedFiles\":128}");
}

int
main(int argc, char **argv)
{
    ns_gui_attach_console();

    NsGuiConfig cfg;
    ns_gui_config_init(&cfg);
    cfg.title = "Northstar GUI SDK Demo (C11)";
    cfg.width = 980;
    cfg.height = 640;
    cfg.frameless = 1;
    cfg.drag_height = 42;
    cfg.drag_right_inset = 120;

    char **u8_argv = argv;
    int u8_argc = argc;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv && wargc > 0) {
        u8_argv = (char **)calloc((size_t)wargc, sizeof(char *));
        if (u8_argv) {
            u8_argc = wargc;
            for (int i = 0; i < wargc; i++)
                u8_argv[i] = wide_to_utf8(wargv[i]);
        } else {
            u8_argv = argv;
        }
    }
#endif

    for (int i = 1; i < u8_argc; i++) {
        if (!u8_argv[i]) continue;
        if (strncmp(u8_argv[i], "--shot=", 7) == 0)
            cfg.shot_path = u8_argv[i] + 7;
        else if (strncmp(u8_argv[i], "--shot-ms=", 10) == 0)
            cfg.shot_ms = atoi(u8_argv[i] + 10);
        else if (strncmp(u8_argv[i], "--url=", 6) == 0 && u8_argv[i][6])
            cfg.url = u8_argv[i] + 6;
        else if (u8_argv[i][0] != '-')
            cfg.url = u8_argv[i];
    }

    if (!cfg.url) {
#ifdef _WIN32
        static char local_html[2048] = { 0 };
        wchar_t wexe[1024] = { 0 };
        if (GetModuleFileNameW(NULL, wexe, 1023) > 0) {
            wchar_t *sep = wcsrchr(wexe, L'\\');
            if (sep) {
                *sep = L'\0';
                wchar_t whtml[1024] = { 0 };
                _snwprintf(whtml, 1023, L"%ls\\web\\index.html", wexe);
                if (GetFileAttributesW(whtml) != INVALID_FILE_ATTRIBUTES &&
                    WideCharToMultiByte(CP_UTF8, 0, whtml, -1, local_html,
                                        (int)sizeof(local_html), NULL, NULL) > 0)
                    cfg.url = local_html;
            }
        }
#endif
        if (!cfg.url)
            cfg.html = "<!doctype html><meta charset='utf-8'><h2>Northstar GUI C11</h2>";
    }

    DemoState state = { 0 };
    NsGuiApp *app = ns_gui_app_create(&cfg);
    ns_gui_app_bind(app, "getAppInfo", cmd_get_app_info, &state);
    ns_gui_app_bind(app, "runAction", cmd_run_action, &state);
    ns_gui_app_bind(app, "checkUpdate", cmd_check_update, &state);

    int rc = ns_gui_app_run(app);
    ns_gui_app_destroy(app);

#ifdef _WIN32
    if (u8_argv != argv) {
        for (int i = 0; i < u8_argc; i++)
            free(u8_argv[i]);
        free(u8_argv);
    }
    if (wargv)
        LocalFree(wargv);
#endif
    return rc;
}
