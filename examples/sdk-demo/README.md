# Northstar GUI SDK 独立示例工程

本目录是 `python scripts/build.py --target=offline --export-sdk` 导出的工程模板（已从 `scripts/build.py` 的内嵌字符串拆出，方便直接阅读与维护）。

导出后在 `dist/` 下生成平级的 `sdk/` 与 `sdk-demo/`（`sdk-demo` 自动探测 `sdk/` 或 `../sdk/`，也支持通过 `NS_SDK_ROOT` 覆盖）：

```text
dist/
├── sdk/
│   ├── include/
│   │   ├── northstar_gui_sdk.h       # SDK v1.2.0 纯 C ABI 头文件
│   │   ├── northstar_gui_sdk.hpp     # 仅头文件 C++17 RAII 封装
│   │   └── northstar_gui_headless.h  # 零 SDL3 离屏 SDK 纯 C ABI 头文件
│   ├── cmake/NorthstarGui/NorthstarGuiConfig.cmake
│   └── lib/<arch>/
│       ├── libnorthstar_gui_sdk.a      # 桌面合并静态库（含 SDL3 / Cairo / GLib / QuickJS / lexbor / wuffs）
│       └── libnorthstar_gui_headless.a # 零 SDL3 离屏合并静态库（供引擎内嵌 / CI 快照）
└── sdk-demo/
    ├── src/
    │   ├── main.cpp                       # C++17 示例（同步路由 + 异步线程 + Channel + 对话框 + dispatch + 生命周期）
    │   └── main_c_minimal.c               # 纯 C11 最小参考示例
    ├── web/index.html                     # 前端演示页面
    ├── assets/app.ico & app.rc            # 应用图标资源
    ├── build.bat                          # 一键编译：build.bat [x64|x86] [cpp|c]
    └── CMakeLists.txt                     # CMake 工程（按指针位宽自动匹配 x64/x86 库）
```

## 导出与编译（Windows）

```powershell
# 1. 导出 x64 静态 SDK（dist/sdk/）与示例工程（dist/sdk-demo/）
#    注意：静态 SDK 需使用非 LTO（GCC）COFF 归档，build.py 会在 --export-sdk 时自动关闭 --lto
python scripts/build.py --target=offline --export-sdk

# 2. 进入导出目录编译运行
cd dist\sdk-demo
.\build.bat x64        # C++17 -> build\x64\sdk-demo.exe
.\build.bat x64 c      # C11   -> build\x64\sdk-demo-c.exe
```

> **说明**：
> - `x64` 与 `x86` 均已在 SDL3 3.4.22 上验证通过（推荐直接使用 `python scripts/build.py --bootstrap --target=offline --arch=x86 --export-sdk` 自动拉取并构建 `sdl3-x86` 与 `x86-prefix` 静态 `pixman`/`libpng`/`cairo`）。
> - 工具链默认探测 `C:\msys64\ucrt64\bin`（可通过环境变量 `NS_UCRT` / `NS_MINGW32` 覆盖）。
> - **无头离屏示例**：不需要窗口与 SDL3 时，可参见 [`../sdk-headless-snapshot/`](../sdk-headless-snapshot/README.md) 与 [`../sdk-offscreen-texture/`](../sdk-offscreen-texture/README.md)（链接 `libnorthstar_gui_headless.a`，Windows x64 示例体积 `10.50 MiB`）。
> - **Linux 与包管理**：Linux 下执行 `python3 scripts/build.py --target=offline --semi-static --export-sdk` 会同步导出 `dist/sdk/lib/linux-x64/`、`NorthstarGuiConfig.cmake` 与 `pkg-config` `.pc` 文件。
> - **许可证提示**：静态链接 `libnorthstar_gui_sdk.a` 或 `libnorthstar_gui_headless.a` 的可执行文件受 `GPL-3.0-or-later` 条款约束；闭源宿主应通过独立进程 IPC 调用 `northstar-gui.exe`。
