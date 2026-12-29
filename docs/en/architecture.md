**English** | [简体中文](../zh-CN/架构与维护.md)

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

| Layer | Windows x64 / x86 | Linux x64 (semi-static / dynamic) |
|---|---|---|
| Window & input | Minimal static SDL3 `3.4.22` (`DIALOG/TRAY=ON`) | Semi-static SDL3 `3.4.22` (`WAYLAND/X11_SHARED` + `DIALOG/TRAY/OFFSCREEN=ON`) or system `libsdl3-dev` |
| Text backend | DirectWrite + Cairo Win32 (zero font-stack DLLs) | `web-text-lib` + Fontconfig / FreeType / HarfBuzz (`fribidi`/`libthai`/`libseccomp` static in semi-static mode) |
| `host.fetch()` | Dynamic `winhttp.dll` (stripped by `-Dhttp_backend=none`) | Runtime `dlopen("libcurl.so.4")` (stripped by `-Dhttp_backend=none`) |
| Frameless & menu | `WM_NCLBUTTONDOWN` + native menu + DWM rounded shadow | `startDrag()` on X11, `--drag-height` on Wayland; zero-GTK Cairo popup menu |

- In `offline` builds, the engine itself (`net.c`) performs **no direct network I/O**. App HTTP uses `system`, compile-time `none`, or a custom `ns_gui_app_set_http_handler()`.
- Licensed under **`GPL-3.0-or-later`**: statically linking `libnorthstar_gui_sdk.a` / `libnorthstar_gui_headless.a` subjects the host to GPL-3.0; proprietary hosts should invoke `northstar-gui` as a separate process over IPC.

## 3. Measured Verification Status

| Metric | Windows x64 | Windows x86 | Linux x64 (WSL2 Ubuntu 26.04) |
|---|---|---|---|
| Binary (GCC `-Os`) | `11.45 MiB` (`12,009,984 B`) | `11.57 MiB` (`12,130,304 B`) | Semi-static `8.88 MiB` (`9,312,776 B`); dynamic `7.18 MiB` |
| Static SDL3 | `5.05 MiB` | `3.14 MiB` | `4.95 MiB` (semi-static) |
| Static / MSVC SDK | `sdk` `24.67 MiB` / `headless` `19.48 MiB`; DLL `11.38`/`10.16 MiB` (`.lib` verified MSVC x64) | `sdk` `19.99 MiB` / `headless` `16.74 MiB`; DLL `11.50`/`10.24 MiB` (`.lib` verified MSVC x86) | `sdk` `19.44 MiB` / `headless` `14.36 MiB` |
| Dependency closure | **0 third-party DLLs**, GUI `00000002` | **0 third-party DLLs**, GUI `00000002` | Semi-static **11** system `DT_NEEDED`, no missing |
| Upstream source check | `0 hooks` + `2` patches, 299 identical | Same | `0 hooks` + `2` patches, 301 identical |
| Unit tests | `sdk_units` **`43/43`**, `headless_multi` **`11/11`** | `sdk_units` **`43/43`**, `headless_multi` **`11/11`** | `sdk_units` **`44/44`**, `headless_multi` **`11/11`** |
| Baseline MD5 | `97F93B16FC6E2D9FF15CDA033F3B6516` | `97F93B16FC6E2D9FF15CDA033F3B6516` | `72ABF09FA01D9E04CD5216B5573E1AFC` |
| Key gates | ClearType 5-scale, live dirty blit, UTF-8/JS, `--shot` anti-hang, DX CLI, C/C++17 demos | ClearType 5-scale, UTF-8/JS, `--shot` anti-hang, 6 C/C++17 demos | FreeType AA 5-scale, WSLg dirty blit, UTF-8/JS, `--shot` anti-hang, DX CLI, `pkg-config` link |

**Known limitations**: upstream lacks `background-clip: text` and `backdrop-filter: blur(...)`; no Chromium-style DevTools GUI, multi-window manager, or auto-updater; `offline` disables audio/video/WebGL/PDF.js/WASM by default; Docker and `ibus`/`fcitx5` are not installed locally in WSL2 (`Dockerfile.ubuntu2404` is built via CI, and Linux CJK IME candidate UI awaits manual verification).

## 4. Upgrading `upstream/`

```bash
git submodule status
git -C upstream fetch --depth 1 origin main && git -C upstream checkout FETCH_HEAD
python3 scripts/build.py --fetch-subprojects
```

1. Diff `meson.options`, `meson.build`, `src/meson.build`, `overlay/patches/*.patch`, and `offline_net_shim.c` / `gio_shim.c`.
2. Rehearse with `--no-md5-gate` on both platforms (`--verify --export-sdk`); once visually confirmed, update `EXPECT_MD5` / `EXPECT_MD5_LINUX` in `scripts/build.py` and the table above, then re-run without `--no-md5-gate`.
3. To roll back, run `git -C upstream checkout <old-sha>`.
