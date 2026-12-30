**English** | [简体中文](../zh-CN/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%91%BD%E4%BB%A4%E8%A1%8C.md)

# Building & CLI Guide

This repository does **not** commit prebuilt `.a` binaries or build outputs. Every third-party static dependency is downloaded from its official release tarball, SHA-256 verified, and compiled locally under `build/` (gitignored).

```text
build/
├─ deps/          outputs from build_sdl3.py and build_cairo_nofont.py
├─ stage/         synthesized build tree
├─ build-*/       Meson / Ninja build directories
├─ verify-*/      temporary verification gate outputs
└─ *.log / *.ini  configure and build logs
```

## 1. Windows (MSYS2 UCRT64 / MinGW32)

> **Toolchain note**: **building the engine from source** on Windows uses MSYS2 GCC, while `--export-sdk` also emits **MSVC-ready `northstar_gui_{sdk,headless}.{dll,def,lib}`** (`NorthstarGui::sdk_shared` / `NorthstarGui::headless_shared`) so downstream apps can compile and link directly with Visual Studio `cl.exe`.

```bash
# UCRT64 shell (Windows x64)
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-meson mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-glib2 mingw-w64-ucrt-x86_64-pixman \
  mingw-w64-ucrt-x86_64-libpng mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libffi \
  mingw-w64-ucrt-x86_64-pcre2 mingw-w64-ucrt-x86_64-python

# MinGW32 shell (only needed for Windows x86; static pixman/libpng/cairo/glib and libpsl/curl headers are fetched automatically)
pacman -S --needed \
  mingw-w64-i686-gcc mingw-w64-i686-meson mingw-w64-i686-ninja \
  mingw-w64-i686-cmake mingw-w64-i686-pkgconf mingw-w64-i686-zlib \
  mingw-w64-i686-libffi mingw-w64-i686-pcre2 \
  mingw-w64-i686-openssl mingw-w64-i686-sqlite mingw-w64-i686-python
```

### One-Command Build (Recommended)

```powershell
# Clone including the upstream submodule
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git

# Auto-fetch subprojects + build SDL3/Cairo (SHA-256 verified) + build + verify + export SDK
python scripts/build.py --bootstrap --target=offline --opt=s --verify --export-sdk

# Optional 32-bit x86 build
python scripts/build.py --bootstrap --target=offline --arch=x86 --opt=s --verify --export-sdk
```

### Step-by-Step Build (for Debugging Dependencies)

```powershell
python scripts/build.py --fetch-subprojects
python scripts/build_sdl3.py --arch=x64          # or --arch=x86 / --arch=all
python scripts/build_cairo_nofont.py --arch=x64  # or --arch=x86 / --arch=all
python scripts/build.py --doctor --arch=x64      # or --arch=x86 / --arch=all
python scripts/build.py --target=offline --opt=s --verify --export-sdk
```

Options & naming notes:
- `--target=offline`: disables direct networking inside the **rendering engine** (`net.c`), while keeping host-level `window.host.fetch()` enabled by default (`--http-backend=system`).
- `--http-backend=none`: strips built-in `winhttp.dll` / `libcurl` code at compile time (Windows binary has zero `winhttp.dll` references).
- `--lto`: Clang `-Os` + Full LTO + `--icf=safe` minimum-size build (requires Clang/LLD; `--export-sdk` automatically disables `--lto` to emit portable COFF archives).
- `--dist <dir>`: override the output directory without touching `dist/`.

## 2. Linux x64 (Ubuntu 26.04+ / WSL2)

```bash
sudo apt update
sudo apt install -y \
  meson ninja-build cmake gcc g++ pkg-config binutils \
  libglib2.0-dev libcairo2-dev libharfbuzz-dev libfribidi-dev libthai-dev \
  libfontconfig1-dev libfreetype-dev libseccomp-dev \
  libsdl3-dev fonts-noto-cjk \
  libcurl4-openssl-dev libpsl-dev libsqlite3-dev libssl-dev

git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git
python3 scripts/build.py --fetch-subprojects
python3 scripts/build.py --doctor

# Dynamic SDL3 build
python3 scripts/build.py --target=offline --verify --export-sdk --build-root ~/.cache/ns-build
```

### Linux Semi-Static Build (11 System `DT_NEEDED` Entries)

Statically links `libSDL3.a`, `libseccomp`, `fribidi`, and `libthai`, while keeping `glibc` and core desktop libraries dynamic:

```bash
python3 scripts/build_sdl3.py --arch=x64 --build-root ~/.cache/ns-sdl3
python3 scripts/build.py --target=offline --semi-static --verify --export-sdk --build-root ~/.cache/ns-build
```

### Ubuntu 24.04 Release Base (`glibc 2.39`)

Binaries built on newer distros such as Ubuntu 26.04 pull in `GLIBC_2.43` due to 5 `libm` float symbols. Use [`scripts/docker/Dockerfile.ubuntu2404`](../../scripts/docker/Dockerfile.ubuntu2404) (aligned with `overlay/meson.build` minimum versions) to produce a semi-static binary capped at ≤ `GLIBC_2.38`:

```bash
docker build -f scripts/docker/Dockerfile.ubuntu2404 -t northstar-gui-builder:24.04 .
docker run --rm -v "$PWD:/src" -w /src northstar-gui-builder:24.04
```

*(Note: verify this image in CI or on a Linux host with Docker when Docker is unavailable locally.)*

## 3. macOS (arm64 / x64, Homebrew)

```bash
brew install meson ninja cmake pkg-config glib cairo harfbuzz fribidi \
  fontconfig freetype sdl3 curl libpsl openssl@3 sqlite

export PKG_CONFIG_PATH="$(brew --prefix openssl@3)/lib/pkgconfig:$(brew --prefix curl)/lib/pkgconfig:$(brew --prefix sqlite)/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git
python3 scripts/build.py --fetch-subprojects
python3 scripts/build.py --doctor --arch=arm64   # use --arch=x64 on Intel Macs
python3 scripts/build.py --target=offline --arch=arm64 --verify --export-sdk --build-root /tmp/ns-build
python3 scripts/bundle_macos.py --exe /tmp/ns-build/out/build-offline-darwin-arm64/src/lite/northstar-gui --out /tmp/ns-bundle
```

> Note: offline builds pull headers only via `partial_dependency(compile_args: true, includes: true)` from `curl` / `openssl@3` / `libpsl` / `sqlite` without linking those dylibs. Headless CI verification defaults to `SDL_VIDEODRIVER=dummy` on macOS (Homebrew SDL3's `offscreen` driver tries to load EGL/GLES). `bundle_macos.py` recursively copies non-system dylibs, rewrites `@loader_path` install names, and ad-hoc signs the `.app` bundle (Apple notarization not included).

## 4. GitHub Actions Verified Matrix

| Platform | Runner | Status | Binary Size | Dependency Closure | Notes |
| --- | --- | --- | --- | --- | --- |
| Windows x64 | `windows-latest` | ✅ Passing | `11.46 MiB` | 0 third-party DLLs (PE GUI) | MSYS2 UCRT64 GCC + `--http-backend=none` + MSVC `cl.exe` DLL/LIB verified |
| Linux x64 | `ubuntu-latest` + 24.04 Docker | ✅ Passing | `8.65 MiB` | 11 system `DT_NEEDED`, `GLIBC <= 2.38` | Semi-static, SDK `18.80 MiB` / headless `14.28 MiB` |
| Linux arm64 | `ubuntu-24.04-arm` + 24.04 Docker | ✅ Passing | `9.03 MiB` | 11 system `DT_NEEDED`, `GLIBC <= 2.38` | Semi-static, identical MD5 to Linux x64, SDK `20.05 MiB` / headless `15.17 MiB` |
| macOS arm64 | `macos-latest` | ✅ Passing | `7.05 MiB` | 11 dylibs (`otool -L`) | SDK `10.81 MiB` / headless `10.71 MiB`, `11/11` headless + `44/44` units |
| macOS x64 | `macos-15-intel` | ✅ Passing | `7.14 MiB` | 11 dylibs (`otool -L`) | CI uses pip venv `meson` + direct `fribidi`/`SDL3` builds to avoid Intel source cascades |
| Windows x86 | `windows-latest` | ✅ Passing | `10.99 MiB` | 0 third-party DLLs (PE GUI) | MSYS2 `MINGW32` + auto-built static `glib-2.82.5` + header-only `libpsl`/`curl` + MSVC `cl.exe` x86 verified |
| Windows arm64 | `windows-11-arm` | ✅ Passing | `10.14 MiB` | 0 third-party DLLs (PE GUI) | MSYS2 `CLANGARM64`, identical MD5 to x64, SDK `22.78 MiB` / headless `18.91 MiB`, `43/43` units |

## 5. Running Tests & Examples

- Unit tests: [`tests/test_sdk_units.c`](../../tests/test_sdk_units.c) (JSON, Capabilities, `dispatch`, `Channel`, HTTP provider, `offline_net_shim` isolation and traversal checks) and [`tests/test_headless_multi.c`](../../tests/test_headless_multi.c) (multi-instance isolation, password `secret`, `eval_result`, and `dump`). See [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) for exact link commands.
- Examples:
  - `examples/hello-ui/`: zero-build HTML/JS demo you can pass directly to `northstar-gui`;
  - `examples/sdk-demo/`: C/C++17 desktop SDK demo;
  - `examples/sdk-headless-snapshot/`: zero-SDL3 offscreen PNG snapshot demo (C11 and C++17, CMake and `build.bat`);
  - `examples/sdk-offscreen-texture/`: zero-SDL3 BGRA + dirty-rect consumption loop demo (C11 and C++17, CMake on Windows / Linux).

## 6. `northstar-gui` CLI Flags

```text
--url=<url>                Open URL or local path (also accepted as positional argument)
--title=<text>             Initial window title (UTF-8)
--size=<W>x<H>             Initial window size in pixels (default 1280x800)
--scale=<0.5..4.0>         Force DPI scale factor (default: auto-detect)
--js / --no-js             Enable / disable JavaScript (default: enabled)
--ua=<string>              Custom User-Agent
--frameless                Frameless window (Windows supports DWM rounded corners & shadow)
--no-round                 Disable rounded corners under --frameless
--drag-height=<N>          Top draggable strip height (CSS px)
--drag-right-inset=<N>     Right exclusion width for the top drag strip (CSS px)
--allow-launch             Allow window.host.launch() (disabled by default)
--watch                    Watch local .html/.css/.js changes and hot-reload
--console                  Mirror page console.* / JS errors to stderr ([console] prefix)
--dev                      Developer mode (--watch + --console, F5 reload, Ctrl+Shift+D dump)
--dump=<kind>              Headless dump to stdout and exit (dom|layout|text|performance|network)
--eval=<js>                Headless eval JS, print result to stdout and exit (chainable with --dump=)
--repl                     Interactive/piped stdin REPL (.dom .layout .text .perf .net .reload .quit .help or JS)
--shot=<out.png>           Offscreen screenshot and exit (UTF-8 paths; fast non-zero on error)
--shot-ms=<ms>             Wait time in ms before capturing screenshot
--selftest                 Scrollbar and lifecycle self-test
--selftest-interactive     Input / selection / IME caret / window.host end-to-end self-test
--version                  Print engine version
```

Common debug environment variables:
- `NS_PARTIAL_BLIT=0`: disable `SDL_UpdateWindowSurfaceRects()` partial blits and force full-frame presentation.
- `NS_GUI_TRACE=1`: print engine round-trip timing traces to `stderr`.
- `NS_NO_WIN32_MITIGATIONS=1`: disable extra Windows ASLR process mitigations when diagnosing third-party hook conflicts.
