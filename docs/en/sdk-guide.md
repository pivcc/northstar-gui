**English** | [简体中文](../zh-CN/SDK%E4%BD%BF%E7%94%A8%E6%8C%87%E5%8D%97.md)

# SDK Guide (v1.3.0)

Northstar GUI ships two static libraries with pure C11 ABIs (zero GLib / Cairo / SDL3 header leakage):

- **Desktop App SDK**: `northstar_gui_sdk.h` + header-only C++17 RAII wrapper `northstar_gui_sdk.hpp` (link `libnorthstar_gui_sdk.a`)
- **Zero-SDL3 Headless SDK**: `northstar_gui_headless.h` (link `libnorthstar_gui_headless.a`)

Running `python[3] scripts/build.py --target=offline --export-sdk` exports headers, static archives, shared libraries (Windows `.dll`/`.def`/`.lib`, Linux `.so`, macOS `.dylib`), `NorthstarGuiConfig.cmake`, and `pkg-config` `.pc` files into `dist/sdk/`.

- On POSIX, `northstar-gui-{sdk,headless}.pc` links the static `.a` explicitly; use `northstar-gui-{sdk,headless}-shared.pc` (includes `-Wl,-rpath`) or CMake's `NorthstarGui::sdk_shared` / `NorthstarGui::headless_shared` for shared linking.
- On Windows, `--export-sdk` also exports the sibling `dist/sdk-demo/` starter template and **MSVC / Rust / C# / Go / Python-ready** `northstar_gui_{sdk,headless}.{dll,def,lib}` binaries.

### Using from MSVC (`cl.exe`)

```bat
:: Headless SDK (C11 / C++17; place northstar_gui_headless.dll next to your exe)
cl /std:c++17 /EHsc /utf-8 /DNS_GUI_USE_SHARED /I dist\sdk\include main.cpp /link dist\sdk\lib\x64\northstar_gui_headless.lib

:: Desktop SDK (C++17 GUI window; in CMake, link NorthstarGui::sdk_shared)
cl /std:c++17 /EHsc /utf-8 /DNS_GUI_USE_SHARED /I dist\sdk\include main.cpp /link dist\sdk\lib\x64\northstar_gui_sdk.lib shell32.lib /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup
```

## 1. Desktop App SDK (C / C++17)

### API Overview

| Category | C API (C++17 `ns::App` exposes matching RAII / lambda methods) |
|---|---|
| Lifecycle & config | `ns_gui_config_init`, `ns_gui_app_create`, `ns_gui_app_run`, `ns_gui_app_destroy`, `ns_gui_run` |
| Main-thread dispatch | `ns_gui_dispatch(app, fn, ud, destroy)` (thread-safe; calls `destroy` on shutdown) |
| JS ↔ native RPC | `ns_gui_app_bind(_ex)`, `unbind`, `ns_gui_req_cmd/payload/resolve/resolve_string/resolve_binary/reject` |
| Events & channels | `ns_gui_emit`, `ns_gui_req_emit(_binary)`, `ns_gui_channel_create/req_create_channel/id/send/close/unref` |
| HTTP provider | `ns_gui_app_set_http_handler`, `ns_gui_req_resolve_http` |
| Init scripts & assets | `ns_gui_app_add_init_script`, `ns_gui_app_set_asset_handler`, `ns_gui_app_map_folder` |
| Capabilities | `ns_gui_capabilities_init`, `ns_gui_app_set_capabilities` (`allow_external/launch/fetch/file_drop`, `allowed_fetch_hosts`, `allowed_origins`) |
| Navigation & DX | `navigate`, `set_html`, `reload`, `set_zoom`, `eval`, `post_eval`, `eval_result`, `dump`, `on_console`, `enable_watch`, `enable_dev` |
| Window & clipboard | `minimize/maximize/restore/close/show/hide/focus/center`, `set_title/size/min_size/max_size/position/fullscreen/topmost/resizable/icon_rgba`, `get_size/position/scale`, `clipboard_get/set_text` |
| Callbacks, dialogs & tray | `on_close_requested`, `on_file_drop`, `dialog_open_file/save_file/open_folder/message/message_ex`, `ns_gui_tray_*` |
| JSON & helpers | `ns_gui_json_get_string/int/bool/double`, `ns_gui_strdup/free/version/attach_console` |

### Minimal C++17 Example (with Custom HTTP Provider)

```cpp
#include "northstar_gui_sdk.hpp"

int main() {
    ns::Config cfg;
    cfg.title  = "My App";
    cfg.width  = 960;
    cfg.height = 640;
    cfg.html   = R"(<!doctype html><meta charset="utf-8">
      <button onclick="window.host.call('ping', {n: 1}).then(r => alert(r.msg))">Ping</button>
      <script>
        window.host.fetch('https://api.local/hello').then(r => console.log(r.status, r.body));
      </script>)";

    ns::App app(cfg);
    app.bind("ping", [](ns::Request req) {
        int n = req.arg_int("n", 0);
        req.resolve("{\"msg\":\"pong " + std::to_string(n) + "\"}");
    });
    app.set_http_handler([](const ns::HttpRequest &req, ns::Request handle) -> bool {
        if (req.url.find("https://api.local/") == 0) {
            handle.resolve_http(200, "application/json", "{\"ok\":true}");
            return true; // handled; may resolve synchronously or asynchronously
        }
        return false; // unhandled: falls back to system HTTP in system mode, rejects in none mode
    });
    return app.run();
}
```

### JS-Side `window.host` API

- Window: `minimize()`, `close()`, `startDrag()`
- System & network: `openExternal(url)`, `launch(exe, args)` (disabled by default), `fetch(url, {method, body, headers})`
- Messaging: `call(cmd, payload)` (returns a Promise), `on(ev, fn)`, `off(ev, fn)`, `once(ev, fn)`, `onChannel(id, onData, onClose)`

## 2. Zero-SDL3 Headless SDK (`northstar_gui_headless.h`)

Designed for embedding in game engines (D3D11/Vulkan/OpenGL/Sokol), video compositors, or CI screenshot services with no window or SDL3 dependency.

- **Lifecycle & loading**: `create(w, h, scale)`, `free`, `load_url`, `set_html`, `set_init_script`, `map_folder`, `resize`, `set_scale`
- **Rendering & snapshots**: `pump`, `render(hl, &frame, wait_ms)` (returns `BGRA8888`, `generation`, `full_damage`, and cross-frame merged `damage_rects[]`), `snapshot_png`
- **Direct input injection**: `inject_mouse_move/down/up/drag/wheel`, `inject_key`, `inject_text`
- **In-process probes & diagnostics**: `eval`, `eval_result`, `dump` (`"dom"|"layout"|"text"|"performance"|"network"`), `free_string`, `get_caret_rect` (includes password `secret`), `get_scroll_state`, `get_cursor_name`, `get_title`, `is_idle`, `open_failed`

See complete C11 / C++17 examples in [`examples/sdk-headless-snapshot/`](../../examples/sdk-headless-snapshot/) and [`examples/sdk-offscreen-texture/`](../../examples/sdk-offscreen-texture/).

## 3. Threading & Safety Rules

- `ns_gui_req_resolve*()`, `ns_gui_req_reject()`, `ns_gui_req_emit*()`, `ns_gui_channel_send/close()`, `ns_gui_dispatch()`, `ns_gui_emit()`, and `ns_gui_post_eval()` are **thread-safe** and may be called from any background thread; late calls after window destruction are safely dropped.
- Window control, dialog, tray, and navigation functions must run on the **main UI thread** (marshal from worker threads via `ns_gui_dispatch()`).
- `ns_gui_app_set_asset_handler()` runs **synchronously on the engine thread**; do not block waiting on the main UI thread.
- `ns_gui_app_set_http_handler()` fires after all `Capabilities` / URL / host / header checks pass; response bodies are capped at `8 MiB`.
