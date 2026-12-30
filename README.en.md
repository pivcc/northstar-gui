[简体中文](README.md) | **English**

# Northstar GUI

A lightweight, cross-platform HTML/CSS/JS desktop GUI shell and C/C++17 SDK built on [Northstar](https://github.com/nordstjernen-web/northstar-web-browser).

## Highlights

- **Tiny binaries, 7-platform CI green**: Windows x64 `11.46 MiB` / x86 `10.99 MiB` / ARM64 `10.14 MiB` (**0 third-party DLLs**); Linux x64 `8.65 MiB` / ARM64 `9.03 MiB` semi-static (11 system `DT_NEEDED`, `GLIBC <= 2.38`); macOS ARM64 `7.05 MiB` / x64 `7.14 MiB` (relocatable `.app` bundler).
- **Zero-config startup**: launching with no arguments auto-loads `web/index.html`, `index.html`, or `hello-ui/index.html`, falling back to a built-in welcome page.
- **Cross-platform SDK & FFI**: ships static `.a` and shared libraries (Windows MSVC-ready `.dll`/`.lib`, Linux `.so`, macOS `.dylib`), C11 ABI + C++17 RAII, CMake / `pkg-config`, and zero-SDL3 `headless`.
- **Read-only upstream & rich DX**: `upstream/` stays a clean Git submodule with customizations isolated in `overlay/` and 2 minimal patches; pluggable HTTP provider (`system` / `none` / custom callback) plus `--watch` / `--dev` / `--eval=` / `--dump=` / `--repl`.

## Quick Start (3 Tracks)

### 1. Web UI only (no compiler needed)

Download the **`*-runtime`** archive for your platform from [Releases](https://github.com/pivcc/northstar-gui/releases), extract it, and run:

```bash
# Double-click northstar-gui to open hello-ui/index.html automatically,
# or point at your own page with live reload & console output:
./northstar-gui path/to/index.html --dev
```

*(On macOS, clear quarantine once for the ad-hoc signed app: `xattr -dr com.apple.quarantine NorthstarGUI.app`.)*

### 2. App integration via VS / CMake / FFI (no MSYS2 needed)

Download the **`*-sdk`** archive for your platform:

- **Visual Studio / MSVC (Windows)**: link `sdk/lib/<arch>/northstar_gui_{sdk,headless}.lib` with `/DNS_GUI_USE_SHARED` (see `sdk-demo/`).
- **CMake / `pkg-config` / Python / Rust / Go**: use `NorthstarGuiConfig.cmake`, `pkg-config`, or the shared `.dll` / `.so` / `.dylib` binaries directly.

### 3. Build or customize from source

```bash
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git
# After installing system packages (see docs/en/building.md), bootstrap, build, verify, and export:
python3 scripts/build.py --bootstrap --target=offline --verify --export-sdk
```

## Documentation

- [`docs/README.md`](docs/README.md) — Bilingual index
- English: [`architecture`](docs/en/architecture.md) · [`building`](docs/en/building.md) · [`sdk-guide`](docs/en/sdk-guide.md)
- 简体中文：[`架构、状态与维护`](docs/zh-CN/%E6%9E%B6%E6%9E%84%E4%B8%8E%E7%BB%B4%E6%8A%A4.md) · [`构建与命令行`](docs/zh-CN/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%91%BD%E4%BB%A4%E8%A1%8C.md) · [`SDK 使用指南`](docs/zh-CN/SDK%E4%BD%BF%E7%94%A8%E6%8C%87%E5%8D%97.md)
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — Contribution guidelines

## License

`GPL-3.0-or-later` (see [`LICENSE`](LICENSE) and [`THIRD-PARTY-LICENSES.md`](THIRD-PARTY-LICENSES.md)). Static SDK linking is subject to GPLv3; proprietary hosts should invoke `northstar-gui` as a separate process over IPC.
