/* Unit tests for Northstar GUI SDK v1.2.0 core behaviors.
 *
 * Tests JSON parsing, Capabilities/allowlist enforcement, dispatch lifecycle,
 * streaming NsGuiChannel ordering, and multi-instance offline_net_shim
 * isolation + path traversal protection.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#endif

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <glib/gstdio.h>

#include "lite_host.h"
#include "northstar_gui_sdk.h"

#define CURL_DISABLE_TYPECHECK 1
#include <curl/curl.h>

extern void ns_offline_set_mem_html(const char *url, const char *html, size_t len);
extern void ns_offline_set_mem_html_ct(const char *url, const char *html, size_t len, const char *ct);
extern void ns_offline_remove_mem_html(const char *url);
extern void ns_offline_clear_mem_html(void);
extern int  ns_offline_map_folder(const char *host, const char *dir);
extern void ns_offline_clear_virtual_maps(void);

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        g_tests_failed++; \
    } \
} while (0)

static void
test_json_helpers(void)
{
    const char *j =
        "{\"s\":\"hello \\\"world\\\" \\u4e2d\\u6587\",\"i\":-42,"
        "\"bt\":true,\"bf\":false,\"d\":3.25,"
        "\"sur\":\"\\uD83D\\uDE00\",\"nest\":{\"k\":\"v\"}}";
    const char *jnul = "{\"nul\":\"a\\u0000b\"}";

    char *s = ns_gui_json_get_string(j, "s");
    CHECK(s && strcmp(s, "hello \"world\" 中文") == 0, "json string unescape + utf8");
    ns_gui_free(s);

    CHECK(ns_gui_json_get_int(j, "i", 99) == -42, "json negative int");
    CHECK(ns_gui_json_get_int(j, "missing", 99) == 99, "json int fallback");
    CHECK(ns_gui_json_get_bool(j, "bt", 0) == 1, "json bool true");
    CHECK(ns_gui_json_get_bool(j, "bf", 1) == 0, "json bool false");
    CHECK(ns_gui_json_get_bool(j, "missing", 1) == 1, "json bool fallback");
    CHECK(fabs(ns_gui_json_get_double(j, "d", -1.0) - 3.25) < 1e-9, "json double");
    CHECK(ns_gui_json_get_string(jnul, "nul") == NULL, "json rejects embedded NUL");

    char *sur = ns_gui_json_get_string(j, "sur");
    CHECK(sur && strcmp(sur, "\xF0\x9F\x98\x80") == 0, "json surrogate pair");
    ns_gui_free(sur);

    CHECK(ns_gui_json_get_string("{bad json", "s") == NULL, "json malformed returns NULL");
    CHECK(ns_gui_json_get_string("{\"a\":1}", "a") == NULL, "json int queried as string returns NULL");
}

static int g_destroy_hits = 0;
static int g_dispatch_order[4];
static int g_dispatch_n = 0;

static void
count_destroy(void *ud)
{
    (void)ud;
    g_destroy_hits++;
}

static void
record_dispatch(NsGuiApp *app, void *ud)
{
    (void)app;
    if (g_dispatch_n < 4)
        g_dispatch_order[g_dispatch_n++] = (int)(gintptr)ud;
}

static void
test_dispatch_and_channel(void)
{
    g_destroy_hits = 0;
    g_dispatch_n = 0;
    LiteHost *h = lite_host_new(NULL, 0, 0);
    CHECK(h != NULL, "lite_host_new");

    CHECK(lite_host_post_dispatch(h, NULL, record_dispatch, (void *)(gintptr)1, count_destroy) == 1, "dispatch #1 queued");
    CHECK(lite_host_post_dispatch(h, NULL, record_dispatch, (void *)(gintptr)2, count_destroy) == 1, "dispatch #2 queued");
    CHECK(lite_host_drain_dispatch(h) == 2, "drain executed 2 items");
    CHECK(g_dispatch_order[0] == 1 && g_dispatch_order[1] == 2, "dispatch FIFO order");
    CHECK(g_destroy_hits == 2, "dispatch destroy called after run");

    /* Queue one item and discard it during shutdown */
    CHECK(lite_host_post_dispatch(h, NULL, record_dispatch, (void *)(gintptr)3, count_destroy) == 1, "dispatch #3 queued");

    /* Channel send + close + send-after-close */
    NsGuiChannel *ch = lite_host_create_channel(h, 1);
    CHECK(ch != NULL && ns_gui_channel_id(ch) > 0, "channel created");
    CHECK(ns_gui_channel_send(ch, "{\"n\":1}") == 1, "channel send while open");
    ns_gui_channel_close(ch);
    CHECK(ns_gui_channel_send(ch, "{\"n\":2}") == 0, "channel send after close returns 0");

    lite_host_shutdown(h);
    CHECK(g_destroy_hits == 3, "shutdown invokes destroy for queued dispatch");
    CHECK(lite_host_post_dispatch(h, NULL, record_dispatch, (void *)(gintptr)4, count_destroy) == 0, "post after shutdown returns 0");
    CHECK(g_destroy_hits == 4, "post after shutdown still invokes destroy");
    CHECK(ns_gui_channel_send(ch, "{\"n\":3}") == 0, "channel send after shutdown returns 0");

    ns_gui_channel_unref(ch);
    lite_host_unref(h);
}

static size_t
buf_write_cb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    GString *s = (GString *)ud;
    g_string_append_len(s, ptr, (gssize)(size * nmemb));
    return size * nmemb;
}

static int
shim_fetch(const char *url, long *out_status, char **out_ct, GString *out_body)
{
    CURL *c = curl_easy_init();
    if (!c) return -1;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, buf_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out_body);
    CURLcode rc = curl_easy_perform(c);
    long st = 0;
    char *ct = NULL;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &st);
        curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &ct);
        if (out_status) *out_status = st;
        if (out_ct) *out_ct = g_strdup(ct ? ct : "");
    }
    curl_easy_cleanup(c);
    return rc == CURLE_OK ? 0 : -1;
}

static void
test_offline_shim_isolation_and_vmap(void)
{
    ns_offline_clear_mem_html();
    ns_offline_clear_virtual_maps();

    ns_offline_set_mem_html("http://northstar.local/a.html", "<h1>A</h1>", 10);
    ns_offline_set_mem_html_ct("http://northstar.local/b.json", "{\"b\":2}", 7, "application/json");
    ns_offline_remove_mem_html("http://northstar.local/a.html");

    long st = 0;
    char *ct = NULL;
    GString *body = g_string_new(NULL);
    CHECK(shim_fetch("http://northstar.local/a.html", &st, &ct, body) != 0, "removed mem html returns error");
    g_free(ct); ct = NULL; g_string_truncate(body, 0);

    CHECK(shim_fetch("http://northstar.local/b.json?x=1", &st, &ct, body) == 0 &&
          st == 200 && strcmp(body->str, "{\"b\":2}") == 0 &&
          ct && strcmp(ct, "application/json") == 0,
          "mem html isolated + query ignored + content_type preserved");
    g_free(ct); ct = NULL; g_string_truncate(body, 0);

    /* Create temp dir for virtual folder mapping tests */
    char *tmp = g_dir_make_tmp("ns-sdk-test-XXXXXX", NULL);
    CHECK(tmp != NULL, "created temp dir");
    if (tmp) {
        char *css_path = g_build_filename(tmp, "app.css", NULL);
        char *dot_path = g_build_filename(tmp, "report..v2.html", NULL);
        g_file_set_contents(css_path, "body{color:red}", 15, NULL);
        g_file_set_contents(dot_path, "<p>ok</p>", 9, NULL);

        CHECK(ns_offline_map_folder("bad/host", tmp) == -1, "map_folder rejects slash in host");
        CHECK(ns_offline_map_folder("appassets", tmp) == 0, "map_folder valid host");

        CHECK(shim_fetch("http://appassets/app.css", &st, &ct, body) == 0 &&
              st == 200 && strcmp(body->str, "body{color:red}") == 0 &&
              ct && strstr(ct, "text/css") != NULL,
              "map_folder serves CSS with real MIME");
        g_free(ct); ct = NULL; g_string_truncate(body, 0);

        CHECK(shim_fetch("http://appassets/report..v2.html", &st, &ct, body) == 0 &&
              st == 200 && strcmp(body->str, "<p>ok</p>") == 0,
              "map_folder allows benign filename with ..");
        g_free(ct); ct = NULL; g_string_truncate(body, 0);

        CHECK(shim_fetch("http://appassets/../secret.txt", &st, &ct, body) != 0,
              "map_folder blocks .. segment traversal");
        g_free(ct); ct = NULL; g_string_truncate(body, 0);

        CHECK(shim_fetch("http://appassets/%2e%2e/secret.txt", &st, &ct, body) != 0,
              "map_folder blocks percent-encoded .. traversal");
        g_free(ct); ct = NULL; g_string_truncate(body, 0);

        CHECK(shim_fetch("http://appassets/foo%5cbar", &st, &ct, body) != 0,
              "map_folder blocks encoded backslash");
        g_free(ct); ct = NULL; g_string_truncate(body, 0);

#ifndef _WIN32
        char *sym = g_build_filename(tmp, "escape.txt", NULL);
        if (symlink("/etc/hosts", sym) == 0) {
            CHECK(shim_fetch("http://appassets/escape.txt", &st, &ct, body) == 0 && st == 403,
                  "map_folder blocks POSIX symlink escape");
            g_free(ct); ct = NULL; g_string_truncate(body, 0);
            g_unlink(sym);
        }
        g_free(sym);
#endif
        g_unlink(css_path);
        g_unlink(dot_path);
        g_rmdir(tmp);
        g_free(css_path);
        g_free(dot_path);
        g_free(tmp);
    }

    g_string_free(body, TRUE);
    ns_offline_clear_virtual_maps();
    ns_offline_clear_mem_html();
}

static int   g_http_calls = 0;
static int   g_http_mode = 0; /* 0 = resolve 201, 1 = oversized reject, 2 = fallback */
static char *g_http_last_url = NULL;
static int   g_http_last_n_headers = -1;

static int
fake_http_handler(const NsGuiHttpRequest *req, NsGuiRequest *handle, void *ud)
{
    (void)ud;
    g_http_calls++;
    g_free(g_http_last_url);
    g_http_last_url = g_strdup(req && req->url ? req->url : "");
    g_http_last_n_headers = req ? (int)req->n_headers : -1;
    if (g_http_mode == 2)
        return 0; /* fall back (caller keeps ownership) */
    if (g_http_mode == 1) {
        ns_gui_req_resolve_http(handle, 200, "text/plain", "x", (size_t)9 * 1024 * 1024);
        return 1;
    }
    ns_gui_req_resolve_http(handle, 201, "application/json", "{\"ok\":true}", 11);
    return 1;
}

static void
test_custom_http_provider(void)
{
    g_http_calls = 0;
    g_http_mode = 0;
    g_free(g_http_last_url);
    g_http_last_url = NULL;
    g_http_last_n_headers = -1;

    LiteHostActions acts;
    memset(&acts, 0, sizeof acts);
    acts.http_fetch = fake_http_handler;
    LiteHost *h = lite_host_new(&acts, 0, 0);
    CHECK(h != NULL, "http provider lite_host_new");

    NsGuiCapabilities caps;
    memset(&caps, 0, sizeof caps);
    caps.allow_external = 1;
    caps.allow_fetch = 1;
    caps.allow_file_drop = 1;
    caps.allowed_fetch_hosts = "api.example.com,127.0.0.1";
    lite_host_set_capabilities(h, &caps);

    /* Blocked host must NOT reach custom handler */
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":1,\"cmd\":\"fetch\",\"payload\":{\"url\":\"https://evil.example.org/x\",\"method\":\"GET\"}}");
    CHECK(g_http_calls == 0, "allowed_fetch_hosts blocks before http_fetch handler");

    /* Backslash bypass must NOT reach custom handler */
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":2,\"cmd\":\"fetch\",\"payload\":{\"url\":\"https://api.example.com\\\\@evil.com/x\",\"method\":\"GET\"}}");
    CHECK(g_http_calls == 0, "backslash URL bypass blocks before http_fetch handler");

    /* Allowed host reaches custom handler with sanitized headers */
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":3,\"cmd\":\"fetch\",\"payload\":{\"url\":\"https://api.example.com/v1\",\"method\":\"post\",\"body\":\"hi\",\"headers\":{\"X-Ok\":\"1\",\"Bad Key\":\"2\",\"X-Ctrl\":\"a\\nb\"}}}");
    CHECK(g_http_calls == 1 && g_http_last_url && strcmp(g_http_last_url, "https://api.example.com/v1") == 0,
          "http_fetch called for allowed host");
    CHECK(g_http_last_n_headers == 1, "http_fetch strips unsafe header names and control chars");

    /* Oversized body safely rejected */
    g_http_mode = 1;
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":4,\"cmd\":\"fetch\",\"payload\":{\"url\":\"https://api.example.com/big\",\"method\":\"GET\"}}");
    CHECK(g_http_calls == 2, "http_fetch handles oversized resolve safely");

    /* Fallback returning 0 cleanly releases handle (uses loopback port 1 to avoid DNS) */
    g_http_mode = 2;
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":5,\"cmd\":\"fetch\",\"payload\":{\"url\":\"http://127.0.0.1:1/fb\",\"method\":\"GET\"}}");
    CHECK(g_http_calls == 3, "http_fetch fallback returning 0 succeeds without crash");

    /* allow_fetch=0 blocks before handler */
    caps.allow_fetch = 0;
    lite_host_set_capabilities(h, &caps);
    lite_host_dispatch(h, NULL, "{\"gen\":0,\"id\":6,\"cmd\":\"fetch\",\"payload\":{\"url\":\"https://api.example.com/no\",\"method\":\"GET\"}}");
    CHECK(g_http_calls == 3, "allow_fetch=0 blocks before http_fetch handler");

    g_free(g_http_last_url);
    g_http_last_url = NULL;
    lite_host_shutdown(h);
    lite_host_unref(h);
}

int
main(void)
{
    test_json_helpers();
    test_dispatch_and_channel();
    test_custom_http_provider();
    test_offline_shim_isolation_and_vmap();
    printf("[unit] %d checks run, %d failed\n", g_tests_run, g_tests_failed);
    return g_tests_failed == 0 ? 0 : 1;
}
