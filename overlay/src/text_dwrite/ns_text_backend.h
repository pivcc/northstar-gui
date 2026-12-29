/* Northstar GUI — text backend abstraction (stage 0 contract).
 *
 * This is the seam that must exist before fontconfig/FreeType/HarfBuzz can be
 * replaced by Windows DirectWrite. The engine currently calls 813 distinct
 * ns_pango_* symbols directly (235 call sites in paint.c, 88 in layout.c), so
 * the backend is deliberately narrow: it exposes only what layout and paint
 * actually consume.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NS_TEXT_BACKEND_H
#define NS_TEXT_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ns_tb_backend ns_tb_backend;
typedef struct ns_tb_font    ns_tb_font;
typedef struct ns_tb_layout  ns_tb_layout;
typedef struct ns_tb_run     ns_tb_run;

typedef enum {
    NS_TB_WEIGHT_NORMAL = 400,
    NS_TB_WEIGHT_BOLD   = 700
} ns_tb_weight;

typedef enum {
    NS_TB_STYLE_NORMAL = 0,
    NS_TB_STYLE_ITALIC = 1
} ns_tb_style;

typedef struct {
    const char *family;      /* CSS font-family, first entry; NULL = default */
    float       size_px;     /* CSS px at 96 DPI == DIP */
    int         weight;      /* 100..900 */
    int         style;       /* ns_tb_style */
    float       letter_spacing;
    const char *locale;      /* e.g. "zh-CN" */
} ns_tb_font_desc;

typedef struct {
    uint16_t  glyph_id;
    float     advance;       /* px */
    float     x_offset, y_offset;
    uint32_t  cluster;       /* byte offset into the source UTF-8 string */
} ns_tb_glyph;

typedef struct {
    float    width, height;
    uint32_t line_count;
    float    baseline;
} ns_tb_metrics;

typedef struct {
    float left, top, right, bottom;
} ns_tb_rect;

/* Typographic metrics of a font at a given px size, in px. Derived from
 * IDWriteFontFace::GetMetrics (design units -> em), not from a hard-coded
 * 0.8/0.2 guess. */
typedef struct {
    float ascent;        /* above baseline */
    float descent;       /* below baseline */
    float line_gap;
    float line_height;   /* ascent + descent + line_gap */
    float cap_height;
    float x_height;
    float approx_char_width;
} ns_tb_font_metrics;

/* One laid-out line. Positions are UTF-16 code-unit indices into the text
 * passed to ns_tb_layout_new. */
typedef struct {
    uint32_t utf16_start;
    uint32_t utf16_length;
    uint32_t trailing_ws;
    float    top;         /* px from layout top */
    float    width;       /* px, exact DirectWrite line width */
    float    height;
    float    baseline;    /* px from layout top */
} ns_tb_line_info;

/* Per-glyph positioning offset (matches DWRITE_GLYPH_OFFSET). */
typedef struct {
    float advance_offset;
    float ascender_offset;
} ns_tb_glyph_offset;

/* One shaped glyph run emitted by IDWriteTextLayout::Draw, already font-
 * fallback-resolved by DirectWrite (CJK, symbols, emoji, webfonts). */
typedef struct {
    const void               *logfontw;       /* const LOGFONTW* for Cairo Win32 */
    float                     font_em_size;   /* DIP (CSS px) */
    float                     baseline_x;     /* DIP relative to layout origin */
    float                     baseline_y;     /* DIP relative to layout origin */
    uint32_t                  glyph_count;
    const uint16_t           *glyph_indices;
    const float              *glyph_advances;
    const ns_tb_glyph_offset *glyph_offsets;  /* may be NULL */
    const uint16_t           *cluster_map;    /* UTF-16 index within run -> glyph index; may be NULL */
    uint32_t                  text_pos_u16;   /* UTF-16 start position in layout text */
    uint32_t                  text_len_u16;   /* UTF-16 length of this run */
    int                       is_rtl;
    int                       is_sideways;
} ns_tb_draw_run;

typedef void (*ns_tb_draw_run_fn)(const ns_tb_draw_run *run, void *user_data);

/* ---- lifecycle ------------------------------------------------------- */

ns_tb_backend *ns_tb_create(void);
void           ns_tb_destroy(ns_tb_backend *tb);
/* Bumped whenever a web font is registered or fonts change; callers use it to
 * invalidate cached glyph strings / layouts, mirroring ns_paint_font_generation. */
uint64_t       ns_tb_generation(const ns_tb_backend *tb);
/* Human-readable backend name, for --version / diagnostics. */
const char    *ns_tb_name(const ns_tb_backend *tb);

/* ---- font matching (replaces FcFontMatch / FcFontSort) ------------------ */

ns_tb_font *ns_tb_font_match(ns_tb_backend *tb, const ns_tb_font_desc *desc);
void        ns_tb_font_release(ns_tb_font *font);
uint32_t    ns_tb_font_glyph_count(const ns_tb_font *font);
/* Localized family name actually resolved (for diagnostics / font fallback). */
const char *ns_tb_font_family(const ns_tb_font *font);
/* Real typographic metrics for a resolved font at its px size. */
int ns_tb_font_get_metrics(const ns_tb_font *font, ns_tb_font_metrics *out);

/* ---- shaping (replaces hb_shape) -------------------------------------- */

/* text is UTF-8; returns a malloc'd array. */
int ns_tb_shape(ns_tb_backend *tb, ns_tb_font *font,
                const char *text, size_t len,
                ns_tb_glyph **out_glyphs, uint32_t *out_count);
void ns_tb_glyphs_free(ns_tb_glyph *glyphs);

/* ---- layout / measurement (replaces NsPangoLayout) --------------------- */

ns_tb_layout *ns_tb_layout_new(ns_tb_backend *tb, const ns_tb_font_desc *desc,
                               const char *text, size_t len,
                               float max_width, float max_height);
void          ns_tb_layout_release(ns_tb_layout *layout);
int           ns_tb_layout_metrics(ns_tb_layout *layout, ns_tb_metrics *out);
int           ns_tb_layout_line_rect(ns_tb_layout *layout, uint32_t line,
                                     ns_tb_rect *out);
/* Per-line geometry; caller frees *out_lines with ns_tb_lines_free(). */
int           ns_tb_layout_lines(ns_tb_layout *layout,
                                 ns_tb_line_info **out_lines,
                                 uint32_t *out_count);
void          ns_tb_lines_free(ns_tb_line_info *lines);
/* Apply a Pango-style line-spacing factor (1.0 = natural). */
int           ns_tb_layout_set_line_spacing(ns_tb_layout *layout, float factor);
/* alignment: 0=left 1=center 2=right; wrap: 0=word 1=char 2=word-char 3=none;
 * ellipsize: 0=none 1=start 2=middle 3=end. */
int           ns_tb_layout_set_paragraph(ns_tb_layout *layout,
                                         int alignment, int wrap,
                                         int ellipsize);
/* Apply inline range styling (family/size/weight/style) onto the layout.
 * Non-positive size_px/weight or negative style leaves that property unchanged. */
int           ns_tb_layout_apply_range_style(ns_tb_layout *layout,
                                             uint32_t u16_start,
                                             uint32_t u16_len,
                                             const char *family,
                                             float size_px,
                                             int weight,
                                             int style);
/* Apply CSS letter-spacing (DIP) across the layout via IDWriteTextLayout1. */
int           ns_tb_layout_set_character_spacing(ns_tb_layout *layout,
                                                 float letter_spacing_px);
/* Walk all DirectWrite-shaped & font-fallback-resolved glyph runs via
 * IDWriteTextLayout::Draw and invoke cb for each run. */
int           ns_tb_layout_draw_runs(ns_tb_layout *layout,
                                     ns_tb_draw_run_fn cb,
                                     void *user_data);
/* UTF-16 code-unit index -> UTF-8 byte offset table, owned by the layout.
 * Length is utf16_len + 1; returns NULL if unavailable. */
uint32_t     *ns_tb_layout_utf8_map(ns_tb_layout *layout, size_t *out_len);
/* Matched GDI face name (UTF-8) for the layout's resolved font. */
const char   *ns_tb_layout_gdi_face(const ns_tb_layout *layout);
/* x in px relative to layout origin -> UTF-8 byte offset.
 * Returns 1 if point is inside text layout, 0 if outside (clamped), < 0 on error. */
int           ns_tb_layout_hit_test(ns_tb_layout *layout, float x, float y,
                                    size_t *out_offset, int *out_trailing);
/* UTF-8 byte offset -> x position (replaces line_index_to_x). */
int           ns_tb_layout_offset_to_x(ns_tb_layout *layout, size_t offset,
                                       int trailing, float *out_x);

/* ---- rasterization ---------------------------------------------------- */

/* Draws into a 32bpp BGRA buffer (top-down, non-premultiplied alpha), the same
 * shape as the BGRA frame the lite shell hands to the window layer. */
int ns_tb_layout_draw(ns_tb_layout *layout, ns_tb_backend *tb,
                      float origin_x, float origin_y,
                      uint32_t color_abgr,
                      uint8_t *bgra, int width, int height, int stride,
                      ns_tb_rect *out_dirty);

/* ---- web fonts (replaces src/font.c + FcConfigAppFontAddFile) ----------- */

/* data must be raw sfnt (TTF/OTF). WOFF/WOFF2 is intentionally NOT accepted:
 * DirectWrite rejects those containers. Returns 0 on success. */
int ns_tb_register_font(ns_tb_backend *tb, const uint8_t *data, size_t len,
                        const char *css_family);
void ns_tb_unregister_fonts(ns_tb_backend *tb);

/* ---- diagnostics ------------------------------------------------------ */

/* Number of system font families visible to the backend. */
uint32_t ns_tb_system_family_count(ns_tb_backend *tb);
/* Enumerate all installed system font family names (UTF-8, including en-US and
 * zh-CN localized names). Free with ns_tb_free_family_list(). */
int ns_tb_list_system_families(ns_tb_backend *tb, char ***out_names,
                               size_t *out_count);
void ns_tb_free_family_list(char **names, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* NS_TEXT_BACKEND_H */
