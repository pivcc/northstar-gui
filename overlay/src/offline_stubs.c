/* Northstar GUI — offline build stand-ins.
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The offline configuration (-DNS_OFFLINE / -Doffline=true) drops the sources
 * that cannot work without a transport or without OpenSSL: WebSocket, SSE,
 * WebCrypto and its JS binding. This file keeps their entry points resolvable
 * so the rest of the engine links unchanged. Every stub is a dead end:
 * ns_fetch_sync_hop() already refuses anything that is not file:/data:/about:,
 * so no page can reach these paths.
 */

#include <glib.h>
#include <string.h>

#include "ws.h"
#include "eventsource.h"
#include "safebrowsing.h"
#include "safebrowsing_google.h"
#include "js_internal.h"

/* ---- WebSocket ------------------------------------------------------- */

/* The JS binding asks this first and throws "WebSocket unsupported" when it
 * returns FALSE, which is exactly the behaviour we want offline. */
gboolean
ns_ws_available(void)
{
    return FALSE;
}

ns_ws *
ns_ws_new(const         char          *url,
          const         char          *origin,
          const         char          *top_url,
          const char *const           *protocols,
          const ns_ws_callbacks       *cbs,
          gpointer                     user_data)
{
    (void)url; (void)origin; (void)top_url;
    (void)protocols; (void)cbs; (void)user_data;
    return NULL;
}

gboolean
ns_ws_send_text(ns_ws *ws, const char *text, gsize len)
{
    (void)ws; (void)text; (void)len;
    return FALSE;
}

gboolean
ns_ws_send_binary(ns_ws *ws, const guint8 *data, gsize len)
{
    (void)ws; (void)data; (void)len;
    return FALSE;
}

void
ns_ws_close(ns_ws *ws, int code, const char *reason)
{
    (void)ws; (void)code; (void)reason;
}

int
ns_ws_state_get(ns_ws *ws)
{
    (void)ws;
    return NS_WS_STATE_CLOSED;
}

void
ns_ws_free(ns_ws *ws)
{
    (void)ws;
}

/* ---- Server-sent events ---------------------------------------------- */

struct ns_es {
    int unused;
};

ns_es *
ns_es_new(const char            *url,
          const char            *origin,
          const char            *last_event_id,
          ns_fetch_policy       *policy,
          const ns_es_callbacks *cbs,
          gpointer               user_data)
{
    (void)url; (void)origin; (void)last_event_id;
    (void)policy; (void)cbs; (void)user_data;
    /* Returning NULL makes the JS constructor throw a TypeError. */
    return NULL;
}

void
ns_es_close(ns_es *es)
{
    (void)es;
}

void
ns_es_free(ns_es *es)
{
    (void)es;
}

/* ---- Safe browsing --------------------------------------------------- */

/* The blocklist is hashed with OpenSSL and only ever matters for hosts, which
 * an offline build never visits: report "not blocked" and keep the
 * interstitial unreachable. */
gboolean
ns_safebrowsing_blocked(const char *host)
{
    (void)host;
    return FALSE;
}

ns_sb_verdict
ns_safebrowsing_check_url(const char *url)
{
    (void)url;
    return NS_SB_SAFE;
}

void
ns_safebrowsing_get_stats(ns_sb_stats *out)
{
    if (out) memset(out, 0, sizeof(*out));
}

void
ns_safebrowsing_allow_host(const char *host)
{
    (void)host;
}

/* ---- Google Safe Browsing (network-only) ----------------------------- */

gboolean
ns_sbg_available(void)
{
    return FALSE;
}

void
ns_sbg_start(void)
{
}

ns_sb_verdict
ns_sbg_check_url(const char *url)
{
    (void)url;
    return NS_SB_SAFE;
}

gboolean
ns_sbg_have_key(void)
{
    return FALSE;
}

void
ns_sbg_get_stats(ns_sb_stats *out)
{
    if (out) memset(out, 0, sizeof(*out));
}

char *
ns_safebrowsing_interstitial(const char *url, const char *host,
                            ns_sb_verdict verdict)
{
    (void)url; (void)host; (void)verdict;
    return NULL;
}

/* ---- WebCrypto ------------------------------------------------------- *//* Leaving crypto.subtle uninstalled is the whole point: the JS side then sees
 * no SubtleCrypto, which is the documented behaviour of a build without it. */
void
ns_webcrypto_install(JSContext *ctx, JSValueConst global, JSValueConst crypto)
{
    (void)ctx; (void)global; (void)crypto;
}

JSValue
ns_webcrypto_clone_key(JSContext *ctx, JSValueConst v)
{
    return JS_DupValue(ctx, v);
}
