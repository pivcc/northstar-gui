[English](../en/sdk-guide.md) | **简体中文**

# SDK 使用指南（v1.3.1）

Northstar GUI 提供两套纯 C11 ABI（零 GLib / Cairo / SDL3 头文件泄露）静态库：

- **桌面应用 SDK**：`northstar_gui_sdk.h` + 仅头文件 C++17 RAII 封装 `northstar_gui_sdk.hpp`（链接 `libnorthstar_gui_sdk.a`）
- **零 SDL3 无头 SDK**：`northstar_gui_headless.h`（链接 `libnorthstar_gui_headless.a`）

执行 `python[3] scripts/build.py --target=offline --export-sdk` 后，头文件、静态库、共享库（Windows `.dll`/`.def`/`.lib`，Linux `.so`，macOS `.dylib`）、`NorthstarGuiConfig.cmake` 与 `pkg-config` `.pc` 文件会输出到 `dist/sdk/`。

- POSIX 上默认 `northstar-gui-{sdk,headless}.pc` 显式链接静态 `.a`；需要动态链接时请改用 `northstar-gui-{sdk,headless}-shared.pc`（自带 `-Wl,-rpath`）或 CMake 的 `NorthstarGui::sdk_shared` / `NorthstarGui::headless_shared`。
- Windows 下同时导出示例模板到平级的 `dist/sdk-demo/`，以及可直接供 **MSVC / Rust / C# / Go / Python** 调用的 `northstar_gui_{sdk,headless}.{dll,def,lib}`。

### MSVC（Visual Studio `cl.exe`）直接接入示例

```bat
:: 无头 SDK（C11 / C++17，将 northstar_gui_headless.dll 放到 exe 同级目录）
cl /std:c++17 /EHsc /utf-8 /DNS_GUI_USE_SHARED /I dist\sdk\include main.cpp /link dist\sdk\lib\x64\northstar_gui_headless.lib

:: 桌面 SDK（C++17 GUI 窗口；若使用 CMake，直接链接 NorthstarGui::sdk_shared）
cl /std:c++17 /EHsc /utf-8 /DNS_GUI_USE_SHARED /I dist\sdk\include main.cpp /link dist\sdk\lib\x64\northstar_gui_sdk.lib shell32.lib /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup
```

## 1. 桌面应用 SDK（C / C++17）

### 主要 API 分类

| 类别 | C API（C++17 `ns::App` 提供同名 RAII / Lambda 方法） |
|---|---|
| 生命周期与配置 | `ns_gui_config_init`、`ns_gui_app_create`、`ns_gui_app_run`、`ns_gui_app_destroy`、`ns_gui_run` |
| 主线程调度 | `ns_gui_dispatch(app, fn, ud, destroy)`（线程安全，关闭时自动调 `destroy`） |
| JS ↔ 原生 RPC | `ns_gui_app_bind(_ex)`、`unbind`、`ns_gui_req_cmd/payload/resolve/resolve_string/resolve_binary/reject` |
| 事件与流式通道 | `ns_gui_emit`、`ns_gui_req_emit(_binary)`、`ns_gui_channel_create/req_create_channel/id/send/close/unref` |
| HTTP Provider | `ns_gui_app_set_http_handler`、`ns_gui_req_resolve_http` |
| 注入与虚拟资源 | `ns_gui_app_add_init_script`、`ns_gui_app_set_asset_handler`、`ns_gui_app_map_folder` |
| 权限策略 | `ns_gui_capabilities_init`、`ns_gui_app_set_capabilities`（`allow_external/launch/fetch/file_drop`、`allowed_fetch_hosts`、`allowed_origins`） |
| 导航与调试（DX） | `navigate`、`set_html`、`reload`、`set_zoom`、`eval`、`post_eval`、`eval_result`、`dump`、`on_console`、`enable_watch`、`enable_dev` |
| 窗口与剪贴板 | `minimize/maximize/restore/close/show/hide/focus/center`、`set_title/size/min_size/max_size/position/fullscreen/topmost/resizable/icon_rgba`、`get_size/position/scale`、`clipboard_get/set_text` |
| 回调、对话框与托盘 | `on_close_requested`、`on_file_drop`、`dialog_open_file/save_file/open_folder/message/message_ex`、`ns_gui_tray_*` |
| JSON 与工具 | `ns_gui_json_get_string/int/bool/double`、`ns_gui_strdup/free/version/attach_console` |

### C++17 最小示例（含自定义 HTTP Provider）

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
            return true; // 已接管，可同步或异步回包
        }
        return false; // 未接管：system 模式回退系统 HTTP，none 模式直接 reject
    });
    return app.run();
}
```

### JS 侧 `window.host` API

- 窗口：`minimize()`、`close()`、`startDrag()`
- 系统与网络：`openExternal(url)`、`launch(exe, args)`（默认禁用）、`fetch(url, {method, body, headers})`
- 通信：`call(cmd, payload)`（返回 Promise）、`on(ev, fn)`、`off(ev, fn)`、`once(ev, fn)`、`onChannel(id, onData, onClose)`

## 2. 零 SDL3 无头 SDK（`northstar_gui_headless.h`）

适合嵌入游戏引擎（D3D11/Vulkan/OpenGL/Sokol）、视频合成器或 CI 截图服务，无需创建窗口或链接 SDL3。

- **生命周期与加载**：`create(w, h, scale)`、`free`、`load_url`、`set_html`、`set_init_script`、`map_folder`、`resize`、`set_scale`
- **渲染与快照**：`pump`、`render(hl, &frame, wait_ms)`（返回 `BGRA8888`、`generation`、`full_damage` 与跨帧合并 `damage_rects[]`）、`snapshot_png`
- **无焦点输入直注**：`inject_mouse_move/down/up/drag/wheel`、`inject_key`、`inject_text`
- **同进程探针与诊断**：`eval`、`eval_result`、`dump`（`"dom"|"layout"|"text"|"performance"|"network"`）、`free_string`、`get_caret_rect`（含密码框 `secret`）、`get_scroll_state`、`get_cursor_name`、`get_title`、`is_idle`、`open_failed`

完整可编译 C11 / C++17 示例见 [`examples/sdk-headless-snapshot/`](../../examples/sdk-headless-snapshot/) 与 [`examples/sdk-offscreen-texture/`](../../examples/sdk-offscreen-texture/)。

## 3. 线程与安全约定

- `ns_gui_req_resolve*()`、`ns_gui_req_reject()`、`ns_gui_req_emit*()`、`ns_gui_channel_send/close()`、`ns_gui_dispatch()`、`ns_gui_emit()`、`ns_gui_post_eval()` 均为**线程安全**，可在任意后台线程调用；窗口关闭后的晚到调用会被安全丢弃。
- 窗口控制、对话框、托盘与导航接口须在**主 UI 线程**调用（后台线程请通过 `ns_gui_dispatch()` 切回）。
- `ns_gui_app_set_asset_handler()` 在**引擎线程同步回调**，请勿阻塞等待主 UI 线程。
- `ns_gui_app_set_http_handler()` 在所有 `Capabilities` / URL / host / 请求头校验通过后触发；响应体上限为 `8 MiB`。
