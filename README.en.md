[简体中文](README.md) | **English**

# Northstar GUI

A lightweight, cross-platform HTML/CSS/JS desktop GUI shell and C/C++17 SDK built on [Northstar](https://github.com/nordstjernen-web/northstar-web-browser).

## Highlights

- **Tiny binaries, 6-platform CI verified**: Windows x64 `11.46 MiB` / arm64 `10.14 MiB` (x86 local `11.57 MiB`) with **0 third-party DLLs**; Linux x64 `8.65 MiB` / arm64 `9.03 MiB` semi-static (11 system `DT_NEEDED`, `GLIBC <= 2.38`); macOS arm64 `7.05 MiB` / x64 `7.14 MiB` (relocatable `.app` via `scripts/bundle_macos.py`). No WebView2 or Chromium runtime required.
- **In-process controllable engine**: raw BGRA framebuffer, cross-frame merged dirty rects, focusless input injection, deterministic PNG snapshots, and in-process caret/scroll probes.
- **Zero-SDL3 headless SDK**: standalone `libnorthstar_gui_headless.a` / `.dll` for embedding into game engines, compositors, or CI screenshot services.
- **Multi-toolchain SDK**: pure C11 ABI + header-only C++17 RAII wrapper with CMake / `pkg-config`, plus **Windows MSVC / FFI-ready DLL + `.lib`** (verified with `cl.exe` x64 & x86).
- **Read-only upstream**: `upstream/` stays a clean Git submodule; all adaptations live in `overlay/` and 2 minimal patches.
- **Secure & developer-friendly**: capability allowlist, pluggable HTTP provider (`system` / `none` / custom handler), and `--watch` / `--dev` / `--eval=` / `--dump=` / `--repl`.

## Quick Start

```bash
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git

# After installing system packages (see docs/en/building.md), one command bootstraps, builds, verifies, and exports the SDK
python3 scripts/build.py --bootstrap --target=offline --verify --export-sdk
```

## Documentation

- [`docs/README.md`](docs/README.md) — Bilingual index
- English: [`architecture`](docs/en/architecture.md) · [`building`](docs/en/building.md) · [`sdk-guide`](docs/en/sdk-guide.md)
- 简体中文：[`架构、状态与维护`](docs/zh-CN/架构与维护.md) · [`构建与命令行`](docs/zh-CN/构建与命令行.md) · [`SDK 使用指南`](docs/zh-CN/SDK使用指南.md)
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — Contribution guidelines

## License

`GPL-3.0-or-later` (see [`LICENSE`](LICENSE) and [`THIRD-PARTY-LICENSES.md`](THIRD-PARTY-LICENSES.md)). Static SDK linking is subject to GPLv3; proprietary hosts should invoke `northstar-gui` as a separate process over IPC.
