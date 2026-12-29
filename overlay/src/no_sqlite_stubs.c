/* Northstar GUI — SQLite-backed storage, replaced by dead ends.
 *
 * The offline shell links no libsqlite3 (1.5 MB). Everything that needed it is
 * browser state an embedded UI has no use for:
 *
 *   cache.c       HTTP response cache       -- nothing is fetched over HTTP
 *   history.c     browsing history          -- a kiosk shell has no address bar
 *   idb.c         IndexedDB                 -- no origin gets a persistent profile
 *   sqlite_db.c   the open/harden/exec trio -- nothing else opens a database
 *
 * localStorage is untouched by this: it already uses one file per origin
 * (see ns_storage_path_for_origin in js.c), so pages keep their key/value
 * state across launches.
 *
 * Each stub keeps the exported signature so call sites compile unchanged and
 * behave the way a cold profile would: every cache lookup misses, every
 * history query comes back empty.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cache.h"
#include "history.h"
#include "idb.h"
#include "sqlite_db.h"

/* ---------------------------------------------------------------- */
/* HTTP cache                                                        */
/* ---------------------------------------------------------------- */

void
ns_cache_init(void)
{
}

void
ns_cache_shutdown(void)
{
}

void
ns_cache_clear(void)
{
}

/* Always a miss: the shell serves file:/data:/about: documents, which are read
 * straight from disk on every load. */
ns_cache_entry *
ns_cache_get(const char *url, const char *partition,
             const char *const *request_headers)
{
    (void)url;
    (void)partition;
    (void)request_headers;
    return NULL;
}

gboolean
ns_cache_is_fresh(const ns_cache_entry *e)
{
    return e != NULL;
}

void
ns_cache_entry_free(ns_cache_entry *e)
{
    if (!e) return;
    g_free(e->final_url);
    g_free(e->content_type);
    g_free(e->cors_allow_origin);
    g_free(e->etag);
    g_free(e->last_modified);
    if (e->body) g_byte_array_free(e->body, TRUE);
    g_free(e);
}

void
ns_cache_put(const char *url,
             const char *partition,
             const char *final_url,
             long status,
             const char *content_type,
             const char *cors_allow_origin,
             const ns_cache_policy_headers *policy,
             const char *etag,
             const char *last_modified,
             const char *cache_control,
             const char *expires_header,
             const char *vary,
             const char *const *request_headers,
             const void *body, gsize body_len)
{
    (void)url;            (void)partition;       (void)final_url;
    (void)status;         (void)content_type;    (void)cors_allow_origin;
    (void)policy;         (void)etag;            (void)last_modified;
    (void)cache_control;  (void)expires_header;  (void)vary;
    (void)request_headers;
    (void)body;           (void)body_len;
}

void
ns_cache_promote_304(const char *url,
                     const char *partition,
                     const char *const *request_headers,
                     const char *cache_control,
                     const char *expires_header)
{
    (void)url; (void)partition; (void)request_headers;
    (void)cache_control; (void)expires_header;
}

/* ---------------------------------------------------------------- */
/* History                                                           */
/* ---------------------------------------------------------------- */

void
ns_history_init(void)
{
}

void
ns_history_shutdown(void)
{
}

void
ns_history_clear(void)
{
}

void
ns_history_record(const char *url, const char *title)
{
    (void)url;
    (void)title;
}

GPtrArray *
ns_history_search(const char *query, guint limit)
{
    (void)query;
    (void)limit;
    return g_ptr_array_new_with_free_func(g_free);
}

char *
ns_history_html_page(void)
{
    /* about:history still has to render something, so hand back a page that
     * says what this build does instead of a bare 404. */
    return g_strdup(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<title>历史记录</title></head><body"
        " style=\"font-family:system-ui;padding:2em;color:#333\">"
        "<h1 style=\"font-size:1.2em;font-weight:600\">历史记录</h1>"
        "<p style=\"color:#666\">离线构建不保存浏览历史。</p>"
        "</body></html>");
}

/* ---------------------------------------------------------------- */
/* IndexedDB                                                         */
/* ---------------------------------------------------------------- */

/* Leaving indexedDB undefined is deliberate: the spec says a page must test for
 * it, and a stub object that silently drops writes is worse than absence. */
void
ns_idb_install(JSContext *ctx, JSValueConst global)
{
    (void)ctx;
    (void)global;
}

/* ---------------------------------------------------------------- */
/* SQLite plumbing                                                   */
/* ---------------------------------------------------------------- */

sqlite3 *
ns_sqlite_open(const char *tag, const char *path, int flags)
{
    (void)tag;
    (void)path;
    (void)flags;
    return NULL;
}

void
ns_sqlite_harden(sqlite3 *db)
{
    (void)db;
}

gboolean
ns_sqlite_exec(sqlite3 *db, const char *tag, const char *sql)
{
    (void)db;
    (void)tag;
    (void)sql;
    return FALSE;
}
