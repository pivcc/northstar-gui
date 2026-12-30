**简体中文** | [English](README.en.md)

# Northstar GUI

基于 [Northstar](https://github.com/nordstjernen-web/northstar-web-browser) 的轻量跨平台 HTML/CSS/JS 桌面 GUI 容器与 C/C++17 SDK。

## 核心亮点

- **极小单文件，6 平台 CI 验证**：Windows x64 `11.46 MiB` / arm64 `10.14 MiB`（x86 本地 `11.57 MiB`）、**0 第三方 DLL**；Linux x64 `8.65 MiB` / arm64 `9.03 MiB` 半静态（11 个系统 `DT_NEEDED`，`GLIBC <= 2.38`）；macOS arm64 `7.05 MiB` / x64 `7.14 MiB`（支持 `scripts/bundle_macos.py` 重定位 `.app`），不依赖 WebView2 或 Chromium 运行时。
- **同进程可控引擎**：原生提供 BGRA 帧缓冲、跨帧合并脏矩形、无焦点输入直注、确定性 PNG 快照与光标/滚动探针。
- **零 SDL3 无头 SDK**：内置独立 `libnorthstar_gui_headless.a` / `.dll`，适合内嵌游戏引擎、视频合成器或 CI 截图服务。
- **开箱即用跨工具链 SDK**：导出纯 C11 ABI + C++17 RAII 封装，附带 CMake / `pkg-config`；Windows 额外提供 **MSVC / FFI 兼容 DLL + `.lib`**（`cl.exe` x64/x86 已实测）。
- **只读上游，极低维护成本**：`upstream/` 保持只读 Git Submodule，本地适配全部收敛在 `overlay/` 与 2 处最小补丁中。
- **安全与 DX 齐备**：内置权限白名单、可插拔 HTTP Provider（`system` / `none` / 自定义回调）、`--watch` / `--dev` / `--eval=` / `--dump=` / `--repl`。

## 快速开始

```bash
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git

# 安装系统依赖后（见 docs/zh-CN/构建与命令行.md），一条命令完成准备、编译、门禁校验与 SDK 导出
python3 scripts/build.py --bootstrap --target=offline --verify --export-sdk
```

## 文档

- [`docs/README.md`](docs/README.md) — 双语文档总入口
- 简体中文：[`架构、状态与维护`](docs/zh-CN/架构与维护.md) · [`构建与命令行`](docs/zh-CN/构建与命令行.md) · [`SDK 使用指南`](docs/zh-CN/SDK使用指南.md)
- English：[`architecture`](docs/en/architecture.md) · [`building`](docs/en/building.md) · [`sdk-guide`](docs/en/sdk-guide.md)
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — 贡献约定

## 许可证

`GPL-3.0-or-later`（详见 [`LICENSE`](LICENSE) 与 [`THIRD-PARTY-LICENSES.md`](THIRD-PARTY-LICENSES.md)）。静态链接 SDK 的宿主须遵循 GPLv3；闭源宿主请通过独立进程 IPC 调用 `northstar-gui`。
