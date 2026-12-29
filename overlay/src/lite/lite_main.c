/* Northstar GUI — CLI shell entry point built on top of northstar_gui_sdk.h.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>

#include "northstar_gui_sdk.h"

extern void ns_gui_set_cli_dev_opts(NsGuiApp *app, const char *dump_kind,
                                     const char *eval_js, int repl);

static void
cli_console_cb(NsGuiApp *app, const char *line, void *ud)
{
    (void)app;
    (void)ud;
    if (line && *line) {
        g_printerr("[console] %s\n", line);
        fflush(stderr);
    }
}

int
main(int argc, char **argv)
{
    NsGuiConfig cfg;
    ns_gui_config_init(&cfg);

    ns_gui_attach_console();
#ifdef _WIN32
    /* On Windows main()'s argv is in the active ANSI codepage (e.g. GBK),
     * whereas GLib/Northstar expect UTF-8 paths. Fetch UTF-8 args via Win32. */
    gchar **utf8_argv = g_win32_get_command_line();
    if (utf8_argv) {
        argv = utf8_argv;
        argc = (int)g_strv_length(utf8_argv);
    }
#endif

    int watch = 0;
    int show_console = 0;
    int dev_mode = 0;
    int repl_mode = 0;
    const char *dump_kind = NULL;
    const char *eval_js = NULL;

    for (int i = 1; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "--url=") && argv[i][6])
            cfg.url = argv[i] + 6;
        else if (g_strcmp0(argv[i], "--watch") == 0)
            watch = 1;
        else if (g_strcmp0(argv[i], "--console") == 0)
            show_console = 1;
        else if (g_strcmp0(argv[i], "--repl") == 0)
            repl_mode = 1;
        else if (g_strcmp0(argv[i], "--dev") == 0) {
            dev_mode = 1;
            watch = 1;
            show_console = 1;
        } else if (g_str_has_prefix(argv[i], "--dump=") && argv[i][7])
            dump_kind = argv[i] + 7;
        else if (g_str_has_prefix(argv[i], "--eval=") && argv[i][7])
            eval_js = argv[i] + 7;
        else if (g_str_has_prefix(argv[i], "--ua=") && argv[i][5])
            cfg.user_agent = argv[i] + 5;
        else if (g_str_has_prefix(argv[i], "--title=") && argv[i][8])
            cfg.title = argv[i] + 8;
        else if (g_strcmp0(argv[i], "--js") == 0)
            cfg.enable_js = 1;
        else if (g_strcmp0(argv[i], "--no-js") == 0)
            cfg.enable_js = 0;
        else if (g_strcmp0(argv[i], "--frameless") == 0)
            cfg.frameless = 1;
        else if (g_strcmp0(argv[i], "--no-round") == 0)
            cfg.no_round = 1;
        else if (g_str_has_prefix(argv[i], "--drag-height="))
            cfg.drag_height = atoi(argv[i] + 14);
        else if (g_str_has_prefix(argv[i], "--drag-right-inset="))
            cfg.drag_right_inset = atoi(argv[i] + 19);
        else if (g_strcmp0(argv[i], "--allow-launch") == 0)
            cfg.allow_launch = 1;
        else if (g_str_has_prefix(argv[i], "--shot="))
            cfg.shot_path = argv[i] + 7;
        else if (g_str_has_prefix(argv[i], "--shot-ms="))
            cfg.shot_ms = atoi(argv[i] + 10);
        else if (g_str_has_prefix(argv[i], "--size=")) {
            int w = 0, h = 0;
            if (sscanf(argv[i] + 7, "%dx%d", &w, &h) == 2 && w > 1 && h > 1) {
                cfg.width = w;
                cfg.height = h;
            }
        } else if (g_str_has_prefix(argv[i], "--scale=")) {
            double s = g_ascii_strtod(argv[i] + 8, NULL);
            if (s >= 0.5 && s <= 4.0)
                cfg.scale = s;
        } else if (g_strcmp0(argv[i], "--selftest") == 0) {
            cfg.selftest = 1;
        } else if (g_strcmp0(argv[i], "--selftest-interactive") == 0) {
            cfg.selftest = 2;
        } else if (g_strcmp0(argv[i], "--version") == 0) {
            g_print("Northstar GUI %s\n", ns_gui_version());
            fflush(stdout);
#ifdef _WIN32
            g_strfreev(utf8_argv);
#endif
            return 0;
        } else if (argv[i][0] != '-') {
            cfg.url = argv[i];
        }
    }

    int rc = 1;
    NsGuiApp *app = ns_gui_app_create(&cfg);
    if (app) {
        if (watch)
            ns_gui_app_enable_watch(app, 1);
        if (show_console)
            ns_gui_app_on_console(app, cli_console_cb, NULL, NULL);
        if (dev_mode)
            ns_gui_app_enable_dev(app, 1);
        if (dump_kind || eval_js || repl_mode)
            ns_gui_set_cli_dev_opts(app, dump_kind, eval_js, repl_mode);
        rc = ns_gui_app_run(app);
        ns_gui_app_destroy(app);
    }
#ifdef _WIN32
    g_strfreev(utf8_argv);
#endif
    return rc;
}
