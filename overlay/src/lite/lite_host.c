/* Northstar GUI — zero-hook JS <-> Native host bridge & WinHTTP client.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "lite_host.h"
#include "platform/ns_platform.h"
#include "version.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#include <dlfcn.h>
#endif

#define LITE_HTTP_MAX_BODY    (8u * 1024u * 1024u) /* 8 MiB response cap */
#define LITE_HTTP_MAX_WORKERS 8

typedef struct {
    NsGuiApp       *app;
    NsGuiDispatchFn fn;
    void            *user_data;
    NsGuiDestroyFn  destroy_fn;
} DispatchItem;

static void
dispatch_item_free(gpointer ptr)
{
    DispatchItem *item = (DispatchItem *)ptr;
    if (!item)
        return;
    if (item->destroy_fn)
        item->destroy_fn(item->user_data);
    g_free(item);
}

struct LiteHost {
    gint            refcount;
    GMutex          lock;
    int             cancelled;
    int             allow_external;
    int             allow_launch;
    int             allow_fetch;
    int             allow_file_drop;
    char           *allowed_fetch_hosts;
    char           *allowed_origins;
    int             frameless;
    LiteHostActions actions;
    LiteWakeCb      wake_cb;
    gpointer        wake_data;
    GPtrArray      *pending_js;       /* owned char* JS snippets */
    GPtrArray      *pending_dispatch; /* owned DispatchItem* UI-thread callbacks */
    guint64         next_chan_id;
    GThreadPool    *http_pool;
};

LiteHost *
lite_host_ref(LiteHost *h)
{
    if (h)
        g_atomic_int_inc(&h->refcount);
    return h;
}

void
lite_host_unref(LiteHost *h)
{
    if (!h)
        return;
    if (!g_atomic_int_dec_and_test(&h->refcount))
        return;
    if (h->pending_js)
        g_ptr_array_free(h->pending_js, TRUE);
    if (h->pending_dispatch)
        g_ptr_array_free(h->pending_dispatch, TRUE);
    g_free(h->allowed_fetch_hosts);
    g_free(h->allowed_origins);
    g_mutex_clear(&h->lock);
    g_free(h);
}

#if !defined(NS_GUI_HTTP_BACKEND_NONE)
static void fetch_pool_worker(gpointer data, gpointer user_data);
#endif

LiteHost *
lite_host_new(const LiteHostActions *actions, int allow_launch, int frameless)
{
    LiteHost *h = g_new0(LiteHost, 1);
    h->refcount = 1;
    g_mutex_init(&h->lock);
    if (actions)
        h->actions = *actions;
    h->allow_external = 1;
    h->allow_launch = allow_launch ? 1 : 0;
    h->allow_fetch = 1;
    h->allow_file_drop = 1;
    h->frameless = frameless ? 1 : 0;
    h->pending_js = g_ptr_array_new_with_free_func(g_free);
    h->pending_dispatch = g_ptr_array_new_with_free_func(dispatch_item_free);
    h->next_chan_id = 1;
#if !defined(NS_GUI_HTTP_BACKEND_NONE)
    h->http_pool = g_thread_pool_new(fetch_pool_worker, NULL,
                                     LITE_HTTP_MAX_WORKERS, FALSE, NULL);
#endif
    return h;
}

void
lite_host_set_capabilities(LiteHost *h, const NsGuiCapabilities *caps)
{
    if (!h || !caps)
        return;
    g_mutex_lock(&h->lock);
    h->allow_external = caps->allow_external ? 1 : 0;
    h->allow_launch = caps->allow_launch ? 1 : 0;
    h->allow_fetch = caps->allow_fetch ? 1 : 0;
    h->allow_file_drop = caps->allow_file_drop ? 1 : 0;
    g_free(h->allowed_fetch_hosts);
    h->allowed_fetch_hosts = (caps->allowed_fetch_hosts && *caps->allowed_fetch_hosts)
                                 ? g_strdup(caps->allowed_fetch_hosts)
                                 : NULL;
    g_free(h->allowed_origins);
    h->allowed_origins = (caps->allowed_origins && *caps->allowed_origins)
                             ? g_strdup(caps->allowed_origins)
                             : NULL;
    g_mutex_unlock(&h->lock);
}

void
lite_host_set_wake_cb(LiteHost *h, LiteWakeCb cb, gpointer user_data)
{
    if (!h)
        return;
    g_mutex_lock(&h->lock);
    h->wake_cb = cb;
    h->wake_data = user_data;
    g_mutex_unlock(&h->lock);
}

void
lite_host_shutdown(LiteHost *h)
{
    if (!h)
        return;
    GThreadPool *pool = NULL;
    GPtrArray *dropped_dispatch = NULL;
    g_mutex_lock(&h->lock);
    h->cancelled = 1;
    h->wake_cb = NULL;
    h->wake_data = NULL;
    memset(&h->actions, 0, sizeof h->actions);
    if (h->pending_dispatch && h->pending_dispatch->len > 0) {
        dropped_dispatch = h->pending_dispatch;
        h->pending_dispatch = NULL;
    }
    pool = h->http_pool;
    h->http_pool = NULL;
    g_mutex_unlock(&h->lock);
    /* Destroy pending dispatch callbacks outside h->lock so destroy_fn can
     * safely call arbitrary code without deadlocking. */
    if (dropped_dispatch)
        g_ptr_array_free(dropped_dispatch, TRUE);
    if (pool)
        g_thread_pool_free(pool, TRUE, FALSE);
}

int
lite_host_post_dispatch(LiteHost *h, NsGuiApp *app,
                        NsGuiDispatchFn fn, void *user_data,
                        NsGuiDestroyFn destroy_fn)
{
    if (!h || !fn) {
        if (destroy_fn) destroy_fn(user_data);
        return 0;
    }
    DispatchItem *item = g_new0(DispatchItem, 1);
    item->app = app;
    item->fn = fn;
    item->user_data = user_data;
    item->destroy_fn = destroy_fn;

    int queued = 0;
    g_mutex_lock(&h->lock);
    if (!h->cancelled && h->pending_dispatch) {
        g_ptr_array_add(h->pending_dispatch, item);
        if (h->wake_cb)
            h->wake_cb(h->wake_data);
        queued = 1;
    }
    g_mutex_unlock(&h->lock);
    if (!queued)
        dispatch_item_free(item);
    return queued;
}

int
lite_host_drain_dispatch(LiteHost *h)
{
    if (!h)
        return 0;
    GPtrArray *batch = NULL;
    g_mutex_lock(&h->lock);
    if (!h->cancelled && h->pending_dispatch && h->pending_dispatch->len > 0) {
        batch = h->pending_dispatch;
        h->pending_dispatch = g_ptr_array_new_with_free_func(dispatch_item_free);
    }
    g_mutex_unlock(&h->lock);
    if (!batch)
        return 0;
    int n = (int)batch->len;
    for (guint i = 0; i < batch->len; i++) {
        DispatchItem *item = (DispatchItem *)g_ptr_array_index(batch, i);
        if (item && item->fn)
            item->fn(item->app, item->user_data);
    }
    g_ptr_array_free(batch, TRUE);
    return n;
}

/* Enqueues a JS snippet and signals the main thread while still holding
 * h->lock so that lite_host_shutdown() clearing wake_cb under h->lock
 * guarantees no worker can call SetEvent(wake_ev) after CloseHandle(). */
static void
host_enqueue_js(LiteHost *h, char *js_owned)
{
    if (!h || !js_owned) {
        g_free(js_owned);
        return;
    }
    g_mutex_lock(&h->lock);
    if (h->cancelled) {
        g_free(js_owned);
    } else {
        g_ptr_array_add(h->pending_js, js_owned);
        if (h->wake_cb)
            h->wake_cb(h->wake_data);
    }
    g_mutex_unlock(&h->lock);
}

int
lite_host_pump(LiteHost *h, LiteView *view)
{
    if (!h || !view)
        return 0;
    GPtrArray *batch = NULL;
    g_mutex_lock(&h->lock);
    if (!h->cancelled && h->pending_js && h->pending_js->len > 0) {
        batch = h->pending_js;
        h->pending_js = g_ptr_array_new_with_free_func(g_free);
    }
    g_mutex_unlock(&h->lock);
    if (!batch)
        return 0;
    int n = (int)batch->len;
    for (guint i = 0; i < batch->len; i++)
        lite_view_eval(view, (const char *)g_ptr_array_index(batch, i));
    g_ptr_array_free(batch, TRUE);
    return n;
}

/* ------------------------------------------------------------------ */
/* Safe JSON string escaping for JS eval callbacks                     */

static void
append_json_escaped(GString *out, const char *s, gssize len)
{
    g_string_append_c(out, '"');
    if (!s) {
        g_string_append_c(out, '"');
        return;
    }
    /* Ensure valid UTF-8 so raw/binary HTTP bodies cannot break JS_Eval. */
    char *valid = g_utf8_make_valid(s, len);
    const char *src = valid ? valid : "";
    size_t n = strlen(src);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)src[i];
        switch (c) {
        case '"':  g_string_append(out, "\\\""); break;
        case '\\': g_string_append(out, "\\\\"); break;
        case '\b': g_string_append(out, "\\b"); break;
        case '\f': g_string_append(out, "\\f"); break;
        case '\n': g_string_append(out, "\\n"); break;
        case '\r': g_string_append(out, "\\r"); break;
        case '\t': g_string_append(out, "\\t"); break;
        case '<':  g_string_append(out, "\\u003c"); break;
        case '>':  g_string_append(out, "\\u003e"); break;
        default:
            if (c < 0x20) {
                g_string_append_printf(out, "\\u%04x", (unsigned)c);
            } else if (c == 0xE2 && i + 2 < n &&
                       (unsigned char)src[i + 1] == 0x80 &&
                       ((unsigned char)src[i + 2] == 0xA8 ||
                        (unsigned char)src[i + 2] == 0xA9)) {
                /* Escape JS line/paragraph separators U+2028 / U+2029 */
                g_string_append_printf(out, "\\u202%c",
                                       (unsigned char)src[i + 2] == 0xA8 ? '8' : '9');
                i += 2;
            } else {
                g_string_append_c(out, (char)c);
            }
            break;
        }
    }
    g_free(valid);
    g_string_append_c(out, '"');
}

static void
append_sanitized_raw_json(GString *out, const char *raw_json)
{
    if (!raw_json || !*raw_json) {
        g_string_append(out, "null");
        return;
    }
    char *valid = g_utf8_make_valid(raw_json, -1);
    const char *src = (valid && *valid) ? valid : "null";
    size_t n = strlen(src);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == 0xE2 && i + 2 < n &&
            (unsigned char)src[i + 1] == 0x80 &&
            ((unsigned char)src[i + 2] == 0xA8 ||
             (unsigned char)src[i + 2] == 0xA9)) {
            g_string_append_printf(out, "\\u202%c",
                                   (unsigned char)src[i + 2] == 0xA8 ? '8' : '9');
            i += 2;
        } else {
            g_string_append_c(out, (char)c);
        }
    }
    g_free(valid);
}

static void
resolve_raw_json(LiteHost *h, int gen, int id, int ok, const char *raw_json)
{
    if (!h || id <= 0)
        return;
    GString *g = g_string_new(NULL);
    g_string_append_printf(
        g, "window.__ns_host_resolve&&window.__ns_host_resolve(%d,%d,%s,",
        gen, id, ok ? "true" : "false");
    append_sanitized_raw_json(g, raw_json);
    g_string_append(g, ");");
    host_enqueue_js(h, g_string_free(g, FALSE));
}

static void
resolve_error(LiteHost *h, int gen, int id, const char *msg)
{
    if (!h || id <= 0)
        return;
    GString *g = g_string_new(NULL);
    g_string_append_printf(
        g, "window.__ns_host_resolve&&window.__ns_host_resolve(%d,%d,false,",
        gen, id);
    append_json_escaped(g, msg ? msg : "host error", -1);
    g_string_append(g, ");");
    host_enqueue_js(h, g_string_free(g, FALSE));
}

void
lite_host_post_eval(LiteHost *h, const char *js)
{
    if (!h || !js || !*js)
        return;
    host_enqueue_js(h, g_utf8_make_valid(js, -1));
}

void
lite_host_emit(LiteHost *h, const char *event_name, const char *data_json)
{
    if (!h || !event_name || !*event_name)
        return;
    GString *g = g_string_new("window.__ns_host_emit&&window.__ns_host_emit(");
    append_json_escaped(g, event_name, -1);
    g_string_append_c(g, ',');
    append_sanitized_raw_json(g, data_json);
    g_string_append(g, ");");
    host_enqueue_js(h, g_string_free(g, FALSE));
}

/* ------------------------------------------------------------------ */
/* Async SDK request handle (refcounted LiteHost -> safe cross-thread) */

struct NsGuiRequest {
    LiteHost *host;
    int       gen;
    int       id;
    char     *cmd;
    char     *payload;
    gint      replied;
};

static NsGuiRequest *
ns_req_new(LiteHost *h, int gen, int id, const char *cmd, const char *payload)
{
    NsGuiRequest *r = g_new0(NsGuiRequest, 1);
    r->host = lite_host_ref(h);
    r->gen = gen;
    r->id = id;
    r->cmd = g_strdup(cmd ? cmd : "");
    r->payload = g_strdup(payload ? payload : "{}");
    return r;
}

static void
ns_req_free(NsGuiRequest *r)
{
    if (!r)
        return;
    lite_host_unref(r->host);
    g_free(r->cmd);
    g_free(r->payload);
    g_free(r);
}

const char *
ns_gui_req_cmd(const NsGuiRequest *req)
{
    return (req && req->cmd) ? req->cmd : "";
}

const char *
ns_gui_req_payload(const NsGuiRequest *req)
{
    return (req && req->payload) ? req->payload : "{}";
}

void
ns_gui_req_emit(NsGuiRequest *req, const char *event_name, const char *data_json)
{
    if (!req || !req->host)
        return;
    lite_host_emit(req->host, event_name, data_json);
}

void
ns_gui_req_resolve(NsGuiRequest *req, const char *raw_json)
{
    if (!req)
        return;
    if (g_atomic_int_compare_and_exchange(&req->replied, 0, 1))
        resolve_raw_json(req->host, req->gen, req->id, 1, raw_json);
    ns_req_free(req);
}

void
ns_gui_req_resolve_string(NsGuiRequest *req, const char *utf8_str)
{
    if (!req)
        return;
    if (g_atomic_int_compare_and_exchange(&req->replied, 0, 1)) {
        GString *g = g_string_new(NULL);
        append_json_escaped(g, utf8_str ? utf8_str : "", -1);
        resolve_raw_json(req->host, req->gen, req->id, 1, g->str);
        g_string_free(g, TRUE);
    }
    ns_req_free(req);
}

void
ns_gui_req_resolve_http(NsGuiRequest *req, int status,
                         const char *content_type,
                         const void *body, size_t body_len)
{
    if (!req)
        return;
    if (g_atomic_int_compare_and_exchange(&req->replied, 0, 1)) {
        if (body_len > (size_t)LITE_HTTP_MAX_BODY) {
            resolve_error(req->host, req->gen, req->id,
                          "response exceeded 8 MiB limit");
        } else {
            GString *g = g_string_new(NULL);
            g_string_append_printf(
                g, "{\"status\":%d,\"ok\":%s,\"body\":",
                status, (status >= 200 && status < 300) ? "true" : "false");
            append_json_escaped(g, (body && body_len > 0) ? (const char *)body : "",
                                (gssize)body_len);
            if (content_type && *content_type) {
                g_string_append(g, ",\"contentType\":");
                append_json_escaped(g, content_type, -1);
            }
            g_string_append_c(g, '}');
            resolve_raw_json(req->host, req->gen, req->id, 1, g->str);
            g_string_free(g, TRUE);
        }
    }
    ns_req_free(req);
}

static char *
build_binary_json(const char *mime, const void *data, size_t len)
{
    gchar *b64 = (data && len > 0)
                     ? g_base64_encode((const guchar *)data, len)
                     : g_strdup("");
    GString *g = g_string_new("{\"encoding\":\"base64\",\"mime\":");
    append_json_escaped(g, (mime && *mime) ? mime : "application/octet-stream", -1);
    g_string_append_printf(g, ",\"size\":%" G_GSIZE_FORMAT ",\"data\":\"%s\"}",
                           (gsize)len, b64 ? b64 : "");
    g_free(b64);
    return g_string_free(g, FALSE);
}

void
ns_gui_req_resolve_binary(NsGuiRequest *req, const char *mime,
                           const void *data, size_t len)
{
    if (!req)
        return;
    if (g_atomic_int_compare_and_exchange(&req->replied, 0, 1)) {
        char *json = build_binary_json(mime, data, len);
        resolve_raw_json(req->host, req->gen, req->id, 1, json);
        g_free(json);
    }
    ns_req_free(req);
}

void
ns_gui_req_emit_binary(NsGuiRequest *req, const char *event_name,
                        const char *mime, const void *data, size_t len)
{
    if (!req || !req->host || !event_name || !*event_name)
        return;
    char *json = build_binary_json(mime, data, len);
    lite_host_emit(req->host, event_name, json);
    g_free(json);
}

void
ns_gui_req_reject(NsGuiRequest *req, const char *err_msg)
{
    if (!req)
        return;
    if (g_atomic_int_compare_and_exchange(&req->replied, 0, 1))
        resolve_error(req->host, req->gen, req->id,
                      err_msg ? err_msg : "host error");
    ns_req_free(req);
}

/* ------------------------------------------------------------------ */
/* Ordered streaming channel (thread-safe, refcounted)                 */

struct NsGuiChannel {
    LiteHost *host;
    int       gen;
    guint64   id;
    gint      closed;
};

NsGuiChannel *
lite_host_create_channel(LiteHost *h, int gen)
{
    if (!h)
        return NULL;
    NsGuiChannel *ch = g_new0(NsGuiChannel, 1);
    ch->host = lite_host_ref(h);
    ch->gen = gen;
    g_mutex_lock(&h->lock);
    ch->id = h->next_chan_id++;
    g_mutex_unlock(&h->lock);
    return ch;
}

NsGuiChannel *
ns_gui_req_create_channel(NsGuiRequest *req)
{
    if (!req || !req->host)
        return NULL;
    return lite_host_create_channel(req->host, req->gen);
}

uint64_t
ns_gui_channel_id(const NsGuiChannel *ch)
{
    return ch ? (uint64_t)ch->id : 0;
}

int
ns_gui_channel_send(NsGuiChannel *ch, const char *data_json)
{
    if (!ch || !ch->host || g_atomic_int_get(&ch->closed))
        return 0;
    GString *g = g_string_new(NULL);
    g_string_append_printf(
        g, "window.__ns_host_chan&&window.__ns_host_chan(%d,%" G_GUINT64_FORMAT ",",
        ch->gen, ch->id);
    append_sanitized_raw_json(g, data_json);
    g_string_append(g, ",false);");
    int ok = 0;
    g_mutex_lock(&ch->host->lock);
    if (!ch->host->cancelled && !g_atomic_int_get(&ch->closed)) {
        g_ptr_array_add(ch->host->pending_js, g_string_free(g, FALSE));
        if (ch->host->wake_cb)
            ch->host->wake_cb(ch->host->wake_data);
        ok = 1;
    } else {
        g_string_free(g, TRUE);
    }
    g_mutex_unlock(&ch->host->lock);
    return ok;
}

void
ns_gui_channel_close(NsGuiChannel *ch)
{
    if (!ch || !ch->host)
        return;
    if (!g_atomic_int_compare_and_exchange(&ch->closed, 0, 1))
        return;
    GString *g = g_string_new(NULL);
    g_string_append_printf(
        g, "window.__ns_host_chan&&window.__ns_host_chan(%d,%" G_GUINT64_FORMAT ",null,true);",
        ch->gen, ch->id);
    host_enqueue_js(ch->host, g_string_free(g, FALSE));
}

void
ns_gui_channel_unref(NsGuiChannel *ch)
{
    if (!ch)
        return;
    ns_gui_channel_close(ch);
    lite_host_unref(ch->host);
    g_free(ch);
}

/* ------------------------------------------------------------------ */
/* Minimal, strict JSON reader (zero external dependencies)            */

static const char *
json_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    return p;
}

static int
hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static int
parse_hex4(const char *p, guint32 *out)
{
    guint32 v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(p[i]);
        if (d < 0) return 0;
        v = (v << 4) | (guint32)d;
    }
    *out = v;
    return 1;
}

/* Parses a JSON string starting at *pp (pointing at '"'), advances *pp past
 * the closing '"', and returns a newly allocated UTF-8 string (or NULL).
 * Rejects embedded NUL (\u0000) and replaces lone UTF-16 surrogates with U+FFFD. */
static char *
json_parse_string(const char **pp)
{
    const char *p = json_skip_ws(*pp);
    if (*p != '"')
        return NULL;
    p++;
    GString *out = g_string_new(NULL);
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) { g_string_free(out, TRUE); return NULL; }
            switch (*p) {
            case '"':  g_string_append_c(out, '"'); p++; break;
            case '\\': g_string_append_c(out, '\\'); p++; break;
            case '/':  g_string_append_c(out, '/'); p++; break;
            case 'b':  g_string_append_c(out, '\b'); p++; break;
            case 'f':  g_string_append_c(out, '\f'); p++; break;
            case 'n':  g_string_append_c(out, '\n'); p++; break;
            case 'r':  g_string_append_c(out, '\r'); p++; break;
            case 't':  g_string_append_c(out, '\t'); p++; break;
            case 'u': {
                p++;
                guint32 cp = 0;
                if (!parse_hex4(p, &cp)) { g_string_free(out, TRUE); return NULL; }
                p += 4;
                if (cp == 0) {
                    /* Reject embedded NUL bytes that would truncate C strings. */
                    g_string_free(out, TRUE);
                    return NULL;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    guint32 lo = 0;
                    if (p[0] == '\\' && p[1] == 'u' &&
                        parse_hex4(p + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                        p += 6;
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                char u8[8];
                int n = g_unichar_to_utf8((gunichar)cp, u8);
                if (n > 0) g_string_append_len(out, u8, n);
                break;
            }
            default:
                g_string_free(out, TRUE);
                return NULL;
            }
        } else {
            g_string_append_c(out, *p++);
        }
    }
    if (*p != '"') {
        g_string_free(out, TRUE);
        return NULL;
    }
    *pp = p + 1;
    return g_string_free(out, FALSE);
}

static const char *json_skip_value(const char *p, int depth);

static const char *
json_skip_value(const char *p, int depth)
{
    if (depth > 32)
        return NULL;
    p = json_skip_ws(p);
    if (*p == '"') {
        char *tmp = json_parse_string(&p);
        g_free(tmp);
        return tmp ? p : NULL;
    }
    if (*p == '{') {
        p = json_skip_ws(p + 1);
        if (*p == '}') return p + 1;
        while (*p) {
            char *k = json_parse_string(&p);
            if (!k) return NULL;
            g_free(k);
            p = json_skip_ws(p);
            if (*p != ':') return NULL;
            p = json_skip_value(p + 1, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == ',') { p++; continue; }
            if (*p == '}') return p + 1;
            return NULL;
        }
        return NULL;
    }
    if (*p == '[') {
        p = json_skip_ws(p + 1);
        if (*p == ']') return p + 1;
        while (*p) {
            p = json_skip_value(p, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == ',') { p++; continue; }
            if (*p == ']') return p + 1;
            return NULL;
        }
        return NULL;
    }
    /* number / true / false / null */
    const char *start = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        p++;
    return (p > start) ? p : NULL;
}

static const char *
json_obj_find(const char *obj_json, const char *key)
{
    if (!obj_json || !key)
        return NULL;
    const char *p = json_skip_ws(obj_json);
    if (*p != '{')
        return NULL;
    p = json_skip_ws(p + 1);
    if (*p == '}')
        return NULL;
    while (*p) {
        char *k = json_parse_string(&p);
        if (!k)
            return NULL;
        p = json_skip_ws(p);
        if (*p != ':') {
            g_free(k);
            return NULL;
        }
        p = json_skip_ws(p + 1);
        int match = (strcmp(k, key) == 0);
        g_free(k);
        if (match)
            return p;
        p = json_skip_value(p, 1);
        if (!p)
            return NULL;
        p = json_skip_ws(p);
        if (*p == ',') { p++; continue; }
        break;
    }
    return NULL;
}

static char *
json_obj_get_string(const char *obj_json, const char *key)
{
    const char *v = json_obj_find(obj_json, key);
    if (!v || *v != '"')
        return NULL;
    return json_parse_string(&v);
}

static int
json_obj_get_int(const char *obj_json, const char *key, int fallback)
{
    const char *v = json_obj_find(obj_json, key);
    if (!v)
        return fallback;
    char *end = NULL;
    long val = strtol(v, &end, 10);
    return (end && end != v) ? (int)val : fallback;
}

static int
json_obj_get_bool(const char *obj_json, const char *key, int fallback)
{
    const char *v = json_obj_find(obj_json, key);
    if (!v)
        return fallback;
    if (strncmp(v, "true", 4) == 0)
        return 1;
    if (strncmp(v, "false", 5) == 0)
        return 0;
    return fallback;
}

static double
json_obj_get_double(const char *obj_json, const char *key, double fallback)
{
    const char *v = json_obj_find(obj_json, key);
    if (!v)
        return fallback;
    char *end = NULL;
    double val = g_ascii_strtod(v, &end);
    return (end && end != v) ? val : fallback;
}

static GPtrArray *
json_obj_get_string_array(const char *obj_json, const char *key)
{
    const char *p = json_obj_find(obj_json, key);
    if (!p || *p != '[')
        return NULL;
    p = json_skip_ws(p + 1);
    GPtrArray *arr = g_ptr_array_new_with_free_func(g_free);
    if (*p == ']')
        return arr;
    int closed = 0;
    while (*p) {
        char *s = json_parse_string(&p);
        if (!s) {
            g_ptr_array_free(arr, TRUE);
            return NULL;
        }
        g_ptr_array_add(arr, s);
        p = json_skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == ']') { closed = 1; break; }
        g_ptr_array_free(arr, TRUE);
        return NULL;
    }
    if (!closed) {
        g_ptr_array_free(arr, TRUE);
        return NULL;
    }
    return arr;
}

static GHashTable *
json_obj_get_string_map(const char *obj_json, const char *key)
{
    const char *p = json_obj_find(obj_json, key);
    if (!p || *p != '{')
        return NULL;
    p = json_skip_ws(p + 1);
    GHashTable *map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (*p == '}')
        return map;
    int closed = 0;
    while (*p) {
        char *k = json_parse_string(&p);
        if (!k) { g_hash_table_destroy(map); return NULL; }
        p = json_skip_ws(p);
        if (*p != ':') { g_free(k); g_hash_table_destroy(map); return NULL; }
        p = json_skip_ws(p + 1);
        char *v = json_parse_string(&p);
        if (!v) {
            g_free(k);
            p = json_skip_value(p, 1);
            if (!p) { g_hash_table_destroy(map); return NULL; }
        } else {
            g_hash_table_replace(map, k, v);
        }
        p = json_skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { closed = 1; break; }
        g_hash_table_destroy(map);
        return NULL;
    }
    if (!closed) {
        g_hash_table_destroy(map);
        return NULL;
    }
    return map;
}

/* ------------------------------------------------------------------ */
/* URL / header / security validation                                  */

static int
is_safe_http_url(const char *url)
{
    if (!url || !*url)
        return 0;
    if (g_ascii_strncasecmp(url, "http://", 7) != 0 &&
        g_ascii_strncasecmp(url, "https://", 8) != 0)
        return 0;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++) {
        if (*p <= 0x20 || *p == 0x7f || *p == '"' || *p == '\'' ||
            *p == '<' || *p == '>' || *p == '\\')
            return 0;
    }
    return 1;
}

/* Extracts normalized lowercase host from an http(s):// URL (stripping
 * userinfo@, :port, and trailing dot). Returns newly allocated host or NULL. */
static char *
extract_url_host(const char *url)
{
    const char *rest = strstr(url, "://");
    if (!rest) return NULL;
    rest += 3;
    const char *end = strpbrk(rest, "/?#\\");
    size_t auth_len = end ? (size_t)(end - rest) : strlen(rest);
    if (auth_len == 0) return NULL;
    const char *last_at = NULL;
    for (size_t i = 0; i < auth_len; i++) {
        if (rest[i] == '@') last_at = rest + i;
    }
    if (last_at) {
        auth_len -= (size_t)((last_at + 1) - rest);
        rest = last_at + 1;
    }
    if (auth_len == 0) return NULL;
    if (rest[0] == '[') {
        const char *rb = (const char *)memchr(rest, ']', auth_len);
        if (!rb) return NULL;
        return g_ascii_strdown(rest + 1, (gssize)(rb - (rest + 1)));
    }
    const char *colon = (const char *)memchr(rest, ':', auth_len);
    size_t hlen = colon ? (size_t)(colon - rest) : auth_len;
    while (hlen > 0 && rest[hlen - 1] == '.') hlen--;
    if (hlen == 0) return NULL;
    return g_ascii_strdown(rest, (gssize)hlen);
}

static int
host_allowed_by_csv(const char *url, const char *csv)
{
    if (!csv || !*csv)
        return 1; /* empty allowlist = allow all http(s) hosts */
    char *host = extract_url_host(url);
    if (!host)
        return 0;
    size_t hlen = strlen(host);
    int allowed = 0;
    char **parts = g_strsplit(csv, ",", -1);
    for (int i = 0; parts && parts[i]; i++) {
        char *pat = g_strstrip(parts[i]);
        if (!*pat) continue;
        char *plow = g_ascii_strdown(pat, -1);
        size_t plen = strlen(plow);
        while (plen > 0 && plow[plen - 1] == '.') {
            plow[--plen] = '\0';
        }
        if (plen == 0) {
            g_free(plow);
            continue;
        }
        if (plow[0] == '.') {
            if (hlen > plen && strcmp(host + (hlen - plen), plow) == 0)
                allowed = 1;
        } else if (strcmp(host, plow) == 0) {
            allowed = 1;
        }
        g_free(plow);
        if (allowed) break;
    }
    g_strfreev(parts);
    g_free(host);
    return allowed;
}

static int
origin_allowed_by_csv(const char *page_url, const char *csv)
{
    if (!csv || !*csv)
        return 1;
    if (!page_url || !*page_url)
        return 0;
    int allowed = 0;
    char **parts = g_strsplit(csv, ",", -1);
    for (int i = 0; parts && parts[i]; i++) {
        char *pat = g_strstrip(parts[i]);
        if (!*pat) continue;
        size_t plen = strlen(pat);
        if (g_ascii_strncasecmp(page_url, pat, plen) == 0) {
            char next = page_url[plen];
            if (next == '\0' || next == '/' || next == '?' || next == '#') {
                allowed = 1;
                break;
            }
        }
    }
    g_strfreev(parts);
    return allowed;
}

static int
has_control_chars(const char *s)
{
    if (!s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f)
            return 1;
    }
    return 0;
}

/* RFC 7230 token characters (tchar) and restricted framing header blocklist. */
static int
is_safe_http_header_name(const char *k)
{
    if (!k || !*k)
        return 0;
    if (g_ascii_strcasecmp(k, "host") == 0 ||
        g_ascii_strcasecmp(k, "content-length") == 0 ||
        g_ascii_strcasecmp(k, "transfer-encoding") == 0 ||
        g_ascii_strcasecmp(k, "connection") == 0)
        return 0;
    for (const unsigned char *p = (const unsigned char *)k; *p; p++) {
        unsigned char c = *p;
        int is_tchar = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                       (c >= '0' && c <= '9') ||
                       (strchr("!#$%&'*+-.^_`|~", (int)c) != NULL);
        if (!is_tchar)
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Windows: dynamic WinHTTP client (0 static import table entries)     */

#ifdef _WIN32

#if !defined(NS_GUI_HTTP_BACKEND_NONE)

typedef LPVOID HINTERNET;
typedef WORD   INTERNET_PORT;

#define WINHTTP_ACCESS_TYPE_DEFAULT_PROXY   0
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#define WINHTTP_NO_PROXY_NAME               NULL
#define WINHTTP_NO_PROXY_BYPASS             NULL
#define WINHTTP_FLAG_SECURE                 0x00800000
#define WINHTTP_ADDREQ_FLAG_ADD             0x20000000
#define WINHTTP_ADDREQ_FLAG_REPLACE         0x80000000
#define WINHTTP_QUERY_STATUS_CODE           19
#define WINHTTP_QUERY_FLAG_NUMBER           0x20000000
#define INTERNET_SCHEME_HTTPS               2

typedef struct {
    DWORD         dwStructSize;
    LPWSTR        lpszScheme;
    DWORD         dwSchemeLength;
    int           nScheme;
    LPWSTR        lpszHostName;
    DWORD         dwHostNameLength;
    INTERNET_PORT nPort;
    LPWSTR        lpszUserName;
    DWORD         dwUserNameLength;
    LPWSTR        lpszPassword;
    DWORD         dwPasswordLength;
    LPWSTR        lpszUrlPath;
    DWORD         dwUrlPathLength;
    LPWSTR        lpszExtraInfo;
    DWORD         dwExtraInfoLength;
} NS_URL_COMPONENTS;

typedef HINTERNET (WINAPI *pfn_WinHttpOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef BOOL      (WINAPI *pfn_WinHttpCloseHandle)(HINTERNET);
typedef BOOL      (WINAPI *pfn_WinHttpSetTimeouts)(HINTERNET, int, int, int, int);
typedef BOOL      (WINAPI *pfn_WinHttpCrackUrl)(LPCWSTR, DWORD, DWORD, NS_URL_COMPONENTS *);
typedef HINTERNET (WINAPI *pfn_WinHttpConnect)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
typedef HINTERNET (WINAPI *pfn_WinHttpOpenRequest)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
typedef BOOL      (WINAPI *pfn_WinHttpAddRequestHeaders)(HINTERNET, LPCWSTR, DWORD, DWORD);
typedef BOOL      (WINAPI *pfn_WinHttpSendRequest)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL      (WINAPI *pfn_WinHttpReceiveResponse)(HINTERNET, LPVOID);
typedef BOOL      (WINAPI *pfn_WinHttpQueryHeaders)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL      (WINAPI *pfn_WinHttpQueryDataAvailable)(HINTERNET, LPDWORD);
typedef BOOL      (WINAPI *pfn_WinHttpReadData)(HINTERNET, LPVOID, DWORD, LPDWORD);

typedef struct {
    int                           loaded;
    int                           ok;
    HMODULE                       mod;
    pfn_WinHttpOpen               open;
    pfn_WinHttpCloseHandle        close;
    pfn_WinHttpSetTimeouts        set_timeouts;
    pfn_WinHttpCrackUrl           crack_url;
    pfn_WinHttpConnect            connect;
    pfn_WinHttpOpenRequest        open_request;
    pfn_WinHttpAddRequestHeaders  add_headers;
    pfn_WinHttpSendRequest        send_request;
    pfn_WinHttpReceiveResponse    receive_response;
    pfn_WinHttpQueryHeaders       query_headers;
    pfn_WinHttpQueryDataAvailable query_avail;
    pfn_WinHttpReadData           read_data;
} WinHttpApi;

static WinHttpApi g_wh;
static GMutex     g_wh_lock;

static int
winhttp_ensure_loaded(void)
{
    g_mutex_lock(&g_wh_lock);
    if (!g_wh.loaded) {
        g_wh.loaded = 1;
        g_wh.mod = LoadLibraryExW(L"winhttp.dll", NULL,
                                  LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (g_wh.mod) {
            g_wh.open             = (pfn_WinHttpOpen)(void *)GetProcAddress(g_wh.mod, "WinHttpOpen");
            g_wh.close            = (pfn_WinHttpCloseHandle)(void *)GetProcAddress(g_wh.mod, "WinHttpCloseHandle");
            g_wh.set_timeouts     = (pfn_WinHttpSetTimeouts)(void *)GetProcAddress(g_wh.mod, "WinHttpSetTimeouts");
            g_wh.crack_url        = (pfn_WinHttpCrackUrl)(void *)GetProcAddress(g_wh.mod, "WinHttpCrackUrl");
            g_wh.connect          = (pfn_WinHttpConnect)(void *)GetProcAddress(g_wh.mod, "WinHttpConnect");
            g_wh.open_request     = (pfn_WinHttpOpenRequest)(void *)GetProcAddress(g_wh.mod, "WinHttpOpenRequest");
            g_wh.add_headers      = (pfn_WinHttpAddRequestHeaders)(void *)GetProcAddress(g_wh.mod, "WinHttpAddRequestHeaders");
            g_wh.send_request     = (pfn_WinHttpSendRequest)(void *)GetProcAddress(g_wh.mod, "WinHttpSendRequest");
            g_wh.receive_response = (pfn_WinHttpReceiveResponse)(void *)GetProcAddress(g_wh.mod, "WinHttpReceiveResponse");
            g_wh.query_headers    = (pfn_WinHttpQueryHeaders)(void *)GetProcAddress(g_wh.mod, "WinHttpQueryHeaders");
            g_wh.query_avail      = (pfn_WinHttpQueryDataAvailable)(void *)GetProcAddress(g_wh.mod, "WinHttpQueryDataAvailable");
            g_wh.read_data        = (pfn_WinHttpReadData)(void *)GetProcAddress(g_wh.mod, "WinHttpReadData");
            g_wh.ok = (g_wh.open && g_wh.close && g_wh.set_timeouts &&
                       g_wh.crack_url && g_wh.connect && g_wh.open_request &&
                       g_wh.add_headers && g_wh.send_request &&
                       g_wh.receive_response && g_wh.query_headers &&
                       g_wh.query_avail && g_wh.read_data);
            if (!g_wh.ok) {
                FreeLibrary(g_wh.mod);
                g_wh.mod = NULL;
            }
        }
    }
    int ok = g_wh.ok;
    g_mutex_unlock(&g_wh_lock);
    return ok;
}

typedef struct {
    LiteHost   *host;
    int         gen;
    int         id;
    char       *url;
    char       *method;
    char       *body;
    GHashTable *headers;
} FetchJob;

static void
fetch_job_free(FetchJob *j)
{
    if (!j) return;
    lite_host_unref(j->host);
    g_free(j->url);
    g_free(j->method);
    g_free(j->body);
    if (j->headers)
        g_hash_table_destroy(j->headers);
    g_free(j);
}

static void
fetch_pool_worker(gpointer data, gpointer user_data)
{
    (void)user_data;
    FetchJob *job = (FetchJob *)data;
    g_mutex_lock(&job->host->lock);
    int cancelled_early = job->host->cancelled;
    g_mutex_unlock(&job->host->lock);
    if (cancelled_early) {
        fetch_job_free(job);
        return;
    }

    if (!winhttp_ensure_loaded()) {
        resolve_error(job->host, job->gen, job->id, "winhttp.dll unavailable");
        fetch_job_free(job);
        return;
    }

    wchar_t *wurl = (wchar_t *)g_utf8_to_utf16(job->url, -1, NULL, NULL, NULL);
    wchar_t *wmethod = (wchar_t *)g_utf8_to_utf16(job->method, -1, NULL, NULL, NULL);
    if (!wurl || !wmethod) {
        g_free(wurl);
        g_free(wmethod);
        resolve_error(job->host, job->gen, job->id, "invalid UTF-8 in URL or method");
        fetch_job_free(job);
        return;
    }

    NS_URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;

    if (!g_wh.crack_url(wurl, 0, 0, &uc) || !uc.lpszHostName || uc.dwHostNameLength == 0) {
        g_free(wurl);
        g_free(wmethod);
        resolve_error(job->host, job->gen, job->id, "malformed URL");
        fetch_job_free(job);
        return;
    }

    wchar_t *whost = g_new0(wchar_t, uc.dwHostNameLength + 1);
    memcpy(whost, uc.lpszHostName, uc.dwHostNameLength * sizeof(wchar_t));

    /* Always preserve lpszExtraInfo (query string) even when URL path is empty. */
    size_t base_len = (uc.lpszUrlPath && uc.dwUrlPathLength > 0) ? uc.dwUrlPathLength : 1;
    size_t extra_len = (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) ? uc.dwExtraInfoLength : 0;
    wchar_t *wpath = g_new0(wchar_t, base_len + extra_len + 1);
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
        memcpy(wpath, uc.lpszUrlPath, uc.dwUrlPathLength * sizeof(wchar_t));
    else
        wpath[0] = L'/';
    if (extra_len > 0)
        memcpy(wpath + base_len, uc.lpszExtraInfo, extra_len * sizeof(wchar_t));

    HINTERNET h_sess = g_wh.open(L"Northstar-Lite/1.0",
                                 WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h_sess) {
        /* Fallback for older Windows builds without AUTOMATIC_PROXY. */
        h_sess = g_wh.open(L"Northstar-Lite/1.0",
                           WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME,
                           WINHTTP_NO_PROXY_BYPASS, 0);
    }

    HINTERNET h_conn = NULL;
    HINTERNET h_req = NULL;
    GByteArray *resp = NULL;
    DWORD status_code = 0;
    char *err_msg = NULL;

    if (!h_sess) {
        err_msg = g_strdup_printf("WinHttpOpen failed (%lu)", GetLastError());
        goto done;
    }
    g_wh.set_timeouts(h_sess, 10000, 10000, 15000, 15000);

    h_conn = g_wh.connect(h_sess, whost, uc.nPort, 0);
    if (!h_conn) {
        err_msg = g_strdup_printf("WinHttpConnect failed (%lu)", GetLastError());
        goto done;
    }

    DWORD req_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    h_req = g_wh.open_request(h_conn, wmethod, wpath, NULL, NULL, NULL, req_flags);
    if (!h_req) {
        err_msg = g_strdup_printf("WinHttpOpenRequest failed (%lu)", GetLastError());
        goto done;
    }

    if (job->headers) {
        GHashTableIter iter;
        gpointer hk = NULL, hv = NULL;
        g_hash_table_iter_init(&iter, job->headers);
        while (g_hash_table_iter_next(&iter, &hk, &hv)) {
            const char *k = (const char *)hk;
            const char *v = (const char *)hv;
            if (!is_safe_http_header_name(k) || has_control_chars(v))
                continue;
            char *line = g_strdup_printf("%s: %s\r\n", k, v ? v : "");
            wchar_t *wline = (wchar_t *)g_utf8_to_utf16(line, -1, NULL, NULL, NULL);
            if (wline) {
                g_wh.add_headers(h_req, wline, (DWORD)-1,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                g_free(wline);
            }
            g_free(line);
        }
    }

    const char *body_ptr = (job->body && *job->body) ? job->body : NULL;
    DWORD body_len = body_ptr ? (DWORD)strlen(body_ptr) : 0;
    if (!g_wh.send_request(h_req, NULL, 0, (LPVOID)body_ptr, body_len, body_len, 0)) {
        err_msg = g_strdup_printf("WinHttpSendRequest failed (%lu)", GetLastError());
        goto done;
    }
    if (!g_wh.receive_response(h_req, NULL)) {
        err_msg = g_strdup_printf("WinHttpReceiveResponse failed (%lu)", GetLastError());
        goto done;
    }

    DWORD sc_size = sizeof status_code;
    if (!g_wh.query_headers(h_req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            NULL, &status_code, &sc_size, NULL)) {
        err_msg = g_strdup_printf("WinHttpQueryHeaders failed (%lu)", GetLastError());
        goto done;
    }

    resp = g_byte_array_new();
    for (;;) {
        g_mutex_lock(&job->host->lock);
        int cancelled = job->host->cancelled;
        g_mutex_unlock(&job->host->lock);
        if (cancelled) {
            err_msg = g_strdup("cancelled");
            goto done;
        }
        DWORD avail = 0;
        if (!g_wh.query_avail(h_req, &avail)) {
            err_msg = g_strdup_printf("WinHttpQueryDataAvailable failed (%lu)", GetLastError());
            goto done;
        }
        if (avail == 0)
            break;
        if (avail > LITE_HTTP_MAX_BODY - resp->len) {
            err_msg = g_strdup("response exceeded 8 MiB limit");
            goto done;
        }
        guint old_len = resp->len;
        g_byte_array_set_size(resp, old_len + avail);
        DWORD got = 0;
        if (!g_wh.read_data(h_req, resp->data + old_len, avail, &got)) {
            err_msg = g_strdup_printf("WinHttpReadData failed (%lu)", GetLastError());
            goto done;
        }
        g_byte_array_set_size(resp, old_len + got);
        if (got == 0)
            break;
    }

done:
    if (h_req)  g_wh.close(h_req);
    if (h_conn) g_wh.close(h_conn);
    if (h_sess) g_wh.close(h_sess);
    g_free(wpath);
    g_free(whost);
    g_free(wmethod);
    g_free(wurl);

    if (err_msg) {
        resolve_error(job->host, job->gen, job->id, err_msg);
        g_free(err_msg);
    } else if (job->id > 0) {
        /* Assemble the final JS callback directly in one GString to avoid
         * an extra full-body copy. */
        GString *js = g_string_new(NULL);
        g_string_append_printf(
            js,
            "window.__ns_host_resolve&&window.__ns_host_resolve(%d,%d,true,"
            "{\"status\":%lu,\"ok\":%s,\"body\":",
            job->gen, job->id, (unsigned long)status_code,
            (status_code >= 200 && status_code < 300) ? "true" : "false");
        append_json_escaped(js,
                            resp && resp->len ? (const char *)resp->data : "",
                            resp ? (gssize)resp->len : 0);
        g_string_append(js, "});");
        host_enqueue_js(job->host, g_string_free(js, FALSE));
    }
    if (resp)
        g_byte_array_free(resp, TRUE);
    fetch_job_free(job);
}

#endif /* !NS_GUI_HTTP_BACKEND_NONE */

/* Windows CommandLineToArgvW-compatible argument quoting. */
static void
append_win32_arg(GString *cmd, const char *arg)
{
    if (cmd->len > 0)
        g_string_append_c(cmd, ' ');
    g_string_append_c(cmd, '"');
    size_t bs = 0;
    for (const char *p = arg; p && *p; p++) {
        if (*p == '\\') {
            bs++;
        } else if (*p == '"') {
            for (size_t i = 0; i < bs * 2 + 1; i++)
                g_string_append_c(cmd, '\\');
            g_string_append_c(cmd, '"');
            bs = 0;
        } else {
            for (size_t i = 0; i < bs; i++)
                g_string_append_c(cmd, '\\');
            bs = 0;
            g_string_append_c(cmd, *p);
        }
    }
    for (size_t i = 0; i < bs * 2; i++)
        g_string_append_c(cmd, '\\');
    g_string_append_c(cmd, '"');
}

#else /* POSIX: dynamic libcurl.so.4 fetch worker (0 extra DT_NEEDED) */

#if !defined(NS_GUI_HTTP_BACKEND_NONE)

typedef struct {
    LiteHost   *host;
    int         gen;
    int         id;
    char       *url;
    char       *method;
    char       *body;
    GHashTable *headers;
} FetchJob;

static void
fetch_job_free(FetchJob *j)
{
    if (!j) return;
    lite_host_unref(j->host);
    g_free(j->url);
    g_free(j->method);
    g_free(j->body);
    if (j->headers)
        g_hash_table_destroy(j->headers);
    g_free(j);
}

typedef void *(*pfn_curl_easy_init)(void);
typedef void  (*pfn_curl_easy_cleanup)(void *);
typedef int   (*pfn_curl_easy_setopt)(void *, int, ...);
typedef int   (*pfn_curl_easy_perform)(void *);
typedef int   (*pfn_curl_easy_getinfo)(void *, int, ...);
typedef const char *(*pfn_curl_easy_strerror)(int);
typedef struct curl_slist *(*pfn_curl_slist_append)(struct curl_slist *, const char *);
typedef void  (*pfn_curl_slist_free_all)(struct curl_slist *);

typedef struct {
    int                    loaded;
    int                    ok;
    void                  *mod;
    pfn_curl_easy_init     init;
    pfn_curl_easy_cleanup  cleanup;
    pfn_curl_easy_setopt   setopt;
    pfn_curl_easy_perform  perform;
    pfn_curl_easy_getinfo  getinfo;
    pfn_curl_easy_strerror strerror_fn;
    pfn_curl_slist_append  slist_append;
    pfn_curl_slist_free_all slist_free;
} PosixCurlApi;

static PosixCurlApi g_pc;
static GMutex       g_pc_lock;

static int
posix_curl_ensure_loaded(void)
{
    g_mutex_lock(&g_pc_lock);
    if (!g_pc.loaded) {
        g_pc.loaded = 1;
#ifdef __APPLE__
        g_pc.mod = dlopen("libcurl.4.dylib", RTLD_LAZY | RTLD_LOCAL);
        if (!g_pc.mod)
            g_pc.mod = dlopen("libcurl.dylib", RTLD_LAZY | RTLD_LOCAL);
#else
        g_pc.mod = dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
        if (!g_pc.mod)
            g_pc.mod = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
#endif
        if (g_pc.mod) {
            g_pc.init         = (pfn_curl_easy_init)dlsym(g_pc.mod, "curl_easy_init");
            g_pc.cleanup      = (pfn_curl_easy_cleanup)dlsym(g_pc.mod, "curl_easy_cleanup");
            g_pc.setopt       = (pfn_curl_easy_setopt)dlsym(g_pc.mod, "curl_easy_setopt");
            g_pc.perform      = (pfn_curl_easy_perform)dlsym(g_pc.mod, "curl_easy_perform");
            g_pc.getinfo      = (pfn_curl_easy_getinfo)dlsym(g_pc.mod, "curl_easy_getinfo");
            g_pc.strerror_fn  = (pfn_curl_easy_strerror)dlsym(g_pc.mod, "curl_easy_strerror");
            g_pc.slist_append = (pfn_curl_slist_append)dlsym(g_pc.mod, "curl_slist_append");
            g_pc.slist_free   = (pfn_curl_slist_free_all)dlsym(g_pc.mod, "curl_slist_free_all");
            g_pc.ok = (g_pc.init && g_pc.cleanup && g_pc.setopt && g_pc.perform &&
                       g_pc.getinfo && g_pc.slist_append && g_pc.slist_free);
            if (!g_pc.ok) {
                dlclose(g_pc.mod);
                g_pc.mod = NULL;
            }
        }
    }
    int ok = g_pc.ok;
    g_mutex_unlock(&g_pc_lock);
    return ok;
}

typedef struct {
    LiteHost   *host;
    GByteArray *buf;
    int         too_big;
    int         cancelled;
} CurlWriteCtx;

static size_t
posix_curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlWriteCtx *ctx = (CurlWriteCtx *)userdata;
    if (!ctx) return 0;
    g_mutex_lock(&ctx->host->lock);
    int cancelled = ctx->host->cancelled;
    g_mutex_unlock(&ctx->host->lock);
    if (cancelled) {
        ctx->cancelled = 1;
        return 0;
    }
    size_t n = size * nmemb;
    if (size > 0 && n / size != nmemb) {
        ctx->too_big = 1;
        return 0;
    }
    if (n > LITE_HTTP_MAX_BODY - ctx->buf->len) {
        ctx->too_big = 1;
        return 0;
    }
    g_byte_array_append(ctx->buf, (const guint8 *)ptr, (guint)n);
    return n;
}

static void
fetch_pool_worker(gpointer data, gpointer user_data)
{
    (void)user_data;
    FetchJob *job = (FetchJob *)data;
    g_mutex_lock(&job->host->lock);
    int cancelled_early = job->host->cancelled;
    g_mutex_unlock(&job->host->lock);
    if (cancelled_early) {
        fetch_job_free(job);
        return;
    }
    if (!posix_curl_ensure_loaded()) {
        resolve_error(job->host, job->gen, job->id, "libcurl.so.4 unavailable on this system");
        fetch_job_free(job);
        return;
    }

    void *eh = g_pc.init();
    if (!eh) {
        resolve_error(job->host, job->gen, job->id, "curl_easy_init failed");
        fetch_job_free(job);
        return;
    }

    /* Stable libcurl ABI option numbers (frozen across libcurl 7.x / 8.x). */
    enum {
        NS_CURLOPT_WRITEDATA      = 10001,
        NS_CURLOPT_URL            = 10002,
        NS_CURLOPT_POSTFIELDS     = 10015,
        NS_CURLOPT_HTTPHEADER     = 10023,
        NS_CURLOPT_CUSTOMREQUEST  = 10036,
        NS_CURLOPT_WRITEFUNCTION  = 20011,
        NS_CURLOPT_TIMEOUT        = 13,
        NS_CURLOPT_FOLLOWLOCATION = 52,
        NS_CURLOPT_MAXREDIRS      = 68,
        NS_CURLOPT_CONNECTTIMEOUT = 78,
        NS_CURLOPT_NOSIGNAL       = 99,
        NS_CURLOPT_POSTFIELDSIZE_LARGE = 30120,
        NS_CURLINFO_RESPONSE_CODE = 0x200002
    };

    GByteArray *resp = g_byte_array_new();
    CurlWriteCtx wctx = { job->host, resp, 0, 0 };
    struct curl_slist *slist = NULL;

    g_pc.setopt(eh, NS_CURLOPT_URL, job->url);
    g_pc.setopt(eh, NS_CURLOPT_CUSTOMREQUEST, job->method);
    g_pc.setopt(eh, NS_CURLOPT_WRITEFUNCTION, posix_curl_write_cb);
    g_pc.setopt(eh, NS_CURLOPT_WRITEDATA, &wctx);
    g_pc.setopt(eh, NS_CURLOPT_TIMEOUT, 15L);
    g_pc.setopt(eh, NS_CURLOPT_CONNECTTIMEOUT, 10L);
    g_pc.setopt(eh, NS_CURLOPT_FOLLOWLOCATION, 1L);
    g_pc.setopt(eh, NS_CURLOPT_MAXREDIRS, 5L);
    g_pc.setopt(eh, NS_CURLOPT_NOSIGNAL, 1L);

    if (job->headers) {
        GHashTableIter iter;
        gpointer hk = NULL, hv = NULL;
        g_hash_table_iter_init(&iter, job->headers);
        while (g_hash_table_iter_next(&iter, &hk, &hv)) {
            const char *k = (const char *)hk;
            const char *v = (const char *)hv;
            if (!is_safe_http_header_name(k) || has_control_chars(v))
                continue;
            char *line = g_strdup_printf("%s: %s", k, v ? v : "");
            slist = g_pc.slist_append(slist, line);
            g_free(line);
        }
        if (slist)
            g_pc.setopt(eh, NS_CURLOPT_HTTPHEADER, slist);
    }

    if (job->body && *job->body) {
        long long blen = (long long)strlen(job->body);
        g_pc.setopt(eh, NS_CURLOPT_POSTFIELDS, job->body);
        g_pc.setopt(eh, NS_CURLOPT_POSTFIELDSIZE_LARGE, blen);
    }

    int rc = g_pc.perform(eh);
    long status_code = 0;
    if (rc == 0)
        g_pc.getinfo(eh, NS_CURLINFO_RESPONSE_CODE, &status_code);

    if (slist) g_pc.slist_free(slist);
    g_pc.cleanup(eh);

    if (wctx.cancelled) {
        resolve_error(job->host, job->gen, job->id, "cancelled");
    } else if (wctx.too_big) {
        resolve_error(job->host, job->gen, job->id, "response exceeded 8 MiB limit");
    } else if (rc != 0) {
        const char *msg = g_pc.strerror_fn ? g_pc.strerror_fn(rc) : "curl perform failed";
        resolve_error(job->host, job->gen, job->id, msg);
    } else if (job->id > 0) {
        GString *js = g_string_new(NULL);
        g_string_append_printf(
            js,
            "window.__ns_host_resolve&&window.__ns_host_resolve(%d,%d,true,"
            "{\"status\":%ld,\"ok\":%s,\"body\":",
            job->gen, job->id, status_code,
            (status_code >= 200 && status_code < 300) ? "true" : "false");
        append_json_escaped(js,
                            resp && resp->len ? (const char *)resp->data : "",
                            resp ? (gssize)resp->len : 0);
        g_string_append(js, "});");
        host_enqueue_js(job->host, g_string_free(js, FALSE));
    }
    g_byte_array_free(resp, TRUE);
    fetch_job_free(job);
}

#endif /* !NS_GUI_HTTP_BACKEND_NONE */

#endif /* _WIN32 */

/* ------------------------------------------------------------------ */
/* Command dispatcher                                                  */

void
lite_host_dispatch(LiteHost *h, LiteView *view, const char *json_line)
{
    if (!h || !json_line || !*json_line)
        return;

    int cur_gen = view ? lite_view_generation(view) : 0;
    int gen = json_obj_get_int(json_line, "gen", cur_gen);
    if (view && gen != cur_gen)
        return; /* drop stale messages from a previous navigation */

    int id = json_obj_get_int(json_line, "id", 0);
    char *cmd = json_obj_get_string(json_line, "cmd");
    if (!cmd)
        return;
    const char *payload = json_obj_find(json_line, "payload");

    if (h->actions.bound_call || h->actions.custom_call) {
        char *payload_slice = NULL;
        if (payload) {
            const char *pend = json_skip_value(payload, 0);
            if (pend && pend > payload)
                payload_slice = g_strndup(payload, (gsize)(pend - payload));
        }
        const char *pstr = payload_slice ? payload_slice : "{}";

        if (h->actions.bound_call) {
            NsGuiRequest *req = ns_req_new(h, gen, id, cmd, pstr);
            if (h->actions.bound_call(cmd, req, h->actions.user_data)) {
                g_free(payload_slice);
                g_free(cmd);
                return;
            }
            ns_req_free(req);
        }

        if (h->actions.custom_call) {
            int handled = 0;
            char *custom_err = NULL;
            char *custom_res = h->actions.custom_call(
                cmd, pstr, &handled, &custom_err, h->actions.user_data);
            g_free(payload_slice);
            if (handled) {
                if (custom_res) {
                    resolve_raw_json(h, gen, id, 1, custom_res);
                    g_free(custom_res);
                } else {
                    resolve_error(h, gen, id,
                                  custom_err ? custom_err : "host error");
                }
                g_free(custom_err);
                g_free(cmd);
                return;
            }
            g_free(custom_res);
            g_free(custom_err);
        } else {
            g_free(payload_slice);
        }
    }

    if (strcmp(cmd, "minimize") == 0) {
        if (h->actions.minimize)
            h->actions.minimize(h->actions.user_data);
        if (id > 0) resolve_raw_json(h, gen, id, 1, "true");
    } else if (strcmp(cmd, "close") == 0) {
        if (h->actions.close)
            h->actions.close(h->actions.user_data);
        if (id > 0) resolve_raw_json(h, gen, id, 1, "true");
    } else if (strcmp(cmd, "drag") == 0) {
        if (h->actions.start_drag)
            h->actions.start_drag(h->actions.user_data);
        if (id > 0) resolve_raw_json(h, gen, id, 1, "true");
    } else if (strcmp(cmd, "ping") == 0 || strcmp(cmd, "info") == 0) {
        g_mutex_lock(&h->lock);
        int al_launch = h->allow_launch;
        g_mutex_unlock(&h->lock);
        GString *info = g_string_new(NULL);
        g_string_append(info, "{\"version\":");
        append_json_escaped(info, NS_VERSION, -1);
        g_string_append_printf(
            info,
            ",\"platform\":\"%s\",\"frameless\":%s,\"allowLaunch\":%s}",
#ifdef _WIN32
            "win32",
#elif defined(__APPLE__)
            "darwin",
#elif defined(__linux__)
            "linux",
#else
            "posix",
#endif
            h->frameless ? "true" : "false",
            al_launch ? "true" : "false");
        resolve_raw_json(h, gen, id, 1, info->str);
        g_string_free(info, TRUE);
    } else if (strcmp(cmd, "openExternal") == 0) {
        g_mutex_lock(&h->lock);
        int al_ext = h->allow_external;
        char *al_orig = h->allowed_origins ? g_strdup(h->allowed_origins) : NULL;
        g_mutex_unlock(&h->lock);
        char *url = payload ? json_obj_get_string(payload, "url") : NULL;
        if (!origin_allowed_by_csv(view ? lite_view_url(view) : NULL, al_orig)) {
            resolve_error(h, gen, id, "openExternal blocked by allowed_origins policy");
        } else if (!al_ext) {
            resolve_error(h, gen, id, "openExternal disabled by capability policy");
        } else if (!is_safe_http_url(url)) {
            resolve_error(h, gen, id, "openExternal only allows http:// or https:// URLs");
        } else {
#ifdef _WIN32
            wchar_t *wurl = (wchar_t *)g_utf8_to_utf16(url, -1, NULL, NULL, NULL);
            if (!wurl) {
                resolve_error(h, gen, id, "invalid UTF-8 URL");
            } else {
                HINSTANCE r = ShellExecuteW(NULL, L"open", wurl, NULL, NULL, SW_SHOWNORMAL);
                g_free(wurl);
                if ((INT_PTR)r > 32)
                    resolve_raw_json(h, gen, id, 1, "true");
                else
                    resolve_error(h, gen, id, "ShellExecuteW failed");
            }
#else
            char *err = NULL;
            if (ns_plat_open_external(url, &err) == 0) {
                resolve_raw_json(h, gen, id, 1, "true");
            } else {
                resolve_error(h, gen, id, err ? err : "openExternal failed");
                g_free(err);
            }
#endif
        }
        g_free(al_orig);
        g_free(url);
    } else if (strcmp(cmd, "launch") == 0) {
        g_mutex_lock(&h->lock);
        int al_launch = h->allow_launch;
        char *al_orig = h->allowed_origins ? g_strdup(h->allowed_origins) : NULL;
        g_mutex_unlock(&h->lock);
        if (!origin_allowed_by_csv(view ? lite_view_url(view) : NULL, al_orig)) {
            resolve_error(h, gen, id, "launch blocked by allowed_origins policy");
        } else if (!al_launch) {
            resolve_error(h, gen, id, "launch disabled (pass --allow-launch to enable)");
        } else {
            char *exe = payload ? json_obj_get_string(payload, "exe") : NULL;
            GPtrArray *args = payload ? json_obj_get_string_array(payload, "args") : NULL;
            if (!exe || !*exe || has_control_chars(exe) ||
                !g_file_test(exe, G_FILE_TEST_IS_REGULAR)) {
                resolve_error(h, gen, id, "invalid or missing executable path");
            } else {
#ifdef _WIN32
                GString *cmdline = g_string_new(NULL);
                append_win32_arg(cmdline, exe);
                int bad_arg = 0;
                if (args) {
                    for (guint i = 0; i < args->len; i++) {
                        const char *a = (const char *)g_ptr_array_index(args, i);
                        if (has_control_chars(a)) { bad_arg = 1; break; }
                        append_win32_arg(cmdline, a);
                    }
                }
                if (bad_arg) {
                    resolve_error(h, gen, id, "control character in launch arguments");
                } else {
                    wchar_t *wexe = (wchar_t *)g_utf8_to_utf16(exe, -1, NULL, NULL, NULL);
                    wchar_t *wcmd = (wchar_t *)g_utf8_to_utf16(cmdline->str, -1, NULL, NULL, NULL);
                    STARTUPINFOW si;
                    PROCESS_INFORMATION pi;
                    memset(&si, 0, sizeof si);
                    memset(&pi, 0, sizeof pi);
                    si.cb = sizeof si;
                    if (wexe && wcmd &&
                        CreateProcessW(wexe, wcmd, NULL, NULL, FALSE,
                                       CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
                        DWORD pid = pi.dwProcessId;
                        CloseHandle(pi.hThread);
                        CloseHandle(pi.hProcess);
                        char *ok_json = g_strdup_printf("{\"pid\":%lu}", (unsigned long)pid);
                        resolve_raw_json(h, gen, id, 1, ok_json);
                        g_free(ok_json);
                    } else {
                        char *emsg = g_strdup_printf("CreateProcessW failed (%lu)", GetLastError());
                        resolve_error(h, gen, id, emsg);
                        g_free(emsg);
                    }
                    g_free(wexe);
                    g_free(wcmd);
                }
                g_string_free(cmdline, TRUE);
#else
                int bad_arg = 0;
                if (args) {
                    for (guint i = 0; i < args->len; i++) {
                        if (has_control_chars((const char *)g_ptr_array_index(args, i))) {
                            bad_arg = 1;
                            break;
                        }
                    }
                }
                if (bad_arg) {
                    resolve_error(h, gen, id, "control character in launch arguments");
                } else {
                    unsigned long pid = 0;
                    char *err = NULL;
                    if (ns_plat_launch_process(exe, args, &pid, &err) == 0) {
                        char *ok_json = g_strdup_printf("{\"pid\":%lu}", pid);
                        resolve_raw_json(h, gen, id, 1, ok_json);
                        g_free(ok_json);
                    } else {
                        resolve_error(h, gen, id, err ? err : "launch failed");
                        g_free(err);
                    }
                }
#endif
            }
            if (args) g_ptr_array_free(args, TRUE);
            g_free(exe);
        }
        g_free(al_orig);
    } else if (strcmp(cmd, "fetch") == 0) {
        char *url = payload ? json_obj_get_string(payload, "url") : NULL;
        char *method = payload ? json_obj_get_string(payload, "method") : NULL;
        char *body = payload ? json_obj_get_string(payload, "body") : NULL;
        GHashTable *headers = payload ? json_obj_get_string_map(payload, "headers") : NULL;
        if (!method || !*method) {
            g_free(method);
            method = g_strdup("GET");
        } else {
            for (char *p = method; *p; p++)
                *p = (char)g_ascii_toupper(*p);
        }
        int method_ok = (strcmp(method, "GET") == 0 || strcmp(method, "POST") == 0 ||
                         strcmp(method, "PUT") == 0 || strcmp(method, "DELETE") == 0 ||
                         strcmp(method, "HEAD") == 0 || strcmp(method, "PATCH") == 0);
        g_mutex_lock(&h->lock);
        int al_fetch = h->allow_fetch;
        char *allow_hosts = h->allowed_fetch_hosts ? g_strdup(h->allowed_fetch_hosts) : NULL;
        char *al_orig = h->allowed_origins ? g_strdup(h->allowed_origins) : NULL;
        g_mutex_unlock(&h->lock);

        if (!origin_allowed_by_csv(view ? lite_view_url(view) : NULL, al_orig)) {
            resolve_error(h, gen, id, "host.fetch blocked by allowed_origins policy");
            g_free(al_orig);
            g_free(allow_hosts);
            g_free(url); g_free(method); g_free(body);
            if (headers) g_hash_table_destroy(headers);
        } else if (!al_fetch) {
            resolve_error(h, gen, id, "host.fetch disabled by capability policy");
            g_free(al_orig);
            g_free(allow_hosts);
            g_free(url); g_free(method); g_free(body);
            if (headers) g_hash_table_destroy(headers);
        } else if (!is_safe_http_url(url)) {
            resolve_error(h, gen, id, "host.fetch only allows http:// or https:// URLs");
            g_free(al_orig);
            g_free(allow_hosts);
            g_free(url); g_free(method); g_free(body);
            if (headers) g_hash_table_destroy(headers);
        } else if (!host_allowed_by_csv(url, allow_hosts)) {
            resolve_error(h, gen, id, "host.fetch blocked by allowed_fetch_hosts policy");
            g_free(al_orig);
            g_free(allow_hosts);
            g_free(url); g_free(method); g_free(body);
            if (headers) g_hash_table_destroy(headers);
        } else if (!method_ok) {
            resolve_error(h, gen, id, "unsupported HTTP method");
            g_free(al_orig);
            g_free(allow_hosts);
            g_free(url); g_free(method); g_free(body);
            if (headers) g_hash_table_destroy(headers);
        } else {
            g_free(al_orig);
            g_free(allow_hosts);
            int custom_handled = 0;
            g_mutex_lock(&h->lock);
            int (*http_fn)(const NsGuiHttpRequest *, NsGuiRequest *, gpointer) =
                h->cancelled ? NULL : h->actions.http_fetch;
            gpointer http_ud = h->actions.user_data;
            g_mutex_unlock(&h->lock);
            if (http_fn) {
                GPtrArray *hk_arr = g_ptr_array_new();
                GPtrArray *hv_arr = g_ptr_array_new();
                if (headers) {
                    GHashTableIter iter;
                    gpointer hk = NULL, hv = NULL;
                    g_hash_table_iter_init(&iter, headers);
                    while (g_hash_table_iter_next(&iter, &hk, &hv)) {
                        const char *k = (const char *)hk;
                        const char *v = (const char *)hv;
                        if (!is_safe_http_header_name(k) || has_control_chars(v))
                            continue;
                        g_ptr_array_add(hk_arr, (gpointer)k);
                        g_ptr_array_add(hv_arr, (gpointer)(v ? v : ""));
                    }
                }
                NsGuiHttpRequest hreq;
                memset(&hreq, 0, sizeof hreq);
                hreq.url = url;
                hreq.method = method;
                hreq.body = body;
                hreq.body_len = body ? strlen(body) : 0;
                hreq.header_keys = hk_arr->len ? (const char *const *)hk_arr->pdata : NULL;
                hreq.header_vals = hv_arr->len ? (const char *const *)hv_arr->pdata : NULL;
                hreq.n_headers = (size_t)hk_arr->len;
                NsGuiRequest *handle = ns_req_new(h, gen, id, "fetch", "{}");
                custom_handled = http_fn(&hreq, handle, http_ud) ? 1 : 0;
                g_ptr_array_free(hk_arr, TRUE);
                g_ptr_array_free(hv_arr, TRUE);
                if (custom_handled) {
                    g_free(url); g_free(method); g_free(body);
                    if (headers) g_hash_table_destroy(headers);
                } else {
                    ns_req_free(handle);
                }
            }
            if (!custom_handled) {
#if defined(NS_GUI_HTTP_BACKEND_NONE)
                resolve_error(h, gen, id, "HTTP backend disabled (built with -Dhttp_backend=none)");
                g_free(url); g_free(method); g_free(body);
                if (headers) g_hash_table_destroy(headers);
#else
                FetchJob *job = g_new0(FetchJob, 1);
                job->host = lite_host_ref(h);
                job->gen = gen;
                job->id = id;
                job->url = url;
                job->method = method;
                job->body = body;
                job->headers = headers;
                GError *err = NULL;
                g_mutex_lock(&h->lock);
                GThreadPool *pool = h->cancelled ? NULL : h->http_pool;
                gboolean pushed = pool ? g_thread_pool_push(pool, job, &err) : FALSE;
                g_mutex_unlock(&h->lock);
                if (!pushed) {
                    resolve_error(h, gen, id, err ? err->message : "HTTP worker pool unavailable");
                    g_clear_error(&err);
                    fetch_job_free(job);
                }
#endif
            }
        }
    } else {
        resolve_error(h, gen, id, "unknown host command");
    }

    g_free(cmd);
}

char *
ns_gui_json_get_string(const char *json, const char *key)
{
    if (!json || !key || !*key)
        return NULL;
    return json_obj_get_string(json, key);
}

int
ns_gui_json_get_int(const char *json, const char *key, int fallback)
{
    if (!json || !key || !*key)
        return fallback;
    return json_obj_get_int(json, key, fallback);
}

int
ns_gui_json_get_bool(const char *json, const char *key, int fallback)
{
    if (!json || !key || !*key)
        return fallback;
    return json_obj_get_bool(json, key, fallback);
}

double
ns_gui_json_get_double(const char *json, const char *key, double fallback)
{
    if (!json || !key || !*key)
        return fallback;
    return json_obj_get_double(json, key, fallback);
}

void
ns_gui_free(void *ptr)
{
    g_free(ptr);
}
