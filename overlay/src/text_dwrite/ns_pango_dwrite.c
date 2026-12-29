/* Northstar GUI — DirectWrite-backed ns_pango_* compatibility layer.
 *
 * Goal: let the engine (paint.c / layout.c / svg.c / mathml.c / js_canvas.c)
 * keep calling the exact same ns_pango_* API, but with no fontconfig,
 * FreeType or HarfBuzz in the process. Replaces the whole web-text-lib
 * implementation at link time; only the public headers are reused for their
 * types, enums and struct layouts.
 *
 * Known limitations (documented, not hidden):
 *   - Rich-text attribute ranges are stored but not fully applied to shaping.
 *   - log attrs / x_ranges / iterators are approximations of the Pango model.
 *   - cairo clipping and non-identity CTM are handled for the common case.
 *   - WOFF2 @font-face is not supported (DirectWrite rejects the container).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ns_pango_dw.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cairo.h>
#include <cairo-win32.h>
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ns_text_backend.h"

/* ------------------------------------------------------------------ */
/* private object definitions (the public headers only forward-declare)  */
/* ------------------------------------------------------------------ */

struct _PangoFontDescription {
    char  *family;
    double size_px;      /* CSS px == DIP */
    int    weight;
    int    style;
    int    stretch;
    char  *variations;
};

struct _PangoFontMetrics {
    int ref;
    int ascent, descent, approx_char_width;
};

struct _PangoContext {
    int ref;
    NsPangoFontDescription *desc;
    NsPangoDirection base_dir;
    cairo_font_options_t *font_options;
    NsPangoFontMap *fontmap;
};

struct _PangoFontMap {
    int ref;
    guint serial;
    ns_tb_backend *backend;
};

struct _PangoLanguage {
    int ref;
    char *name;
};

struct _PangoFontFamily {
    int ref;
    char *name;
};

struct _PangoAttrList {
    int ref;
    GPtrArray *attrs;
};

struct _PangoTabArray {
    int ref;
    GArray *tabs;
};

struct _PangoFcFontMap {
    int dummy;
};

/* Engine code calls g_object_unref(layout), so a layout must be a real
 * GObject. Embedding GObject as the first member keeps every other field
 * reachable through the same pointer while making ref/unref/finalize valid. */
struct _PangoLayout {
    GObject parent;
    NsPangoContext *context;
    char *text;
    int text_len;
    NsPangoFontDescription *desc;
    NsPangoAttrList *attrs;
    int width;                /* Pango units, -1 = unbounded */
    int height;
    NsPangoAlignment alignment;
    NsPangoWrapMode wrap;
    NsPangoEllipsizeMode ellipsize;
    gboolean justify, auto_dir;
    int indent;
    float line_spacing;
    NsPangoTabArray *tabs;
    /* lazily built DirectWrite layout */
    ns_tb_layout *tb_layout;
    NsPangoLogAttr *log_attrs;
    int log_attrs_len;
    GArray *lines;            /* NsPangoLayoutLine, owned */
    ns_tb_line_info *tb_lines;
    uint32_t tb_line_count;
    double ascent_px, descent_px, natural_px;
    double letter_spacing_px, word_spacing_px;
};

struct _PangoLayoutIter {
    NsPangoLayout *layout;
    int line;
};

typedef struct {
    int align;
    int location;
} ns_tab_stop;

static ns_tb_backend *g_backend;
static NsPangoFontMap *g_fontmap;
static NsPangoContext *g_default_context;
static NsPangoLanguage *g_default_language;
static GPtrArray *g_family_names;

#define NS_TB_SCALE ((double)NS_PANGO_SCALE)

static ns_tb_backend *
backend(void)
{
    if (!g_backend) g_backend = ns_tb_create();
    return g_backend;
}

static void
append_family_unique(const char *name)
{
    if (!name || !*name) return;
    for (guint i = 0; i < g_family_names->len; i++) {
        const char *ex = (const char *)g_ptr_array_index(g_family_names, i);
        if (ex && g_ascii_strcasecmp(ex, name) == 0)
            return;
    }
    g_ptr_array_add(g_family_names, g_strdup(name));
}

static void
fill_fontmap_families(void)
{
    static const char *fallback_and_generics[] = {
        "Microsoft YaHei", "微软雅黑", "Microsoft YaHei UI", "SimSun", "宋体",
        "SimHei", "黑体", "Microsoft JhengHei", "Microsoft JhengHei UI",
        "DengXian", "等线", "SimSun-ExtB", "NSimSun", "新宋体",
        "Segoe UI", "Consolas", "Courier New", "Arial", "Times New Roman",
        "Tahoma", "sans-serif", "serif", "monospace", "system-ui",
        "ui-sans-serif", "ui-serif", "ui-monospace"
    };
    if (!g_family_names)
        g_family_names = g_ptr_array_new_with_free_func(g_free);
    else
        g_ptr_array_set_size(g_family_names, 0);

    char **sys_names = NULL;
    size_t sys_count = 0;
    if (ns_tb_list_system_families(backend(), &sys_names, &sys_count) == 0 && sys_names) {
        for (size_t i = 0; i < sys_count; i++)
            append_family_unique(sys_names[i]);
        ns_tb_free_family_list(sys_names, sys_count);
    }
    for (gsize i = 0; i < G_N_ELEMENTS(fallback_and_generics); i++)
        append_family_unique(fallback_and_generics[i]);
}

/* ---- font description ------------------------------------------------ */

NsPangoFontDescription *
ns_pango_font_description_new(void)
{
    NsPangoFontDescription *d = g_new0(NsPangoFontDescription, 1);
    d->size_px = 14.0;
    d->weight = NS_PANGO_WEIGHT_NORMAL;
    d->style = NS_PANGO_STYLE_NORMAL;
    d->stretch = NS_PANGO_STRETCH_NORMAL;
    d->family = g_strdup("Microsoft YaHei");
    return d;
}

void
ns_pango_font_description_free(NsPangoFontDescription *d)
{
    if (!d) return;
    g_free(d->family);
    g_free(d->variations);
    g_free(d);
}

void
ns_pango_font_description_set_family(NsPangoFontDescription *d, const char *family)
{
    if (!d || !family) return;
    g_free(d->family);
    d->family = g_strdup(family);
}

void
ns_pango_font_description_set_weight(NsPangoFontDescription *d, NsPangoWeight w)
{
    if (d) d->weight = (int)w;
}

void
ns_pango_font_description_set_style(NsPangoFontDescription *d, NsPangoStyle s)
{
    if (d) d->style = (int)s;
}

void
ns_pango_font_description_set_stretch(NsPangoFontDescription *d, NsPangoStretch s)
{
    if (d) d->stretch = (int)s;
}

void
ns_pango_font_description_set_absolute_size(NsPangoFontDescription *d, double size)
{
    if (d && size > 0) d->size_px = size / NS_TB_SCALE;
}

void
ns_pango_font_description_set_variations(NsPangoFontDescription *d,
                                         const char *variations)
{
    if (!d) return;
    g_free(d->variations);
    d->variations = variations ? g_strdup(variations) : NULL;
}

NsPangoFontDescription *
ns_pango_font_description_from_string(const char *str)
{
    NsPangoFontDescription *d = ns_pango_font_description_new();
    if (!str || !*str) return d;
    /* Accept the "Family Style Weight Size" and plain "Family Size" forms. */
    gchar **tok = g_strsplit_set(str, " ,", -1);
    for (int i = 0; tok[i]; i++) {
        if (!*tok[i]) continue;
        char *end = NULL;
        double v = g_ascii_strtod(tok[i], &end);
        if (end && *end == '\0') { d->size_px = v; continue; }
        if (!g_ascii_strcasecmp(tok[i], "Bold")) { d->weight = NS_PANGO_WEIGHT_BOLD; continue; }
        if (!g_ascii_strcasecmp(tok[i], "Italic") || !g_ascii_strcasecmp(tok[i], "Oblique")) {
            d->style = NS_PANGO_STYLE_ITALIC; continue;
        }
        if (d->family && !g_ascii_strcasecmp(d->family, "Microsoft YaHei"))
            ns_pango_font_description_set_family(d, tok[i]);
    }
    g_strfreev(tok);
    return d;
}

static ns_tb_font_desc
to_tb_desc(const NsPangoFontDescription *d)
{
    ns_tb_font_desc r;
    memset(&r, 0, sizeof r);
    r.family = d && d->family ? d->family : "Microsoft YaHei";
    r.size_px = d && d->size_px > 0 ? (float)d->size_px : 14.0f;
    r.weight = d ? d->weight : 400;
    r.style = d && d->style != NS_PANGO_STYLE_NORMAL ? NS_TB_STYLE_ITALIC
                                                    : NS_TB_STYLE_NORMAL;
    r.locale = "zh-CN";
    return r;
}

/* Real typographic metrics for a font description, in Pango units.
 * Uses IDWriteFontFace::GetMetrics through the backend rather than a
 * hard-coded 0.8/0.2 split: wrong ascent/descent propagates into
 * ns_paint_apply_css_line_spacing(), strut calculations and every line box,
 * which is what previously compressed the whole page. */
static void
real_metrics(const NsPangoFontDescription *d, double *asc, double *desc,
             double *natural, double *cw)
{
    ns_tb_font_desc td = to_tb_desc(d);
    ns_tb_font *f = ns_tb_font_match(backend(), &td);
    ns_tb_font_metrics fm;
    double size = td.size_px;
    if (f && ns_tb_font_get_metrics(f, &fm) == 0) {
        *asc = fm.ascent;
        *desc = fm.descent;
        *natural = fm.line_height > 0 ? fm.line_height : fm.ascent + fm.descent;
        *cw = fm.approx_char_width;
        ns_tb_font_release(f);
        return;
    }
    if (f) ns_tb_font_release(f);
    *asc = size * 0.88;
    *desc = size * 0.22;
    *natural = *asc + *desc;
    *cw = size * 0.5;
}

/* ---- font map / context / language / metrics -------------------------- */

NsPangoFontMap *
ns_pango_cairo_font_map_get_default(void)
{
    if (!g_fontmap) {
        g_fontmap = g_new0(NsPangoFontMap, 1);
        g_fontmap->ref = 1;
        g_fontmap->serial = 1;
        g_fontmap->backend = backend();
        fill_fontmap_families();
    }
    return g_fontmap;
}

NsPangoContext *
ns_pango_font_map_create_context(NsPangoFontMap *fontmap)
{
    NsPangoContext *c = g_new0(NsPangoContext, 1);
    c->ref = 1;
    c->fontmap = fontmap ? fontmap : ns_pango_cairo_font_map_get_default();
    c->desc = ns_pango_font_description_new();
    c->base_dir = NS_PANGO_DIRECTION_LTR;
    c->font_options = cairo_font_options_create();
    return c;
}

NsPangoFontDescription *
ns_pango_context_get_font_description(NsPangoContext *c)
{
    return c ? c->desc : NULL;
}

void
ns_pango_context_set_base_dir(NsPangoContext *c, NsPangoDirection dir)
{
    if (c) c->base_dir = dir;
}

NsPangoDirection
ns_pango_context_get_base_dir(NsPangoContext *c)
{
    return c ? c->base_dir : NS_PANGO_DIRECTION_LTR;
}

guint
ns_pango_font_map_get_serial(NsPangoFontMap *fm)
{
    if (!fm) return 0;
    return (guint)ns_tb_generation(fm->backend) + fm->serial;
}

void
ns_pango_font_map_list_families(NsPangoFontMap *fm, NsPangoFontFamily ***families,
                                int *n_families)
{
    (void)fm;
    if (!g_family_names || g_family_names->len == 0) fill_fontmap_families();
    int count = g_family_names ? (int)g_family_names->len : 0;
    NsPangoFontFamily **out = g_new0(NsPangoFontFamily *, count > 0 ? count : 1);
    for (int i = 0; i < count; i++) {
        out[i] = g_new0(NsPangoFontFamily, 1);
        out[i]->ref = 1;
        out[i]->name = g_strdup((const char *)g_ptr_array_index(g_family_names, (guint)i));
    }
    if (families) *families = out;
    else {
        for (int i = 0; i < count; i++) {
            g_free(out[i]->name);
            g_free(out[i]);
        }
        g_free(out);
    }
    if (n_families) *n_families = count;
}

const char *
ns_pango_font_family_get_name(NsPangoFontFamily *family)
{
    return family ? family->name : NULL;
}

NsPangoFontMetrics *
ns_pango_context_get_metrics(NsPangoContext *c, const NsPangoFontDescription *desc,
                             NsPangoLanguage *language)
{
    (void)c; (void)language;
    NsPangoFontMetrics *m = g_new0(NsPangoFontMetrics, 1);
    double asc, dsc, natural, cw;
    m->ref = 1;
    real_metrics(desc, &asc, &dsc, &natural, &cw);
    m->ascent = (int)(asc * NS_TB_SCALE + 0.5);
    m->descent = (int)(dsc * NS_TB_SCALE + 0.5);
    m->approx_char_width = (int)(cw * NS_TB_SCALE + 0.5);
    return m;
}

int ns_pango_font_metrics_get_ascent(NsPangoFontMetrics *m) { return m ? m->ascent : 0; }
int ns_pango_font_metrics_get_descent(NsPangoFontMetrics *m) { return m ? m->descent : 0; }
int ns_pango_font_metrics_get_approximate_char_width(NsPangoFontMetrics *m) { return m ? m->approx_char_width : 0; }
void ns_pango_font_metrics_unref(NsPangoFontMetrics *m) { if (m && --m->ref <= 0) g_free(m); }

NsPangoLanguage *
ns_pango_language_from_string(const char *language)
{
    if (!g_default_language) {
        g_default_language = g_new0(NsPangoLanguage, 1);
        g_default_language->ref = 1;
        g_default_language->name = g_strdup(language ? language : "zh-CN");
    }
    return g_default_language;
}

/* ---- attributes (range model preserved, shaping effect simplified) ---- */

static NsPangoAttrClass g_attr_classes[64];
static int g_attr_class_count;

static NsPangoAttrClass *
attr_class(NsPangoAttrType type, gboolean boolean_value, int int_value,
           double dbl_value, const char *str_value, guint16 r, guint16 g, guint16 b)
{
    (void)type; (void)boolean_value; (void)int_value; (void)dbl_value;
    (void)str_value; (void)r; (void)g; (void)b;
    int i = (int)type;
    if (i < 0 || i >= (int)G_N_ELEMENTS(g_attr_classes)) i = 0;
    if (!g_attr_classes[i].destroy) {
        g_attr_classes[i].type = type;
        g_attr_classes[i].destroy = (void (*)(NsPangoAttribute *))g_free;
        if (i + 1 > g_attr_class_count) g_attr_class_count = i + 1;
    }
    return &g_attr_classes[i];
}

typedef struct {
    NsPangoAttribute attr;
    gboolean bval;
    int ival;
    double dval;
    char *sval;
    guint16 r, g, b;
    NsPangoRectangle ink, logical;
} ns_dw_attr;

static NsPangoAttribute *
attr_new(NsPangoAttrType type)
{
    ns_dw_attr *a = g_new0(ns_dw_attr, 1);
    a->attr.klass = attr_class(type, FALSE, 0, 0.0, NULL, 0, 0, 0);
    a->attr.start_index = 0;
    a->attr.end_index = G_MAXUINT;
    return (NsPangoAttribute *)a;
}

/* Attribute constructors keep the range model but store values off to the
 * side; the shaper applies the layout-level font description only. */
NsPangoAttribute *ns_pango_attr_language_new(NsPangoLanguage *language)
{ (void)language; return attr_new(NS_PANGO_ATTR_LANGUAGE); }
NsPangoAttribute *ns_pango_attr_family_new(const char *family)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_FAMILY); a->sval = g_strdup(family ? family : ""); return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_foreground_new(guint16 r, guint16 g, guint16 b)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_FOREGROUND); a->r=r; a->g=g; a->b=b; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_background_new(guint16 r, guint16 g, guint16 b)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_BACKGROUND); a->r=r; a->g=g; a->b=b; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_size_new_absolute(int size)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_ABSOLUTE_SIZE); a->ival = size; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_style_new(NsPangoStyle v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_STYLE); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_weight_new(NsPangoWeight v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_WEIGHT); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_variant_new(NsPangoVariant v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_VARIANT); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_stretch_new(NsPangoStretch v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_STRETCH); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_font_desc_new(const NsPangoFontDescription *desc)
{ (void)desc; return attr_new(NS_PANGO_ATTR_FONT_DESC); }
NsPangoAttribute *ns_pango_attr_underline_new(NsPangoUnderline v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_UNDERLINE); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_underline_color_new(guint16 r, guint16 g, guint16 b)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_UNDERLINE_COLOR); a->r=r; a->g=g; a->b=b; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_overline_new(NsPangoOverline v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_OVERLINE); a->ival = (int)v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_overline_color_new(guint16 r, guint16 g, guint16 b)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_OVERLINE_COLOR); a->r=r; a->g=g; a->b=b; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_strikethrough_new(gboolean v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_STRIKETHROUGH); a->bval = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_strikethrough_color_new(guint16 r, guint16 g, guint16 b)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_STRIKETHROUGH_COLOR); a->r=r; a->g=g; a->b=b; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_rise_new(int v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_RISE); a->ival = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_letter_spacing_new(int v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_LETTER_SPACING); a->ival = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_word_spacing_new(int v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_WORD_SPACING); a->ival = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_shape_new(const NsPangoRectangle *ink, const NsPangoRectangle *logical)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_SHAPE); if (ink) a->ink = *ink; if (logical) a->logical = *logical; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_font_features_new(const char *v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_FONT_FEATURES); a->sval = g_strdup(v ? v : ""); return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_foreground_alpha_new(guint16 v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_FOREGROUND_ALPHA); a->ival = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_background_alpha_new(guint16 v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_BACKGROUND_ALPHA); a->ival = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_allow_breaks_new(gboolean v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_ALLOW_BREAKS); a->bval = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_insert_hyphens_new(gboolean v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_INSERT_HYPHENS); a->bval = v; return (NsPangoAttribute *)a; }
NsPangoAttribute *ns_pango_attr_skip_ink_new(NsPangoSkipInk v)
{ ns_dw_attr *a = (ns_dw_attr *)attr_new(NS_PANGO_ATTR_SKIP_INK); a->ival = (int)v; return (NsPangoAttribute *)a; }

NsPangoAttrList *
ns_pango_attr_list_new(void)
{
    NsPangoAttrList *l = g_new0(NsPangoAttrList, 1);
    l->ref = 1;
    l->attrs = g_ptr_array_new();
    return l;
}

void
ns_pango_attr_list_insert(NsPangoAttrList *list, NsPangoAttribute *attr)
{
    if (!list || !attr) return;
    /* Match Pango's pango_attr_list_insert(): keep list sorted by start_index
     * ascending, placing newly inserted equal-start_index attrs AFTER existing
     * ones so later insertions win in forward resolution. */
    guint pos = list->attrs->len;
    while (pos > 0) {
        NsPangoAttribute *prev = (NsPangoAttribute *)g_ptr_array_index(list->attrs, pos - 1);
        if (prev && prev->start_index <= attr->start_index)
            break;
        pos--;
    }
    g_ptr_array_insert(list->attrs, (gint)pos, attr);
}

void
ns_pango_attr_list_unref(NsPangoAttrList *list)
{
    if (!list || --list->ref > 0) return;
    for (guint i = 0; i < list->attrs->len; i++) {
        ns_dw_attr *a = (ns_dw_attr *)g_ptr_array_index(list->attrs, i);
        g_free(a->sval);
        g_free(a);
    }
    g_ptr_array_free(list->attrs, TRUE);
    g_free(list);
}

/* ---- tabs ------------------------------------------------------------- */

NsPangoTabArray *
ns_pango_tab_array_new(gint initial_size, gboolean positions_in_pixels)
{
    (void)positions_in_pixels;
    NsPangoTabArray *t = g_new0(NsPangoTabArray, 1);
    t->ref = 1;
    t->tabs = g_array_new(FALSE, TRUE, sizeof(ns_tab_stop));
    if (initial_size > 0) g_array_set_size(t->tabs, (guint)initial_size);
    return t;
}

void
ns_pango_tab_array_set_tab(NsPangoTabArray *t, gint index, NsPangoTabAlign align,
                           gint location)
{
    if (!t) return;
    if (index >= (gint)t->tabs->len) g_array_set_size(t->tabs, (guint)index + 1);
    ns_tab_stop *s = &g_array_index(t->tabs, ns_tab_stop, index);
    s->align = (int)align;
    s->location = location;
}

void
ns_pango_tab_array_free(NsPangoTabArray *t)
{
    if (!t) return;
    g_array_free(t->tabs, TRUE);
    g_free(t);
}

/* ---- layout ----------------------------------------------------------- */

static void
layout_clear(NsPangoLayout *l)
{
    if (l->tb_layout) { ns_tb_layout_release(l->tb_layout); l->tb_layout = NULL; }
    g_free(l->log_attrs);
    l->log_attrs = NULL;
    l->log_attrs_len = 0;
    if (l->lines) g_array_free(l->lines, TRUE);
    l->lines = NULL;
    if (l->tb_lines) ns_tb_lines_free(l->tb_lines);
    l->tb_lines = NULL;
    l->tb_line_count = 0;
    l->letter_spacing_px = 0.0;
    l->word_spacing_px = 0.0;
}

/* ---- inline attribute helpers ----------------------------------------- */

typedef struct {
    const char *family;
    double      size_px;      /* <= 0 means layout default */
    int         weight;       /* <= 0 means layout default */
    int         style;        /* < 0 means layout default */
    gboolean    has_fg;
    guint16     fg_r, fg_g, fg_b;
    gboolean    has_fg_alpha;
    guint16     fg_alpha;
    gboolean    has_bg;
    guint16     bg_r, bg_g, bg_b;
    gboolean    has_bg_alpha;
    guint16     bg_alpha;
    gboolean    underline;
    gboolean    strikethrough;
} ns_run_style;

static gboolean
layout_has_paint_attrs(const NsPangoLayout *l)
{
    if (!l || !l->attrs || !l->attrs->attrs || l->attrs->attrs->len == 0)
        return FALSE;
    for (guint i = 0; i < l->attrs->attrs->len; i++) {
        ns_dw_attr *a = (ns_dw_attr *)g_ptr_array_index(l->attrs->attrs, i);
        if (!a || !a->attr.klass) continue;
        switch (a->attr.klass->type) {
        case NS_PANGO_ATTR_FOREGROUND:
        case NS_PANGO_ATTR_FOREGROUND_ALPHA:
        case NS_PANGO_ATTR_BACKGROUND:
        case NS_PANGO_ATTR_BACKGROUND_ALPHA:
        case NS_PANGO_ATTR_UNDERLINE:
        case NS_PANGO_ATTR_STRIKETHROUGH:
            return TRUE;
        default:
            break;
        }
    }
    return FALSE;
}

static void
resolve_paint_style(const NsPangoLayout *l, guint byte_off, ns_run_style *out)
{
    memset(out, 0, sizeof *out);
    out->style = -1;
    out->fg_alpha = 65535;
    out->bg_alpha = 65535;
    if (!l || !l->attrs || !l->attrs->attrs) return;
    /* Forward pass matching Pango's attr-list cascade (later entries win).
     * Special case: upstream emit_text_control appends NS_INLINE_COLOR before
     * NS_INLINE_SELECTION, so paint.c's reverse loop inserts selection
     * (bg=#b4d5fe + fg=#000000) before the input's text color when selection
     * starts at index 0. Track a matching selection bg+fg pair over the exact
     * same range so selection text stays legible black on #b4d5fe without
     * inverting normal nested <span> / ::first-line / find-highlight cascade. */
    gboolean has_sel_bg = FALSE;
    guint sel_bg_start = 0, sel_bg_end = 0;
    gboolean has_sel_fg = FALSE;
    for (guint i = 0; i < l->attrs->attrs->len; i++) {
        ns_dw_attr *a = (ns_dw_attr *)g_ptr_array_index(l->attrs->attrs, i);
        if (!a || !a->attr.klass) continue;
        if (byte_off < a->attr.start_index || byte_off >= a->attr.end_index)
            continue;
        switch (a->attr.klass->type) {
        case NS_PANGO_ATTR_FOREGROUND:
            out->has_fg = TRUE;
            out->fg_r = a->r; out->fg_g = a->g; out->fg_b = a->b;
            if (has_sel_bg && a->r == 0 && a->g == 0 && a->b == 0 &&
                a->attr.start_index == sel_bg_start &&
                a->attr.end_index == sel_bg_end) {
                has_sel_fg = TRUE;
            }
            break;
        case NS_PANGO_ATTR_FOREGROUND_ALPHA:
            out->has_fg_alpha = TRUE;
            out->fg_alpha = (guint16)a->ival;
            break;
        case NS_PANGO_ATTR_BACKGROUND:
            out->has_bg = TRUE;
            out->bg_r = a->r; out->bg_g = a->g; out->bg_b = a->b;
            if (a->r == 0xb400 && a->g == 0xd500 && a->b == 0xfe00) {
                has_sel_bg = TRUE;
                sel_bg_start = a->attr.start_index;
                sel_bg_end = a->attr.end_index;
            }
            break;
        case NS_PANGO_ATTR_BACKGROUND_ALPHA:
            out->has_bg_alpha = TRUE;
            out->bg_alpha = (guint16)a->ival;
            break;
        case NS_PANGO_ATTR_UNDERLINE:
            out->underline = (a->ival != NS_PANGO_UNDERLINE_NONE);
            break;
        case NS_PANGO_ATTR_STRIKETHROUGH:
            out->strikethrough = a->bval ? TRUE : FALSE;
            break;
        default:
            break;
        }
    }
    if (has_sel_fg && out->has_bg &&
        out->bg_r == 0xb400 && out->bg_g == 0xd500 && out->bg_b == 0xfe00) {
        out->has_fg = TRUE;
        out->fg_r = 0; out->fg_g = 0; out->fg_b = 0;
    }
}

static gboolean
paint_style_equal(const ns_run_style *a, const ns_run_style *b)
{
    if (a->has_fg != b->has_fg) return FALSE;
    if (a->has_fg && (a->fg_r != b->fg_r || a->fg_g != b->fg_g || a->fg_b != b->fg_b))
        return FALSE;
    if (a->has_fg_alpha != b->has_fg_alpha) return FALSE;
    if (a->has_fg_alpha && a->fg_alpha != b->fg_alpha) return FALSE;
    if (a->has_bg != b->has_bg) return FALSE;
    if (a->has_bg && (a->bg_r != b->bg_r || a->bg_g != b->bg_g || a->bg_b != b->bg_b))
        return FALSE;
    if (a->has_bg_alpha != b->has_bg_alpha) return FALSE;
    if (a->has_bg_alpha && a->bg_alpha != b->bg_alpha) return FALSE;
    if (a->underline != b->underline || a->strikethrough != b->strikethrough)
        return FALSE;
    return TRUE;
}

static uint32_t
u8_to_u16(uint32_t byte_off, size_t map_cap, const UINT32 *map)
{
    if (!map || map_cap == 0) return byte_off;
    size_t lo = 0, hi = map_cap - 1;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (map[mid] < byte_off) lo = mid + 1;
        else hi = mid;
    }
    return (uint32_t)lo;
}

static void
layout_apply_inline_attrs(NsPangoLayout *l, size_t map_cap, const UINT32 *map)
{
    if (!l || !l->tb_layout || !l->attrs || !l->attrs->attrs || !map || map_cap < 2)
        return;
    uint32_t u16_total = (uint32_t)(map_cap - 1);
    /* Forward pass matching Pango's attr-list cascade (later/innermost entries win). */
    for (guint i = 0; i < l->attrs->attrs->len; i++) {
        ns_dw_attr *a = (ns_dw_attr *)g_ptr_array_index(l->attrs->attrs, i);
        if (!a || !a->attr.klass) continue;
        guint sb = a->attr.start_index;
        guint eb = a->attr.end_index;
        if (eb <= sb) continue;
        uint32_t u0 = u8_to_u16(sb, map_cap, map);
        uint32_t u1 = (eb >= (guint)l->text_len) ? u16_total
                                                 : u8_to_u16(eb, map_cap, map);
        if (u1 <= u0 || u0 >= u16_total) continue;
        uint32_t ulen = u1 - u0;
        switch (a->attr.klass->type) {
        case NS_PANGO_ATTR_FAMILY:
            if (a->sval && *a->sval)
                ns_tb_layout_apply_range_style(l->tb_layout, u0, ulen, a->sval, 0.0f, 0, -1);
            break;
        case NS_PANGO_ATTR_ABSOLUTE_SIZE:
            if (a->ival > 0)
                ns_tb_layout_apply_range_style(l->tb_layout, u0, ulen, NULL,
                                               (float)((double)a->ival / NS_TB_SCALE), 0, -1);
            break;
        case NS_PANGO_ATTR_WEIGHT:
            if (a->ival > 0)
                ns_tb_layout_apply_range_style(l->tb_layout, u0, ulen, NULL, 0.0f, a->ival, -1);
            break;
        case NS_PANGO_ATTR_STYLE:
            ns_tb_layout_apply_range_style(l->tb_layout, u0, ulen, NULL, 0.0f, 0,
                                           a->ival != NS_PANGO_STYLE_NORMAL ? NS_TB_STYLE_ITALIC
                                                                            : NS_TB_STYLE_NORMAL);
            break;
        default:
            break;
        }
    }
}

static void
layout_extract_spacing(NsPangoLayout *l)
{
    l->letter_spacing_px = 0.0;
    l->word_spacing_px = 0.0;
    if (!l || !l->attrs || !l->attrs->attrs) return;
    for (guint i = 0; i < l->attrs->attrs->len; i++) {
        ns_dw_attr *a = (ns_dw_attr *)g_ptr_array_index(l->attrs->attrs, i);
        if (!a || !a->attr.klass) continue;
        if (a->attr.klass->type == NS_PANGO_ATTR_LETTER_SPACING)
            l->letter_spacing_px = (double)a->ival / NS_TB_SCALE;
        else if (a->attr.klass->type == NS_PANGO_ATTR_WORD_SPACING)
            l->word_spacing_px = (double)a->ival / NS_TB_SCALE;
    }
}

/* UTF-16 index -> UTF-8 byte index for the current layout text. */
static int
u16_to_u8(NsPangoLayout *l, uint32_t u16, size_t map_cap, UINT32 *map)
{
    if (map && u16 < map_cap) return (int)map[u16];
    return l->text_len;
}

static void
layout_ensure(NsPangoLayout *l)
{
    if (!l || l->tb_layout) return;
    layout_extract_spacing(l);
    ns_tb_backend *tb = backend();
    ns_tb_font_desc td = to_tb_desc(l->desc);
    td.letter_spacing = (float)l->letter_spacing_px;
    double asc, desc, natural, cw;
    if (l->context && l->context->desc && !l->desc) td = to_tb_desc(l->context->desc);
    real_metrics(l->desc ? l->desc : l->context->desc, &asc, &desc, &natural, &cw);
    l->ascent_px = asc;
    l->descent_px = desc;
    l->natural_px = natural;

    float maxw = l->width > 0 ? (float)(l->width / NS_TB_SCALE) : 1e6f;
    float maxh = l->height > 0 ? (float)(l->height / NS_TB_SCALE) : 1e6f;
    l->tb_layout = ns_tb_layout_new(tb, &td, l->text ? l->text : "",
                                    (size_t)(l->text_len >= 0 ? l->text_len : 0),
                                    maxw, maxh);
    if (!l->tb_layout) return;

    /* Apply the Pango line-spacing factor that ns_paint_apply_css_line_spacing
     * sets from CSS line-height. Without this the layout uses DirectWrite's
     * natural height while the engine assumes a scaled one. */
    if (l->line_spacing > 0.0f && (l->line_spacing < 0.999f || l->line_spacing > 1.001f))
        ns_tb_layout_set_line_spacing(l->tb_layout, l->line_spacing);

    /* Alignment / wrapping must reach DirectWrite too. */
    ns_tb_layout_set_paragraph(l->tb_layout,
                               (int)l->alignment, (int)l->wrap,
                               (int)l->ellipsize);

    /* Apply inline font/weight/style/size attributes and CSS letter-spacing
     * BEFORE querying line metrics so wrapping & extents match DrawGlyphRun. */
    size_t map_cap = 0;
    UINT32 *map = ns_tb_layout_utf8_map(l->tb_layout, &map_cap);
    layout_apply_inline_attrs(l, map_cap, map);
    if (fabs(l->letter_spacing_px) > 0.01)
        ns_tb_layout_set_character_spacing(l->tb_layout, (float)l->letter_spacing_px);

    /* Build line descriptors from real DirectWrite line metrics. The backend
     * exposes a UTF-16 index -> UTF-8 byte map so ranges stay byte-accurate. */
    l->lines = g_array_new(FALSE, TRUE, sizeof(NsPangoLayoutLine));
    if (ns_tb_layout_lines(l->tb_layout, &l->tb_lines, &l->tb_line_count) == 0 &&
        l->tb_line_count > 0) {
        for (uint32_t k = 0; k < l->tb_line_count; k++) {
            NsPangoLayoutLine line;
            memset(&line, 0, sizeof line);
            line.layout = l;
            line.start_index = u16_to_u8(l, l->tb_lines[k].utf16_start,
                                         map_cap, map);
            {
                uint32_t end = l->tb_lines[k].utf16_start +
                               l->tb_lines[k].utf16_length;
                int e = u16_to_u8(l, end, map_cap, map);
                line.length = e - line.start_index;
            }
            if (line.length < 0) line.length = 0;
            line.is_paragraph_start = (k == 0) ? 1 : 0;
            line.resolved_dir = NS_PANGO_DIRECTION_LTR;
            g_array_append_val(l->lines, line);
        }
    } else {
        NsPangoLayoutLine line;
        memset(&line, 0, sizeof line);
        line.layout = l;
        line.start_index = 0;
        line.length = l->text_len;
        line.is_paragraph_start = 1;
        line.resolved_dir = NS_PANGO_DIRECTION_LTR;
        g_array_append_val(l->lines, line);
    }
}

static void
layout_log_attrs(NsPangoLayout *l)
{
    if (l->log_attrs) return;
    int n = (l->text_len > 0 ? l->text_len : 0) + 1;
    l->log_attrs = g_new0(NsPangoLogAttr, (gsize)n);
    l->log_attrs_len = n;
    const char *t = l->text ? l->text : "";
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        gboolean boundary = (i == 0) || (c < 0x80) || ((c & 0xc0) != 0x80);
        l->log_attrs[i].is_char_break = boundary ? 1 : 0;
        l->log_attrs[i].is_cursor_position = boundary ? 1 : 0;
        l->log_attrs[i].is_line_break = (i > 0 && t[i-1] == ' ') ? 1 : 0;
        l->log_attrs[i].is_white = (c == ' ' || c == '\t' || c == '\n') ? 1 : 0;
        l->log_attrs[i].is_word_start = boundary && (i == 0 || t[i-1] == ' ') ? 1 : 0;
        l->log_attrs[i].is_word_end = (i > 0 && (unsigned char)t[i-1] != ' ' && c == ' ') ? 1 : 0;
        l->log_attrs[i].backspace_deletes_character = boundary ? 1 : 0;
    }
}

static void
layout_finalize(GObject *obj)
{
    NsPangoLayout *l = (NsPangoLayout *)obj;
    layout_clear(l);
    g_free(l->text);
    if (l->desc) ns_pango_font_description_free(l->desc);
    if (l->attrs) ns_pango_attr_list_unref(l->attrs);
    G_OBJECT_CLASS(g_type_class_peek(G_TYPE_OBJECT))->finalize(obj);
}

static void
layout_class_init(gpointer klass, gpointer data)
{
    (void)data;
    ((GObjectClass *)klass)->finalize = layout_finalize;
}

static GType
layout_gtype(void)
{
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(GObjectClass), NULL, NULL,
            layout_class_init, NULL, NULL,
            sizeof(NsPangoLayout), 0, NULL, NULL,
        };
        t = g_type_register_static(G_TYPE_OBJECT, "NsDwPangoLayout", &info, 0);
    }
    return t;
}

NsPangoLayout *
ns_pango_layout_new(NsPangoContext *context)
{
    NsPangoLayout *l = (NsPangoLayout *)g_object_new(layout_gtype(), NULL);
    l->context = context ? context : ns_pango_font_map_create_context(NULL);
    l->width = -1;
    l->height = -1;
    l->alignment = NS_PANGO_ALIGN_LEFT;
    l->wrap = NS_PANGO_WRAP_WORD;
    l->ellipsize = NS_PANGO_ELLIPSIZE_NONE;
    l->auto_dir = TRUE;
    l->line_spacing = 1.0f;
    return l;
}

NsPangoContext *
ns_pango_layout_get_context(NsPangoLayout *l)
{
    return l ? l->context : NULL;
}

void ns_pango_layout_set_text(NsPangoLayout *l, const char *text, int length)
{
    if (!l) return;
    layout_clear(l);
    g_free(l->text);
    if (length < 0) length = text ? (int)strlen(text) : 0;
    l->text_len = length;
    l->text = g_strndup(text ? text : "", (gsize)length);
}
void ns_pango_layout_set_font_description(NsPangoLayout *l, const NsPangoFontDescription *d)
{
    if (!l || !d) return;
    layout_clear(l);
    if (l->desc) ns_pango_font_description_free(l->desc);
    l->desc = ns_pango_font_description_new();
    l->desc->size_px = d->size_px;
    l->desc->weight = d->weight;
    l->desc->style = d->style;
    l->desc->stretch = d->stretch;
    ns_pango_font_description_set_family(l->desc, d->family ? d->family : "Microsoft YaHei");
}
const NsPangoFontDescription *ns_pango_layout_get_font_description(NsPangoLayout *l)
{ return l ? (l->desc ? l->desc : (l->context ? l->context->desc : NULL)) : NULL; }
void ns_pango_layout_set_attributes(NsPangoLayout *l, NsPangoAttrList *attrs)
{
    if (!l) return;
    layout_clear(l);
    if (attrs) attrs->ref++;
    if (l->attrs) ns_pango_attr_list_unref(l->attrs);
    l->attrs = attrs;
}
void ns_pango_layout_set_width(NsPangoLayout *l, int w) { if (l) { layout_clear(l); l->width = w; } }
int ns_pango_layout_get_width(NsPangoLayout *l) { return l ? l->width : -1; }
void ns_pango_layout_set_height(NsPangoLayout *l, int h) { if (l) { layout_clear(l); l->height = h; } }
void ns_pango_layout_set_wrap(NsPangoLayout *l, NsPangoWrapMode w) { if (l) { layout_clear(l); l->wrap = w; } }
void ns_pango_layout_set_indent(NsPangoLayout *l, int i) { if (l) { layout_clear(l); l->indent = i; } }
void ns_pango_layout_set_line_spacing(NsPangoLayout *l, float f) { if (l) { layout_clear(l); l->line_spacing = f; } }
void ns_pango_layout_set_justify(NsPangoLayout *l, gboolean j) { if (l) l->justify = j; }
gboolean ns_pango_layout_get_justify(NsPangoLayout *l) { return l ? l->justify : FALSE; }
void ns_pango_layout_set_auto_dir(NsPangoLayout *l, gboolean a) { if (l) l->auto_dir = a; }
void ns_pango_layout_set_alignment(NsPangoLayout *l, NsPangoAlignment a) { if (l) l->alignment = a; }
NsPangoAlignment ns_pango_layout_get_alignment(NsPangoLayout *l) { return l ? l->alignment : NS_PANGO_ALIGN_LEFT; }
void ns_pango_layout_set_tabs(NsPangoLayout *l, NsPangoTabArray *t) { if (l) l->tabs = t; }
void ns_pango_layout_set_ellipsize(NsPangoLayout *l, NsPangoEllipsizeMode e) { if (l) l->ellipsize = e; }
void ns_pango_layout_context_changed(NsPangoLayout *l) { if (l) layout_clear(l); }

void
ns_pango_layout_get_extents(NsPangoLayout *l, NsPangoRectangle *ink, NsPangoRectangle *logical)
{
    layout_ensure(l);
    ns_tb_metrics m = {0, 0, 1, 0};
    if (l && l->tb_layout) ns_tb_layout_metrics(l->tb_layout, &m);
    NsPangoRectangle r;
    r.x = 0; r.y = 0;
    r.width = (int)ceil((double)m.width * NS_TB_SCALE);
    r.height = (int)(m.height * NS_TB_SCALE);
    if (ink) *ink = r;
    if (logical) *logical = r;
}
void
ns_pango_layout_get_pixel_extents(NsPangoLayout *l, NsPangoRectangle *ink, NsPangoRectangle *logical)
{
    layout_ensure(l);
    ns_tb_metrics m = {0, 0, 1, 0};
    if (l && l->tb_layout) ns_tb_layout_metrics(l->tb_layout, &m);
    NsPangoRectangle r;
    r.x = 0; r.y = 0;
    r.width = (int)ceil((double)m.width);
    r.height = (int)ceil((double)m.height);
    if (ink) *ink = r;
    if (logical) *logical = r;
}
void ns_pango_layout_get_size(NsPangoLayout *l, int *w, int *h)
{ NsPangoRectangle r; ns_pango_layout_get_extents(l, NULL, &r); if (w) *w = r.width; if (h) *h = r.height; }
void ns_pango_layout_get_pixel_size(NsPangoLayout *l, int *w, int *h)
{ NsPangoRectangle r; ns_pango_layout_get_pixel_extents(l, NULL, &r); if (w) *w = r.width; if (h) *h = r.height; }

int ns_pango_layout_get_baseline(NsPangoLayout *l)
{
    if (!l) return 0;
    layout_ensure(l);
    if (l->tb_lines && l->tb_line_count > 0)
        return (int)(l->tb_lines[0].baseline * NS_TB_SCALE + 0.5);
    return (int)(l->ascent_px * NS_TB_SCALE + 0.5);
}
int ns_pango_layout_get_line_count(NsPangoLayout *l)
{
    layout_ensure(l);
    return (l && l->lines) ? (int)l->lines->len : 1;
}
NsPangoLayoutLine *
ns_pango_layout_get_line_readonly(NsPangoLayout *l, int line)
{
    layout_ensure(l);
    if (!l || !l->lines || line < 0 || line >= (int)l->lines->len) return NULL;
    return &g_array_index(l->lines, NsPangoLayoutLine, (guint)line);
}
static int
line_index_of(NsPangoLayout *layout, NsPangoLayoutLine *line)
{
    if (!layout || !layout->lines || !line) return 0;
    for (guint i = 0; i < layout->lines->len; i++) {
        NsPangoLayoutLine *cand = &g_array_index(layout->lines, NsPangoLayoutLine, i);
        if (cand == line || cand->start_index == line->start_index) return (int)i;
    }
    return 0;
}

void ns_pango_layout_line_get_extents(NsPangoLayoutLine *line, NsPangoRectangle *ink, NsPangoRectangle *logical)
{
    NsPangoRectangle r = {0, 0, 0, 0};
    if (line && line->layout) {
        NsPangoLayout *l = (NsPangoLayout *)line->layout;
        int idx;
        layout_ensure(l);
        idx = line_index_of(l, line);
        if (l->tb_lines && l->tb_line_count > 0 && idx < (int)l->tb_line_count) {
            r.x = 0;
            r.y = (int)(l->tb_lines[idx].top * NS_TB_SCALE + 0.5);
            if (l->tb_lines[idx].width > 0.0f)
                r.width = (int)ceil((double)l->tb_lines[idx].width * NS_TB_SCALE);
            else
                r.width = l->width > 0 ? l->width : 0;
            r.height = (int)(l->tb_lines[idx].height * NS_TB_SCALE + 0.5);
        }
        if (r.width <= 0) {
            ns_tb_metrics m = {0,0,1,0};
            if (l->tb_layout) ns_tb_layout_metrics(l->tb_layout, &m);
            r.width = (int)ceil((double)m.width * NS_TB_SCALE);
        }
        if (r.height <= 0) {
            ns_tb_metrics m = {0,0,1,0};
            if (l->tb_layout) ns_tb_layout_metrics(l->tb_layout, &m);
            r.height = (int)(m.height * NS_TB_SCALE);
        }
    }
    if (ink) *ink = r;
    if (logical) *logical = r;
}
void ns_pango_layout_line_get_x_ranges(NsPangoLayoutLine *line, int start, int end,
                                       int **ranges, int *n_ranges)
{
    (void)line; (void)start; (void)end;
    int *r = g_new0(int, 2);
    r[0] = 0; r[1] = (int)(200 * NS_TB_SCALE);
    if (ranges) *ranges = r; else g_free(r);
    if (n_ranges) *n_ranges = 1;
}
void ns_pango_layout_line_index_to_x(NsPangoLayoutLine *line, int index, gboolean trailing, int *x)
{
    float fx = 0;
    if (line && line->layout)
        ns_tb_layout_offset_to_x(line->layout->tb_layout, (size_t)index, trailing ? 1 : 0, &fx);
    if (x) *x = (int)(fx * NS_TB_SCALE);
}

NsPangoLayoutIter *ns_pango_layout_get_iter(NsPangoLayout *l)
{ layout_ensure(l); NsPangoLayoutIter *it = g_new0(NsPangoLayoutIter, 1); it->layout = l; return it; }
void ns_pango_layout_iter_free(NsPangoLayoutIter *it) { g_free(it); }
NsPangoLayoutLine *ns_pango_layout_iter_get_line_readonly(NsPangoLayoutIter *it)
{ return it ? ns_pango_layout_get_line_readonly(it->layout, it->line) : NULL; }
gboolean ns_pango_layout_iter_next_line(NsPangoLayoutIter *it)
{ if (!it || !it->layout) return FALSE; return ++it->line < ns_pango_layout_get_line_count(it->layout); }
void ns_pango_layout_iter_get_line_extents(NsPangoLayoutIter *it, NsPangoRectangle *ink, NsPangoRectangle *logical)
{ ns_pango_layout_line_get_extents(ns_pango_layout_iter_get_line_readonly(it), ink, logical); }
int ns_pango_layout_iter_get_baseline(NsPangoLayoutIter *it)
{
    NsPangoLayout *l;
    if (!it || !it->layout) return 0;
    l = it->layout;
    layout_ensure(l);
    if (l->tb_lines && it->line >= 0 && it->line < (int)l->tb_line_count)
        return (int)(l->tb_lines[it->line].baseline * NS_TB_SCALE + 0.5);
    return (int)(l->ascent_px * NS_TB_SCALE + 0.5);
}

const NsPangoLogAttr *ns_pango_layout_get_log_attrs_readonly(NsPangoLayout *l, gint *n)
{ if (!l) { if (n) *n = 0; return NULL; } layout_log_attrs(l); if (n) *n = l->log_attrs_len; return l->log_attrs; }
void ns_pango_layout_index_to_pos(NsPangoLayout *l, int index, NsPangoRectangle *pos)
{
    float x = 0; if (l) { layout_ensure(l); if (l->tb_layout) ns_tb_layout_offset_to_x(l->tb_layout, (size_t)index, 0, &x); }
    if (pos) { pos->x = (int)(x * NS_TB_SCALE); pos->y = 0; pos->width = 0; pos->height = (int)(14.0 * NS_TB_SCALE); }
}
void ns_pango_layout_index_to_line_x(NsPangoLayout *l, int index, gboolean trailing, int *line, int *x)
{ if (line) *line = 0; float fx = 0; if (l) { layout_ensure(l); if (l->tb_layout) ns_tb_layout_offset_to_x(l->tb_layout, (size_t)index, trailing ? 1 : 0, &fx); } if (x) *x = (int)(fx * NS_TB_SCALE); }
gboolean ns_pango_layout_xy_to_index(NsPangoLayout *l, int x, int y, int *index, int *trailing)
{
    size_t off = 0; int tr = 0; int inside = 0;
    if (l) {
        layout_ensure(l);
        if (l->tb_layout)
            inside = ns_tb_layout_hit_test(l->tb_layout,
                                           (float)(x / NS_TB_SCALE),
                                           (float)(y / NS_TB_SCALE),
                                           &off, &tr);
    }
    if (index) *index = (int)off;
    if (trailing) *trailing = tr;
    return inside > 0 ? TRUE : FALSE;
}

void ns_pango_get_log_attrs(const char *text, int length, int level, NsPangoLanguage *lang,
                            NsPangoLogAttr *attrs, int attrs_len)
{
    (void)level; (void)lang;
    if (!attrs || attrs_len <= 0) return;
    memset(attrs, 0, sizeof(*attrs) * (gsize)attrs_len);
    const char *t = text ? text : "";
    for (int i = 0; i < attrs_len; i++) {
        unsigned char c = (unsigned char)t[i];
        gboolean boundary = (i == 0) || (c < 0x80) || ((c & 0xc0) != 0x80);
        attrs[i].is_char_break = boundary ? 1 : 0;
        attrs[i].is_cursor_position = boundary ? 1 : 0;
        attrs[i].is_line_break = (i > 0 && t[i-1] == ' ') ? 1 : 0;
        attrs[i].is_white = (c == ' ' || c == '\t') ? 1 : 0;
        attrs[i].backspace_deletes_character = boundary ? 1 : 0;
    }
}

/* ---- cairo bridge ----------------------------------------------------- */

const cairo_font_options_t *ns_pango_cairo_context_get_font_options(NsPangoContext *c)
{ return c ? c->font_options : NULL; }
void ns_pango_cairo_context_set_font_options(NsPangoContext *c, const cairo_font_options_t *o)
{ if (!c) return; if (c->font_options) cairo_font_options_destroy(c->font_options); c->font_options = o ? cairo_font_options_copy(o) : cairo_font_options_create(); }
NsPangoLayout *ns_pango_cairo_create_layout(cairo_t *cr)
{ (void)cr; if (!g_default_context) g_default_context = ns_pango_font_map_create_context(NULL); return ns_pango_layout_new(g_default_context); }

/* Native Cairo Win32 font rendering backed by DirectWrite shaping & fallback.
 *
 * IDWriteTextLayout::Draw emits per-font-face glyph runs with exact DirectWrite
 * font fallback (CJK, symbols, emoji, webfonts) and positions; each run is
 * handed directly to Cairo's built-in cairo_win32_font_face + cairo_show_glyphs
 * (or cairo_glyph_path), letting Cairo handle ClearType RGB subpixel blending,
 * device_offset, arbitrary CTM scaling, rounded/complex clips, opacity groups
 * and vector outlines natively. */

#define NS_CAIRO_FACE_CACHE_CAP 64

typedef struct {
    cairo_font_face_t *face;
    LONG               weight;
    BYTE               italic;
    BYTE               charset;
    guint64            gen;
    WCHAR              name[LF_FACESIZE];
    guint64            stamp;
} ns_cairo_face_slot;

static _Thread_local ns_cairo_face_slot t_cairo_faces[NS_CAIRO_FACE_CACHE_CAP];
static _Thread_local guint64            t_cairo_face_clock = 0;

static cairo_font_face_t *
cached_win32_font_face(const LOGFONTW *src_lf)
{
    if (!src_lf) return NULL;
    guint64 gen = ns_dw_font_generation();
    int empty_idx = -1;
    int oldest_idx = 0;
    guint64 oldest_stamp = G_MAXUINT64;

    for (int i = 0; i < NS_CAIRO_FACE_CACHE_CAP; i++) {
        ns_cairo_face_slot *s = &t_cairo_faces[i];
        if (!s->face) {
            if (empty_idx < 0) empty_idx = i;
            continue;
        }
        if (s->gen == gen &&
            s->weight == src_lf->lfWeight &&
            s->italic == src_lf->lfItalic &&
            s->charset == src_lf->lfCharSet &&
            wcsncmp(s->name, src_lf->lfFaceName, LF_FACESIZE) == 0) {
            s->stamp = ++t_cairo_face_clock;
            return s->face;
        }
        if (s->stamp < oldest_stamp) {
            oldest_stamp = s->stamp;
            oldest_idx = i;
        }
    }

    LOGFONTW lf = *src_lf;
    lf.lfHeight = 0;
    lf.lfWidth = 0;
    lf.lfQuality = CLEARTYPE_QUALITY;
    cairo_font_face_t *ff = cairo_win32_font_face_create_for_logfontw(&lf);
    if (!ff) return NULL;

    int slot = empty_idx >= 0 ? empty_idx : oldest_idx;
    if (t_cairo_faces[slot].face)
        cairo_font_face_destroy(t_cairo_faces[slot].face);
    t_cairo_faces[slot].face = ff;
    t_cairo_faces[slot].weight = lf.lfWeight;
    t_cairo_faces[slot].italic = lf.lfItalic;
    t_cairo_faces[slot].charset = lf.lfCharSet;
    t_cairo_faces[slot].gen = gen;
    wcsncpy(t_cairo_faces[slot].name, lf.lfFaceName, LF_FACESIZE - 1);
    t_cairo_faces[slot].name[LF_FACESIZE - 1] = 0;
    t_cairo_faces[slot].stamp = ++t_cairo_face_clock;
    return ff;
}

typedef struct {
    cairo_t       *cr;
    NsPangoLayout *layout;
    double         origin_x;
    double         origin_y;
    gboolean       as_path;
    gboolean       is_a8;
    gboolean       has_paint_attrs;
    int            only_line_idx;
    const UINT32  *u16_map;
    size_t         u16_map_cap;
} ns_cairo_draw_ctx;

static guint
glyph_to_utf8_offset(const ns_cairo_draw_ctx *dctx,
                     const ns_tb_draw_run *run,
                     uint32_t glyph_idx)
{
    uint32_t u16_pos = run->text_pos_u16;
    if (run->cluster_map && run->text_len_u16 > 0) {
        /* DirectWrite clusterMap is monotonically non-decreasing in logical
         * UTF-16 order; pick the last UTF-16 unit whose cluster glyph <= glyph_idx
         * so continuation glyphs of 1-to-N clusters inherit their cluster style. */
        gboolean found = FALSE;
        for (uint32_t u = 0; u < run->text_len_u16; u++) {
            uint16_t cg = run->cluster_map[u];
            if (cg <= glyph_idx) {
                u16_pos = run->text_pos_u16 + u;
                found = TRUE;
                if (cg == glyph_idx) break;
            } else if (found) {
                break;
            }
        }
    }
    if (dctx->u16_map && u16_pos < dctx->u16_map_cap)
        return (guint)dctx->u16_map[u16_pos];
    return (guint)(dctx->layout->text_len > 0 ? dctx->layout->text_len : 0);
}

static void
stroke_run_decorations(cairo_t *cr, const ns_run_style *rs,
                       double x0, double x1, double baseline_y, double em_px)
{
    if ((!rs->underline && !rs->strikethrough) || fabs(x1 - x0) < 0.5)
        return;
    cairo_set_line_width(cr, MAX(1.0, em_px / 14.0));
    if (rs->underline) {
        double uy = baseline_y + MAX(1.5, em_px * 0.12);
        cairo_move_to(cr, x0, uy);
        cairo_line_to(cr, x1, uy);
        cairo_stroke(cr);
    }
    if (rs->strikethrough) {
        double sy = baseline_y - em_px * 0.30;
        cairo_move_to(cr, x0, sy);
        cairo_line_to(cr, x1, sy);
        cairo_stroke(cr);
    }
}

static gboolean
glyph_is_obj_replacement(const ns_cairo_draw_ctx *dctx,
                         const ns_tb_draw_run *run, uint32_t glyph_idx)
{
    if (!dctx || !dctx->layout || !dctx->layout->text)
        return FALSE;
    guint off = glyph_to_utf8_offset(dctx, run, glyph_idx);
    if ((int)off + 3 > dctx->layout->text_len)
        return FALSE;
    const unsigned char *s = (const unsigned char *)dctx->layout->text + off;
    return s[0] == 0xEF && s[1] == 0xBF && s[2] == 0xBC;
}

static void
emit_visible_glyphs(cairo_t *cr, const ns_cairo_draw_ctx *dctx,
                    const ns_tb_draw_run *run,
                    const cairo_glyph_t *glyphs,
                    uint32_t start, uint32_t end,
                    gboolean as_path)
{
    uint32_t count = end > start ? (end - start) : 0;
    if (count == 0)
        return;
    cairo_glyph_t stack_buf[256];
    cairo_glyph_t *vis = (count <= G_N_ELEMENTS(stack_buf))
                             ? stack_buf
                             : (cairo_glyph_t *)g_malloc(sizeof(cairo_glyph_t) * count);
    if (!vis)
        return;
    int n_vis = 0;
    for (uint32_t i = start; i < end; i++) {
        /* Skip U+FFFC object replacement placeholders inserted by layout.c for
         * inline-block / replaced boxes (Pango skips them; DirectWrite draws .notdef). */
        if (glyph_is_obj_replacement(dctx, run, i))
            continue;
        vis[n_vis++] = glyphs[i];
    }
    if (n_vis > 0) {
        if (as_path)
            cairo_glyph_path(cr, vis, n_vis);
        else
            cairo_show_glyphs(cr, vis, n_vis);
    }
    if (vis != stack_buf)
        g_free(vis);
}

static void
cairo_draw_run_cb(const ns_tb_draw_run *run, void *user_data)
{
    ns_cairo_draw_ctx *dctx = (ns_cairo_draw_ctx *)user_data;
    if (!dctx || !run || !run->logfontw || run->glyph_count == 0)
        return;

    double y_shift = 0.0;
    if (dctx->only_line_idx >= 0 && dctx->layout->tb_lines &&
        dctx->only_line_idx < (int)dctx->layout->tb_line_count) {
        const ns_tb_line_info *li = &dctx->layout->tb_lines[dctx->only_line_idx];
        uint32_t ls = li->utf16_start;
        uint32_t le = ls + li->utf16_length;
        if (run->text_pos_u16 < ls || run->text_pos_u16 >= le)
            return;
        y_shift = -(double)li->top;
    }

    cairo_font_face_t *ff = cached_win32_font_face((const LOGFONTW *)run->logfontw);
    if (!ff) return;

    cairo_t *cr = dctx->cr;
    cairo_set_font_face(cr, ff);
    cairo_set_font_size(cr, (double)run->font_em_size);

    cairo_glyph_t stack_glyphs[256];
    cairo_glyph_t *glyphs = (run->glyph_count <= G_N_ELEMENTS(stack_glyphs))
                                ? stack_glyphs
                                : (cairo_glyph_t *)g_malloc(sizeof(cairo_glyph_t) * run->glyph_count);
    if (!glyphs) return;

    double base_x = dctx->origin_x + (double)run->baseline_x;
    double base_y = dctx->origin_y + (double)run->baseline_y + y_shift;
    double pen_x = 0.0;
    for (uint32_t i = 0; i < run->glyph_count; i++) {
        double adv = run->glyph_advances ? (double)run->glyph_advances[i] : 0.0;
        double x_off = run->glyph_offsets ? (double)run->glyph_offsets[i].advance_offset : 0.0;
        double y_off = run->glyph_offsets ? (double)run->glyph_offsets[i].ascender_offset : 0.0;
        if (run->is_rtl) {
            pen_x -= adv;
            glyphs[i].x = base_x + pen_x - x_off;
        } else {
            glyphs[i].x = base_x + pen_x + x_off;
            pen_x += adv;
        }
        glyphs[i].index = (unsigned long)run->glyph_indices[i];
        glyphs[i].y = base_y - y_off;
    }

    if (dctx->as_path) {
        emit_visible_glyphs(cr, dctx, run, glyphs, 0, run->glyph_count, TRUE);
    } else if (!dctx->has_paint_attrs) {
        emit_visible_glyphs(cr, dctx, run, glyphs, 0, run->glyph_count, FALSE);
    } else {
        double em = run->font_em_size > 1.0f ? (double)run->font_em_size : 14.0;
        double bg_asc = em * 0.88;
        double bg_dsc = em * 0.24;
        if (dctx->layout->ascent_px > 0.0 && dctx->layout->descent_px > 0.0) {
            double base_sz = (dctx->layout->desc && dctx->layout->desc->size_px > 0.0)
                                 ? dctx->layout->desc->size_px : 14.0;
            if (fabs(em - base_sz) < 0.5) {
                bg_asc = dctx->layout->ascent_px;
                bg_dsc = dctx->layout->descent_px;
            }
        }
        double seg_pen = 0.0;
        uint32_t pos = 0;
        while (pos < run->glyph_count) {
            ns_run_style rs;
            resolve_paint_style(dctx->layout, glyph_to_utf8_offset(dctx, run, pos), &rs);
            uint32_t end = pos + 1;
            while (end < run->glyph_count) {
                ns_run_style ers;
                resolve_paint_style(dctx->layout, glyph_to_utf8_offset(dctx, run, end), &ers);
                if (!paint_style_equal(&rs, &ers)) break;
                end++;
            }
            double seg_adv = 0.0;
            for (uint32_t k = pos; k < end; k++)
                seg_adv += run->glyph_advances ? (double)run->glyph_advances[k] : 0.0;
            double seg_x0 = run->is_rtl ? (base_x - seg_pen - seg_adv) : (base_x + seg_pen);
            double seg_x1 = seg_x0 + seg_adv;
            seg_pen += seg_adv;

            if (!dctx->is_a8 && rs.has_bg && seg_adv > 0.0) {
                double bg_a = rs.has_bg_alpha ? (rs.bg_alpha / 65535.0) : 1.0;
                cairo_save(cr);
                cairo_set_source_rgba(cr, rs.bg_r / 65535.0,
                                      rs.bg_g / 65535.0,
                                      rs.bg_b / 65535.0, bg_a);
                cairo_rectangle(cr, seg_x0, base_y - bg_asc, seg_adv, bg_asc + bg_dsc);
                cairo_fill(cr);
                cairo_restore(cr);
            }

            cairo_save(cr);
            gboolean use_alpha_group = (!rs.has_fg && rs.has_fg_alpha && rs.fg_alpha < 65535);
            if (use_alpha_group)
                cairo_push_group(cr);
            if (rs.has_fg) {
                double a = rs.has_fg_alpha ? (rs.fg_alpha / 65535.0) : 1.0;
                cairo_set_source_rgba(cr, rs.fg_r / 65535.0,
                                      rs.fg_g / 65535.0,
                                      rs.fg_b / 65535.0, a);
            }
            emit_visible_glyphs(cr, dctx, run, glyphs, pos, end, FALSE);
            if (rs.underline || rs.strikethrough) {
                stroke_run_decorations(cr, &rs, seg_x0, seg_x1, base_y, em);
            }
            if (use_alpha_group) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, rs.fg_alpha / 65535.0);
            }
            cairo_restore(cr);
            pos = end;
        }
    }

    if (glyphs != stack_glyphs)
        g_free(glyphs);
}

typedef struct {
    NsPangoLayout *layout;
    double         origin_x;
    double         origin_y;
    int            only_line_idx;
    gboolean       have_bounds;
    double         min_x, min_y, max_x, max_y;
} ns_run_bounds_ctx;

static void
collect_run_bounds_cb(const ns_tb_draw_run *run, void *user_data)
{
    ns_run_bounds_ctx *bctx = (ns_run_bounds_ctx *)user_data;
    if (!bctx || !run || !run->logfontw || run->glyph_count == 0)
        return;

    double y_shift = 0.0;
    if (bctx->only_line_idx >= 0 && bctx->layout->tb_lines &&
        bctx->only_line_idx < (int)bctx->layout->tb_line_count) {
        const ns_tb_line_info *li = &bctx->layout->tb_lines[bctx->only_line_idx];
        uint32_t ls = li->utf16_start;
        uint32_t le = ls + li->utf16_length;
        if (run->text_pos_u16 < ls || run->text_pos_u16 >= le)
            return;
        y_shift = -(double)li->top;
    }

    double bx = bctx->origin_x + (double)run->baseline_x;
    double by = bctx->origin_y + (double)run->baseline_y + y_shift;
    double em = run->font_em_size > 1.0f ? (double)run->font_em_size : 14.0;
    double total_adv = 0.0;
    for (uint32_t i = 0; i < run->glyph_count; i++)
        total_adv += run->glyph_advances ? (double)run->glyph_advances[i] : 0.0;

    /* Conservative ink box covering italic overhang, ascender, descender & underline. */
    double pad_x = fmax(2.0, em * 0.25);
    double rx0 = (run->is_rtl ? (bx - total_adv) : bx) - pad_x;
    double rx1 = (run->is_rtl ? bx : (bx + total_adv)) + pad_x;
    double ry0 = by - em * 1.15;
    double ry1 = by + em * 0.45;

    if (!bctx->have_bounds) {
        bctx->min_x = rx0; bctx->min_y = ry0;
        bctx->max_x = rx1; bctx->max_y = ry1;
        bctx->have_bounds = TRUE;
    } else {
        if (rx0 < bctx->min_x) bctx->min_x = rx0;
        if (ry0 < bctx->min_y) bctx->min_y = ry0;
        if (rx1 > bctx->max_x) bctx->max_x = rx1;
        if (ry1 > bctx->max_y) bctx->max_y = ry1;
    }
}

/* Cairo's software compositor drops ClearType component-alpha to grayscale
 * whenever the clip contains a curved path (e.g. CSS border-radius +
 * overflow:hidden) or fractional-pixel clip edges at non-integer DPI scales.
 * When the actual glyph-run ink box (intersected with the clip extents) lies
 * strictly inside the clip (verified on a 3x3 grid via cairo_in_clip), we
 * replace the clip ONLY with that tested, backend-pixel-aligned rectangle so
 * corners/overhangs cannot bleed while restoring full RGB ClearType. */
static void
promote_interior_clip_for_cleartype(cairo_t *cr, cairo_surface_t *surf,
                                    double ux0, double uy0,
                                    double ux1, double uy1)
{
    if (!(ux1 > ux0 && uy1 > uy0))
        return;

    cairo_matrix_t ctm;
    cairo_get_matrix(cr, &ctm);
    if (fabs(ctm.xy) > 1e-6 || fabs(ctm.yx) > 1e-6 ||
        ctm.xx <= 1e-6 || ctm.yy <= 1e-6)
        return;

    cairo_rectangle_list_t *clist = cairo_copy_clip_rectangle_list(cr);
    gboolean need_promote = (!clist || clist->status == CAIRO_STATUS_CLIP_NOT_REPRESENTABLE);
    if (clist)
        cairo_rectangle_list_destroy(clist);
    if (!need_promote)
        return;

    double cx0 = 0.0, cy0 = 0.0, cx1 = 0.0, cy1 = 0.0;
    cairo_clip_extents(cr, &cx0, &cy0, &cx1, &cy1);
    if (!(cx1 > cx0 && cy1 > cy0))
        return;

    /* Account for surface device offset (used by libnorthstar.c scroll pad and
     * cairo_push_group) so snapped clip edges land on exact integer backend pixels. */
    double dox = 0.0, doy = 0.0;
    if (surf)
        cairo_surface_get_device_offset(surf, &dox, &doy);

    double dcx0 = cx0, dcy0 = cy0, dcx1 = cx1, dcy1 = cy1;
    cairo_user_to_device(cr, &dcx0, &dcy0);
    cairo_user_to_device(cr, &dcx1, &dcy1);
    /* Snap clip extents strictly INWARD in backend surface pixel space. */
    double ix0 = ceil(dcx0 + dox - 1e-4) - dox;
    double iy0 = ceil(dcy0 + doy - 1e-4) - doy;
    double ix1 = floor(dcx1 + dox + 1e-4) - dox;
    double iy1 = floor(dcy1 + doy + 1e-4) - doy;
    if (!(ix1 > ix0 + 1.0 && iy1 > iy0 + 1.0))
        return;

    double dbx0 = ux0, dby0 = uy0, dbx1 = ux1, dby1 = uy1;
    cairo_user_to_device(cr, &dbx0, &dby0);
    cairo_user_to_device(cr, &dbx1, &dby1);
    /* Snap ink box OUTWARD in backend pixels, then clamp strictly inside [ix0..ix1]. */
    double tx0 = fmax(ix0, floor(dbx0 + dox) - dox);
    double ty0 = fmax(iy0, floor(dby0 + doy) - doy);
    double tx1 = fmin(ix1, ceil(dbx1 + dox) - dox);
    double ty1 = fmin(iy1, ceil(dby1 + doy) - doy);
    if (!(tx1 >= tx0 + 1.0 && ty1 >= ty0 + 1.0))
        return;

    /* Verify a 3x3 grid over [tx0, tx1] x [ty0, ty1] is strictly inside the clip. */
    double xs[3] = { tx0 + 0.5, 0.5 * (tx0 + tx1), tx1 - 0.5 };
    double ys[3] = { ty0 + 0.5, 0.5 * (ty0 + ty1), ty1 - 0.5 };
    for (int yi = 0; yi < 3; yi++) {
        for (int xi = 0; xi < 3; xi++) {
            double px = xs[xi], py = ys[yi];
            cairo_device_to_user(cr, &px, &py);
            if (!cairo_in_clip(cr, px, py))
                return;
        }
    }

    /* Replace the clip ONLY with the verified interior box [tx0, tx1] x [ty0, ty1]
     * using identity matrix to avoid fractional-CTM round-trip drift. */
    cairo_reset_clip(cr);
    cairo_identity_matrix(cr);
    cairo_rectangle(cr, tx0, ty0, tx1 - tx0, ty1 - ty0);
    cairo_clip(cr);
    cairo_set_matrix(cr, &ctm);
}

static void
draw_into_cairo(cairo_t *cr, NsPangoLayout *l, gboolean as_path, int only_line_idx)
{
    if (!cr || !l) return;
    layout_ensure(l);
    if (!l->tb_layout || !l->text || l->text_len <= 0) return;

    double ox = 0.0, oy = 0.0;
    if (cairo_has_current_point(cr))
        cairo_get_current_point(cr, &ox, &oy);

    cairo_save(cr);
    gboolean is_a8 = FALSE;
    if (!as_path) {
        cairo_surface_t *surf = cairo_get_group_target(cr);
        is_a8 = (surf &&
                 cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_IMAGE &&
                 cairo_image_surface_get_format(surf) == CAIRO_FORMAT_A8);
        if (!is_a8 && only_line_idx < 0) {
            ns_run_bounds_ctx bctx;
            memset(&bctx, 0, sizeof bctx);
            bctx.layout        = l;
            bctx.origin_x      = ox;
            bctx.origin_y      = oy;
            bctx.only_line_idx = only_line_idx;
            ns_tb_layout_draw_runs(l->tb_layout, collect_run_bounds_cb, &bctx);
            if (bctx.have_bounds)
                promote_interior_clip_for_cleartype(cr, surf,
                                                    bctx.min_x, bctx.min_y,
                                                    bctx.max_x, bctx.max_y);
        }
        cairo_font_options_t *fo = cairo_font_options_create();
        cairo_get_font_options(cr, fo);
        if (is_a8) {
            cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
        } else {
            cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_SUBPIXEL);
            cairo_font_options_set_subpixel_order(fo, CAIRO_SUBPIXEL_ORDER_RGB);
        }
        cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_FULL);
        cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
        cairo_set_font_options(cr, fo);
        cairo_font_options_destroy(fo);
    }

    ns_cairo_draw_ctx dctx;
    memset(&dctx, 0, sizeof dctx);
    dctx.cr              = cr;
    dctx.layout          = l;
    dctx.origin_x        = ox;
    dctx.origin_y        = oy;
    dctx.as_path         = as_path;
    dctx.is_a8           = is_a8;
    dctx.has_paint_attrs = layout_has_paint_attrs(l);
    dctx.only_line_idx   = only_line_idx;
    dctx.u16_map         = ns_tb_layout_utf8_map(l->tb_layout, &dctx.u16_map_cap);

    ns_tb_layout_draw_runs(l->tb_layout, cairo_draw_run_cb, &dctx);
    cairo_restore(cr);
}

void ns_pango_cairo_show_layout(cairo_t *cr, NsPangoLayout *l) { draw_into_cairo(cr, l, FALSE, -1); }
void ns_pango_cairo_show_layout_line(cairo_t *cr, NsPangoLayoutLine *line)
{
    if (!line || !line->layout) return;
    draw_into_cairo(cr, line->layout, FALSE, line_index_of(line->layout, line));
}
void ns_pango_cairo_layout_path(cairo_t *cr, NsPangoLayout *l) { draw_into_cairo(cr, l, TRUE, -1); }

/* ---- misc ------------------------------------------------------------- */

void ns_pango_fc_font_map_config_changed(NsPangoFcFontMap *fm) { (void)fm; if (g_fontmap) g_fontmap->serial++; }
void ns_pango_cache_get_stats(guint64 *h, guint64 *m, guint64 *s, guint64 *e)
{ if (h) *h = 0; if (m) *m = 0; if (s) *s = 0; if (e) *e = 0; }
void ns_pango_break_cache_stats(guint64 *h, guint64 *m, guint64 *s, guint64 *e)
{ ns_pango_cache_get_stats(h, m, s, e); }
void ns_pango_item_cache_stats(guint64 *h, guint64 *m, guint64 *s, guint64 *e)
{ ns_pango_cache_get_stats(h, m, s, e); }
const char *ns_pango_version_string(void) { return "1.58.2 (DirectWrite backend)"; }

/* Web-font registration hook used by src/font.c under NS_TEXT_DWRITE. */
int
ns_dw_register_font(const guint8 *data, gsize len, const char *css_family)
{
    return ns_tb_register_font(backend(), data, (size_t)len, css_family);
}
guint64
ns_dw_font_generation(void)
{
    ns_tb_backend *tb = backend();
    return tb ? ns_tb_generation(tb) : 0;
}
