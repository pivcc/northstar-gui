/* Northstar GUI — self-contained ns_pango_* declarations for the
 * DirectWrite text backend.
 *
 * When NS_TEXT_DWRITE is defined, src/ns_pango.h includes this header instead
 * of <web-text-lib/pangocairo.h> + <web-text-lib/pangofc-fontmap.h>. The
 * public API, enum values, struct layouts and NS_PANGO_SCALE match the
 * original web-text-lib headers exactly, so paint.c / layout.c / svg.c /
 * mathml.c / js_canvas.c need no changes whatsoever.
 *
 * Keeping this header independent of fontconfig/freetype/harfbuzz headers is
 * what lets the offline build drop those three DLLs entirely.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NS_TEXT_DWRITE_PANGO_H
#define NS_TEXT_DWRITE_PANGO_H

/* The original web-text-lib headers pulled these in transitively. The engine
 * sources rely on that, so keep the exact same set of declarations available. */
#include <stdio.h>
#include <stdlib.h>
#include <glib.h>
#include <glib-object.h>
#include <cairo.h>

G_BEGIN_DECLS

#define NS_PANGO_SCALE 1024

/* ---- opaque / public types -------------------------------------------- */

typedef struct _PangoContext          NsPangoContext;
typedef struct _PangoFontMap          NsPangoFontMap;
typedef struct _PangoFontDescription  NsPangoFontDescription;
typedef struct _PangoFontMetrics      NsPangoFontMetrics;
typedef struct _PangoFontFamily       NsPangoFontFamily;
typedef struct _PangoFontFace         NsPangoFontFace;
typedef struct _PangoLanguage         NsPangoLanguage;
typedef struct _PangoLayout           NsPangoLayout;
typedef struct _PangoLayoutLine       NsPangoLayoutLine;
typedef struct _PangoLayoutIter       NsPangoLayoutIter;
typedef struct _PangoAttrList         NsPangoAttrList;
typedef struct _PangoAttrClass        NsPangoAttrClass;
typedef struct _PangoAttribute        NsPangoAttribute;
typedef struct _PangoTabArray         NsPangoTabArray;
typedef struct _PangoFcFontMap        NsPangoFcFontMap;
typedef struct _PangoLogAttr          NsPangoLogAttr;
typedef struct _PangoRectangle        NsPangoRectangle;

struct _PangoRectangle { int x; int y; int width; int height; };

struct _PangoLogAttr {
    guint is_line_break : 1;
    guint is_mandatory_break : 1;
    guint is_char_break : 1;
    guint is_white : 1;
    guint is_cursor_position : 1;
    guint is_word_start : 1;
    guint is_word_end : 1;
    guint is_sentence_boundary : 1;
    guint is_sentence_start : 1;
    guint is_sentence_end : 1;
    guint backspace_deletes_character : 1;
    guint is_expandable_space : 1;
    guint is_word_boundary : 1;
    guint break_inserts_hyphen : 1;
    guint break_removes_preceding : 1;
    guint reserved : 17;
};

struct _PangoLayoutLine {
    NsPangoLayout *layout;
    gint start_index;
    gint length;
    GSList *runs;
    guint is_paragraph_start : 1;
    guint resolved_dir : 3;
};

typedef enum {
    NS_PANGO_ALIGN_LEFT,
    NS_PANGO_ALIGN_CENTER,
    NS_PANGO_ALIGN_RIGHT
} NsPangoAlignment;

typedef enum {
    NS_PANGO_WRAP_WORD,
    NS_PANGO_WRAP_CHAR,
    NS_PANGO_WRAP_WORD_CHAR,
    NS_PANGO_WRAP_NONE
} NsPangoWrapMode;

typedef enum {
    NS_PANGO_ELLIPSIZE_NONE,
    NS_PANGO_ELLIPSIZE_START,
    NS_PANGO_ELLIPSIZE_MIDDLE,
    NS_PANGO_ELLIPSIZE_END
} NsPangoEllipsizeMode;

typedef enum {
    NS_PANGO_STYLE_NORMAL,
    NS_PANGO_STYLE_OBLIQUE,
    NS_PANGO_STYLE_ITALIC
} NsPangoStyle;

typedef enum {
    NS_PANGO_VARIANT_NORMAL,
    NS_PANGO_VARIANT_SMALL_CAPS,
    NS_PANGO_VARIANT_ALL_SMALL_CAPS,
    NS_PANGO_VARIANT_PETITE_CAPS,
    NS_PANGO_VARIANT_ALL_PETITE_CAPS,
    NS_PANGO_VARIANT_UNICASE,
    NS_PANGO_VARIANT_TITLE_CAPS
} NsPangoVariant;

typedef enum {
    NS_PANGO_WEIGHT_THIN = 100,
    NS_PANGO_WEIGHT_ULTRALIGHT = 200,
    NS_PANGO_WEIGHT_LIGHT = 300,
    NS_PANGO_WEIGHT_SEMILIGHT = 350,
    NS_PANGO_WEIGHT_BOOK = 380,
    NS_PANGO_WEIGHT_NORMAL = 400,
    NS_PANGO_WEIGHT_MEDIUM = 500,
    NS_PANGO_WEIGHT_SEMIBOLD = 600,
    NS_PANGO_WEIGHT_BOLD = 700,
    NS_PANGO_WEIGHT_ULTRABOLD = 800,
    NS_PANGO_WEIGHT_HEAVY = 900,
    NS_PANGO_WEIGHT_ULTRAHEAVY = 1000
} NsPangoWeight;

typedef enum {
    NS_PANGO_STRETCH_ULTRA_CONDENSED,
    NS_PANGO_STRETCH_EXTRA_CONDENSED,
    NS_PANGO_STRETCH_CONDENSED,
    NS_PANGO_STRETCH_SEMI_CONDENSED,
    NS_PANGO_STRETCH_NORMAL,
    NS_PANGO_STRETCH_SEMI_EXPANDED,
    NS_PANGO_STRETCH_EXPANDED,
    NS_PANGO_STRETCH_EXTRA_EXPANDED,
    NS_PANGO_STRETCH_ULTRA_EXPANDED
} NsPangoStretch;

typedef enum {
    NS_PANGO_DIRECTION_LTR,
    NS_PANGO_DIRECTION_RTL,
    NS_PANGO_DIRECTION_TTB_LTR,
    NS_PANGO_DIRECTION_TTB_RTL,
    NS_PANGO_DIRECTION_WEAK_LTR,
    NS_PANGO_DIRECTION_WEAK_RTL,
    NS_PANGO_DIRECTION_NEUTRAL
} NsPangoDirection;

typedef enum {
    NS_PANGO_UNDERLINE_NONE,
    NS_PANGO_UNDERLINE_SINGLE,
    NS_PANGO_UNDERLINE_DOUBLE,
    NS_PANGO_UNDERLINE_LOW,
    NS_PANGO_UNDERLINE_ERROR,
    NS_PANGO_UNDERLINE_SINGLE_LINE,
    NS_PANGO_UNDERLINE_DOUBLE_LINE,
    NS_PANGO_UNDERLINE_ERROR_LINE
} NsPangoUnderline;

typedef enum {
    NS_PANGO_OVERLINE_NONE,
    NS_PANGO_OVERLINE_SINGLE
} NsPangoOverline;

typedef enum {
    NS_PANGO_SKIP_INK_NONE,
    NS_PANGO_SKIP_INK_AUTO,
    NS_PANGO_SKIP_INK_ALL
} NsPangoSkipInk;

#define NS_PANGO_BREAKS_KEEP_ALL 4

typedef enum {
    NS_PANGO_TAB_LEFT,
    NS_PANGO_TAB_RIGHT,
    NS_PANGO_TAB_CENTER,
    NS_PANGO_TAB_DECIMAL
} NsPangoTabAlign;

typedef enum {
    NS_PANGO_ATTR_INVALID,
    NS_PANGO_ATTR_LANGUAGE,
    NS_PANGO_ATTR_FAMILY,
    NS_PANGO_ATTR_STYLE,
    NS_PANGO_ATTR_WEIGHT,
    NS_PANGO_ATTR_VARIANT,
    NS_PANGO_ATTR_STRETCH,
    NS_PANGO_ATTR_SIZE,
    NS_PANGO_ATTR_ABSOLUTE_SIZE,
    NS_PANGO_ATTR_FONT_DESC,
    NS_PANGO_ATTR_FOREGROUND,
    NS_PANGO_ATTR_BACKGROUND,
    NS_PANGO_ATTR_UNDERLINE,
    NS_PANGO_ATTR_STRIKETHROUGH,
    NS_PANGO_ATTR_RISE,
    NS_PANGO_ATTR_SHAPE,
    NS_PANGO_ATTR_SCALE,
    NS_PANGO_ATTR_FALLBACK,
    NS_PANGO_ATTR_LETTER_SPACING,
    NS_PANGO_ATTR_UNDERLINE_COLOR,
    NS_PANGO_ATTR_STRIKETHROUGH_COLOR,
    NS_PANGO_ATTR_ABSOLUTE_LINE_HEIGHT,
    NS_PANGO_ATTR_GRAVITY,
    NS_PANGO_ATTR_GRAVITY_HINT,
    NS_PANGO_ATTR_FONT_FEATURES,
    NS_PANGO_ATTR_FOREGROUND_ALPHA,
    NS_PANGO_ATTR_BACKGROUND_ALPHA,
    NS_PANGO_ATTR_ALLOW_BREAKS,
    NS_PANGO_ATTR_SHOW,
    NS_PANGO_ATTR_INSERT_HYPHENS,
    NS_PANGO_ATTR_OVERLINE,
    NS_PANGO_ATTR_OVERLINE_COLOR,
    NS_PANGO_ATTR_LINE_HEIGHT,
    NS_PANGO_ATTR_ABSOLUTE_LINE_HEIGHT_,
    NS_PANGO_ATTR_TEXT_TRANSFORM,
    NS_PANGO_ATTR_WORD_SPACING,
    NS_PANGO_ATTR_SENTENCE,
    NS_PANGO_ATTR_SKIP_INK,
    NS_PANGO_ATTR_USER_DATA
} NsPangoAttrType;

struct _PangoAttrClass {
    NsPangoAttrType type;
    NsPangoAttribute *(*copy)(const NsPangoAttribute *attr);
    void (*destroy)(NsPangoAttribute *attr);
    gboolean (*equal)(const NsPangoAttribute *a, const NsPangoAttribute *b);
};

struct _PangoAttribute {
    const NsPangoAttrClass *klass;
    guint start_index;
    guint end_index;
};

/* Compatibility macros referenced by appmain.c / font.c. */
#define NS_PANGO_FC_FONT_MAP(obj)       ((NsPangoFcFontMap *)(obj))
#define NS_PANGO_IS_FC_FONT_MAP(obj)    ((obj) != NULL)

/* ---- layout ------------------------------------------------------------ */

NsPangoLayout *ns_pango_layout_new(NsPangoContext *context);
NsPangoContext *ns_pango_layout_get_context(NsPangoLayout *layout);
void ns_pango_layout_set_attributes(NsPangoLayout *layout, NsPangoAttrList *attrs);
void ns_pango_layout_set_text(NsPangoLayout *layout, const char *text, int length);
void ns_pango_layout_set_font_description(NsPangoLayout *layout, const NsPangoFontDescription *desc);
const NsPangoFontDescription *ns_pango_layout_get_font_description(NsPangoLayout *layout);
void ns_pango_layout_set_width(NsPangoLayout *layout, int width);
int ns_pango_layout_get_width(NsPangoLayout *layout);
void ns_pango_layout_set_height(NsPangoLayout *layout, int height);
void ns_pango_layout_set_wrap(NsPangoLayout *layout, NsPangoWrapMode wrap);
void ns_pango_layout_set_indent(NsPangoLayout *layout, int indent);
void ns_pango_layout_set_line_spacing(NsPangoLayout *layout, float factor);
void ns_pango_layout_set_justify(NsPangoLayout *layout, gboolean justify);
gboolean ns_pango_layout_get_justify(NsPangoLayout *layout);
void ns_pango_layout_set_auto_dir(NsPangoLayout *layout, gboolean auto_dir);
void ns_pango_layout_set_alignment(NsPangoLayout *layout, NsPangoAlignment alignment);
NsPangoAlignment ns_pango_layout_get_alignment(NsPangoLayout *layout);
void ns_pango_layout_set_tabs(NsPangoLayout *layout, NsPangoTabArray *tabs);
void ns_pango_layout_set_ellipsize(NsPangoLayout *layout, NsPangoEllipsizeMode ellipsize);
void ns_pango_layout_context_changed(NsPangoLayout *layout);
const NsPangoLogAttr *ns_pango_layout_get_log_attrs_readonly(NsPangoLayout *layout, gint *n_attrs);
void ns_pango_layout_index_to_pos(NsPangoLayout *layout, int index_, NsPangoRectangle *pos);
void ns_pango_layout_index_to_line_x(NsPangoLayout *layout, int index_, gboolean trailing, int *line, int *x_pos);
gboolean ns_pango_layout_xy_to_index(NsPangoLayout *layout, int x, int y, int *index_, int *trailing);
void ns_pango_layout_get_extents(NsPangoLayout *layout, NsPangoRectangle *ink, NsPangoRectangle *logical);
void ns_pango_layout_get_pixel_extents(NsPangoLayout *layout, NsPangoRectangle *ink, NsPangoRectangle *logical);
void ns_pango_layout_get_size(NsPangoLayout *layout, int *width, int *height);
void ns_pango_layout_get_pixel_size(NsPangoLayout *layout, int *width, int *height);
int ns_pango_layout_get_baseline(NsPangoLayout *layout);
int ns_pango_layout_get_line_count(NsPangoLayout *layout);
NsPangoLayoutLine *ns_pango_layout_get_line_readonly(NsPangoLayout *layout, int line);
void ns_pango_layout_line_get_extents(NsPangoLayoutLine *line, NsPangoRectangle *ink, NsPangoRectangle *logical);
void ns_pango_layout_line_get_x_ranges(NsPangoLayoutLine *line, int start, int end, int **ranges, int *n_ranges);
void ns_pango_layout_line_index_to_x(NsPangoLayoutLine *line, int index_, gboolean trailing, int *x_pos);
NsPangoLayoutIter *ns_pango_layout_get_iter(NsPangoLayout *layout);
void ns_pango_layout_iter_free(NsPangoLayoutIter *iter);
NsPangoLayoutLine *ns_pango_layout_iter_get_line_readonly(NsPangoLayoutIter *iter);
gboolean ns_pango_layout_iter_next_line(NsPangoLayoutIter *iter);
void ns_pango_layout_iter_get_line_extents(NsPangoLayoutIter *iter, NsPangoRectangle *ink, NsPangoRectangle *logical);
int ns_pango_layout_iter_get_baseline(NsPangoLayoutIter *iter);

/* ---- cairo bridge ------------------------------------------------------- */

NsPangoFontMap *ns_pango_cairo_font_map_get_default(void);
void ns_pango_cairo_context_set_font_options(NsPangoContext *context, const cairo_font_options_t *options);
const cairo_font_options_t *ns_pango_cairo_context_get_font_options(NsPangoContext *context);
NsPangoLayout *ns_pango_cairo_create_layout(cairo_t *cr);
void ns_pango_cairo_show_layout_line(cairo_t *cr, NsPangoLayoutLine *line);
void ns_pango_cairo_show_layout(cairo_t *cr, NsPangoLayout *layout);
void ns_pango_cairo_layout_path(cairo_t *cr, NsPangoLayout *layout);

/* ---- font description / metrics / fontmap ------------------------------- */

NsPangoFontDescription *ns_pango_font_description_new(void);
void ns_pango_font_description_free(NsPangoFontDescription *desc);
void ns_pango_font_description_set_family(NsPangoFontDescription *desc, const char *family);
void ns_pango_font_description_set_style(NsPangoFontDescription *desc, NsPangoStyle style);
void ns_pango_font_description_set_weight(NsPangoFontDescription *desc, NsPangoWeight weight);
void ns_pango_font_description_set_stretch(NsPangoFontDescription *desc, NsPangoStretch stretch);
void ns_pango_font_description_set_absolute_size(NsPangoFontDescription *desc, double size);
void ns_pango_font_description_set_variations(NsPangoFontDescription *desc, const char *variations);
NsPangoFontDescription *ns_pango_font_description_from_string(const char *str);
int ns_pango_font_metrics_get_ascent(NsPangoFontMetrics *metrics);
int ns_pango_font_metrics_get_descent(NsPangoFontMetrics *metrics);
int ns_pango_font_metrics_get_approximate_char_width(NsPangoFontMetrics *metrics);
void ns_pango_font_metrics_unref(NsPangoFontMetrics *metrics);
const char *ns_pango_font_family_get_name(NsPangoFontFamily *family);
NsPangoFontMetrics *ns_pango_context_get_metrics(NsPangoContext *context, const NsPangoFontDescription *desc, NsPangoLanguage *language);
NsPangoFontDescription *ns_pango_context_get_font_description(NsPangoContext *context);
void ns_pango_context_set_base_dir(NsPangoContext *context, NsPangoDirection direction);
NsPangoDirection ns_pango_context_get_base_dir(NsPangoContext *context);
NsPangoContext *ns_pango_font_map_create_context(NsPangoFontMap *fontmap);
void ns_pango_font_map_list_families(NsPangoFontMap *fontmap, NsPangoFontFamily ***families, int *n_families);
guint ns_pango_font_map_get_serial(NsPangoFontMap *fontmap);
NsPangoLanguage *ns_pango_language_from_string(const char *language);

/* ---- tabs --------------------------------------------------------------- */

NsPangoTabArray *ns_pango_tab_array_new(gint initial_size, gboolean positions_in_pixels);
void ns_pango_tab_array_free(NsPangoTabArray *tab_array);
void ns_pango_tab_array_set_tab(NsPangoTabArray *tab_array, gint tab_index, NsPangoTabAlign alignment, gint location);

/* ---- attributes --------------------------------------------------------- */

NsPangoAttribute *ns_pango_attr_language_new(NsPangoLanguage *language);
NsPangoAttribute *ns_pango_attr_family_new(const char *family);
NsPangoAttribute *ns_pango_attr_foreground_new(guint16 r, guint16 g, guint16 b);
NsPangoAttribute *ns_pango_attr_background_new(guint16 r, guint16 g, guint16 b);
NsPangoAttribute *ns_pango_attr_size_new_absolute(int size);
NsPangoAttribute *ns_pango_attr_style_new(NsPangoStyle style);
NsPangoAttribute *ns_pango_attr_weight_new(NsPangoWeight weight);
NsPangoAttribute *ns_pango_attr_variant_new(NsPangoVariant variant);
NsPangoAttribute *ns_pango_attr_stretch_new(NsPangoStretch stretch);
NsPangoAttribute *ns_pango_attr_font_desc_new(const NsPangoFontDescription *desc);
NsPangoAttribute *ns_pango_attr_underline_new(NsPangoUnderline underline);
NsPangoAttribute *ns_pango_attr_underline_color_new(guint16 r, guint16 g, guint16 b);
NsPangoAttribute *ns_pango_attr_strikethrough_new(gboolean strikethrough);
NsPangoAttribute *ns_pango_attr_strikethrough_color_new(guint16 r, guint16 g, guint16 b);
NsPangoAttribute *ns_pango_attr_rise_new(int rise);
NsPangoAttribute *ns_pango_attr_letter_spacing_new(int letter_spacing);
NsPangoAttribute *ns_pango_attr_word_spacing_new(int word_spacing);
NsPangoAttribute *ns_pango_attr_shape_new(const NsPangoRectangle *ink, const NsPangoRectangle *logical);
NsPangoAttribute *ns_pango_attr_font_features_new(const char *features);
NsPangoAttribute *ns_pango_attr_foreground_alpha_new(guint16 alpha);
NsPangoAttribute *ns_pango_attr_background_alpha_new(guint16 alpha);
NsPangoAttribute *ns_pango_attr_allow_breaks_new(gboolean allow_breaks);
NsPangoAttribute *ns_pango_attr_insert_hyphens_new(gboolean insert_hyphens);
NsPangoAttribute *ns_pango_attr_overline_new(NsPangoOverline overline);
NsPangoAttribute *ns_pango_attr_overline_color_new(guint16 r, guint16 g, guint16 b);
NsPangoAttribute *ns_pango_attr_skip_ink_new(NsPangoSkipInk skip_ink);
NsPangoAttrList *ns_pango_attr_list_new(void);
void ns_pango_attr_list_unref(NsPangoAttrList *list);
void ns_pango_attr_list_insert(NsPangoAttrList *list, NsPangoAttribute *attr);

/* ---- misc --------------------------------------------------------------- */

void ns_pango_fc_font_map_config_changed(NsPangoFcFontMap *fcfontmap);
void ns_pango_get_log_attrs(const char *text, int length, int level, NsPangoLanguage *language, NsPangoLogAttr *attrs, int attrs_len);
void ns_pango_cache_get_stats(guint64 *hits, guint64 *misses, guint64 *skipped, guint64 *entries);
void ns_pango_break_cache_stats(guint64 *hits, guint64 *misses, guint64 *skipped, guint64 *entries);
void ns_pango_item_cache_stats(guint64 *hits, guint64 *misses, guint64 *skipped, guint64 *entries);
const char *ns_pango_version_string(void);

/* ---- DirectWrite-only hooks used by src/font.c -------------------------- */

int ns_dw_register_font(const guint8 *data, gsize len, const char *css_family);
guint64 ns_dw_font_generation(void);

G_END_DECLS

#endif /* NS_TEXT_DWRITE_PANGO_H */
