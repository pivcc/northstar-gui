/* Northstar GUI — offline transport shim.
 *
 * The official net.c is kept verbatim (no NS_OFFLINE surgery), so all of its
 * curl / public-suffix / OpenSSL / SQLite references are still compiled in.
 * In offline builds, curl_easy_* also serves registered in-memory HTML, custom
 * asset handlers (ns_offline_set_asset_handler), and virtual folder mappings
 * (ns_offline_map_folder) with traversal and symlink/reparse containment.
 *
 * Defining CURL_STATICLIB (meson.build, offline branch) drops the
 * __declspec(dllimport) from curl's declarations, so these definitions resolve
 * the plain curl_* symbols instead of the __imp_curl_* import thunks the DLL
 * would otherwise need.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <glib.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* Pull in the real declarations so every definition below type-checks against
 * the same prototypes net.c uses. */
#define CURL_DISABLE_TYPECHECK 1
#include <curl/curl.h>
#include <libpsl.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <sqlite3.h>

/* ---- in-memory HTML responder (for embedded SDK apps) ----------------- */

typedef size_t (*OfflineWriteFn)(char *ptr, size_t size, size_t nmemb, void *userdata);

typedef struct {
    char           *url;
    OfflineWriteFn  write_cb;
    void           *write_data;
    OfflineWriteFn  header_cb;
    void           *header_data;
    long            status;
    char            content_type[128];
    int             connect_only;
} OfflineEasy;

typedef struct {
    char   *data;
    size_t  len;
    char    content_type[128];
} OfflineMemPage;

static void
offline_mem_page_free(gpointer ptr)
{
    OfflineMemPage *p = (OfflineMemPage *)ptr;
    if (!p) return;
    g_free(p->data);
    g_free(p);
}

static GMutex      g_mem_mu;
static GHashTable *g_mem_pages = NULL; /* url -> OfflineMemPage* */

/* Optional custom asset handler (invoked synchronously on the engine thread). */
typedef int (*OfflineAssetHandlerCb)(const char     *url,
                                     const char     *method,
                                     int            *out_status,
                                     const char    **out_content_type,
                                     const void    **out_body,
                                     size_t         *out_body_len,
                                     void          (*(*out_free_fn))(void *),
                                     void          **out_free_ctx,
                                     void           *user_data);

void ns_offline_set_asset_handler(OfflineAssetHandlerCb cb, void *user_data);
int  ns_offline_map_folder(const char *host, const char *dir);
void ns_offline_clear_virtual_maps(void);
void ns_offline_set_mem_html(const char *url, const char *html, size_t len);
void ns_offline_set_mem_html_ct(const char *url, const char *html, size_t len,
                                const char *content_type);
void ns_offline_remove_mem_html(const char *url);
void ns_offline_clear_mem_html(void);

static OfflineAssetHandlerCb g_asset_cb = NULL;
static void                 *g_asset_ud = NULL;

typedef struct {
    char *host; /* lowercase host (e.g. "appassets") */
    char *dir;  /* canonical absolute directory path */
} VirtualMap;

static GPtrArray *g_vmaps = NULL;

void
ns_offline_set_asset_handler(OfflineAssetHandlerCb cb, void *user_data)
{
    g_mutex_lock(&g_mem_mu);
    g_asset_cb = cb;
    g_asset_ud = user_data;
    g_mutex_unlock(&g_mem_mu);
}

int
ns_offline_map_folder(const char *host, const char *dir)
{
    if (!host || !*host || !dir || !*dir)
        return -1;
    for (const unsigned char *p = (const unsigned char *)host; *p; p++) {
        if (*p <= 0x20 || *p == 0x7f || *p == '/' || *p == '\\' ||
            *p == ':' || *p == '?' || *p == '#' || *p == '@')
            return -1;
    }
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR))
        return -1;
#ifdef _WIN32
    char *canon = g_canonicalize_filename(dir, NULL);
#else
    char *rp = realpath(dir, NULL);
    char *canon = rp ? g_strdup(rp) : g_canonicalize_filename(dir, NULL);
    free(rp);
#endif
    if (!canon)
        return -1;
    char *hlow = g_ascii_strdown(host, -1);

    g_mutex_lock(&g_mem_mu);
    if (!g_vmaps)
        g_vmaps = g_ptr_array_new();
    for (guint i = 0; i < g_vmaps->len; i++) {
        VirtualMap *m = (VirtualMap *)g_ptr_array_index(g_vmaps, i);
        if (strcmp(m->host, hlow) == 0) {
            g_free(m->dir);
            m->dir = canon;
            g_free(hlow);
            g_mutex_unlock(&g_mem_mu);
            return 0;
        }
    }
    VirtualMap *m = g_new0(VirtualMap, 1);
    m->host = hlow;
    m->dir = canon;
    g_ptr_array_add(g_vmaps, m);
    g_mutex_unlock(&g_mem_mu);
    return 0;
}

void
ns_offline_clear_virtual_maps(void)
{
    g_mutex_lock(&g_mem_mu);
    if (g_vmaps) {
        for (guint i = 0; i < g_vmaps->len; i++) {
            VirtualMap *m = (VirtualMap *)g_ptr_array_index(g_vmaps, i);
            g_free(m->host);
            g_free(m->dir);
            g_free(m);
        }
        g_ptr_array_free(g_vmaps, TRUE);
        g_vmaps = NULL;
    }
    g_mutex_unlock(&g_mem_mu);
}

static const char *
offline_guess_mime(const char *path)
{
    if (!path) return "application/octet-stream";
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (g_ascii_strcasecmp(dot, ".html") == 0 || g_ascii_strcasecmp(dot, ".htm") == 0)
        return "text/html; charset=utf-8";
    if (g_ascii_strcasecmp(dot, ".css") == 0)  return "text/css; charset=utf-8";
    if (g_ascii_strcasecmp(dot, ".js") == 0 || g_ascii_strcasecmp(dot, ".mjs") == 0)
        return "application/javascript; charset=utf-8";
    if (g_ascii_strcasecmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (g_ascii_strcasecmp(dot, ".svg") == 0)  return "image/svg+xml";
    if (g_ascii_strcasecmp(dot, ".png") == 0)  return "image/png";
    if (g_ascii_strcasecmp(dot, ".jpg") == 0 || g_ascii_strcasecmp(dot, ".jpeg") == 0)
        return "image/jpeg";
    if (g_ascii_strcasecmp(dot, ".gif") == 0)  return "image/gif";
    if (g_ascii_strcasecmp(dot, ".webp") == 0) return "image/webp";
    if (g_ascii_strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    if (g_ascii_strcasecmp(dot, ".woff") == 0)  return "font/woff";
    if (g_ascii_strcasecmp(dot, ".ttf") == 0)   return "font/ttf";
    if (g_ascii_strcasecmp(dot, ".ico") == 0)   return "image/x-icon";
    if (g_ascii_strcasecmp(dot, ".txt") == 0)   return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

/* Safe path containment check for virtual host folder mappings. */
static gboolean
offline_path_inside_root(const char *root, const char *candidate)
{
    size_t rlen = strlen(root);
    if (rlen == 0) return FALSE;
#ifdef _WIN32
    if (g_ascii_strncasecmp(candidate, root, rlen) != 0)
        return FALSE;
#else
    if (strncmp(candidate, root, rlen) != 0)
        return FALSE;
#endif
    char next = candidate[rlen];
    return next == '\0' || next == '/' || next == '\\';
}

static int
offline_try_vmap(const char *url, int *out_status, const char **out_mime,
                 char **out_body, size_t *out_len)
{
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0))
        return 0;
    const char *rest = strstr(url, "://") + 3;
    const char *slash = strpbrk(rest, "/?#");
    size_t hlen = slash ? (size_t)(slash - rest) : strlen(rest);
    if (hlen == 0 || hlen > 255)
        return 0;
    char host_buf[256];
    memcpy(host_buf, rest, hlen);
    host_buf[hlen] = '\0';
    for (char *p = host_buf; *p; p++)
        *p = g_ascii_tolower(*p);

    const char *path_start = (slash && *slash == '/') ? slash : "/";
    const char *path_end = strpbrk(path_start, "?#");
    char *raw_rel = path_end ? g_strndup(path_start, (gsize)(path_end - path_start))
                             : g_strdup(path_start);
    char *dec_rel = g_uri_unescape_string(raw_rel, NULL);
    g_free(raw_rel);
    if (!dec_rel)
        return 0;

    /* Reject backslash traversal, Windows drive/UNC syntax, and ".." segments
     * (while allowing benign filenames like "report..v2.html"). */
    if (strchr(dec_rel, '\\') || strchr(dec_rel, ':')) {
        g_free(dec_rel);
        return 0;
    }
    {
        const char *seg = dec_rel;
        while (*seg) {
            while (*seg == '/') seg++;
            if (!*seg) break;
            const char *end = strchr(seg, '/');
            size_t slen = end ? (size_t)(end - seg) : strlen(seg);
            if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
                g_free(dec_rel);
                return 0;
            }
            if (!end) break;
            seg = end + 1;
        }
    }

    char *dir_copy = NULL;
    g_mutex_lock(&g_mem_mu);
    if (g_vmaps) {
        for (guint i = 0; i < g_vmaps->len; i++) {
            VirtualMap *m = (VirtualMap *)g_ptr_array_index(g_vmaps, i);
            if (strcmp(m->host, host_buf) == 0) {
                dir_copy = g_strdup(m->dir);
                break;
            }
        }
    }
    g_mutex_unlock(&g_mem_mu);
    if (!dir_copy) {
        g_free(dec_rel);
        return 0;
    }

    const char *rel = dec_rel;
    while (*rel == '/') rel++;
    if (*rel == '\0') rel = "index.html";
    char *joined = g_build_filename(dir_copy, rel, NULL);
#ifdef _WIN32
    char *canon = g_canonicalize_filename(joined, NULL);
#else
    char *rp = realpath(joined, NULL);
    char *canon = rp ? g_strdup(rp) : NULL;
    free(rp);
    if (!canon) {
        /* If file doesn't exist yet, still verify lexical containment for 404 vs 403. */
        char *lex = g_canonicalize_filename(joined, NULL);
        if (lex && offline_path_inside_root(dir_copy, lex)) {
            g_free(lex);
            g_free(joined);
            g_free(dec_rel);
            g_free(dir_copy);
            *out_status = 404;
            *out_mime = "text/plain; charset=utf-8";
            *out_body = g_strdup("Not Found");
            *out_len = 9;
            return 1;
        }
        g_free(lex);
    }
#endif
    g_free(joined);
    g_free(dec_rel);

    if (!canon || !offline_path_inside_root(dir_copy, canon)) {
        g_free(canon);
        g_free(dir_copy);
        *out_status = 403;
        *out_mime = "text/plain; charset=utf-8";
        *out_body = g_strdup("Forbidden");
        *out_len = 9;
        return 1;
    }
    g_free(dir_copy);

#ifdef _WIN32
    /* Reject NTFS symlinks/junctions (reparse points) to block root escape. */
    {
        wchar_t *wpath = (wchar_t *)g_utf8_to_utf16(canon, -1, NULL, NULL, NULL);
        if (wpath) {
            DWORD attrs = GetFileAttributesW(wpath);
            g_free(wpath);
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                g_free(canon);
                *out_status = 403;
                *out_mime = "text/plain; charset=utf-8";
                *out_body = g_strdup("Forbidden");
                *out_len = 9;
                return 1;
            }
        }
    }
#endif

    if (!g_file_test(canon, G_FILE_TEST_IS_REGULAR)) {
        g_free(canon);
        *out_status = 404;
        *out_mime = "text/plain; charset=utf-8";
        *out_body = g_strdup("Not Found");
        *out_len = 9;
        return 1;
    }

    gchar *contents = NULL;
    gsize len = 0;
    if (!g_file_get_contents(canon, &contents, &len, NULL)) {
        g_free(canon);
        return 0;
    }
    *out_status = 200;
    *out_mime = offline_guess_mime(canon);
    *out_body = contents;
    *out_len = (size_t)len;
    g_free(canon);
    return 1;
}

void
ns_offline_set_mem_html_ct(const char *url, const char *html, size_t len,
                           const char *content_type)
{
    if (!url || !*url)
        return;
    /* Normalize lookup key by stripping any ?query or #fragment. */
    const char *cut = strpbrk(url, "?#");
    char *key = cut ? g_strndup(url, (gsize)(cut - url)) : g_strdup(url);

    g_mutex_lock(&g_mem_mu);
    if (!html || len == 0) {
        if (g_mem_pages)
            g_hash_table_remove(g_mem_pages, key);
        g_free(key);
        g_mutex_unlock(&g_mem_mu);
        return;
    }
    if (!g_mem_pages)
        g_mem_pages = g_hash_table_new_full(g_str_hash, g_str_equal,
                                            g_free, offline_mem_page_free);
    OfflineMemPage *page = g_new0(OfflineMemPage, 1);
    page->data = (char *)g_malloc(len + 1);
    memcpy(page->data, html, len);
    page->data[len] = '\0';
    page->len = len;
    g_strlcpy(page->content_type,
              (content_type && *content_type) ? content_type : "text/html; charset=utf-8",
              sizeof page->content_type);
    g_hash_table_replace(g_mem_pages, key, page);
    g_mutex_unlock(&g_mem_mu);
}

void
ns_offline_set_mem_html(const char *url, const char *html, size_t len)
{
    ns_offline_set_mem_html_ct(url, html, len, "text/html; charset=utf-8");
}

void
ns_offline_remove_mem_html(const char *url)
{
    if (!url || !*url)
        return;
    const char *cut = strpbrk(url, "?#");
    char *key = cut ? g_strndup(url, (gsize)(cut - url)) : g_strdup(url);
    g_mutex_lock(&g_mem_mu);
    if (g_mem_pages)
        g_hash_table_remove(g_mem_pages, key);
    g_mutex_unlock(&g_mem_mu);
    g_free(key);
}

void
ns_offline_clear_mem_html(void)
{
    g_mutex_lock(&g_mem_mu);
    if (g_mem_pages) {
        g_hash_table_destroy(g_mem_pages);
        g_mem_pages = NULL;
    }
    g_mutex_unlock(&g_mem_mu);
}

static OfflineMemPage *
offline_lookup_mem_page_locked(const char *req_url)
{
    if (!g_mem_pages || !req_url || !*req_url)
        return NULL;
    OfflineMemPage *p = (OfflineMemPage *)g_hash_table_lookup(g_mem_pages, req_url);
    if (p)
        return p;
    const char *cut = strpbrk(req_url, "?#");
    if (!cut)
        return NULL;
    char *base = g_strndup(req_url, (gsize)(cut - req_url));
    p = (OfflineMemPage *)g_hash_table_lookup(g_mem_pages, base);
    g_free(base);
    return p;
}

/* ---- libcurl ---------------------------------------------------------- */

CURLcode
curl_global_init(long flags)
{
    (void)flags;
    return CURLE_OK;
}

void
curl_global_cleanup(void)
{
}

CURL *
curl_easy_init(void)
{
    g_mutex_lock(&g_mem_mu);
    int active = (g_mem_pages != NULL && g_hash_table_size(g_mem_pages) > 0) ||
                 (g_asset_cb != NULL) ||
                 (g_vmaps != NULL && g_vmaps->len > 0);
    g_mutex_unlock(&g_mem_mu);
    if (!active)
        return NULL;
    return (CURL *)g_new0(OfflineEasy, 1);
}

void
curl_easy_cleanup(CURL *curl)
{
    OfflineEasy *h = (OfflineEasy *)curl;
    if (!h) return;
    g_free(h->url);
    g_free(h);
}

CURLcode
curl_easy_setopt(CURL *curl, CURLoption option, ...)
{
    OfflineEasy *h = (OfflineEasy *)curl;
    if (!h) return CURLE_BAD_FUNCTION_ARGUMENT;
    va_list ap;
    va_start(ap, option);
    switch (option) {
    case CURLOPT_URL: {
        const char *u = va_arg(ap, const char *);
        g_free(h->url);
        h->url = u ? g_strdup(u) : NULL;
        break;
    }
    case CURLOPT_WRITEFUNCTION:
        h->write_cb = va_arg(ap, OfflineWriteFn);
        break;
    case CURLOPT_WRITEDATA:
        h->write_data = va_arg(ap, void *);
        break;
    case CURLOPT_HEADERFUNCTION:
        h->header_cb = va_arg(ap, OfflineWriteFn);
        break;
    case CURLOPT_HEADERDATA:
        h->header_data = va_arg(ap, void *);
        break;
    case CURLOPT_CONNECT_ONLY:
        h->connect_only = va_arg(ap, long) != 0;
        break;
    default:
        break;
    }
    va_end(ap);
    return CURLE_OK;
}

CURLcode
curl_easy_perform(CURL *curl)
{
    OfflineEasy *h = (OfflineEasy *)curl;
    if (!h || !h->url || h->connect_only)
        return CURLE_UNSUPPORTED_PROTOCOL;

    char *body = NULL;
    size_t body_len = 0;
    int status = 200;
    const char *content_type = "text/html; charset=utf-8";
    void (*ext_free)(void *) = NULL;
    void *ext_free_ctx = NULL;
    const void *ext_body = NULL;
    OfflineAssetHandlerCb asset_cb = NULL;
    void *asset_ud = NULL;

    g_mutex_lock(&g_mem_mu);
    OfflineMemPage *mp = offline_lookup_mem_page_locked(h->url);
    if (mp && mp->data && mp->len > 0) {
        body = (char *)g_malloc(mp->len);
        memcpy(body, mp->data, mp->len);
        body_len = mp->len;
        content_type = mp->content_type;
    } else {
        asset_cb = g_asset_cb;
        asset_ud = g_asset_ud;
    }
    g_mutex_unlock(&g_mem_mu);

    if (!body && asset_cb) {
        int cb_status = 200;
        const char *cb_ct = NULL;
        const void *cb_body = NULL;
        size_t cb_len = 0;
        void (*cb_free)(void *) = NULL;
        void *cb_free_ctx = NULL;
        if (asset_cb(h->url, "GET", &cb_status, &cb_ct, &cb_body, &cb_len,
                     &cb_free, &cb_free_ctx, asset_ud) == 1) {
            status = cb_status;
            if (cb_ct && *cb_ct) content_type = cb_ct;
            ext_body = cb_body;
            body_len = cb_len;
            ext_free = cb_free;
            ext_free_ctx = cb_free_ctx;
        }
    }

    if (!body && !ext_body) {
        if (!offline_try_vmap(h->url, &status, &content_type, &body, &body_len))
            return CURLE_UNSUPPORTED_PROTOCOL;
    }

    h->status = (long)status;
    g_strlcpy(h->content_type, content_type ? content_type : "application/octet-stream",
              sizeof h->content_type);
    if (h->header_cb) {
        char status_line[64];
        g_snprintf(status_line, sizeof status_line,
                   "HTTP/1.1 %d %s\r\n", status,
                   status == 200 ? "OK" : (status == 403 ? "Forbidden" :
                   (status == 404 ? "Not Found" : "Response")));
        char ct_line[256];
        g_snprintf(ct_line, sizeof ct_line, "Content-Type: %s\r\n", content_type);
        const char *hdrs[] = { status_line, ct_line, "Cache-Control: no-store\r\n", "\r\n" };
        for (size_t i = 0; i < G_N_ELEMENTS(hdrs); i++) {
            size_t hl = strlen(hdrs[i]);
            h->header_cb((char *)hdrs[i], 1, hl, h->header_data);
        }
    }
    const char *src = body ? body : (const char *)ext_body;
    if (h->write_cb && src && body_len > 0) {
        const size_t kChunk = 65536;
        size_t off = 0;
        while (off < body_len) {
            size_t n = body_len - off;
            if (n > kChunk) n = kChunk;
            size_t took = h->write_cb((char *)(src + off), 1, n, h->write_data);
            if (took != n) {
                g_free(body);
                if (ext_free && ext_free_ctx) ext_free(ext_free_ctx);
                return CURLE_WRITE_ERROR;
            }
            off += n;
        }
    }
    g_free(body);
    if (ext_free && ext_free_ctx) ext_free(ext_free_ctx);
    return CURLE_OK;
}

CURLcode
curl_easy_getinfo(CURL *curl, CURLINFO info, ...)
{
    OfflineEasy *h = (OfflineEasy *)curl;
    if (!h) return CURLE_BAD_FUNCTION_ARGUMENT;
    CURLcode rc = CURLE_OK;
    va_list ap;
    va_start(ap, info);
    switch (info) {
    case CURLINFO_RESPONSE_CODE:
        *va_arg(ap, long *) = h->status;
        break;
    case CURLINFO_EFFECTIVE_URL:
        *va_arg(ap, char **) = h->url;
        break;
    case CURLINFO_REDIRECT_COUNT:
        *va_arg(ap, long *) = 0L;
        break;
    case CURLINFO_CONTENT_TYPE:
        *va_arg(ap, char **) = (h->content_type[0] != '\0') ? h->content_type : NULL;
        break;
    default:
        rc = CURLE_UNKNOWN_OPTION;
        break;
    }
    va_end(ap);
    return rc;
}

const char *
curl_easy_strerror(CURLcode code)
{
    (void)code;
    return "offline: no network transport";
}

char *
curl_version(void)
{
    return (char *)"offline (no libcurl)";
}

curl_version_info_data *
curl_version_info(CURLversion age)
{
    (void)age;
    /* ns_net_init() guards with `if (vi && vi->ssl_version && ...)`. */
    return NULL;
}

time_t
curl_getdate(const char *p, const time_t *unused)
{
    (void)p; (void)unused;
    return (time_t)-1;
}

struct curl_slist *
curl_slist_append(struct curl_slist *list, const char *string)
{
    (void)list; (void)string;
    return NULL;
}

void
curl_slist_free_all(struct curl_slist *list)
{
    (void)list;
}

CURLSH *
curl_share_init(void)
{
    return NULL;           /* ns_net_share_new() bails out on NULL */
}

CURLSHcode
curl_share_setopt(CURLSH *share, CURLSHoption option, ...)
{
    (void)share; (void)option;
    return CURLSHE_BAD_OPTION;
}

CURLSHcode
curl_share_cleanup(CURLSH *share)
{
    (void)share;
    return CURLSHE_OK;
}

CURLM *
curl_multi_init(void)
{
    return NULL;
}

CURLMcode
curl_multi_cleanup(CURLM *multi)
{
    (void)multi;
    return CURLM_OK;
}

CURLMcode
curl_multi_add_handle(CURLM *multi, CURL *curl)
{
    (void)multi; (void)curl;
    return CURLM_BAD_HANDLE;
}

CURLMcode
curl_multi_remove_handle(CURLM *multi, CURL *curl)
{
    (void)multi; (void)curl;
    return CURLM_BAD_HANDLE;
}

CURLMcode
curl_multi_setopt(CURLM *multi, CURLMoption option, ...)
{
    (void)multi; (void)option;
    return CURLM_BAD_HANDLE;
}

CURLMcode
curl_multi_perform(CURLM *multi, int *running_handles)
{
    (void)multi;
    if (running_handles) *running_handles = 0;
    return CURLM_OK;
}

CURLMcode
curl_multi_poll(CURLM *multi, struct curl_waitfd extra_fds[],
                 unsigned int extra_nfds, int timeout_ms, int *numfds)
{
    (void)multi; (void)extra_fds; (void)extra_nfds; (void)timeout_ms;
    if (numfds) *numfds = 0;
    return CURLM_OK;
}

CURLMcode
curl_multi_timeout(CURLM *multi, long *timeout_ms)
{
    (void)multi;
    if (timeout_ms) *timeout_ms = -1;
    return CURLM_OK;
}

CURLMcode
curl_multi_wakeup(CURLM *multi)
{
    (void)multi;
    return CURLM_OK;
}

CURLMsg *
curl_multi_info_read(CURLM *multi, int *msgs_in_queue)
{
    (void)multi;
    if (msgs_in_queue) *msgs_in_queue = 0;
    return NULL;
}

/* ---- public suffix list ---------------------------------------------- */

const psl_ctx_t *
psl_builtin(void)
{
    return NULL;            /* all call sites guard with `if (psl)` */
}

int
psl_is_public_suffix(const psl_ctx_t *psl, const char *domain)
{
    (void)psl; (void)domain;
    return 0;
}

const char *
psl_registrable_domain(const psl_ctx_t *psl, const char *domain)
{
    (void)psl; (void)domain;
    return NULL;
}

/* ---- OpenSSL ---------------------------------------------------------- */

const char *
OpenSSL_version(int type)
{
    (void)type;
    return "offline (no OpenSSL)";
}

int
RAND_bytes(unsigned char *buf, int num)
{
    /* Only ns_rng_warmup_thread() calls this, purely to touch the RNG. */
    if (buf && num > 0) memset(buf, 0, (size_t)num);
    return 1;
}

/* ---- SQLite (about:diagnostics only) ---------------------------------- */

const char *
sqlite3_libversion(void)
{
    return "offline (no SQLite)";
}
