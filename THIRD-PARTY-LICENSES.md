# Third-Party Licenses & Notices

This project (**Northstar GUI / Northstar GUI**) is licensed under the
**GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**; see
[`LICENSE`](LICENSE).

It is an independent cross-platform shell and embedding SDK built on top of
the upstream **Northstar Web Browser** (`GPL-3.0-or-later`):
<https://github.com/nordstjernen-web/northstar-web-browser>

## Key Third-Party Dependencies

| Component | License | Role |
|---|---|---|
| Northstar Web Browser (`upstream/`) | GPL-3.0-or-later | HTML / CSS / Layout / Paint / JS browser engine |
| SDL3 (`libsdl-org/SDL`) | zlib License | Cross-platform windowing, events, HiDPI & IME shell |
| Cairo (`cairographics.org`) | LGPL-2.1-or-later / MPL-1.1 | 2D vector rendering backend |
| GLib / GObject / GIO | LGPL-2.1-or-later | Core utilities and object system |
| QuickJS (`bellard/quickjs`) | MIT | JavaScript engine |
| lexbor (`lexbor/lexbor`) | Apache-2.0 (+ BSD-2-Clause strtod) | HTML/CSS/URL parser |
| Wuffs (`google/wuffs`) | Apache-2.0 | Memory-safe image decoders |
| web-text-lib (`upstream/src/web-text-lib`) | LGPL-2.1-or-later | Linux/macOS text shaping & layout (Pango fork) |
| Pixman / libpng / zlib / PCRE2 / libffi | MIT / libpng / zlib / BSD | Static support libraries (Windows) |

For the complete upstream notice text covering all bundled and dynamically
linked browser dependencies, see [`upstream/THIRD-PARTY-LICENSES.md`](upstream/THIRD-PARTY-LICENSES.md).

## Embedding / Static SDK Note

Because `libnorthstar_gui_sdk.a` statically links the `GPL-3.0-or-later`
engine, any executable that links it directly is subject to the terms of
GPLv3. Proprietary host applications that wish to remain closed-source should
run `northstar-gui` as a separate process and communicate via IPC rather than
linking the static archive.
