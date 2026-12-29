/* Northstar GUI Headless Snapshot Demo — zero SDL3, zero OS window.
 *
 * Links against libnorthstar_gui_headless.a (exported by --export-sdk).
 * Demonstrates:
 *   1. Creating an offscreen HTML/CSS/JS renderer
 *   2. Injecting synthetic mouse click + UTF-8 text input
 *   3. Inspecting same-process caret rect & damage rects (no JS roundtrip)
 *   4. Exporting the rendered frame as a PNG image
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "northstar_gui_headless.h"

#include <stdio.h>
#include <stdlib.h>

static const char *DEMO_HTML =
    "<!doctype html><meta charset='utf-8'>"
    "<title>Headless Snapshot Demo</title>"
    "<style>"
    "*{box-sizing:border-box;}"
    "body{margin:0;padding:36px;background:#0f172a;color:#e2e8f0;"
    "font-family:\"Microsoft YaHei\",\"Noto Sans CJK SC\",sans-serif;}"
    ".card{background:#1e293b;border:1px solid #334155;border-radius:14px;padding:24px;max-width:680px;}"
    "h1{margin:0 0 8px;font-size:26px;color:#fbbf24;}"
    "p{margin:0 0 18px;color:#94a3b8;font-size:15px;line-height:1.5;}"
    ".input-row{margin:0 0 16px;}"
    "input{display:block;width:100%;height:46px;padding:0 14px;font-size:16px;border-radius:8px;"
    "border:1px solid #475569;background:#0f172a;color:#f8fafc;}"
    ".badge{display:inline-block;padding:6px 12px;border-radius:999px;"
    "background:#065f46;color:#6ee7b7;font-size:13px;}"
    "</style>"
    "<div class='card'>"
    "<h1>Northstar GUI Headless (Zero SDL3)</h1>"
    "<p>Offscreen HTML/CSS/JS rendering with synthetic input injection and incremental damage rects.</p>"
    "<div class='input-row'><input id='box' placeholder='Waiting for synthetic input...' /></div>"
    "<div class='badge' id='status'>ready</div>"
    "</div>"
    "<script>"
    "document.getElementById('box').addEventListener('input',function(e){"
    "document.getElementById('status').textContent='typed: '+e.target.value;"
    "});"
    "</script>";

int
main(int argc, char **argv)
{
    const char *out_png = (argc > 1 && argv[1][0]) ? argv[1] : "headless-snapshot.png";

    NsGuiHeadless *hl = ns_gui_headless_create(960, 480, 1.0);
    if (!hl) {
        fprintf(stderr, "[headless] create failed\n");
        return 1;
    }

    if (ns_gui_headless_set_html(hl, DEMO_HTML) != 0) {
        fprintf(stderr, "[headless] set_html failed\n");
        ns_gui_headless_free(hl);
        return 2;
    }

    NsGuiHeadlessFrame fr;
    int got = ns_gui_headless_render(hl, &fr, 5000);
    if (got <= 0) {
        fprintf(stderr, "[headless] initial render failed (rc=%d)\n", got);
        ns_gui_headless_free(hl);
        return 3;
    }
    printf("[headless] frame #1: %dx%d full_damage=%d n_damage=%d title='%s'\n",
           fr.width, fr.height, fr.full_damage, fr.n_damage,
           ns_gui_headless_get_title(hl));

    /* Inject synthetic click into the <input> box and type UTF-8 text. */
    ns_gui_headless_inject_mouse_down(hl, 180, 175, 0, 0, 1);
    ns_gui_headless_inject_mouse_up(hl, 180, 175);
    ns_gui_headless_inject_text(hl, "Hello 无头渲染!");

    /* Pump & render incremental update. */
    int rc_snap = ns_gui_headless_snapshot_png(hl, out_png, 500);
    if (rc_snap != 0) {
        fprintf(stderr, "[headless] snapshot_png failed (rc=%d)\n", rc_snap);
        ns_gui_headless_free(hl);
        return 4;
    }

    int cx = 0, cy = 0, ch = 0, secret = 0;
    int has_caret = ns_gui_headless_get_caret_rect(hl, &cx, &cy, &ch, &secret);
    int sx = 0, sy = 0, pw = 0, ph = 0;
    ns_gui_headless_get_scroll_state(hl, &sx, &sy, &pw, &ph);
    printf("[headless] wrote %s | caret=%d(%d,%d,%d secret=%d) scroll=(%d,%d) page=%dx%d\n",
           out_png, has_caret, cx, cy, ch, secret, sx, sy, pw, ph);

    ns_gui_headless_free(hl);
    return 0;
}
