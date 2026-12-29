/* Multi-instance headless integration test:
 *   1. Two concurrent NsGuiHeadless instances with distinct HTML do not clobber
 *      each other's memory HTML.
 *   2. Freeing instance #1 leaves instance #2 cleanly reloadable.
 *   3. Password <input type="password"> reports caret_rect with secret == 1.
 *   4. Incremental DOM update produces a valid frame.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "northstar_gui_headless.h"

#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s\n", msg); \
        g_fails++; \
    } \
} while (0)

int
main(void)
{
    const char *html1 =
        "<!doctype html><meta charset='utf-8'><title>InstOne</title>"
        "<body style='margin:0;padding:0'><input id='pw' type='password' style='position:fixed;left:10px;top:10px;width:200px;height:36px' /></body>";
    const char *html2 =
        "<!doctype html><meta charset='utf-8'><title>InstTwo</title>"
        "<body><div id='d'>Two</div></body>";

    NsGuiHeadless *h1 = ns_gui_headless_create(640, 360, 1.0);
    NsGuiHeadless *h2 = ns_gui_headless_create(640, 360, 1.0);
    CHECK(h1 && h2, "created two concurrent headless instances");

    CHECK(ns_gui_headless_set_html(h1, html1) == 0, "h1 set_html");
    CHECK(ns_gui_headless_set_html(h2, html2) == 0, "h2 set_html");

    NsGuiHeadlessFrame f1, f2;
    CHECK(ns_gui_headless_render(h1, &f1, 5000) == 1, "h1 initial render");
    CHECK(ns_gui_headless_render(h2, &f2, 5000) == 1, "h2 initial render");

    const char *t1 = ns_gui_headless_get_title(h1);
    const char *t2 = ns_gui_headless_get_title(h2);
    CHECK(t1 && strcmp(t1, "InstOne") == 0, "h1 kept its own title");
    CHECK(t2 && strcmp(t2, "InstTwo") == 0, "h2 kept its own title");

    /* Click password field in h1 and check caret secret flag */
    ns_gui_headless_inject_mouse_down(h1, 60, 28, 0, 0, 1);
    ns_gui_headless_inject_mouse_up(h1, 60, 28);
    ns_gui_headless_inject_text(h1, "abc");
    (void)ns_gui_headless_render(h1, &f1, 800);
    int cx = 0, cy = 0, ch = 0, secret = 0;
    int has_caret = ns_gui_headless_get_caret_rect(h1, &cx, &cy, &ch, &secret);
    printf("[headless-test] h1 caret=%d(%d,%d,%d secret=%d)\n", has_caret, cx, cy, ch, secret);
    CHECK(has_caret == 1 && secret == 1, "password field reports secret=1");

    /* Free h1, verify h2 still has its own isolated mem HTML on reload */
    ns_gui_headless_free(h1);
    ns_gui_headless_eval(h2, "document.title='InstTwoReloaded';document.getElementById('d').textContent='Updated';");
    int got2 = ns_gui_headless_render(h2, &f2, 1500);
    printf("[headless-test] h2 update rc=%d full_dmg=%d n_dmg=%d title='%s'\n",
           got2, got2 == 1 ? f2.full_damage : -1, got2 == 1 ? f2.n_damage : -1,
           ns_gui_headless_get_title(h2));
    CHECK(got2 == 1 && strcmp(ns_gui_headless_get_title(h2), "InstTwoReloaded") == 0,
          "h2 stayed alive after h1 freed");

    /* Verify DX eval_result & diagnostic dump APIs */
    char *ev = ns_gui_headless_eval_result(h2, "String(20 + 22)", 2000);
    CHECK(ev && strstr(ev, "42") != NULL, "headless eval_result returns value");
    ns_gui_headless_free_string(ev);

    char *dom = ns_gui_headless_dump(h2, "dom", 2000);
    CHECK(dom && strstr(dom, "Updated") != NULL, "headless dump dom contains updated text");
    ns_gui_headless_free_string(dom);

    ns_gui_headless_free(h2);
    printf("[headless-test] %d checks run, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
