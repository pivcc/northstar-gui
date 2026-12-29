/* Northstar GUI SDK — header-only C++17 wrapper over northstar_gui_sdk.h.
 *
 * Keeps the underlying static library ABI 100% pure C while giving C++ code:
 *   - RAII move-only ns::Request (safe to move into std::thread; auto-rejects
 *     if dropped or on unhandled exception so JS Promises never hang)
 *   - RAII move-only ns::Channel (ordered streaming push to JS)
 *   - Lambda command routing, UI-thread dispatch, close/drop callbacks,
 *     native dialogs, window controls, virtual folder mapping & capabilities
 *   - Zero third-party JSON dependencies: arg_string / arg_int / arg_bool /
 *     arg_double / ns::json_quote
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef NORTHSTAR_GUI_SDK_HPP
#define NORTHSTAR_GUI_SDK_HPP

#include "northstar_gui_sdk.h"

#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ns {

inline void attach_console() noexcept { ns_gui_attach_console(); }
inline const char *version() noexcept { return ns_gui_version(); }

/* Escapes a UTF-8 string into a safe JSON string literal ("..."). */
inline std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '<':  out += "\\u003c"; break;
        case '>':  out += "\\u003e"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else if (c == 0xE2 && i + 2 < s.size() &&
                       static_cast<unsigned char>(s[i + 1]) == 0x80 &&
                       (static_cast<unsigned char>(s[i + 2]) == 0xA8 ||
                        static_cast<unsigned char>(s[i + 2]) == 0xA9)) {
                out += (static_cast<unsigned char>(s[i + 2]) == 0xA8) ? "\\u2028" : "\\u2029";
                i += 2;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

/* Move-only RAII ordered streaming channel (thread-safe). */
class Channel {
public:
    explicit Channel(NsGuiChannel *raw = nullptr) noexcept : raw_(raw) {}

    Channel(Channel &&other) noexcept : raw_(other.raw_) { other.raw_ = nullptr; }
    Channel &operator=(Channel &&other) noexcept {
        if (this != &other) {
            reset();
            raw_ = other.raw_;
            other.raw_ = nullptr;
        }
        return *this;
    }

    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;

    ~Channel() { reset(); }

    explicit operator bool() const noexcept { return raw_ != nullptr; }
    uint64_t id() const noexcept { return raw_ ? ns_gui_channel_id(raw_) : 0; }

    bool send(std::string_view data_json) const {
        if (!raw_) return false;
        std::string buf(data_json);
        return ns_gui_channel_send(raw_, buf.c_str()) != 0;
    }

    void close() noexcept {
        if (raw_) ns_gui_channel_close(raw_);
    }

    void reset() noexcept {
        if (raw_) {
            NsGuiChannel *c = raw_;
            raw_ = nullptr;
            ns_gui_channel_unref(c);
        }
    }

private:
    NsGuiChannel *raw_ = nullptr;
};

/* Move-only RAII handle for one JS -> Native window.host.call(...) invocation. */
class Request {
public:
    explicit Request(NsGuiRequest *raw = nullptr) noexcept : raw_(raw) {}

    Request(Request &&other) noexcept : raw_(other.raw_) { other.raw_ = nullptr; }
    Request &operator=(Request &&other) noexcept {
        if (this != &other) {
            drop_if_pending();
            raw_ = other.raw_;
            other.raw_ = nullptr;
        }
        return *this;
    }

    Request(const Request &) = delete;
    Request &operator=(const Request &) = delete;

    ~Request() { drop_if_pending(); }

    explicit operator bool() const noexcept { return raw_ != nullptr; }
    bool replied() const noexcept { return raw_ == nullptr; }

    std::string_view cmd() const noexcept {
        return raw_ ? std::string_view(ns_gui_req_cmd(raw_)) : std::string_view{};
    }

    std::string_view payload() const noexcept {
        return raw_ ? std::string_view(ns_gui_req_payload(raw_)) : std::string_view{"{}"};
    }

    std::string arg_string(const char *key, std::string fallback = {}) const {
        if (!raw_ || !key) return fallback;
        char *val = ns_gui_json_get_string(ns_gui_req_payload(raw_), key);
        if (!val) return fallback;
        std::string res(val);
        ns_gui_free(val);
        return res;
    }

    int arg_int(const char *key, int fallback = 0) const noexcept {
        if (!raw_ || !key) return fallback;
        return ns_gui_json_get_int(ns_gui_req_payload(raw_), key, fallback);
    }

    bool arg_bool(const char *key, bool fallback = false) const noexcept {
        if (!raw_ || !key) return fallback;
        return ns_gui_json_get_bool(ns_gui_req_payload(raw_), key, fallback ? 1 : 0) != 0;
    }

    double arg_double(const char *key, double fallback = 0.0) const noexcept {
        if (!raw_ || !key) return fallback;
        return ns_gui_json_get_double(ns_gui_req_payload(raw_), key, fallback);
    }

    Channel create_channel() const noexcept {
        return raw_ ? Channel(ns_gui_req_create_channel(raw_)) : Channel{};
    }

    void emit(const char *event_name, std::string_view data_json = "null") const {
        if (!raw_ || !event_name) return;
        std::string buf(data_json);
        ns_gui_req_emit(raw_, event_name, buf.c_str());
    }

    void resolve(std::string_view raw_json = "null") {
        if (!raw_) return;
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        std::string buf(raw_json);
        ns_gui_req_resolve(r, buf.c_str());
    }

    void resolve_string(std::string_view utf8_str) {
        if (!raw_) return;
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        std::string buf(utf8_str);
        ns_gui_req_resolve_string(r, buf.c_str());
    }

    void resolve_http(int status, std::string_view content_type,
                      const void *body, size_t len) {
        if (!raw_) return;
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        std::string cbuf(content_type);
        ns_gui_req_resolve_http(r, status, cbuf.empty() ? nullptr : cbuf.c_str(), body, len);
    }

    void resolve_http(int status, std::string_view content_type,
                      std::string_view body) {
        resolve_http(status, content_type, body.data(), body.size());
    }

    /* Detaches the raw handle without rejecting (used internally on fallback). */
    NsGuiRequest *release() noexcept {
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        return r;
    }

    void resolve_binary(std::string_view mime, const void *data, size_t len) {
        if (!raw_) return;
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        std::string mbuf(mime);
        ns_gui_req_resolve_binary(r, mbuf.c_str(), data, len);
    }

    void emit_binary(const char *event_name, std::string_view mime,
                     const void *data, size_t len) const {
        if (!raw_ || !event_name) return;
        std::string mbuf(mime);
        ns_gui_req_emit_binary(raw_, event_name, mbuf.c_str(), data, len);
    }

    void reject(std::string_view err_msg) {
        if (!raw_) return;
        NsGuiRequest *r = raw_;
        raw_ = nullptr;
        std::string buf(err_msg);
        ns_gui_req_reject(r, buf.c_str());
    }

private:
    void drop_if_pending() noexcept {
        if (raw_) {
            NsGuiRequest *r = raw_;
            raw_ = nullptr;
            ns_gui_req_reject(r, "request dropped without reply");
        }
    }

    NsGuiRequest *raw_ = nullptr;
};

struct HttpRequest {
    std::string                                      url;
    std::string                                      method;
    std::string                                      body;
    std::vector<std::pair<std::string, std::string>> headers;
};

struct Capabilities {
    bool        allow_external      = true;
    bool        allow_launch        = false;
    bool        allow_fetch         = true;
    bool        allow_file_drop     = true;
    std::string allowed_fetch_hosts;
    std::string allowed_origins;

    NsGuiCapabilities to_c() const noexcept {
        NsGuiCapabilities c;
        ns_gui_capabilities_init(&c);
        c.allow_external      = allow_external ? 1 : 0;
        c.allow_launch        = allow_launch ? 1 : 0;
        c.allow_fetch         = allow_fetch ? 1 : 0;
        c.allow_file_drop     = allow_file_drop ? 1 : 0;
        c.allowed_fetch_hosts = allowed_fetch_hosts.empty() ? nullptr : allowed_fetch_hosts.c_str();
        c.allowed_origins     = allowed_origins.empty() ? nullptr : allowed_origins.c_str();
        return c;
    }
};

struct Config {
    std::string title            = "Northstar GUI";
    std::string url;
    std::string html;
    std::string user_agent;
    std::string shot_path;
    std::string cursor_path;
    int         width            = 1280;
    int         height           = 800;
    double      scale            = 0.0;
    bool        frameless        = false;
    bool        no_round         = false;
    int         drag_height      = 0;
    int         drag_right_inset = 260;
    bool        enable_js        = true;
    bool        allow_launch     = false;
    int         shot_ms          = 4000;

    NsGuiConfig to_c() const noexcept {
        NsGuiConfig c;
        ns_gui_config_init(&c);
        c.title            = title.empty() ? nullptr : title.c_str();
        c.url              = url.empty() ? nullptr : url.c_str();
        c.html             = html.empty() ? nullptr : html.c_str();
        c.user_agent       = user_agent.empty() ? nullptr : user_agent.c_str();
        c.shot_path        = shot_path.empty() ? nullptr : shot_path.c_str();
        c.width            = width;
        c.height           = height;
        c.scale            = scale;
        c.frameless        = frameless ? 1 : 0;
        c.no_round         = no_round ? 1 : 0;
        c.drag_height      = drag_height;
        c.drag_right_inset = drag_right_inset;
        c.enable_js        = enable_js ? 1 : 0;
        c.allow_launch     = allow_launch ? 1 : 0;
        c.shot_ms          = shot_ms;
        c.cursor_path      = cursor_path.empty() ? nullptr : cursor_path.c_str();
        return c;
    }
};

class App {
public:
    using Handler        = std::function<void(Request)>;
    using DispatchFn     = std::function<void()>;
    using CloseHandler   = std::function<bool()>;
    using FileDropHandler= std::function<void(const std::string &)>;
    using ConsoleHandler = std::function<void(const std::string &)>;
    using HttpHandler    = std::function<bool(const HttpRequest &, Request)>;
    using TextCallback   = std::function<void(const std::string &)>;
    using DialogCallback = std::function<void(std::vector<std::string>)>;

    explicit App(const Config &cfg) {
        NsGuiConfig c = cfg.to_c();
        app_ = ns_gui_app_create(&c);
    }

    explicit App(const NsGuiConfig &cfg)
        : app_(ns_gui_app_create(&cfg)) {}

    App(App &&other) noexcept : app_(other.app_) { other.app_ = nullptr; }
    App &operator=(App &&other) noexcept {
        if (this != &other) {
            if (app_) ns_gui_app_destroy(app_);
            app_ = other.app_;
            other.app_ = nullptr;
        }
        return *this;
    }

    App(const App &) = delete;
    App &operator=(const App &) = delete;

    ~App() {
        if (app_) {
            ns_gui_app_destroy(app_);
            app_ = nullptr;
        }
    }

    explicit operator bool() const noexcept { return app_ != nullptr; }
    NsGuiApp *raw() const noexcept { return app_; }

    void set_capabilities(const Capabilities &caps) {
        if (!app_) return;
        NsGuiCapabilities c = caps.to_c();
        ns_gui_app_set_capabilities(app_, &c);
    }

    void bind(std::string_view cmd, Handler handler) {
        if (!app_ || cmd.empty()) return;
        std::string name(cmd);
        if (!handler) {
            ns_gui_app_unbind(app_, name.c_str());
            return;
        }
        auto *box = new Handler(std::move(handler));
        ns_gui_app_bind_ex(app_, name.c_str(), &cmd_trampoline, box, &destroy_fn<Handler>);
    }

    void unbind(std::string_view cmd) {
        if (!app_ || cmd.empty()) return;
        std::string name(cmd);
        ns_gui_app_unbind(app_, name.c_str());
    }

    void add_init_script(std::string_view js) {
        if (!app_ || js.empty()) return;
        std::string buf(js);
        ns_gui_app_add_init_script(app_, buf.c_str());
    }

    void set_http_handler(HttpHandler handler) {
        if (!app_) return;
        if (!handler) {
            ns_gui_app_set_http_handler(app_, nullptr, nullptr, nullptr);
            return;
        }
        auto *box = new HttpHandler(std::move(handler));
        ns_gui_app_set_http_handler(app_, &http_trampoline, box, &destroy_fn<HttpHandler>);
    }

    bool map_folder(std::string_view host, std::string_view utf8_dir) {
        if (!app_ || host.empty() || utf8_dir.empty()) return false;
        std::string h(host), d(utf8_dir);
        return ns_gui_app_map_folder(app_, h.c_str(), d.c_str()) == 0;
    }

    void on_close_requested(CloseHandler handler) {
        if (!app_) return;
        if (!handler) {
            ns_gui_app_on_close_requested(app_, nullptr, nullptr, nullptr);
            return;
        }
        auto *box = new CloseHandler(std::move(handler));
        ns_gui_app_on_close_requested(app_, &close_trampoline, box, &destroy_fn<CloseHandler>);
    }

    void on_file_drop(FileDropHandler handler) {
        if (!app_) return;
        if (!handler) {
            ns_gui_app_on_file_drop(app_, nullptr, nullptr, nullptr);
            return;
        }
        auto *box = new FileDropHandler(std::move(handler));
        ns_gui_app_on_file_drop(app_, &drop_trampoline, box, &destroy_fn<FileDropHandler>);
    }

    void on_console(ConsoleHandler handler) {
        if (!app_) return;
        if (!handler) {
            ns_gui_app_on_console(app_, nullptr, nullptr, nullptr);
            return;
        }
        auto *box = new ConsoleHandler(std::move(handler));
        ns_gui_app_on_console(app_, &console_trampoline, box, &destroy_fn<ConsoleHandler>);
    }

    void enable_watch(bool on) {
        if (app_) ns_gui_app_enable_watch(app_, on ? 1 : 0);
    }

    void enable_dev(bool on) {
        if (app_) ns_gui_app_enable_dev(app_, on ? 1 : 0);
    }

    void eval_result(std::string_view js, TextCallback cb) const {
        if (!app_ || js.empty() || !cb) return;
        std::string buf(js);
        auto *box = new TextCallback(std::move(cb));
        ns_gui_eval_result(app_, buf.c_str(), &text_trampoline, box, &destroy_fn<TextCallback>);
    }

    void dump(std::string_view kind, TextCallback cb) const {
        if (!app_ || kind.empty() || !cb) return;
        std::string buf(kind);
        auto *box = new TextCallback(std::move(cb));
        ns_gui_dump(app_, buf.c_str(), &text_trampoline, box, &destroy_fn<TextCallback>);
    }

    bool dispatch(DispatchFn fn) const {
        if (!app_ || !fn) return false;
        auto *box = new DispatchFn(std::move(fn));
        return ns_gui_dispatch(app_, &dispatch_trampoline, box, &destroy_fn<DispatchFn>) != 0;
    }

    Channel create_channel() const noexcept {
        return app_ ? Channel(ns_gui_channel_create(app_)) : Channel{};
    }

    void emit(const char *event_name, std::string_view data_json = "null") const {
        if (!app_ || !event_name) return;
        std::string buf(data_json);
        ns_gui_emit(app_, event_name, buf.c_str());
    }

    void post_eval(std::string_view js) const {
        if (!app_ || js.empty()) return;
        std::string buf(js);
        ns_gui_post_eval(app_, buf.c_str());
    }

    void eval(std::string_view js) const {
        if (!app_ || js.empty()) return;
        std::string buf(js);
        ns_gui_eval(app_, buf.c_str());
    }

    void navigate(std::string_view url) const {
        if (!app_ || url.empty()) return;
        std::string buf(url);
        ns_gui_navigate(app_, buf.c_str());
    }

    void set_html(std::string_view html) const {
        if (!app_) return;
        std::string buf(html);
        ns_gui_set_html(app_, buf.c_str());
    }

    void reload() const { if (app_) ns_gui_reload(app_); }
    void set_zoom(double scale) const { if (app_) ns_gui_set_zoom(app_, scale); }

    void minimize() const { if (app_) ns_gui_minimize(app_); }
    void maximize() const { if (app_) ns_gui_maximize(app_); }
    void restore() const { if (app_) ns_gui_restore(app_); }
    void close() const { if (app_) ns_gui_close(app_); }
    void show() const { if (app_) ns_gui_show(app_); }
    void hide() const { if (app_) ns_gui_hide(app_); }
    void focus() const { if (app_) ns_gui_focus(app_); }
    void center() const { if (app_) ns_gui_center(app_); }
    void set_title(std::string_view t) const {
        if (!app_) return;
        std::string buf(t);
        ns_gui_set_title(app_, buf.c_str());
    }
    void set_size(int w, int h) const { if (app_) ns_gui_set_size(app_, w, h); }
    void get_size(int &w, int &h) const { if (app_) ns_gui_get_size(app_, &w, &h); }
    void set_min_size(int w, int h) const { if (app_) ns_gui_set_min_size(app_, w, h); }
    void set_max_size(int w, int h) const { if (app_) ns_gui_set_max_size(app_, w, h); }
    void set_position(int x, int y) const { if (app_) ns_gui_set_position(app_, x, y); }
    void get_position(int &x, int &y) const { if (app_) ns_gui_get_position(app_, &x, &y); }
    void set_fullscreen(bool fs) const { if (app_) ns_gui_set_fullscreen(app_, fs ? 1 : 0); }
    void set_topmost(bool on) const { if (app_) ns_gui_set_topmost(app_, on ? 1 : 0); }
    void set_resizable(bool on) const { if (app_) ns_gui_set_resizable(app_, on ? 1 : 0); }
    bool set_icon_rgba(const unsigned char *rgba, int w, int h) const {
        return app_ ? (ns_gui_set_icon_rgba(app_, rgba, w, h) != 0) : false;
    }
    double scale() const noexcept { return app_ ? ns_gui_get_scale(app_) : 1.0; }

    std::string clipboard_get_text() const {
        if (!app_) return {};
        char *s = ns_gui_clipboard_get_text(app_);
        if (!s) return {};
        std::string out(s);
        ns_gui_free(s);
        return out;
    }

    bool clipboard_set_text(std::string_view text) const {
        if (!app_) return false;
        std::string buf(text);
        return ns_gui_clipboard_set_text(app_, buf.c_str()) != 0;
    }

    void dialog_open_file(const std::vector<NsGuiFileFilter> &filters,
                          const char *default_location,
                          bool allow_many,
                          DialogCallback cb) const {
        if (!app_ || !cb) return;
        auto *box = new DialogCallback(std::move(cb));
        ns_gui_dialog_open_file(
            app_,
            filters.empty() ? nullptr : filters.data(),
            static_cast<int>(filters.size()),
            default_location,
            allow_many ? 1 : 0,
            &dialog_trampoline, box, &destroy_fn<DialogCallback>);
    }

    void dialog_save_file(const std::vector<NsGuiFileFilter> &filters,
                          const char *default_location,
                          DialogCallback cb) const {
        if (!app_ || !cb) return;
        auto *box = new DialogCallback(std::move(cb));
        ns_gui_dialog_save_file(
            app_,
            filters.empty() ? nullptr : filters.data(),
            static_cast<int>(filters.size()),
            default_location,
            &dialog_trampoline, box, &destroy_fn<DialogCallback>);
    }

    void dialog_open_folder(const char *default_location,
                            bool allow_many,
                            DialogCallback cb) const {
        if (!app_ || !cb) return;
        auto *box = new DialogCallback(std::move(cb));
        ns_gui_dialog_open_folder(
            app_,
            default_location,
            allow_many ? 1 : 0,
            &dialog_trampoline, box, &destroy_fn<DialogCallback>);
    }

    /* Move-friendly helper for capturing move-only ns::Request in dialog lambdas. */
    template <typename Fn>
    void dialog_open_file_move(const std::vector<NsGuiFileFilter> &filters,
                               const char *default_location,
                               bool allow_many,
                               Fn &&cb) const {
        if (!app_) return;
        using FnDec = std::decay_t<Fn>;
        auto *box = new FnDec(std::forward<Fn>(cb));
        ns_gui_dialog_open_file(
            app_,
            filters.empty() ? nullptr : filters.data(),
            static_cast<int>(filters.size()),
            default_location,
            allow_many ? 1 : 0,
            &dialog_fn_trampoline<FnDec>, box, &destroy_fn<FnDec>);
    }

    bool dialog_message(NsGuiMsgBoxKind kind, std::string_view title,
                        std::string_view message) const {
        if (!app_) return false;
        std::string t(title), m(message);
        return ns_gui_dialog_message(app_, kind, t.c_str(), m.c_str()) != 0;
    }

    int dialog_message_ex(NsGuiMsgBoxKind kind, std::string_view title,
                          std::string_view message,
                          const std::vector<NsGuiMsgButton> &buttons,
                          int default_id = 0, int cancel_id = -1) const {
        if (!app_) return cancel_id;
        std::string t(title), m(message);
        return ns_gui_dialog_message_ex(
            app_, kind, t.c_str(), m.c_str(),
            buttons.empty() ? nullptr : buttons.data(),
            static_cast<int>(buttons.size()), default_id, cancel_id);
    }

    int run() { return app_ ? ns_gui_app_run(app_) : 1; }

private:
    template <typename T>
    static void destroy_fn(void *ud) { delete static_cast<T *>(ud); }

    static void cmd_trampoline(NsGuiApp *, NsGuiRequest *raw_req, void *ud) {
        auto *fn = static_cast<Handler *>(ud);
        try {
            (*fn)(Request(raw_req));
        } catch (...) {
        }
    }

    static void dispatch_trampoline(NsGuiApp *, void *ud) {
        auto *fn = static_cast<DispatchFn *>(ud);
        try {
            (*fn)();
        } catch (...) {
        }
    }

    static int close_trampoline(NsGuiApp *, void *ud) {
        auto *fn = static_cast<CloseHandler *>(ud);
        try {
            return (*fn)() ? 1 : 0;
        } catch (...) {
            return 1;
        }
    }

    static void drop_trampoline(NsGuiApp *, const char *path, void *ud) {
        auto *fn = static_cast<FileDropHandler *>(ud);
        try {
            (*fn)(path ? std::string(path) : std::string{});
        } catch (...) {
        }
    }

    static int http_trampoline(NsGuiApp *, const NsGuiHttpRequest *req,
                               NsGuiRequest *handle, void *ud) {
        auto *fn = static_cast<HttpHandler *>(ud);
        HttpRequest hr;
        if (req) {
            hr.url    = req->url ? req->url : "";
            hr.method = req->method ? req->method : "GET";
            if (req->body && req->body_len > 0)
                hr.body.assign(req->body, req->body_len);
            hr.headers.reserve(req->n_headers);
            for (size_t i = 0; i < req->n_headers; ++i) {
                if (req->header_keys && req->header_keys[i])
                    hr.headers.emplace_back(
                        req->header_keys[i],
                        (req->header_vals && req->header_vals[i]) ? req->header_vals[i] : "");
            }
        }
        Request r(handle);
        try {
            if ((*fn)(hr, std::move(r)))
                return 1;
        } catch (...) {
            if (r)
                r.reject("exception in http handler");
            return 1;
        }
        if (r) {
            (void)r.release();
            return 0;
        }
        return 1;
    }

    static void console_trampoline(NsGuiApp *, const char *line, void *ud) {
        auto *fn = static_cast<ConsoleHandler *>(ud);
        try {
            (*fn)(line ? std::string(line) : std::string{});
        } catch (...) {
        }
    }

    static void text_trampoline(NsGuiApp *, const char *text, void *ud) {
        auto *fn = static_cast<TextCallback *>(ud);
        try {
            (*fn)(text ? std::string(text) : std::string{});
        } catch (...) {
        }
    }

    template <typename Fn>
    static void dialog_fn_trampoline(NsGuiApp *, const char *const *paths, int count, void *ud) {
        auto *fn = static_cast<Fn *>(ud);
        try {
            std::vector<std::string> res;
            if (paths && count > 0) {
                res.reserve(static_cast<size_t>(count));
                for (int i = 0; i < count; ++i)
                    if (paths[i]) res.emplace_back(paths[i]);
            }
            (*fn)(std::move(res));
        } catch (...) {
        }
    }

    static void dialog_trampoline(NsGuiApp *, const char *const *paths, int count, void *ud) {
        auto *fn = static_cast<DialogCallback *>(ud);
        try {
            std::vector<std::string> res;
            if (paths && count > 0) {
                res.reserve(static_cast<size_t>(count));
                for (int i = 0; i < count; ++i)
                    if (paths[i]) res.emplace_back(paths[i]);
            }
            (*fn)(std::move(res));
        } catch (...) {
        }
    }

    NsGuiApp *app_ = nullptr;
};

/* Move-only RAII wrapper for SDL3 system tray icon & menu. */
class Tray {
public:
    using ItemFn = std::function<void()>;

    Tray() = default;
    explicit Tray(const App &app, std::string_view tooltip = {})
        : tray_(app.raw() ? ns_gui_tray_create(app.raw(), std::string(tooltip).c_str()) : nullptr) {}

    Tray(Tray &&o) noexcept : tray_(o.tray_) { o.tray_ = nullptr; }
    Tray &operator=(Tray &&o) noexcept {
        if (this != &o) {
            reset();
            tray_ = o.tray_;
            o.tray_ = nullptr;
        }
        return *this;
    }

    Tray(const Tray &) = delete;
    Tray &operator=(const Tray &) = delete;

    ~Tray() { reset(); }

    explicit operator bool() const noexcept { return tray_ != nullptr; }

    void set_tooltip(std::string_view tooltip) {
        if (tray_) ns_gui_tray_set_tooltip(tray_, std::string(tooltip).c_str());
    }

    bool add_item(std::string_view label, ItemFn fn) {
        if (!tray_) return false;
        std::string lbl(label);
        if (!fn) return ns_gui_tray_add_item(tray_, lbl.c_str(), nullptr, nullptr, nullptr) == 0;
        auto *box = new ItemFn(std::move(fn));
        return ns_gui_tray_add_item(tray_, lbl.c_str(), &item_trampoline, box, &destroy_item) == 0;
    }

    void add_separator() {
        if (tray_) ns_gui_tray_add_separator(tray_);
    }

    void reset() noexcept {
        if (tray_) {
            ns_gui_tray_destroy(tray_);
            tray_ = nullptr;
        }
    }

private:
    static void item_trampoline(NsGuiApp *, void *ud) {
        auto *fn = static_cast<ItemFn *>(ud);
        try {
            (*fn)();
        } catch (...) {
        }
    }
    static void destroy_item(void *ud) { delete static_cast<ItemFn *>(ud); }

    NsGuiTray *tray_ = nullptr;
};

} // namespace ns

#endif /* NORTHSTAR_GUI_SDK_HPP */
