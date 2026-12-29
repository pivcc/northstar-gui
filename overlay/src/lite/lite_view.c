/* Northstar GUI — GTK-free page view.
 *
 * Everything that touches ns_page_session runs on the engine thread, exactly
 * like the GTK frontend did: requests are posted with ns_engine_thread_post and
 * results bounce back to the main loop as idle callbacks. The main thread only
 * ever sees a plain BGRA buffer it can hand to the window layer.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "lite_view.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enginethread.h"
#include "page_session.h"
#include "proc_limits.h"

extern void ns_browser_set_init_script_cb(char *(*cb)(const char *url, void *ud), void *ud);

enum {
    OP_OPEN,
    OP_RENDER,
    OP_VIEWPORT,
    OP_CLICK,
    OP_RELEASE,
    OP_KEY,
    OP_SCROLL,
    OP_SELECT,
    OP_HOVER,
    OP_SCROLLBAR,
    OP_EVAL,
    OP_DUMP,
    OP_CLOSE,
};

typedef struct {
    GMutex   lock;
    GCond    cond;
    int      done;
    char    *result;
    gint     refcount;
} SyncWait;

static SyncWait *
sync_wait_new(void)
{
    SyncWait *sw = g_new0(SyncWait, 1);
    g_mutex_init(&sw->lock);
    g_cond_init(&sw->cond);
    sw->refcount = 2; /* caller + engine thread */
    return sw;
}

static void
sync_wait_unref(SyncWait *sw)
{
    if (!sw) return;
    if (!g_atomic_int_dec_and_test(&sw->refcount))
        return;
    g_free(sw->result);
    g_cond_clear(&sw->cond);
    g_mutex_clear(&sw->lock);
    g_free(sw);
}

typedef struct {
    LiteView         *v;
    int               op;
    char             *url;
    char             *key;
    char             *code;
    int               x, y, dx, dy, mods, button, clicks, kind, keycode;
    int               w, h;
    int               load_seq;
    LiteTextCb        text_cb;
    gpointer          text_ud;
    LiteTextDestroyFn text_destroy;
    SyncWait         *sync;
} Req;

typedef struct {
    LiteView *v;
    int       op;
    int       ok;
    int       have_frame;
    int       animating;
    int       caret;
    int       page_w, page_h;
    int       scroll_x, scroll_y;
    int       prevented;
    int       kind;
    int       caret_checked;
    int       caret_valid;
    int       caret_x, caret_y, caret_h;
    int       caret_secret;
    char     *href;
    char     *cursor;
    char     *title;
    char     *url;
    char     *nav;
    char     *clipboard;
    char     *host_ndjson;
    char     *console_lines;
    char     *text_result;
    LiteTextCb        text_cb;
    gpointer          text_ud;
    LiteTextDestroyFn text_destroy;
} Res;

struct LiteView {
    int width, height;       /* window size in device pixels */
    double scale;            /* device pixels per CSS pixel */
    int page_w, page_h;      /* page size in CSS pixels */
    int scroll_x, scroll_y;  /* scroll offset in CSS pixels */
    int opened;
    int loading;
    int open_failed;

    /* Scrollbar probing: the engine has to be asked whether a press landed on
     * a scrollbar, which is asynchronous, so drags are buffered until the
     * answer arrives (same dance as the GTK frontend). */
    int sb_probe;
    int sb_dragging;
    int sb_last_x, sb_last_y;
    int sb_have_last;

    GMutex lock;
    GCond  close_cond;
    unsigned char *buf[2];   /* double buffer: engine writes back, swaps front */
    size_t buf_cap[2];
    unsigned char *present;  /* main-thread copy handed to the window layer */
    size_t present_cap;
    int front;
    int frame_w, frame_h;
    int frame_ver;
    /* Cross-frame merged damage rects accumulated until lite_view_take_frame(). */
    int dmg_full;
    int dmg_n;
    LiteDamageRect dmg_pending[LITE_MAX_DAMAGE_RECTS];
    LiteDamageRect dmg_out[LITE_MAX_DAMAGE_RECTS];
    char *init_script;       /* guarded by v->lock */

    int load_seq;
    int open_load_seq;       /* load_seq for current OP_OPEN, guarded by v->lock */
    int render_inflight;
    int render_pending;
    int hover_inflight;
    int hover_pending;
    int hover_x, hover_y;
    int hover_sent_x, hover_sent_y;
    int hover_has_sent;
    int drag_inflight;
    int drag_pending;
    int drag_x, drag_y;
    int want_tick;
    gint64 last_tick_us;
    int closed;
    int close_done;
    gint session_woke;       /* atomic flag set by ns_page_session wake cb */

    LiteWakeCb wake_cb;
    gpointer   wake_data;

    char host_tag[40];       /* per-view secret console prefix for window.host */

    char *title;
    char *url;
    char *cursor;
    char *clipboard;
    GPtrArray *host_msgs;    /* owned char* JSON lines from window.host */
    GPtrArray *console_msgs; /* owned char* non-bridge console.* lines */

    /* Focused editable control caret anchor in CSS viewport pixels. */
    int caret_valid;
    int caret_x, caret_y, caret_h;
    int caret_secret;

    ns_page_session *session; /* engine thread only */
};

/* Invokes the registered wakeup callback while still holding v->lock so that
 * lite_view_free() clearing wake_cb under v->lock guarantees no call can race
 * against CloseHandle(wake_ev) on shutdown. */
static void
view_signal_wake(LiteView *v)
{
    g_mutex_lock(&v->lock);
    if (!v->closed && v->wake_cb)
        v->wake_cb(v->wake_data);
    g_mutex_unlock(&v->lock);
}

static void
session_wake_cb(gpointer user_data)
{
    LiteView *v = (LiteView *)user_data;
    if (!v)
        return;
    g_atomic_int_set(&v->session_woke, 1);
    view_signal_wake(v);
}

/* Builds the zero-hook JS bridge for a specific navigation generation and
 * per-view console channel tag. Outbound messages are emitted via console.log
 * so OP_RENDER can drain them via ns_page_session_console() without calling
 * ns_page_session_eval() (which would reset s->frame_valid = 0 and break
 * ns_browser_tick() + damage tracking). */
static char *
build_host_bridge_js(const char *tag, int gen)
{
    return g_strdup_printf(
        "(function(){"
        "var TAG='%s',GEN=%d,seq=1,pending=Object.create(null),listeners=Object.create(null),channels=Object.create(null);"
        "var log=console.log.bind(console);"
        "function push(cmd,payload,want){"
        "var id=want?(seq++):0;"
        "try{log(TAG+JSON.stringify({gen:GEN,id:id,cmd:String(cmd||''),payload:payload||{}}));}catch(_e){}"
        "try{if(typeof requestAnimationFrame==='function')requestAnimationFrame(function(){});}catch(_e){}"
        "if(!want)return;"
        "return new Promise(function(resolve,reject){"
        "pending[id]={resolve:resolve,reject:reject};"
        "});"
        "}"
        "var resolveFn=function(gen,id,ok,data){"
        "if(gen!==GEN)return;"
        "var p=pending[id];"
        "if(!p)return;"
        "delete pending[id];"
        "if(ok)p.resolve(data);"
        "else p.reject(new Error(typeof data==='string'?data:'host error'));"
        "};"
        "var emitFn=function(ev,data){"
        "var list=listeners[String(ev||'')];"
        "if(!list||!list.length)return;"
        "var copy=list.slice();"
        "for(var i=0;i<copy.length;i++){try{copy[i](data);}catch(_e){}}"
        "};"
        "var chanFn=function(gen,id,data,closed){"
        "if(gen!==GEN)return;"
        "var ch=channels[String(id)];"
        "if(!ch)return;"
        "if(closed){delete channels[String(id)];if(typeof ch.onClose==='function'){try{ch.onClose();}catch(_e){}}return;}"
        "if(typeof ch.onData==='function'){try{ch.onData(data);}catch(_e){}}"
        "};"
        "function onChannelFn(id,onData,onClose){"
        "var key=String(id);"
        "channels[key]={onData:onData,onClose:onClose};"
        "return function(){delete channels[key];};"
        "}"
        "function offFn(ev,fn){"
        "ev=String(ev||'');"
        "var a=listeners[ev];"
        "if(!a)return;"
        "if(!fn){delete listeners[ev];return;}"
        "var i=a.indexOf(fn);"
        "if(i>=0)a.splice(i,1);"
        "}"
        "function onFn(ev,fn){"
        "ev=String(ev||'');"
        "if(!ev||typeof fn!=='function')return function(){};"
        "var a=listeners[ev]||(listeners[ev]=[]);"
        "a.push(fn);"
        "return function(){offFn(ev,fn);};"
        "}"
        "function onceFn(ev,fn){"
        "if(typeof fn!=='function')return function(){};"
        "var unsub=onFn(ev,function(d){unsub();fn(d);});"
        "return unsub;"
        "}"
        "var api=Object.freeze({"
        "minimize:function(){push('minimize',{},false);},"
        "close:function(){push('close',{},false);},"
        "startDrag:function(){push('drag',{},false);},"
        "openExternal:function(u){return push('openExternal',{url:String(u||'')},true);},"
        "launch:function(e,a){return push('launch',{exe:String(e||''),args:Array.isArray(a)?a.map(String):[]},true);},"
        "fetch:function(u,o){o=o||{};return push('fetch',{"
        "url:String(u||''),method:String(o.method||'GET'),"
        "body:o.body!=null?String(o.body):'',"
        "headers:(o.headers&&typeof o.headers==='object')?o.headers:{}"
        "},true);},"
        "call:function(c,p){return push(String(c||''),p||{},true);},"
        "on:onFn,"
        "off:offFn,"
        "once:onceFn,"
        "onChannel:onChannelFn"
        "});"
        "try{"
        "Object.defineProperty(window,'__ns_host_resolve',{value:resolveFn,writable:false,configurable:false,enumerable:false});"
        "Object.defineProperty(window,'__ns_host_emit',{value:emitFn,writable:false,configurable:false,enumerable:false});"
        "Object.defineProperty(window,'__ns_host_chan',{value:chanFn,writable:false,configurable:false,enumerable:false});"
        "Object.defineProperty(window,'host',{value:api,writable:false,configurable:false,enumerable:true});"
        "}catch(_e){"
        "window.__ns_host_resolve=resolveFn;"
        "window.__ns_host_emit=emitFn;"
        "window.__ns_host_chan=chanFn;"
        "window.host=api;"
        "}"
        "try{window.dispatchEvent(new Event('hostready'));}catch(_e){}"
        "})();",
        tag, gen);
}

/* Drains any window.host messages emitted via the console buffer without
 * touching s->frame_valid. O(1) when the console buffer is empty. */
static void
drain_host_queue(LiteView *v, ns_page_session *s, Res *res)
{
    if (!v || !s || !res)
        return;
    char *clog = ns_page_session_console(s);
    if (!clog || !*clog) {
        g_free(clog);
        return;
    }
    size_t tag_len = strlen(v->host_tag);
    GString *matched = NULL;
    GString *unmatched = NULL;
    const char *p = clog;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *hit = NULL;
        if (len > tag_len) {
            if (strncmp(p, v->host_tag, tag_len) == 0) {
                hit = p + tag_len;
            } else {
                /* Console lines may carry a level prefix such as "[log] ". */
                const char *cand = g_strstr_len(p, (gssize)len, v->host_tag);
                if (cand && cand > p && cand[-1] == ' ' &&
                    (size_t)(cand - p) <= 16)
                    hit = cand + tag_len;
            }
        }
        if (hit && hit < p + len && *hit == '{') {
            size_t jlen = (size_t)((p + len) - hit);
            if (!matched)
                matched = g_string_new(NULL);
            if (matched->len > 0)
                g_string_append_c(matched, '\n');
            g_string_append_len(matched, hit, (gssize)jlen);
        } else if (len > 0) {
            if (!unmatched)
                unmatched = g_string_new(NULL);
            if (unmatched->len > 0)
                g_string_append_c(unmatched, '\n');
            g_string_append_len(unmatched, p, (gssize)len);
        }
        if (!nl)
            break;
        p = nl + 1;
    }
    g_free(clog);
    if (matched)
        res->host_ndjson = g_string_free(matched, FALSE);
    if (unmatched)
        res->console_lines = g_string_free(unmatched, FALSE);
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */

/* Set NS_GUI_TRACE=1 to trace the engine round trips on stderr. */
static void
tr(const char *what, const char *detail)
{
    if (!g_getenv("NS_GUI_TRACE"))
        return;
    g_printerr("[trace] %s%s%s\n", what, detail ? ": " : "",
               detail ? detail : "");
}

static void
view_set_str(char **slot, const char *value)
{
    if (!value || !*value) {
        if (!*slot) return;
        g_free(*slot);
        *slot = NULL;
        return;
    }
    if (*slot && strcmp(*slot, value) == 0)
        return;
    char *copy = g_strdup(value);
    g_free(*slot);
    *slot = copy;
}

static void post(LiteView *v, Req *req);
static Req *req_new(LiteView *v, int op);
static int css_w(LiteView *v);
static int css_h(LiteView *v);
static void scroll_set(LiteView *v, int y);

static void
enqueue_host_ndjson(LiteView *v, const char *ndjson)
{
    if (!v || !ndjson || !*ndjson)
        return;
    if (!v->host_msgs)
        v->host_msgs = g_ptr_array_new_with_free_func(g_free);
    const char *p = ndjson;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0)
            g_ptr_array_add(v->host_msgs, g_strndup(p, len));
        if (!nl)
            break;
        p = nl + 1;
    }
}

static void
enqueue_console_lines(LiteView *v, const char *lines)
{
    if (!v || !lines || !*lines)
        return;
    if (!v->console_msgs)
        v->console_msgs = g_ptr_array_new_with_free_func(g_free);
    const char *p = lines;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0) {
            if (v->console_msgs->len >= 256)
                g_ptr_array_remove_index(v->console_msgs, 0);
            g_ptr_array_add(v->console_msgs, g_strndup(p, len));
        }
        if (!nl)
            break;
        p = nl + 1;
    }
}

static gboolean
deliver(gpointer data)
{
    Res *res = data;
    LiteView *v = res->v;

    if (v->closed)
        goto out;

    if (res->host_ndjson && *res->host_ndjson)
        enqueue_host_ndjson(v, res->host_ndjson);
    if (res->console_lines && *res->console_lines)
        enqueue_console_lines(v, res->console_lines);

    if (res->caret_checked) {
        v->caret_valid = res->caret_valid;
        if (res->caret_valid) {
            v->caret_x = res->caret_x;
            v->caret_y = res->caret_y;
            v->caret_h = res->caret_h;
            v->caret_secret = res->caret_secret;
        } else {
            v->caret_secret = 0;
        }
    }

    switch (res->op) {
    case OP_OPEN:
        if (res->url) {
            view_set_str(&v->url, res->url);
            view_set_str(&v->title, res->title);
        }
        if (res->ok) {
            v->opened = 1;
            v->loading = 0;
            v->open_failed = 0;
            v->page_w = res->page_w;
            v->page_h = res->page_h;
            g_mutex_lock(&v->lock);
            v->scroll_x = 0;
            v->scroll_y = 0;
            g_mutex_unlock(&v->lock);
            v->render_pending = 1;
        } else {
            v->loading = 0;
            v->open_failed = 1;
            v->caret_valid = 0;
        }
        /* A JS redirect right after load is followed the same way the GTK
         * frontend does it: reload the requested URL. */
        if (res->nav && *res->nav) {
            char *nav = g_strdup(res->nav);
            lite_view_load(v, nav);
            g_free(nav);
        }
        break;
    case OP_VIEWPORT:
        if (res->ok) {
            v->page_w = res->page_w;
            v->page_h = res->page_h;
            /* A taller viewport can leave the offset past the end. */
            int max = v->page_h - css_h(v);
            if (max < 0) max = 0;
            g_mutex_lock(&v->lock);
            if (v->scroll_y > max) v->scroll_y = max;
            if (v->scroll_y < 0) v->scroll_y = 0;
            g_mutex_unlock(&v->lock);
            v->render_pending = 1;
        }
        break;
    case OP_RENDER:
        v->render_inflight = 0;
        if (res->ok) {
            if (res->page_w > 0) v->page_w = res->page_w;
            if (res->page_h > 0) v->page_h = res->page_h;
            g_mutex_lock(&v->lock);
            if (res->scroll_x >= 0) v->scroll_x = res->scroll_x;
            if (res->scroll_y >= 0) v->scroll_y = res->scroll_y;
            else {
                /* Content may have shrunk under us (image loaded, list
                 * collapsed): keep the offset in range. */
                int max = v->page_h - css_h(v);
                if (max < 0) max = 0;
                if (v->scroll_y > max) v->scroll_y = max;
            }
            g_mutex_unlock(&v->lock);
            if (res->animating || res->caret) v->want_tick = 1;
            if (res->title) view_set_str(&v->title, res->title);
            if (res->url)   view_set_str(&v->url, res->url);
            if (res->clipboard) view_set_str(&v->clipboard, res->clipboard);
            if (res->have_frame) v->frame_ver++;
            if (res->nav && *res->nav) {
                char *nav = g_strdup(res->nav);
                lite_view_load(v, nav);
                g_free(nav);
            }
        }
        break;
    case OP_CLICK:
        if (res->href && *res->href) {
            lite_view_load(v, res->href);
        } else {
            v->render_pending = 1;
        }
        break;
    case OP_HOVER:
        if (v->hover_inflight > 0) v->hover_inflight--;
        view_set_str(&v->cursor, res->cursor);
        if (res->href && *res->href) view_set_str(&v->cursor, "pointer");
        if (res->ok) v->render_pending = 1;
        break;
    case OP_KEY:
        if (res->href && *res->href) lite_view_load(v, res->href);
        else v->render_pending = 1;
        break;
    case OP_SELECT:
        if (res->kind == 1 && v->drag_inflight > 0)
            v->drag_inflight--;
        if (res->kind == 4 && res->href && *res->href)
            view_set_str(&v->clipboard, res->href);
        v->render_pending = 1;
        break;
    case OP_SCROLLBAR:
        /* A press that the engine accepted means the pointer grabbed a
         * scrollbar thumb: from now on drags scroll instead of selecting.
         * Drags that arrived while we were still waiting are replayed here. */
        if (res->kind == 0) {
            if (res->ok) {
                v->sb_dragging = 1;
                if (v->sb_have_last) {
                    Req *req = req_new(v, OP_SCROLLBAR);
                    req->kind = 1;
                    req->x = v->sb_last_x;
                    req->y = v->sb_last_y;
                    post(v, req);
                }
            }
            v->sb_probe = 0;
        }
        v->render_pending = 1;
        break;
    case OP_EVAL:
        if (res->ok)
            v->render_pending = 1;
        if (res->text_cb)
            res->text_cb(res->text_result, res->text_ud);
        break;
    case OP_DUMP:
        if (res->text_cb)
            res->text_cb(res->text_result, res->text_ud);
        break;
    default:
        v->render_pending = 1;
        break;
    }

out:
    if (res->text_destroy)
        res->text_destroy(res->text_ud);
    g_free(res->href);
    g_free(res->cursor);
    g_free(res->title);
    g_free(res->url);
    g_free(res->nav);
    g_free(res->clipboard);
    g_free(res->host_ndjson);
    g_free(res->console_lines);
    g_free(res->text_result);
    g_free(res);
    return G_SOURCE_REMOVE;
}

static void
req_free(Req *req)
{
    if (req->text_destroy)
        req->text_destroy(req->text_ud);
    sync_wait_unref(req->sync);
    g_free(req->url);
    g_free(req->key);
    g_free(req->code);
    g_free(req);
}

static Res *
res_new(LiteView *v, int op)
{
    Res *res = g_new0(Res, 1);
    res->v = v;
    res->op = op;
    res->scroll_x = -1;
    res->scroll_y = -1;
    return res;
}

/* Creates the session on first use; engine thread only. */
static ns_page_session *
session_get(LiteView *v)
{
    if (v->session)
        return v->session;
    v->session = ns_page_session_new(NS_PROC_MAX_WIDTH, NS_PROC_MAX_HEIGHT);
    if (v->session) {
        ns_page_session_set_video_layers(v->session, FALSE);
        ns_page_session_set_wake(v->session, session_wake_cb, v);
    }
    return v->session;
}

/* Renders a frame into the back buffer and swaps it in. */
static void
do_render(LiteView *v, ns_page_session *s, Req *req, Res *res)
{
    ns_page_frame fr;
    memset(&fr, 0, sizeof fr);
    /* width/height are device pixels, scroll is in CSS pixels; the engine
     * applies `scale` when it maps one to the other. */
    int rw = req->w, rh = req->h;
    double sc;
    int sx, sy;
    g_mutex_lock(&v->lock);
    sc = v->scale > 0 ? v->scale : 1.0;
    sx = v->scroll_x;
    sy = v->scroll_y;
    g_mutex_unlock(&v->lock);
    /* The session caps its surfaces at NS_PROC_MAX_*; on a display whose device
     * pixels exceed that, keep the layout identical and render at a slightly
     * coarser ratio instead of cropping the page. */
    if (rw > NS_PROC_MAX_WIDTH || rh > NS_PROC_MAX_HEIGHT) {
        double f = MIN((double)NS_PROC_MAX_WIDTH / rw,
                       (double)NS_PROC_MAX_HEIGHT / rh);
        rw = (int)(rw * f);
        rh = (int)(rh * f);
        sc *= f;
    }
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    ns_page_session_set_frame_time(s, g_get_monotonic_time());
    if (ns_page_session_render(s, rw, rh, sx, sy,
                               sc, 1, &fr) != 0)
        return;

    res->ok = 1;
    res->page_w = fr.page_w;
    res->page_h = fr.page_h;
    res->scroll_x = fr.scroll_x;
    res->scroll_y = fr.scroll_y;
    res->animating = fr.animating;
    res->caret = fr.caret_blinking;
    /* Upstream 1.0.35-dev reports the native layout caret rect directly in
     * CSS viewport pixels — zero extra JS eval needed. */
    res->caret_checked = 1;
    if (fr.caret_h > 0) {
        res->caret_valid = 1;
        res->caret_x = fr.caret_x;
        res->caret_y = fr.caret_y;
        res->caret_h = fr.caret_h;
        res->caret_secret = fr.caret_secret;
    } else {
        res->caret_valid = 0;
        res->caret_secret = 0;
    }
    if (fr.nav && *fr.nav)     res->nav = g_strdup(fr.nav);
    if (fr.url && *fr.url && g_ascii_strncasecmp(fr.url, "data:", 5) != 0)
        res->url = g_strdup(fr.url);
    if (fr.title && *fr.title) res->title = g_strdup(fr.title);
    if (fr.clipboard)          res->clipboard = ns_page_session_clipboard(s);

    if (!fr.unchanged && fr.pixels && fr.width > 0 && fr.height > 0 &&
        fr.width <= NS_PROC_MAX_WIDTH && fr.height <= NS_PROC_MAX_HEIGHT &&
        fr.stride >= fr.width * 4) {
        size_t need = (size_t)fr.width * 4u * (size_t)fr.height;
        int dst_stride = fr.width * 4;
        g_mutex_lock(&v->lock);
        int back_idx = v->front ^ 1;
        if (v->buf_cap[back_idx] < need) {
            unsigned char *nb = (unsigned char *)g_try_realloc(v->buf[back_idx], need);
            if (!nb) {
                g_mutex_unlock(&v->lock);
                ns_page_frame_clear(&fr);
                return;
            }
            v->buf[back_idx] = nb;
            v->buf_cap[back_idx] = need;
        }
        unsigned char *back = v->buf[back_idx];
        for (int y = 0; y < fr.height; y++)
            memcpy(back + (size_t)y * dst_stride,
                   fr.pixels + (size_t)y * fr.stride,
                   (size_t)dst_stride);
        int prev_w = v->frame_w, prev_h = v->frame_h;
        v->frame_w = fr.width;
        v->frame_h = fr.height;
        v->front = back_idx;
        if (prev_w != fr.width || prev_h != fr.height || fr.n_damage <= 0 || !fr.damage) {
            v->dmg_full = 1;
            v->dmg_n = 0;
        } else if (!v->dmg_full) {
            for (int i = 0; i < fr.n_damage; i++) {
                if (v->dmg_n >= LITE_MAX_DAMAGE_RECTS) {
                    v->dmg_full = 1;
                    v->dmg_n = 0;
                    break;
                }
                LiteDamageRect r = {
                    fr.damage[i * 4 + 0], fr.damage[i * 4 + 1],
                    fr.damage[i * 4 + 2], fr.damage[i * 4 + 3]
                };
                if (r.w > 0 && r.h > 0)
                    v->dmg_pending[v->dmg_n++] = r;
            }
        }
        g_mutex_unlock(&v->lock);
        res->have_frame = 1;
    }
    ns_page_frame_clear(&fr);
}

static char *
view_init_script_cb(const char *url, void *ud)
{
    LiteView *v = (LiteView *)ud;
    (void)url;
    if (!v)
        return NULL;
    GString *out = g_string_new(NULL);
    g_mutex_lock(&v->lock);
    char *bridge = build_host_bridge_js(v->host_tag, v->open_load_seq);
    char *extra = v->init_script ? g_strdup(v->init_script) : NULL;
    g_mutex_unlock(&v->lock);
    if (bridge) {
        g_string_append(out, bridge);
        g_string_append_c(out, '\n');
        g_free(bridge);
    }
    if (extra && *extra)
        g_string_append(out, extra);
    g_free(extra);
    return g_string_free(out, out->len == 0);
}

static void
view_install_init_hook(LiteView *v)
{
    ns_browser_set_init_script_cb(view_init_script_cb, v);
}

void
lite_view_set_init_script(LiteView *v, const char *js)
{
    if (!v)
        return;
    g_mutex_lock(&v->lock);
    g_free(v->init_script);
    v->init_script = (js && *js) ? g_strdup(js) : NULL;
    g_mutex_unlock(&v->lock);
}

/* Engine-thread job: runs one request against the session and posts its result. */
static void
run_req(gpointer data)
{
    Req *req = data;
    LiteView *v = req->v;

    if (req->op == OP_CLOSE) {
        if (v->session) {
            ns_page_session_set_wake(v->session, NULL, NULL);
            ns_page_session_free(v->session);
        }
        req_free(req);
        /* Final touch of `v`: signal lite_view_free() and never touch `v`
         * again afterwards (no deliver idle, no wake callback). */
        g_mutex_lock(&v->lock);
        v->session = NULL;
        v->close_done = 1;
        g_cond_signal(&v->close_cond);
        g_mutex_unlock(&v->lock);
        return;
    }

    ns_page_session *s = session_get(v);
    if (!s) {
        if (req->sync) {
            g_mutex_lock(&req->sync->lock);
            req->sync->done = 1;
            g_cond_signal(&req->sync->cond);
            g_mutex_unlock(&req->sync->lock);
            req_free(req);
            return;
        }
        Res *res = res_new(v, req->op);
        g_idle_add(deliver, res);
        view_signal_wake(v);
        req_free(req);
        return;
    }

    Res *res = res_new(v, req->op);
    switch (req->op) {
    case OP_OPEN: {
        ns_page_info info;
        memset(&info, 0, sizeof info);
        g_mutex_lock(&v->lock);
        v->open_load_seq = req->load_seq;
        g_mutex_unlock(&v->lock);
        view_install_init_hook(v);
        tr("open begin", req->url);
        int open_rc = ns_page_session_open(s, req->url, req->w, req->h,
                                           NS_PROC_SETTLE_MS, 1, 1, &info);
        ns_browser_set_init_script_cb(NULL, NULL);
        tr("open end", open_rc == 0 ? "ok" : "failed");
        if (open_rc == 0 && info.ok) {
            res->ok = 1;
            res->page_w = info.page_width;
            res->page_h = info.page_height;
            res->title = g_strdup(info.title ? info.title : "");
            if (info.url && *info.url && g_ascii_strncasecmp(info.url, "data:", 5) != 0)
                res->url = g_strdup(info.url);
            res->nav = info.nav ? g_strdup(info.nav) : NULL;
            drain_host_queue(v, s, res);
        }
        ns_page_info_clear(&info);
        break;
    }
    case OP_RENDER:
        tr("render begin", NULL);
        do_render(v, s, req, res);
        if (res->ok)
            drain_host_queue(v, s, res);
        tr("render end", NULL);
        break;
    case OP_VIEWPORT: {
        ns_page_info info;
        memset(&info, 0, sizeof info);
        if (ns_page_session_set_viewport(s, req->w, req->h, &info) == 0) {
            res->ok = info.ok;
            res->page_w = info.page_width;
            res->page_h = info.page_height;
        }
        ns_page_info_clear(&info);
        break;
    }
    case OP_CLICK:
        res->href = ns_page_session_click(s, req->x, req->y, req->mods);
        drain_host_queue(v, s, res);
        break;
    case OP_RELEASE:
        res->href = ns_page_session_release(s, &res->ok);
        drain_host_queue(v, s, res);
        break;
    case OP_KEY:
        res->href = ns_page_session_key(s, req->kind, req->key, req->code,
                                        req->keycode, req->mods,
                                        &res->prevented);
        drain_host_queue(v, s, res);
        break;
    case OP_SCROLL:
        res->ok = ns_page_session_scroll(s, req->x, req->y, req->dx, req->dy);
        break;
    case OP_SELECT:
        res->kind = req->kind;
        res->href = ns_page_session_select(s, req->kind, req->x, req->y);
        break;
    case OP_HOVER:
        res->ok = ns_page_session_hover(s, req->x, req->y, &res->href,
                                        &res->cursor) == 1;
        break;
    case OP_SCROLLBAR:
        res->kind = req->kind;
        res->ok = ns_page_session_scrollbar(s, req->kind, req->x, req->y);
        break;
    case OP_EVAL:
        if (req->url && *req->url) {
            char *r = ns_page_session_eval(s, req->url);
            res->ok = 1;
            drain_host_queue(v, s, res);
            if (req->sync) {
                g_mutex_lock(&req->sync->lock);
                req->sync->result = r;
                req->sync->done = 1;
                g_cond_signal(&req->sync->cond);
                g_mutex_unlock(&req->sync->lock);
            } else if (req->text_cb) {
                res->text_result = r;
                res->text_cb = req->text_cb;
                res->text_ud = req->text_ud;
                res->text_destroy = req->text_destroy;
                req->text_cb = NULL;
                req->text_ud = NULL;
                req->text_destroy = NULL;
            } else {
                g_free(r);
            }
        } else if (req->sync) {
            g_mutex_lock(&req->sync->lock);
            req->sync->done = 1;
            g_cond_signal(&req->sync->cond);
            g_mutex_unlock(&req->sync->lock);
        } else if (req->text_cb) {
            res->text_cb = req->text_cb;
            res->text_ud = req->text_ud;
            res->text_destroy = req->text_destroy;
            req->text_cb = NULL;
            req->text_ud = NULL;
            req->text_destroy = NULL;
        }
        break;
    case OP_DUMP: {
        char *raw = (req->url && *req->url) ? ns_page_session_dump(s, req->url) : NULL;
        /* Upstream ns_page_session_dump(..., "dom") may truncate multi-byte
         * UTF-8 text nodes on a raw byte boundary; repair before exposing. */
        char *d = raw ? g_utf8_make_valid(raw, -1) : NULL;
        g_free(raw);
        res->ok = (d != NULL);
        if (req->sync) {
            g_mutex_lock(&req->sync->lock);
            req->sync->result = d;
            req->sync->done = 1;
            g_cond_signal(&req->sync->cond);
            g_mutex_unlock(&req->sync->lock);
        } else if (req->text_cb) {
            res->text_result = d;
            res->text_cb = req->text_cb;
            res->text_ud = req->text_ud;
            res->text_destroy = req->text_destroy;
            req->text_cb = NULL;
            req->text_ud = NULL;
            req->text_destroy = NULL;
        } else {
            g_free(d);
        }
        break;
    }
    default:
        break;
    }
    if (res->href && !*res->href)
        g_clear_pointer(&res->href, g_free);

    if (req->sync && (req->op == OP_EVAL || req->op == OP_DUMP)) {
        /* Sync caller handles its own result without bouncing to idle loop
         * unless OP_EVAL emitted console/host messages. */
        if (req->op == OP_DUMP || (!res->host_ndjson && !res->console_lines)) {
            req_free(req);
            g_free(res->href);
            g_free(res->cursor);
            g_free(res->title);
            g_free(res->url);
            g_free(res->nav);
            g_free(res->clipboard);
            g_free(res->host_ndjson);
            g_free(res->console_lines);
            g_free(res->text_result);
            g_free(res);
            return;
        }
    }

    req_free(req);
    g_idle_add(deliver, res);
    view_signal_wake(v);
}

static void
post(LiteView *v, Req *req)
{
    req->v = v;
    ns_engine_thread_post(run_req, req);
}

static Req *
req_new(LiteView *v, int op)
{
    Req *req = g_new0(Req, 1);
    req->v = v;
    req->op = op;
    req->w = v->width;
    req->h = v->height;
    return req;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */

LiteView *
lite_view_new(int width, int height)
{
    LiteView *v = g_new0(LiteView, 1);
    g_mutex_init(&v->lock);
    g_cond_init(&v->close_cond);
    v->width = width > 0 ? width : 1;
    v->height = height > 0 ? height : 1;
    v->scale = 1.0;
    guint32 r1 = g_random_int();
    guint32 r2 = g_random_int();
    g_snprintf(v->host_tag, sizeof v->host_tag, "__NS_HOST_%08x%08x:", r1, r2);
    /* Allocate framebuffers lazily on first render with g_try_realloc instead of
     * reserving 3 x 6144x3456x4 (~243 MiB) upfront, avoiding OOM aborts on x86
     * or low-memory systems. */
    return v;
}

void
lite_view_set_wake_cb(LiteView *v, LiteWakeCb cb, gpointer user_data)
{
    if (!v)
        return;
    g_mutex_lock(&v->lock);
    v->wake_cb = cb;
    v->wake_data = user_data;
    g_mutex_unlock(&v->lock);
}

void
lite_view_free(LiteView *v)
{
    if (!v)
        return;
    g_mutex_lock(&v->lock);
    v->closed = 1;
    v->wake_cb = NULL;
    v->wake_data = NULL;
    g_mutex_unlock(&v->lock);
    post(v, req_new(v, OP_CLOSE));
    /* Wait until OP_CLOSE completes on the engine thread while draining any
     * pending GLib idle callbacks so no deliver() or engine job can touch `v`
     * after free. */
    g_mutex_lock(&v->lock);
    while (!v->close_done) {
        g_mutex_unlock(&v->lock);
        while (g_main_context_iteration(NULL, FALSE))
            ;
        g_mutex_lock(&v->lock);
        if (v->close_done)
            break;
        g_cond_wait_until(&v->close_cond, &v->lock,
                          g_get_monotonic_time() + 10000);
    }
    g_mutex_unlock(&v->lock);
    while (g_main_context_iteration(NULL, FALSE))
        ;
    if (v->host_msgs)
        g_ptr_array_free(v->host_msgs, TRUE);
    if (v->console_msgs)
        g_ptr_array_free(v->console_msgs, TRUE);
    g_free(v->buf[0]);
    g_free(v->buf[1]);
    g_free(v->present);
    g_free(v->title);
    g_free(v->url);
    g_free(v->cursor);
    g_free(v->clipboard);
    g_free(v->init_script);
    g_cond_clear(&v->close_cond);
    g_mutex_clear(&v->lock);
    g_free(v);
}

/* Viewport size in CSS pixels (what the layout engine works in). */
static int
css_w(LiteView *v)
{
    double s = v->scale > 0 ? v->scale : 1.0;
    int w = (int)(v->width / s);
    return w > 1 ? w : 1;
}

static int
css_h(LiteView *v)
{
    double s = v->scale > 0 ? v->scale : 1.0;
    int h = (int)(v->height / s);
    return h > 1 ? h : 1;
}

void
lite_view_load(LiteView *v, const char *url)
{
    if (!url || !*url)
        return;
    view_set_str(&v->url, url);
    v->loading = 1;
    v->open_failed = 0;
    v->caret_valid = 0;
    v->hover_inflight = 0;
    v->hover_pending = 0;
    v->hover_has_sent = 0;
    v->drag_inflight = 0;
    v->drag_pending = 0;
    v->load_seq++;
    if (v->host_msgs)
        g_ptr_array_set_size(v->host_msgs, 0);
    Req *req = req_new(v, OP_OPEN);
    req->url = g_strdup(url);
    req->w = css_w(v);
    req->h = css_h(v);
    req->load_seq = v->load_seq;
    post(v, req);
}

void
lite_view_reload(LiteView *v)
{
    const char *cur = v->url ? v->url : NULL;
    if (cur && *cur)
        lite_view_load(v, cur);
}

void
lite_view_resize(LiteView *v, int width, int height)
{
    if (width <= 1 || height <= 1)
        return;
    g_mutex_lock(&v->lock);
    v->width = width;
    v->height = height;
    g_mutex_unlock(&v->lock);
    if (!v->opened)
        return;
    Req *req = req_new(v, OP_VIEWPORT);
    req->w = css_w(v);
    req->h = css_h(v);
    post(v, req);
    v->render_pending = 1;
}

void
lite_view_set_scale(LiteView *v, double scale)
{
    if (!(scale > 0) || scale == v->scale)
        return;
    g_mutex_lock(&v->lock);
    v->scale = scale;
    g_mutex_unlock(&v->lock);
    if (!v->opened)
        return;
    Req *req = req_new(v, OP_VIEWPORT);
    req->w = css_w(v);
    req->h = css_h(v);
    post(v, req);
    v->render_pending = 1;
}

double
lite_view_scale(LiteView *v)
{
    return v->scale;
}

/* Scrollbar press/drag/release. Coordinates are window device pixels: the
 * engine hit-tests the viewport itself, so the scroll offset is added, not the
 * page origin. Returns 1 while the scrollbar owns the pointer. */
int
lite_view_scrollbar(LiteView *v, int kind, int x, int y)
{
    if (!v->opened)
        return 0;
    double s = v->scale > 0 ? v->scale : 1.0;

    if (kind == 0) {
        v->sb_probe = 1;
        v->sb_dragging = 0;
        v->sb_have_last = 0;
    } else if (kind == 1) {
        if (!v->sb_dragging) {
            if (v->sb_probe) {
                /* Answer not in yet: remember where the pointer is and let the
                 * press handler replay it once we know the verdict. */
                v->sb_last_x = v->scroll_x + (int)(x / s);
                v->sb_last_y = v->scroll_y + (int)(y / s);
                v->sb_have_last = 1;
                return 1;
            }
            return 0;
        }
    } else { /* release */
        int was = v->sb_dragging || v->sb_probe;
        v->sb_dragging = 0;
        v->sb_probe = 0;
        v->sb_have_last = 0;
        if (!was)
            return 0;
        Req *req = req_new(v, OP_SCROLLBAR);
        req->kind = 2;
        post(v, req);
        return 1;
    }

    Req *req = req_new(v, OP_SCROLLBAR);
    req->kind = kind;
    req->x = v->scroll_x + (int)(x / s);
    req->y = v->scroll_y + (int)(y / s);
    post(v, req);
    return 1;
}

/* Converts window device pixels to page CSS coordinates (scroll offset plus
 * the device pixel ratio). */
static void
to_page(LiteView *v, int x, int y, int *px, int *py)
{
    double s = v->scale > 0 ? v->scale : 1.0;
    *px = v->scroll_x + (int)(x / s);
    *py = v->scroll_y + (int)(y / s);
}

void
lite_view_mouse_move(LiteView *v, int x, int y)
{
    if (!v->opened)
        return;
    int px = 0, py = 0;
    to_page(v, x, y, &px, &py);
    if (!v->hover_pending && v->hover_has_sent &&
        px == v->hover_sent_x && py == v->hover_sent_y)
        return;
    v->hover_x = px;
    v->hover_y = py;
    v->hover_pending = 1;
}

void
lite_view_mouse_down(LiteView *v, int x, int y, int button, int mods,
                     int clicks)
{
    if (!v->opened)
        return;
    if (button == 1) { /* middle click: open the link under the pointer */
        v->hover_inflight++;
        Req *req = req_new(v, OP_HOVER);
        to_page(v, x, y, &req->x, &req->y);
        post(v, req);
        return;
    }
    Req *req = req_new(v, OP_CLICK);
    to_page(v, x, y, &req->x, &req->y);
    req->mods = mods;
    post(v, req);

    if (clicks == 2 || clicks == 3) {
        Req *sel = req_new(v, OP_SELECT);
        to_page(v, x, y, &sel->x, &sel->y);
        sel->kind = clicks == 2 ? 5 : 6;
        post(v, sel);
    } else if (mods & 1) { /* shift-click extends the selection */
        v->drag_inflight++;
        Req *sel = req_new(v, OP_SELECT);
        to_page(v, x, y, &sel->x, &sel->y);
        sel->kind = 1;
        post(v, sel);
    }
}

void
lite_view_mouse_up(LiteView *v, int x, int y)
{
    if (!v->opened)
        return;
    if (v->drag_pending) {
        v->drag_pending = 0;
        v->drag_inflight++;
        Req *dreq = req_new(v, OP_SELECT);
        dreq->x = v->drag_x;
        dreq->y = v->drag_y;
        dreq->kind = 1;
        post(v, dreq);
    }
    Req *req = req_new(v, OP_RELEASE);
    to_page(v, x, y, &req->x, &req->y);
    post(v, req);
    int px = 0, py = 0;
    to_page(v, x, y, &px, &py);
    v->hover_x = px;
    v->hover_y = py;
    v->hover_pending = 1;
}

void
lite_view_mouse_drag(LiteView *v, int x, int y)
{
    if (!v->opened)
        return;
    int px = 0, py = 0;
    to_page(v, x, y, &px, &py);
    v->drag_x = px;
    v->drag_y = py;
    v->drag_pending = 1;
}

void
lite_view_wheel(LiteView *v, int x, int y, double dx, double dy)
{
    (void)x;
    (void)y;
    if (!v->opened)
        return;
    /* Document scrolling is driven by the viewport offset handed to
     * ns_page_session_render(), not by the engine's scroll hit test (that one
     * moves nested scrolling boxes). Horizontal wheel input is ignored: the
     * shell has no horizontal scrollbar. */
    (void)dx;
    scroll_set(v, v->scroll_y + (int)(dy * 60.0));
}

/* Scrolls the *document* to an absolute CSS offset. The engine paints the
 * root at the offset passed to ns_page_session_render(), so the shell owns this
 * value; ns_page_session_scroll() only moves nested scrolling boxes. */
static void
scroll_set(LiteView *v, int y)
{
    int vh = css_h(v);
    int max = v->page_h - vh;
    if (max < 0)
        max = 0;
    if (y < 0)
        y = 0;
    if (y > max)
        y = max;
    if (y == v->scroll_y)
        return;
    int dy_scroll = y - v->scroll_y;
    g_mutex_lock(&v->lock);
    v->scroll_y = y;
    g_mutex_unlock(&v->lock);
    if (v->caret_valid)
        v->caret_y -= dy_scroll;
    v->render_pending = 1;
}

void
lite_view_scroll_by(LiteView *v, int dy)
{
    if (!v->opened)
        return;
    if (dy == 0) {
        /* Still repaint: the shell uses this to redraw the scrollbar after a
         * drag ends. */
        v->render_pending = 1;
        return;
    }
    scroll_set(v, v->scroll_y + dy);
}

void
lite_view_key(LiteView *v, int kind, const char *key, const char *code,
              int keycode, int mods)
{
    if (!v->opened)
        return;
    Req *req = req_new(v, OP_KEY);
    req->kind = kind;
    req->key = g_strdup(key ? key : "");
    req->code = g_strdup(code ? code : "");
    req->keycode = keycode;
    req->mods = mods;
    post(v, req);
}

void
lite_view_text(LiteView *v, const char *utf8)
{
    if (!utf8 || !*utf8)
        return;
    lite_view_key(v, 2, utf8, "", 0, 0);
}

void
lite_view_eval(LiteView *v, const char *js)
{
    if (!v || v->closed || !v->opened || !js || !*js)
        return;
    Req *req = req_new(v, OP_EVAL);
    req->url = g_strdup(js);
    post(v, req);
}

void
lite_view_eval_result(LiteView *v, const char *js,
                      LiteTextCb cb, gpointer user_data,
                      LiteTextDestroyFn destroy_fn)
{
    if (!v || v->closed || !v->opened || !js || !*js || !cb) {
        if (destroy_fn) destroy_fn(user_data);
        return;
    }
    Req *req = req_new(v, OP_EVAL);
    req->url = g_strdup(js);
    req->text_cb = cb;
    req->text_ud = user_data;
    req->text_destroy = destroy_fn;
    post(v, req);
}

void
lite_view_dump(LiteView *v, const char *kind,
               LiteTextCb cb, gpointer user_data,
               LiteTextDestroyFn destroy_fn)
{
    if (!v || v->closed || !v->opened || !kind || !*kind || !cb) {
        if (destroy_fn) destroy_fn(user_data);
        return;
    }
    Req *req = req_new(v, OP_DUMP);
    req->url = g_strdup(kind);
    req->text_cb = cb;
    req->text_ud = user_data;
    req->text_destroy = destroy_fn;
    post(v, req);
}

static char *
view_sync_text_op(LiteView *v, int op, const char *arg, int timeout_ms)
{
    if (!v || v->closed || !v->opened || !arg || !*arg)
        return NULL;
    if (timeout_ms <= 0) timeout_ms = 5000;
    SyncWait *sw = sync_wait_new();
    Req *req = req_new(v, op);
    req->url = g_strdup(arg);
    req->sync = sw;
    post(v, req);

    gint64 deadline = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    char *out = NULL;
    g_mutex_lock(&sw->lock);
    while (!sw->done) {
        if (!g_cond_wait_until(&sw->cond, &sw->lock, deadline))
            break;
    }
    if (sw->done) {
        out = sw->result;
        sw->result = NULL;
    }
    g_mutex_unlock(&sw->lock);
    sync_wait_unref(sw);
    return out;
}

char *
lite_view_eval_sync(LiteView *v, const char *js, int timeout_ms)
{
    return view_sync_text_op(v, OP_EVAL, js, timeout_ms);
}

char *
lite_view_dump_sync(LiteView *v, const char *kind, int timeout_ms)
{
    return view_sync_text_op(v, OP_DUMP, kind, timeout_ms);
}

int
lite_view_take_frame(LiteView *v, LiteFrame *out)
{
    g_mutex_lock(&v->lock);
    int w = v->frame_w, h = v->frame_h;
    int fresh = v->frame_ver != out->have;
    unsigned char *src = v->buf[v->front];
    size_t need = (w > 0 && h > 0) ? ((size_t)w * 4u * (size_t)h) : 0;
    if (!fresh || need == 0 || !src || v->buf_cap[v->front] < need) {
        g_mutex_unlock(&v->lock);
        return 0;
    }
    if (v->present_cap < need) {
        unsigned char *np = (unsigned char *)g_try_realloc(v->present, need);
        if (!np) {
            g_mutex_unlock(&v->lock);
            return 0;
        }
        v->present = np;
        v->present_cap = need;
    }
    memcpy(v->present, src, need);
    int full_dmg = v->dmg_full;
    int n_dmg = full_dmg ? 0 : v->dmg_n;
    if (n_dmg > 0)
        memcpy(v->dmg_out, v->dmg_pending, (size_t)n_dmg * sizeof(LiteDamageRect));
    v->dmg_full = 0;
    v->dmg_n = 0;
    g_mutex_unlock(&v->lock);

    out->have = v->frame_ver;
    out->w = w;
    out->h = h;
    out->pixels = v->present;
    out->page_w = v->page_w;
    out->page_h = v->page_h;
    out->scroll_x = v->scroll_x;
    out->scroll_y = v->scroll_y;
    out->full_damage = full_dmg;
    out->n_damage = n_dmg;
    out->damage_rects = n_dmg > 0 ? v->dmg_out : NULL;
    return 1;
}

int
lite_view_wants_tick(LiteView *v, gint64 now_us)
{
    if (!v || !v->want_tick)
        return 0;
    if (now_us > 0 && v->last_tick_us > 0 && (now_us - v->last_tick_us) < 16000)
        return 0;
    v->want_tick = 0;
    v->last_tick_us = now_us;
    v->render_pending = 1;
    return 1;
}

const char *
lite_view_title(LiteView *v)
{
    return v->title;
}

const char *
lite_view_url(LiteView *v)
{
    return v->url;
}

const char *
lite_view_cursor(LiteView *v)
{
    return v->cursor;
}

int
lite_view_loading(LiteView *v)
{
    return v->loading;
}

int
lite_view_open_failed(LiteView *v)
{
    return v ? v->open_failed : 0;
}

int
lite_view_is_idle(LiteView *v)
{
    if (!v)
        return 1;
    if (v->loading || v->render_inflight || v->render_pending || v->want_tick ||
        v->hover_inflight || v->hover_pending || v->drag_inflight || v->drag_pending)
        return 0;
    if (g_atomic_int_get(&v->session_woke))
        return 0;
    if (v->host_msgs && v->host_msgs->len > 0)
        return 0;
    return 1;
}

int
lite_view_generation(LiteView *v)
{
    return v ? v->load_seq : 0;
}

void
lite_view_scroll_pos(LiteView *v, int *x, int *y)
{
    if (x) *x = v->scroll_x;
    if (y) *y = v->scroll_y;
}

void
lite_view_page_size(LiteView *v, int *w, int *h)
{
    if (w) *w = v->page_w;
    if (h) *h = v->page_h;
}

int
lite_view_caret_info(LiteView *v, int *x, int *y, int *h, int *secret)
{
    int ok = lite_view_caret_rect(v, x, y, h);
    if (secret)
        *secret = (ok && v) ? v->caret_secret : 0;
    return ok;
}

int
lite_view_caret_rect(LiteView *v, int *x, int *y, int *h)
{
    if (!v || !v->caret_valid || v->width <= 0 || v->height <= 0)
        return 0;
    double s = v->scale > 0.0 ? v->scale : 1.0;
    int dx = (int)lround(v->caret_x * s);
    int dy = (int)lround(v->caret_y * s);
    int dh = (int)lround(v->caret_h * s);
    if (dh < 4) dh = 16;
    if (dh > v->height) dh = v->height;
    if (dx < -16 || dy < -dh || dx > v->width + 16 || dy > v->height + 16)
        return 0;
    if (dx < 0) dx = 0;
    if (dx >= v->width) dx = v->width - 1;
    if (dy < 0) dy = 0;
    if (dy >= v->height) dy = v->height - 1;
    if (x) *x = dx;
    if (y) *y = dy;
    if (h) *h = dh;
    return 1;
}

char *
lite_view_take_clipboard(LiteView *v)
{
    char *text = v->clipboard;
    v->clipboard = NULL;
    return text;
}

char *
lite_view_take_host_message(LiteView *v)
{
    if (!v || !v->host_msgs || v->host_msgs->len == 0)
        return NULL;
    return (char *)g_ptr_array_steal_index(v->host_msgs, 0);
}

char *
lite_view_take_console_message(LiteView *v)
{
    if (!v || !v->console_msgs || v->console_msgs->len == 0)
        return NULL;
    return (char *)g_ptr_array_steal_index(v->console_msgs, 0);
}

void
lite_view_copy(LiteView *v)
{
    if (!v->opened)
        return;
    Req *req = req_new(v, OP_SELECT);
    req->kind = 4; /* copy selection */
    post(v, req);
}

void
lite_view_pump(LiteView *v)
{
    if (!v->opened)
        return;
    if (v->drag_pending && v->drag_inflight == 0) {
        v->drag_pending = 0;
        v->drag_inflight++;
        Req *req = req_new(v, OP_SELECT);
        req->x = v->drag_x;
        req->y = v->drag_y;
        req->kind = 1;
        post(v, req);
    }
    if (v->hover_pending && v->hover_inflight == 0) {
        v->hover_pending = 0;
        v->hover_inflight++;
        v->hover_sent_x = v->hover_x;
        v->hover_sent_y = v->hover_y;
        v->hover_has_sent = 1;
        Req *req = req_new(v, OP_HOVER);
        req->x = v->hover_x;
        req->y = v->hover_y;
        post(v, req);
    }
    if (g_atomic_int_compare_and_exchange(&v->session_woke, 1, 0))
        v->render_pending = 1;
    if (v->render_pending && !v->render_inflight) {
        v->render_pending = 0;
        v->render_inflight = 1;
        post(v, req_new(v, OP_RENDER));
    }
}
