**English** | [简体中文](../zh-CN/%E6%9E%B6%E6%9E%84%E4%B8%8E%E7%BB%B4%E6%8A%A4.md)

# Architecture, Status & Maintenance

Northstar GUI is a lightweight cross-platform HTML/CSS/JS desktop shell and C/C++17 static SDK built on top of the read-only upstream **Northstar `1.0.35-dev`** snapshot (`upstream/` Git submodule, pinned at `5902bb12`).

## 1. Source Isolation & Modules

```text
upstream/  (Git submodule, read-only)
   + overlay/ (shell, PAL, SDK, DirectWrite backend, offline shims, Meson overrides)
   + overlay/patches/ (minimal incremental patches applied only to the staged tree)
   ↓ synthesized by scripts/build.py
build/stage/ (temporary build tree, gitignored)
```

- Build gates verify that every upstream `.c/.h` file in `build/stage/` matches `upstream/` byte-for-byte (currently `0 hooks` + `2` patches: `0001-layout-password-anchor-pos.patch`, `0002-libnorthstar-init-script.patch`).

| Path | Responsibility |
|---|---|
| `overlay/src/lite/lite_app.c` | SDL3 window/events/IME/drop/clipboard, native dialogs & tray, partial dirty-rect blit, custom scrollbars, zero-GTK Linux Cairo context menu & default icon, X11 drag, `--watch`/`--dev`/`--repl` |
| `overlay/src/lite/lite_view.c` | Main/engine thread async bridge, BGRA double buffer, cross-frame merged `damage_rects[]`, `OP_EVAL`, and `OP_DUMP` (sanitized with `g_utf8_make_valid()`) |
| `overlay/src/lite/lite_host.c` | `window.host` router, `NsGuiCapabilities` allowlist, `ns_gui_dispatch`, `NsGuiChannel`, pluggable HTTP provider (`system` / `none`) |
| `overlay/src/lite/lite_headless.c` | Zero-SDL3 offscreen rendering backend (in-memory HTML, direct input injection, probes, PNG snapshots) |
| `overlay/src/lite/platform/` | Win32 / POSIX abstraction (process init, self-exe path, `openExternal`, `posix_spawn`) |
| `overlay/src/text_dwrite/` | Windows DirectWrite + Cairo Win32 ClearType RGB (skips `U+FFFC` placeholders) |
| `overlay/src/offline_net_shim.c` | `offline` transport shim (per-instance in-memory HTML, `asset_handler`, traversal & symlink/reparse-point-safe `map_folder`) |

## 2. Platform, Network & Licensing Boundaries

| Layer | Windows x64 / x86 / arm64 | Linux x64 / arm64 (semi-static / dynamic) | macOS arm64 / x64 |
|---|---|---|---|
| Window & input | Minimal static SDL3 `3.4.22` (`DIALOG/TRAY=ON`) | Semi-static SDL3 `3.4.22` (`WAYLAND/X11_SHARED` + `DIALOG/TRAY/OFFSCREEN=ON`) or system `libsdl3-dev` | Homebrew / tarball `SDL3` (CI headless defaults to `SDL_VIDEODRIVER=dummy`) |
| Text backend | DirectWrite + Cairo Win32 (zero font-stack DLLs) | `web-text-lib` + Fontconfig / FreeType / HarfBuzz (`fribidi`/`libthai`/`libseccomp` static in semi-static mode) | `web-text-lib` + Fontconfig / FreeType / HarfBuzz / FriBidi |
| `host.fetch()` | Dynamic `winhttp.dll` (stripped by `-Dhttp_backend=none`) | Runtime `dlopen("libcurl.so.4")` (stripped by `-Dhttp_backend=none`) | Runtime `dlopen("libcurl.dylib")` (stripped by `-Dhttp_backend=none`) |
| Frameless & menu | `WM_NCLBUTTONDOWN` + native menu + DWM rounded shadow | `startDrag()` on X11, `--drag-height` on Wayland; zero-GTK Cairo popup menu | `scripts/bundle_macos.py` ad-hoc signed `.app` (Apple notarization not included) |

- In `offline` builds, the engine itself (`net.c`) performs **no direct network I/O**. App HTTP uses `system`, compile-time `none`, or a custom `ns_gui_app_set_http_handler()`.
- Licensed under **`GPL-3.0-or-later`**: statically linking `libnorthstar_gui_sdk.a` / `libnorthstar_gui_headless.a` subjects the host to GPL-3.0; proprietary hosts should invoke `northstar-gui` as a separate process over IPC.

## 3. Measured Verification Status

| Metric | Windows x64 / arm64 (CI) | Linux x64 / arm64 (CI 24.04) | macOS arm64 / x64 (CI) |
|---|---|---|---|
| Binary | `11.46 MiB` / `10.14 MiB` | `8.65 MiB` / `9.03 MiB` (semi-static) | `7.05 MiB` / `7.14 MiB` |
| Static / shared SDK | `sdk` `24.66`/`22.78 MiB`; `headless` `19.48`/`18.91 MiB`; DLL `11.39`/`10.08 MiB` (x64 MSVC verified) | `sdk` `18.80`/`20.05 MiB`; `headless` `14.28`/`15.17 MiB` (real C11/C++17 link) | `sdk` `10.81`/`10.99 MiB`; `headless` `10.71`/`10.89 MiB` (x64 `.app` `18.86 MiB`) |
| Dependency closure | **0 third-party DLLs**, GUI `00000002` | **11** system `DT_NEEDED`, `GLIBC <= 2.38` | `otool -L` **11 dylibs** (`.app` 23 bundled dylibs, ad-hoc signed) |
| Unit tests | `sdk_units` **`43/43`** (`system`/`none`) | `sdk_units` **`44/44`**, `headless_multi` **`11/11`** | `sdk_units` **`44/44`**, `headless_multi` **`11/11`** |
| Baseline MD5 | `97F93B16FC6E2D9FF15CDA033F3B6516` | `72ABF09FA01D9E04CD5216B5573E1AFC` | arm64 `9CC04524...` / x64 `0C57CD40...` |

*(Note: Windows x86 `MINGW32` is also CI-green at `10.99 MiB`, 0 third-party DLLs, `sdk` `19.65 MiB` / `headless` `16.40 MiB` / DLL `10.92 MiB`, `sdk_units 43/43` (`system`/`none`), identical MD5 `97F93B16FC6E2D9FF15CDA033F3B6516`, and MSVC x86 `.lib` verified; `scripts/build_cairo_nofont.py --arch=x86` automatically builds static `glib-2.82.5` and fetches header-only `libpsl`/`curl` from SHA-256-verified official sources when omitted by MSYS2.)*

**Known limitations**: upstream lacks `background-clip: text` and `backdrop-filter: blur(...)`; no Chromium-style DevTools GUI, multi-window manager, or auto-updater; `offline` disables audio/video/WebGL/PDF.js/WASM by default; real-desktop Linux `IBus`/`Fcitx5` + Cairo menu regression, macOS display/Retina inspection, and Apple notarization require native hardware and developer certificates.

## 4. Upgrading `upstream/`

```bash
git submodule status
git -C upstream fetch --depth 1 origin main && git -C upstream checkout FETCH_HEAD
python3 scripts/build.py --fetch-subprojects
```

1. Diff `meson.options`, `meson.build`, `src/meson.build`, `overlay/patches/*.patch`, and `offline_net_shim.c` / `gio_shim.c`.
2. Rehearse with `--no-md5-gate` on both platforms (`--verify --export-sdk`); once visually confirmed, update `EXPECT_MD5` / `EXPECT_MD5_LINUX` in `scripts/build.py` and the table above, then re-run without `--no-md5-gate`.
3. To roll back, run `git -C upstream checkout <old-sha>`.
