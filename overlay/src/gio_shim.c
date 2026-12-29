/* Northstar GUI — the leftover GIO entries the engine still calls.
 *
 * The offline shell links no libgio. Everything GIO was really needed for --
 * async HTTP tasks (g_task_*), cancellable network requests, MIME sniffing for
 * downloaded files -- lives behind the network stack that `-Doffline=true`
 * removes. What survives is a short tail: a cancellable handle, an extension
 * to MIME lookup, and the GListModel interface Pango's font map declares.
 *
 * These are drop-in definitions of the same symbols with the same signatures,
 * so no call site changes: the linker resolves them inside the executable
 * instead of emitting an import.
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdarg.h>
#include <string.h>

#include <glib-object.h>
#include <gio/gio.h>

/* ------------------------------------------------------------------ */
/* GCancellable                                                       */
/* ------------------------------------------------------------------ */

/* A real GObject, not a bare struct: call sites hand the handle to
 * g_set_object() and g_object_unref(), which both require a GObject.
 * The cancel flag rides along as object data. */

GCancellable *
g_cancellable_new(void)
{
    return (GCancellable *)g_object_new(G_TYPE_OBJECT, NULL);
}

void
g_cancellable_cancel(GCancellable *cancellable)
{
    if (cancellable)
        g_object_set_data(G_OBJECT(cancellable), "ns-cancelled",
                          GINT_TO_POINTER(1));
}

gboolean
g_cancellable_is_cancelled(GCancellable *cancellable)
{
    return cancellable != NULL &&
           g_object_get_data(G_OBJECT(cancellable), "ns-cancelled") != NULL;
}

/* ------------------------------------------------------------------ */
/* MIME lookup                                                        */
/* ------------------------------------------------------------------ */

/* Extension table, ordered so that the entries the engine actually asks
 * about (documents, images it hands to <img>, media it refuses) come first.
 * g_content_type_guess() is called from ext.c and js.c for File/Blob types
 * and from net.c for fetched resources -- the latter is gone offline. */

static const struct {
    const char *ext;
    const char *type;
} ns_mime_by_ext[] = {
    { "html", "text/html" },      { "htm",  "text/html" },
    { "xhtml","application/xhtml+xml" },
    { "css",  "text/css" },       { "js",   "application/javascript" },
    { "mjs",  "application/javascript" },
    { "json", "application/json" }, { "xml", "application/xml" },
    { "txt",  "text/plain" },     { "csv",  "text/csv" },
    { "md",   "text/markdown" },
    { "svg",  "image/svg+xml" },  { "png",  "image/png" },
    { "jpg",  "image/jpeg" },     { "jpeg", "image/jpeg" },
    { "gif",  "image/gif" },      { "webp", "image/webp" },
    { "avif", "image/avif" },     { "bmp",  "image/bmp" },
    { "ico",  "image/x-icon" },   { "woff", "font/woff" },
    { "woff2","font/woff2" },     { "ttf",  "font/ttf" },
    { "otf",  "font/otf" },
    { "mp4",  "video/mp4" },      { "webm", "video/webm" },
    { "mp3",  "audio/mpeg" },     { "ogg",  "audio/ogg" },
    { "wav",  "audio/wav" },
    { "pdf",  "application/pdf" }, { "zip", "application/zip" },
    { "wasm", "application/wasm" },
};

/* Content sniffing, the part a browser actually relies on: an extension can
 * lie, the first bytes usually cannot. Only the four magic numbers the
 * engine can encounter are recognised; everything else falls back to the
 * extension. */
static const char *
ns_mime_sniff(const guchar *data, gsize len)
{
    if (!data || len < 4) return NULL;
    if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0)
        return "image/png";
    if (data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff)
        return "image/jpeg";
    if (memcmp(data, "GIF8", 4) == 0)
        return "image/gif";
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 &&
        memcmp(data + 8, "WEBP", 4) == 0)
        return "image/webp";
    return NULL;
}

static const char *
ns_ext_of(const char *filename)
{
    if (!filename) return NULL;
    const char *dot = strrchr(filename, '.');
    if (!dot || dot[1] == '\0') return NULL;
    return dot + 1;
}

char *
g_content_type_guess(const char *filename, const guchar *data, gsize data_size,
                     gboolean *result_uncertain)
{
    const char *sniffed = ns_mime_sniff(data, data_size);
    if (sniffed) {
        if (result_uncertain) *result_uncertain = FALSE;
        return g_strdup(sniffed);
    }

    const char *ext = ns_ext_of(filename);
    if (ext) {
        for (gsize i = 0; i < G_N_ELEMENTS(ns_mime_by_ext); i++) {
            if (g_ascii_strcasecmp(ext, ns_mime_by_ext[i].ext) == 0) {
                if (result_uncertain) *result_uncertain = FALSE;
                return g_strdup(ns_mime_by_ext[i].type);
            }
        }
    }

    /* No extension and no recognisable magic: say so rather than inventing a
     * type. Callers treat the "uncertain" flag as "ask again later". */
    if (result_uncertain) *result_uncertain = TRUE;
    return NULL;
}

char *
g_content_type_get_mime_type(const char *content_type)
{
    return content_type ? g_strdup(content_type) : NULL;
}

/* ------------------------------------------------------------------ */
/* GListModel                                                         */
/* ------------------------------------------------------------------ */

/* Pango's font map declares itself a GListModel so GTK can watch the font
 * family list. Without GTK nothing ever connects to that signal, but the
 * interface still has to exist and be registerable, so register it here with
 * the same layout GLib would have. */

static gsize ns_list_model_type_id;

GType
g_list_model_get_type(void)
{
    if (g_once_init_enter(&ns_list_model_type_id)) {
        GTypeInfo info = {
            sizeof(GListModelInterface),   /* class_size */
            NULL, NULL, NULL, NULL, NULL,  /* base/class init */
            0, 0,                          /* instance_size / n_preallocs */
            NULL, NULL,                    /* value table */
        };
        GType id = g_type_register_static(G_TYPE_INTERFACE, "NsListModel",
                                          &info, 0);
        g_once_init_leave(&ns_list_model_type_id, id);
    }
    return (GType)ns_list_model_type_id;
}

guint
g_list_model_get_n_items(GListModel *list)
{
    if (!list) return 0;
    GListModelInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(list, g_list_model_get_type(),
                                      GListModelInterface);
    return (iface && iface->get_n_items) ? iface->get_n_items(list) : 0;
}

GType
g_list_model_get_item_type(GListModel *list)
{
    if (!list) return G_TYPE_INVALID;
    GListModelInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(list, g_list_model_get_type(),
                                      GListModelInterface);
    return (iface && iface->get_item_type) ? iface->get_item_type(list)
                                           : G_TYPE_INVALID;
}

gpointer
g_list_model_get_item(GListModel *list, guint position)
{
    if (!list) return NULL;
    GListModelInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(list, g_list_model_get_type(),
                                      GListModelInterface);
    return (iface && iface->get_item) ? iface->get_item(list, position) : NULL;
}

/* Nothing is listening; the notification exists only for GTK's benefit. */
void
g_list_model_items_changed(GListModel *list, guint position, guint removed,
                           guint added)
{
    (void)list;
    (void)position;
    (void)removed;
    (void)added;
}

/* ------------------------------------------------------------------ */
/* GTask                                                              */
/* ------------------------------------------------------------------ */

/* net.c builds its async fetch pipeline on GTask. An offline shell never
 * completes a real network request, but g_task_new() is still reached on
 * paths that end early -- a fetch the policy refused, an empty file: read --
 * and those must not crash, so the type has to exist and be ref-countable.
 *
 * Workers run inline: with no transport there is no long-running work worth
 * moving to a pool thread, and doing it here keeps the completion order the
 * caller already assumes. The finished task is handed back through an idle
 * source, which is where a GTask callback normally arrives from.
 *
 * GAsyncResult is not implemented: no call site in the tree casts to it, they
 * all go through G_TASK(). */

typedef struct _GTaskClass { GObjectClass parent_class; } GTaskClass;

struct _GTask {
    GObject             parent_instance;
    GMainContext       *context;
    gpointer            source_object;
    gpointer            task_data;
    GDestroyNotify      task_data_destroy;
    GAsyncReadyCallback callback;
    gpointer            callback_data;
    gpointer            result;
    GDestroyNotify      result_destroy;
    GError             *error;
    const char         *name;
    const char         *source_tag;
    guint               completed : 1;
};

G_DEFINE_TYPE(GTask, g_task, G_TYPE_OBJECT)

static void
g_task_finalize(GObject *obj)
{
    GTask *task = G_TASK(obj);

    g_clear_pointer(&task->context, g_main_context_unref);
    if (task->task_data && task->task_data_destroy)
        task->task_data_destroy(task->task_data);
    if (task->result && task->result_destroy)
        task->result_destroy(task->result);
    g_clear_error(&task->error);

    G_OBJECT_CLASS(g_task_parent_class)->finalize(obj);
}

static void
g_task_class_init(GTaskClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = g_task_finalize;
}

static void
g_task_init(GTask *task)
{
    (void)task;
}

static gboolean
ns_task_complete_idle(gpointer data)
{
    GTask *task = data;

    if (task->callback)
        task->callback(task->source_object, (GAsyncResult *)task,
                       task->callback_data);
    return G_SOURCE_REMOVE;
}

static void
ns_task_schedule(GTask *task)
{
    if (task->completed) return;
    task->completed = TRUE;
    GSource *src = g_idle_source_new();
    g_source_set_callback(src, ns_task_complete_idle,
                          g_object_ref(task), g_object_unref);
    g_source_attach(src, task->context);
    g_source_unref(src);
}

GTask *
g_task_new(gpointer source_object, GCancellable *cancellable,
           GAsyncReadyCallback callback, gpointer callback_data)
{
    (void)cancellable;
    GTask *task = g_object_new(g_task_get_type(), NULL);
    /* Capture the thread-default GMainContext just like real GIO GTask so
     * completion callbacks always dispatch on the caller's loop (e.g.
     * ns-engine's context rather than the UI thread's default context). */
    task->context = g_main_context_ref_thread_default();
    task->source_object = source_object;
    task->callback = callback;
    task->callback_data = callback_data;
    return task;
}

gboolean
g_task_is_valid(gpointer result, gpointer source_object)
{
    (void)source_object;
    return result != NULL &&
           G_TYPE_CHECK_INSTANCE_TYPE((GObject *)result, g_task_get_type());
}

void
g_task_set_task_data(GTask *task, gpointer task_data, GDestroyNotify destroy)
{
    g_return_if_fail(task != NULL);
    if (task->task_data && task->task_data_destroy)
        task->task_data_destroy(task->task_data);
    task->task_data = task_data;
    task->task_data_destroy = destroy;
}

gpointer
g_task_get_task_data(GTask *task)
{
    return task ? task->task_data : NULL;
}

/* gio/gtask.h wraps this in a macro that calls the real function through a
 * parenthesised name -- (g_task_set_source_tag)(task, tag). Undefine it so the
 * definition here is a definition; every call site keeps expanding through the
 * macro and reaches this function. */
#undef g_task_set_source_tag
void
g_task_set_source_tag(GTask *task, gpointer source_tag)
{
    if (task) task->source_tag = source_tag;
}

gpointer
g_task_get_source_tag(GTask *task)
{
    return task ? task->source_tag : NULL;
}

void
g_task_set_static_name(GTask *task, const char *name)
{
    if (task) task->name = name;
}

const char *
g_task_get_name(GTask *task)
{
    return task ? task->name : NULL;
}

void
g_task_return_pointer(GTask *task, gpointer result, GDestroyNotify destroy)
{
    g_return_if_fail(task != NULL);
    if (task->result && task->result_destroy)
        task->result_destroy(task->result);
    task->result = result;
    task->result_destroy = destroy;
    ns_task_schedule(task);
}

void
g_task_return_boolean(GTask *task, gboolean result)
{
    g_return_if_fail(task != NULL);
    if (task->result && task->result_destroy)
        task->result_destroy(task->result);
    task->result = GINT_TO_POINTER(result ? 1 : 0);
    task->result_destroy = NULL;
    ns_task_schedule(task);
}

void
g_task_return_error(GTask *task, GError *error)
{
    g_return_if_fail(task != NULL);
    g_clear_error(&task->error);
    task->error = error;      /* takes ownership, as GIO does */
    ns_task_schedule(task);
}

void
g_task_return_new_error(GTask *task, GQuark domain, gint code,
                        const char *format, ...)
{
    g_return_if_fail(task != NULL);
    va_list ap;
    va_start(ap, format);
    g_clear_error(&task->error);
    task->error = g_error_new_valist(domain, code, format, ap);
    va_end(ap);
    ns_task_schedule(task);
}

void
g_task_run_in_thread(GTask *task, GTaskThreadFunc task_func)
{
    g_return_if_fail(task != NULL);
    /* Inline, then make sure completion is queued even if the worker returned
     * without a result (a cancellation, for instance). */
    task_func(task, task->source_object, task->task_data, NULL);
    ns_task_schedule(task);
}

gpointer
g_task_propagate_pointer(GTask *task, GError **error)
{
    if (!task) return NULL;
    if (task->error) {
        if (error)
            *error = g_steal_pointer(&task->error);
        else
            g_clear_error(&task->error);
        return NULL;
    }
    gpointer result = task->result;
    task->result = NULL;
    task->result_destroy = NULL;
    return result;
}

gboolean
g_task_had_error(GTask *task)
{
    return task && task->error != NULL;
}

/* ------------------------------------------------------------------ */
/* GError domain                                                      */
/* ------------------------------------------------------------------ */

GQuark
g_io_error_quark(void)
{
    return g_quark_from_static_string("g-io-error-quark");
}

/* ------------------------------------------------------------------ */
/* Import thunks                                                      */
/* ------------------------------------------------------------------ */

/* MSYS2's GIO headers declare every entry point __declspec(dllimport), so each
 * call site compiles to an indirect call through __imp_<name> rather than a
 * direct reference. Those slots normally come from libgio-2.0.dll.a; with the
 * import library gone, point them at the definitions above. One slot per
 * symbol, no code. */

#define NS_IMPORT_SLOT(name) \
    void *__imp_##name = (void *)(name)

NS_IMPORT_SLOT(g_cancellable_cancel);
NS_IMPORT_SLOT(g_cancellable_is_cancelled);
NS_IMPORT_SLOT(g_cancellable_new);
NS_IMPORT_SLOT(g_content_type_get_mime_type);
NS_IMPORT_SLOT(g_content_type_guess);
NS_IMPORT_SLOT(g_io_error_quark);
NS_IMPORT_SLOT(g_list_model_get_item);
NS_IMPORT_SLOT(g_list_model_get_item_type);
NS_IMPORT_SLOT(g_list_model_get_n_items);
NS_IMPORT_SLOT(g_list_model_get_type);
NS_IMPORT_SLOT(g_list_model_items_changed);
NS_IMPORT_SLOT(g_task_get_name);
NS_IMPORT_SLOT(g_task_get_source_tag);
NS_IMPORT_SLOT(g_task_get_task_data);
NS_IMPORT_SLOT(g_task_had_error);
NS_IMPORT_SLOT(g_task_is_valid);
NS_IMPORT_SLOT(g_task_new);
NS_IMPORT_SLOT(g_task_propagate_pointer);
NS_IMPORT_SLOT(g_task_return_error);
NS_IMPORT_SLOT(g_task_return_new_error);
NS_IMPORT_SLOT(g_task_return_pointer);
NS_IMPORT_SLOT(g_task_run_in_thread);
NS_IMPORT_SLOT(g_task_set_source_tag);
NS_IMPORT_SLOT(g_task_set_static_name);
NS_IMPORT_SLOT(g_task_set_task_data);

