/* Northstar GUI SDK — C++17 standalone starter example (recommended).
 *
 * Copy the exported sdk-demo/ folder into any project and run build.bat (or
 * CMake) to produce a standalone Windows GUI executable with zero third-party
 * DLL imports.
 *
 * Demonstrates:
 *   1. Sync command routing: app.bind("getAppInfo", ...) / app.bind("runAction", ...)
 *   2. Async worker thread:  move ns::Request into std::thread so UI stays responsive
 *   3. Native -> JS push:    req.emit("taskProgress", json) -> window.host.on(...)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "northstar_gui_sdk.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

static std::string
wide_to_utf8(const wchar_t *ws)
{
    if (!ws) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return {};
    std::string out(static_cast<size_t>(need - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), need, nullptr, nullptr);
    return out;
}

static std::string
find_local_web_index()
{
    wchar_t wexe[1024] = { 0 };
    DWORD n = GetModuleFileNameW(nullptr, wexe,
                                 static_cast<DWORD>(sizeof(wexe) / sizeof(wexe[0]) - 1));
    if (n == 0) return {};
    wchar_t *sep = wcsrchr(wexe, L'\\');
    if (!sep) return {};
    *sep = L'\0';
    wchar_t whtml[1024] = { 0 };
    _snwprintf(whtml, sizeof(whtml) / sizeof(whtml[0]) - 1,
               L"%ls\\web\\index.html", wexe);
    if (GetFileAttributesW(whtml) != INVALID_FILE_ATTRIBUTES)
        return wide_to_utf8(whtml);
    return {};
}
#endif

static const char *FALLBACK_HTML =
    "<!doctype html><meta charset='utf-8'>"
    "<body style='background:#141820;color:#eef2f7;font-family:\"Microsoft YaHei\",sans-serif;padding:32px'>"
    "<h2>Northstar GUI SDK C++ Fallback Page</h2>"
    "<p>No sibling web/index.html was found; inline HTML was loaded instead.</p>"
    "</body>";

int
main(int argc, char **argv)
{
    ns::attach_console();

    ns::Config cfg;
    cfg.title            = "Northstar GUI SDK Demo (C++17)";
    cfg.width            = 980;
    cfg.height           = 640;
    cfg.frameless        = true;
    cfg.drag_height      = 42;
    cfg.drag_right_inset = 120;

    std::vector<std::string> args;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv && wargc > 0) {
        for (int i = 1; i < wargc; ++i)
            args.push_back(wide_to_utf8(wargv[i]));
        LocalFree(wargv);
    }
#else
    for (int i = 1; i < argc; ++i)
        args.emplace_back(argv[i]);
#endif
    (void)argc;
    (void)argv;

    for (const auto &a : args) {
        if (a.rfind("--shot=", 0) == 0)
            cfg.shot_path = a.substr(7);
        else if (a.rfind("--shot-ms=", 0) == 0)
            cfg.shot_ms = std::atoi(a.c_str() + 10);
        else if (a.rfind("--url=", 0) == 0 && a.size() > 6)
            cfg.url = a.substr(6);
        else if (a == "--no-frameless")
            cfg.frameless = false;
        else if (!a.empty() && a[0] != '-')
            cfg.url = a;
    }

    if (cfg.url.empty()) {
#ifdef _WIN32
        cfg.url = find_local_web_index();
#endif
        if (cfg.url.empty())
            cfg.html = FALLBACK_HTML;
    }

    ns::App app(cfg);
    std::atomic<int> action_count{0};
    std::vector<std::thread> workers;

    /* Stage 2: pre-script injected before inline <script> tags run */
    app.add_init_script("window.__NS_DEMO_BOOT__ = { sdk: '1.1.0', mode: 'desktop' };");

    /* Stage 1: lifecycle close guard & OS file drop listener */
    app.on_close_requested([]() {
        /* Return true to allow closing, false to veto (e.g. unsaved edits). */
        return true;
    });
    app.on_file_drop([&](const std::string &path) {
        app.emit("fileDropped", std::string("{\"path\":") + ns::json_quote(path) + "}");
    });

    /* Stage 1: native SDL3 file open dialog (callback runs on UI thread) */
    app.bind("pickFile", [&](ns::Request req) {
        auto sreq = std::make_shared<ns::Request>(std::move(req));
        std::vector<NsGuiFileFilter> filters = { { "All files", "*" } };
        app.dialog_open_file(filters, nullptr, false,
            [sreq](std::vector<std::string> paths) {
                if (paths.empty()) {
                    sreq->resolve("{\"cancelled\":true,\"paths\":[]}");
                    return;
                }
                std::string arr = "[";
                for (size_t i = 0; i < paths.size(); ++i) {
                    if (i) arr += ",";
                    arr += ns::json_quote(paths[i]);
                }
                arr += "]";
                sreq->resolve(std::string("{\"cancelled\":false,\"paths\":") + arr + "}");
            });
    });

    /* 1. Sync JS -> C++ call */
    app.bind("getAppInfo", [&](ns::Request req) {
        unsigned long pid = 0;
#ifdef _WIN32
        pid = static_cast<unsigned long>(GetCurrentProcessId());
#endif
        char buf[256];
        std::snprintf(buf, sizeof buf,
                      "{\"app\":\"NorthstarSdkDemo\",\"lang\":\"C++17\",\"arch\":\"%s\","
                      "\"engine\":\"%s\",\"pid\":%lu,\"clicks\":%d}",
                      sizeof(void *) == 8 ? "x64" : "x86",
                      ns::version(), pid, action_count.load());
        req.resolve(buf);
    });

    /* 2. Sync JS -> C++ call reading JSON payload fields safely */
    app.bind("runAction", [&](ns::Request req) {
        int clicks = ++action_count;
        std::string target = req.arg_string("target", "default");
        std::string mode   = req.arg_string("mode", "standard");
        std::string json =
            std::string("{\"ok\":true,\"clicks\":") + std::to_string(clicks) +
            ",\"target\":" + ns::json_quote(target) +
            ",\"mode\":" + ns::json_quote(mode) + "}";
        req.resolve(json);
    });

    /* 3. Async background thread + real-time C++ -> JS event push.
     *    Moving `req` into the detached thread is lifetime-safe: if the window
     *    closes mid-task, req.emit/resolve become safe no-ops. */
    app.bind("checkUpdate", [&](ns::Request req) {
        int step_ms = req.arg_int("stepMs", 50);
        if (step_ms < 10) step_ms = 10;
        if (step_ms > 500) step_ms = 500;

        auto ch = req.create_channel();
        uint64_t ch_id = ch.id();
        workers.emplace_back([&app, req = std::move(req), ch = std::move(ch), ch_id, step_ms]() mutable {
            struct Stage { int pct; const char *msg; };
            const Stage stages[] = {
                {  30, "Reading manifest..." },
                {  70, "Verifying local files..." },
                { 100, "Up to date" },
            };
            for (const auto &st : stages) {
                std::string ev =
                    std::string("{\"pct\":") + std::to_string(st.pct) +
                    ",\"msg\":" + ns::json_quote(st.msg) + "}";
                req.emit("taskProgress", ev);
                ch.send(ev);
                std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
            }
            ch.close();
            /* Stage 1: thread-safe UI-thread dispatch */
            app.dispatch([&app]() {
                app.set_title("Northstar GUI SDK Demo (C++17) - Ready");
            });
            req.resolve(
                std::string("{\"upToDate\":true,\"version\":\"1.0.0\",\"checkedFiles\":128,\"channelId\":") +
                std::to_string(ch_id) + "}");
        });
    });

    int rc = app.run();
    for (auto &t : workers) {
        if (t.joinable())
            t.join();
    }
    return rc;
}
