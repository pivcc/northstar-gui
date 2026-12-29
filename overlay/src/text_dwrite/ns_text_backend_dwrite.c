/* Northstar GUI — Windows DirectWrite/GDI text backend.
 *
 * Implements ns_text_backend.h with system DLLs only:
 *   font matching  : IDWriteFontCollection / IDWriteFontFamily (replaces fontconfig)
 *   font loading   : IDWriteFontFace + IDWriteGdiInterop      (replaces FreeType)
 *   shaping        : IDWriteTextAnalyzer::GetGlyphs/Placements (replaces HarfBuzz)
 *   layout/measure : IDWriteTextLayout                        (replaces NsPangoLayout)
 *   rasterization  : GDI ETO_GLYPH_INDEX on a 32bpp DIB       (replaces cairo/Pango glyphs)
 *   web fonts      : AddFontMemResourceEx + CreateFontFromLOGFONT
 *
 * dwrite.dll is loaded at run time; no import library is linked. The only PE
 * imports are KERNEL32 / USER32 / GDI32 / ole32 and the UCRT API set.
 *
 * Build (MSYS2 UCRT64):
 *   gcc -O2 -c ns_text_backend_dwrite.c -o ns_text_backend_dwrite.o
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ns_text_backend.h"

#include <windows.h>
#include <dwrite.h>
#include <dwrite_1.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <math.h>

/* Local IIDs from the Windows SDK so no uuid import library is required. */
static const IID NS_IID_IUnknown = {
    0x00000000, 0x0000, 0x0000,
    {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};
static const IID NS_IID_DWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b,
    {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}
};
static const IID NS_IID_DWritePixelSnapping = {
    0xeaf3a2da, 0xecf4, 0x4d24,
    {0xb6, 0x44, 0xb3, 0x4f, 0x68, 0x42, 0x02, 0x4b}
};
static const IID NS_IID_DWriteTextRenderer = {
    0xef8a8135, 0x5cc6, 0x45fe,
    {0x88, 0x25, 0xc5, 0xa0, 0x72, 0x4e, 0xb8, 0x19}
};
static const IID NS_IID_DWriteTextLayout1 = {
    0x9064d822, 0x80a7, 0x465c,
    {0xa9, 0x86, 0xdf, 0x65, 0xf7, 0x8b, 0x8f, 0xeb}
};

typedef HRESULT (WINAPI *ns_dwrite_create_fn)(DWRITE_FACTORY_TYPE,
                                              REFIID, IUnknown **);

/* ------------------------------------------------------------------ */
/* internal types                                                      */
/* ------------------------------------------------------------------ */

typedef struct ns_tb_webfont {
    char   *family;
    void   *mem;             /* must stay alive for AddFontMemResourceEx */
    size_t  len;
    HANDLE  handle;
    struct ns_tb_webfont *next;
} ns_tb_webfont;

struct ns_tb_backend {
    HMODULE              dw;
    ns_dwrite_create_fn  create_factory;
    IDWriteFactory      *factory;
    IDWriteFontCollection *collection;
    IDWriteGdiInterop   *gdi;
    IDWriteTextAnalyzer *analyzer;
    uint64_t             generation;
    uint32_t             family_count;
    ns_tb_webfont       *webfonts;
    int                  com_owned;
};

struct ns_tb_font {
    ns_tb_backend   *tb;
    IDWriteFont     *font;
    IDWriteFontFace *face;
    LOGFONTW         logfont;
    char             family[128];
    char             gdi_face[128];
    float            size_px;
    int              weight;
    int              style;
    char            *locale;
};

typedef struct {
    LOGFONTW            logfont;
    float               font_em_size;
    float               baseline_x;
    float               baseline_y;
    uint32_t            glyph_count;
    uint16_t           *glyph_indices;
    float              *glyph_advances;
    ns_tb_glyph_offset *glyph_offsets;
    uint16_t           *cluster_map;
    uint32_t            text_pos_u16;
    uint32_t            text_len_u16;
    int                 is_rtl;
    int                 is_sideways;
} ns_tb_cached_run;

struct ns_tb_layout {
    ns_tb_backend *tb;
    ns_tb_font    *font;
    IDWriteTextFormat *format;
    IDWriteTextLayout *layout;
    WCHAR         *utf16;
    UINT32         utf16_len;
    char          *utf8;
    size_t         utf8_len;
    UINT32        *u16_to_u8;    /* UTF-16 index -> UTF-8 byte offset */
    ns_tb_glyph   *glyphs;
    uint32_t       glyph_count;
    ns_tb_cached_run *cached_runs;
    uint32_t       cached_run_count;
    uint32_t       cached_run_cap;
    int            runs_cached;
};

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void
wstr_to_utf8(const WCHAR *w, char *out, size_t outcap)
{
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)outcap, NULL, NULL);
}

/* UTF-8 -> UTF-16 with an explicit UTF-16-index -> UTF-8-byte-offset map.
 * Deliberately hand-written: CP_UTF8 behavior in MultiByteToWideChar varied
 * across older Windows builds, so we decode UTF-8 explicitly to stay Win7-safe. */
static WCHAR *
utf8_to_utf16(const char *s, size_t len, UINT32 *out_len,
              UINT32 **out_map, size_t *out_map_len)
{
    size_t i = 0, n = 0;
    WCHAR *w;
    UINT32 *map;
    size_t cap = len + 2;

    w = (WCHAR *)calloc(cap, sizeof(WCHAR));
    map = (UINT32 *)calloc(cap + 1, sizeof(UINT32));
    if (!w || !map) { free(w); free(map); return NULL; }

    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        size_t start = i, adv;

        if (c < 0x80)       { cp = c;       adv = 1; }
        else if (c < 0xE0)  { cp = c & 0x1f; adv = 2; }
        else if (c < 0xF0)  { cp = c & 0x0f; adv = 3; }
        else                { cp = c & 0x07; adv = 4; }
        if (i + adv > len) adv = 1;

        if (adv == 1) cp = (unsigned char)s[i];
        else {
            size_t k;
            for (k = 1; k < adv; k++) {
                unsigned char cc = (unsigned char)s[i + k];
                if ((cc & 0xc0) != 0x80) { adv = 1; cp = c; break; }
                cp = (cp << 6) | (cc & 0x3f);
            }
        }
        if (adv == 1) cp = (unsigned char)s[i];
        i += adv;

        if (cp > 0xffff) {
            cp -= 0x10000;
            if (n + 2 >= cap) break;
            w[n]   = (WCHAR)(0xd800 + (cp >> 10));  map[n]   = (UINT32)start; n++;
            w[n]   = (WCHAR)(0xdc00 + (cp & 0x3ff)); map[n] = (UINT32)start; n++;
        } else {
            if (n + 1 >= cap) break;
            w[n] = (WCHAR)cp; map[n] = (UINT32)start; n++;
        }
    }
    w[n] = 0;
    map[n] = (UINT32)len;
    *out_len = (UINT32)n;
    *out_map = map;
    *out_map_len = n + 1;
    return w;
}

static WCHAR *
utf8_dup_w(const char *s)
{
    int n;
    WCHAR *w;
    if (!s) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0)
        n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (WCHAR *)calloc((size_t)n, sizeof(WCHAR));
    if (w) {
        if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0)
            MultiByteToWideChar(CP_ACP, 0, s, -1, w, n);
    }
    return w;
}

static DWRITE_FONT_WEIGHT
to_dw_weight(int w)
{
    if (w < 150) return DWRITE_FONT_WEIGHT_THIN;
    if (w < 250) return DWRITE_FONT_WEIGHT_EXTRA_LIGHT;
    if (w < 350) return DWRITE_FONT_WEIGHT_LIGHT;
    if (w < 450) return DWRITE_FONT_WEIGHT_NORMAL;
    if (w < 550) return DWRITE_FONT_WEIGHT_MEDIUM;
    if (w < 650) return DWRITE_FONT_WEIGHT_SEMI_BOLD;
    if (w < 750) return DWRITE_FONT_WEIGHT_BOLD;
    if (w < 850) return DWRITE_FONT_WEIGHT_EXTRA_BOLD;
    return DWRITE_FONT_WEIGHT_BLACK;
}

/* CSS generic families -> a real system family. This is the minimal form of
 * the fallback chain; IDWriteFontFallback handles per-character fallback. */
static const WCHAR *
resolve_generic(const char *family, int monospace_pref)
{
    if (!family || !*family) return L"Microsoft YaHei";
    if (!_stricmp(family, "sans-serif") || !_stricmp(family, "system-ui") ||
        !_stricmp(family, "ui-sans-serif"))
        return L"Microsoft YaHei";
    if (!_stricmp(family, "serif") || !_stricmp(family, "ui-serif"))
        return L"SimSun";
    if (!_stricmp(family, "monospace") || !_stricmp(family, "ui-monospace") ||
        monospace_pref)
        return L"Consolas";
    return NULL;
}

static int match_from_collection(ns_tb_backend *tb, const WCHAR *family,
                                 int weight, int style, IDWriteFont **out);
static int match_webfont(ns_tb_backend *tb, const char *family,
                         IDWriteFont **out);

/* Walk a comma-separated CSS font-family list and match the first available
 * webfont, generic family, or installed system font. Uninstalled platform-only
 * names (e.g. -apple-system, BlinkMacSystemFont, PingFang SC) are skipped. */
static int
match_css_family_list(ns_tb_backend *tb, const char *list,
                      int weight, int style, IDWriteFont **out_font)
{
    const char *p;
    if (!list || !*list) return -1;
    p = list;
    while (*p) {
        char tok[128];
        const char *q;
        size_t n;
        const WCHAR *gen;

        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        q = p;
        while (*q && *q != ',') q++;
        n = (size_t)(q - p);
        while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
        if (n >= 2 && ((p[0] == '"' && p[n - 1] == '"') ||
                       (p[0] == '\'' && p[n - 1] == '\''))) {
            p++;
            n -= 2;
        }
        if (n > 0 && n < sizeof tok) {
            memcpy(tok, p, n);
            tok[n] = '\0';

            if (match_webfont(tb, tok, out_font) == 0)
                return 0;

            gen = resolve_generic(tok, 0);
            if (gen) {
                if (match_from_collection(tb, gen, weight, style, out_font) == 0)
                    return 0;
            } else {
                WCHAR *wtok = utf8_dup_w(tok);
                if (wtok) {
                    int ok = match_from_collection(tb, wtok, weight, style, out_font);
                    free(wtok);
                    if (ok == 0) return 0;
                }
            }
        }
        p = *q ? q + 1 : q;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

ns_tb_backend *
ns_tb_create(void)
{
    ns_tb_backend *tb;
    HRESULT hr;

    tb = (ns_tb_backend *)calloc(1, sizeof *tb);
    if (!tb) return NULL;

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    tb->com_owned = SUCCEEDED(hr);

    tb->dw = LoadLibraryW(L"dwrite.dll");
    if (!tb->dw) goto fail;
    tb->create_factory = (ns_dwrite_create_fn)(void *)GetProcAddress(
                             tb->dw, "DWriteCreateFactory");
    if (!tb->create_factory) goto fail;

    hr = tb->create_factory(DWRITE_FACTORY_TYPE_SHARED,
                            &NS_IID_DWriteFactory, (IUnknown **)&tb->factory);
    if (FAILED(hr)) goto fail;
    hr = tb->factory->lpVtbl->GetSystemFontCollection(tb->factory,
                                                      &tb->collection, FALSE);
    if (FAILED(hr)) goto fail;
    tb->family_count = tb->collection->lpVtbl->GetFontFamilyCount(tb->collection);

    hr = tb->factory->lpVtbl->GetGdiInterop(tb->factory, &tb->gdi);
    if (FAILED(hr)) goto fail;      /* GDI rasterization needs this */
    hr = tb->factory->lpVtbl->CreateTextAnalyzer(tb->factory, &tb->analyzer);
    if (FAILED(hr)) goto fail;

    tb->generation = 1;
    return tb;

fail:
    ns_tb_destroy(tb);
    return NULL;
}

void
ns_tb_destroy(ns_tb_backend *tb)
{
    if (!tb) return;
    ns_tb_unregister_fonts(tb);
    if (tb->analyzer)   tb->analyzer->lpVtbl->Release(tb->analyzer);
    if (tb->gdi)        tb->gdi->lpVtbl->Release(tb->gdi);
    if (tb->collection) tb->collection->lpVtbl->Release(tb->collection);
    if (tb->factory)    tb->factory->lpVtbl->Release(tb->factory);
    if (tb->dw)         FreeLibrary(tb->dw);
    if (tb->com_owned)  CoUninitialize();
    free(tb);
}

const char *
ns_tb_name(const ns_tb_backend *tb)
{
    (void)tb;
    return "DirectWrite/GDI (system DLLs only)";
}

uint64_t
ns_tb_generation(const ns_tb_backend *tb)
{
    return tb ? tb->generation : 0;
}

uint32_t
ns_tb_system_family_count(ns_tb_backend *tb)
{
    return tb ? tb->family_count : 0;
}

static void
append_localized_name(IDWriteLocalizedStrings *names, UINT32 idx,
                      char ***arr, size_t *len, size_t *cap)
{
    UINT32 slen = 0;
    WCHAR *wbuf;
    int need;
    char *u8;
    size_t i;

    if (FAILED(names->lpVtbl->GetStringLength(names, idx, &slen)) || slen == 0)
        return;
    wbuf = (WCHAR *)calloc((size_t)slen + 1, sizeof(WCHAR));
    if (!wbuf) return;
    if (FAILED(names->lpVtbl->GetString(names, idx, wbuf, slen + 1))) {
        free(wbuf);
        return;
    }
    need = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
    if (need <= 1) { free(wbuf); return; }
    u8 = (char *)malloc((size_t)need);
    if (!u8) { free(wbuf); return; }
    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, u8, need, NULL, NULL);
    free(wbuf);

    for (i = 0; i < *len; i++) {
        if (_stricmp((*arr)[i], u8) == 0) {
            free(u8);
            return;
        }
    }
    if (*len >= *cap) {
        size_t ncap = (*cap == 0) ? 128 : (*cap * 2);
        char **narr = (char **)realloc(*arr, ncap * sizeof(char *));
        if (!narr) { free(u8); return; }
        *arr = narr;
        *cap = ncap;
    }
    (*arr)[(*len)++] = u8;
}

int
ns_tb_list_system_families(ns_tb_backend *tb, char ***out_names,
                           size_t *out_count)
{
    char **arr = NULL;
    size_t len = 0, cap = 0;
    UINT32 count, i;

    if (!tb || !tb->collection || !out_names || !out_count) return -1;
    *out_names = NULL;
    *out_count = 0;

    count = tb->collection->lpVtbl->GetFontFamilyCount(tb->collection);
    for (i = 0; i < count; i++) {
        IDWriteFontFamily *fam = NULL;
        IDWriteLocalizedStrings *names = NULL;
        if (FAILED(tb->collection->lpVtbl->GetFontFamily(tb->collection, i, &fam)) || !fam)
            continue;
        if (SUCCEEDED(fam->lpVtbl->GetFamilyNames(fam, &names)) && names) {
            UINT32 idx = 0;
            BOOL ex = FALSE;
            if (SUCCEEDED(names->lpVtbl->FindLocaleName(names, L"en-US", &idx, &ex)) && ex)
                append_localized_name(names, idx, &arr, &len, &cap);
            else if (names->lpVtbl->GetCount(names) > 0)
                append_localized_name(names, 0, &arr, &len, &cap);

            idx = 0; ex = FALSE;
            if (SUCCEEDED(names->lpVtbl->FindLocaleName(names, L"zh-CN", &idx, &ex)) && ex)
                append_localized_name(names, idx, &arr, &len, &cap);
            names->lpVtbl->Release(names);
        }
        fam->lpVtbl->Release(fam);
    }

    *out_names = arr;
    *out_count = len;
    return 0;
}

void
ns_tb_free_family_list(char **names, size_t count)
{
    size_t i;
    if (!names) return;
    for (i = 0; i < count; i++) free(names[i]);
    free(names);
}

/* ------------------------------------------------------------------ */
/* font matching                                                       */
/* ------------------------------------------------------------------ */

static int
match_from_collection(ns_tb_backend *tb, const WCHAR *family,
                      int weight, int style, IDWriteFont **out)
{
    UINT32 index = 0;
    BOOL exists = FALSE;
    IDWriteFontFamily *fam = NULL;
    IDWriteFont *font = NULL;
    HRESULT hr;

    hr = tb->collection->lpVtbl->FindFamilyName(tb->collection, family,
                                                &index, &exists);
    if (FAILED(hr) || !exists) return -1;
    hr = tb->collection->lpVtbl->GetFontFamily(tb->collection, index, &fam);
    if (FAILED(hr) || !fam) return -1;
    hr = fam->lpVtbl->GetFirstMatchingFont(
             fam, to_dw_weight(weight), DWRITE_FONT_STRETCH_NORMAL,
             style == NS_TB_STYLE_ITALIC ? DWRITE_FONT_STYLE_ITALIC
                                         : DWRITE_FONT_STYLE_NORMAL,
             &font);
    fam->lpVtbl->Release(fam);
    if (FAILED(hr) || !font) return -1;
    *out = font;
    return 0;
}

static int
match_webfont(ns_tb_backend *tb, const char *family, IDWriteFont **out)
{
    ns_tb_webfont *wf;
    LOGFONTW lf;
    WCHAR *wfamily;
    HRESULT hr;

    for (wf = tb->webfonts; wf; wf = wf->next) {
        if (_stricmp(wf->family, family)) continue;
        wfamily = utf8_dup_w(family);
        if (!wfamily) return -1;
        ZeroMemory(&lf, sizeof lf);
        lf.lfCharSet = DEFAULT_CHARSET;
        wcsncpy(lf.lfFaceName, wfamily, LF_FACESIZE - 1);
        free(wfamily);
        hr = tb->gdi->lpVtbl->CreateFontFromLOGFONT(tb->gdi, &lf, out);
        return FAILED(hr) ? -1 : 0;
    }
    return -1;
}

ns_tb_font *
ns_tb_font_match(ns_tb_backend *tb, const ns_tb_font_desc *desc)
{
    ns_tb_font *f;
    IDWriteFont *font = NULL;
    IDWriteFontFamily *fam = NULL;
    IDWriteLocalizedStrings *names = NULL;
    const WCHAR *generic;
    WCHAR *wfamily = NULL;
    BOOL is_system = FALSE;
    HRESULT hr;

    if (!tb || !desc) return NULL;
    f = (ns_tb_font *)calloc(1, sizeof *f);
    if (!f) return NULL;
    f->tb = tb;
    f->size_px = desc->size_px > 0 ? desc->size_px : 14.0f;
    f->weight = desc->weight ? desc->weight : 400;
    f->style = desc->style;
    f->locale = _strdup(desc->locale ? desc->locale : "zh-CN");

    /* 1-2. walk CSS font-family list (webfonts, generics, installed fonts) */
    generic = resolve_generic(desc->family, 0);
    if (desc->family &&
        match_css_family_list(tb, desc->family, f->weight, f->style, &font) == 0)
        goto got_font;

    /* 3. generic / missing family -> system default */
    if (!generic) generic = L"Microsoft YaHei";
    if (match_from_collection(tb, generic, f->weight, f->style, &font) != 0) {
        if (match_from_collection(tb, L"Segoe UI", f->weight, f->style,
                                  &font) != 0) {
            free(f->locale);
            free(f);
            return NULL;
        }
    }

got_font:
    hr = font->lpVtbl->CreateFontFace(font, &f->face);
    if (FAILED(hr)) goto fail_font;

    hr = tb->gdi->lpVtbl->ConvertFontToLOGFONT(tb->gdi, font,
                                               &f->logfont, &is_system);
    if (FAILED(hr)) goto fail_face;
    f->logfont.lfHeight = -(LONG)(f->size_px + 0.5f);
    f->logfont.lfWidth = 0;
    f->logfont.lfWeight = f->weight >= 600 ? FW_BOLD : FW_NORMAL;
    f->logfont.lfItalic = (BYTE)(f->style == NS_TB_STYLE_ITALIC);
    f->logfont.lfQuality = CLEARTYPE_QUALITY;
    wstr_to_utf8(f->logfont.lfFaceName, f->gdi_face, sizeof f->gdi_face);

    /* localized family name for diagnostics */
    hr = font->lpVtbl->GetFontFamily(font, &fam);
    if (SUCCEEDED(hr) && fam) {
        hr = fam->lpVtbl->GetFamilyNames(fam, &names);
        if (SUCCEEDED(hr) && names) {
            UINT32 idx = 0, len = 0;
            BOOL ex = FALSE;
            WCHAR *buf;
            names->lpVtbl->FindLocaleName(names, L"zh-CN", &idx, &ex);
            if (!ex) idx = 0;
            names->lpVtbl->GetStringLength(names, idx, &len);
            buf = (WCHAR *)calloc((size_t)len + 1, sizeof(WCHAR));
            if (buf) {
                names->lpVtbl->GetString(names, idx, buf, len + 1);
                wstr_to_utf8(buf, f->family, sizeof f->family);
                free(buf);
            }
            names->lpVtbl->Release(names);
        }
        fam->lpVtbl->Release(fam);
    }
    if (!f->family[0]) {
        const WCHAR *src = generic ? generic : L"Microsoft YaHei";
        wstr_to_utf8(src, f->family, sizeof f->family);
    }
    f->font = font;
    return f;

fail_face:
    f->face->lpVtbl->Release(f->face);
fail_font:
    font->lpVtbl->Release(font);
    free(f->locale);
    free(f);
    return NULL;
}

void
ns_tb_font_release(ns_tb_font *font)
{
    if (!font) return;
    if (font->face) font->face->lpVtbl->Release(font->face);
    if (font->font) font->font->lpVtbl->Release(font->font);
    free(font->locale);
    free(font);
}

uint32_t
ns_tb_font_glyph_count(const ns_tb_font *font)
{
    return font && font->face ? font->face->lpVtbl->GetGlyphCount(font->face) : 0;
}

const char *
ns_tb_font_family(const ns_tb_font *font)
{
    return font ? font->family : "";
}

int
ns_tb_font_get_metrics(const ns_tb_font *font, ns_tb_font_metrics *out)
{
    DWRITE_FONT_METRICS dm;
    float em, size;
    if (!font || !font->face || !out) return -1;
    font->face->lpVtbl->GetMetrics(font->face, &dm);
    em = (float)(dm.designUnitsPerEm ? dm.designUnitsPerEm : 2048);
    size = font->size_px > 0 ? font->size_px : 14.0f;
    out->ascent = size * (float)dm.ascent / em;
    out->descent = size * (float)dm.descent / em;
    out->line_gap = size * (float)dm.lineGap / em;
    out->line_height = out->ascent + out->descent + out->line_gap;
    out->cap_height = size * (float)dm.capHeight / em;
    out->x_height = size * (float)dm.xHeight / em;
    /* '0' advance, falling back to a conservative 0.5 em. */
    {
        UINT32 cp = '0';
        UINT16 gid = 0;
        FLOAT adv = 0;
        if (SUCCEEDED(font->face->lpVtbl->GetGlyphIndices(
                          font->face, &cp, 1, &gid)) && gid) {
            DWRITE_GLYPH_METRICS gm;
            if (SUCCEEDED(font->face->lpVtbl->GetDesignGlyphMetrics(
                              font->face, &gid, 1, &gm, FALSE)))
                adv = size * (float)gm.advanceWidth / em;
        }
        out->approx_char_width = adv > 0 ? adv : size * 0.5f;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* shaping                                                             */
/* ------------------------------------------------------------------ */

int
ns_tb_shape(ns_tb_backend *tb, ns_tb_font *font,
            const char *text, size_t len,
            ns_tb_glyph **out_glyphs, uint32_t *out_count)
{
    WCHAR *wtext;
    UINT32 wlen = 0, *map = NULL;
    size_t map_len = 0;
    UINT32 maxg, actual = 0, i;
    UINT16 *clusters = NULL, *ids = NULL;
    DWRITE_SHAPING_TEXT_PROPERTIES *tp = NULL;
    DWRITE_SHAPING_GLYPH_PROPERTIES *gp = NULL;
    FLOAT *adv = NULL;
    DWRITE_GLYPH_OFFSET *offs = NULL;
    DWRITE_SCRIPT_ANALYSIS sa;
    WCHAR *wlocale = NULL;
    ns_tb_glyph *glyphs;
    HRESULT hr;

    if (!tb || !font || !text || !out_glyphs) return -1;
    *out_glyphs = NULL;
    *out_count = 0;
    if (!len) return 0;

    wtext = utf8_to_utf16(text, len, &wlen, &map, &map_len);
    if (!wtext) return -2;
    maxg = wlen * 2 + 16;

    clusters = (UINT16 *)calloc(maxg + wlen + 2, sizeof(UINT16));
    ids = (UINT16 *)calloc(maxg, sizeof(UINT16));
    tp = (DWRITE_SHAPING_TEXT_PROPERTIES *)calloc(wlen + 1, sizeof *tp);
    gp = (DWRITE_SHAPING_GLYPH_PROPERTIES *)calloc(maxg, sizeof *gp);
    adv = (FLOAT *)calloc(maxg, sizeof(FLOAT));
    offs = (DWRITE_GLYPH_OFFSET *)calloc(maxg, sizeof *offs);
    if (!clusters || !ids || !tp || !gp || !adv || !offs) goto fail;

    ZeroMemory(&sa, sizeof sa);
    wlocale = utf8_dup_w(font->locale ? font->locale : "zh-CN");

    hr = tb->analyzer->lpVtbl->GetGlyphs(
             tb->analyzer, wtext, wlen, font->face, FALSE, FALSE, &sa,
             wlocale, NULL, NULL, NULL, 0, maxg,
             clusters, tp, ids, gp, &actual);
    if (FAILED(hr) || !actual) goto fail;

    hr = tb->analyzer->lpVtbl->GetGlyphPlacements(
             tb->analyzer, wtext, clusters, tp, wlen, ids, gp, actual,
             font->face, font->size_px, FALSE, FALSE, &sa,
             wlocale, NULL, NULL, 0, adv, offs);
    if (FAILED(hr)) goto fail;

    glyphs = (ns_tb_glyph *)calloc(actual, sizeof *glyphs);
    if (!glyphs) goto fail;
    for (i = 0; i < actual; i++) {
        glyphs[i].glyph_id = ids[i];
        glyphs[i].advance = adv[i];
        glyphs[i].x_offset = offs[i].advanceOffset;
        glyphs[i].y_offset = -offs[i].ascenderOffset;
        {
            UINT16 c = clusters[i];
            glyphs[i].cluster = (c < wlen) ? map[c] : (UINT32)len;
        }
    }
    *out_glyphs = glyphs;
    *out_count = actual;

    free(wlocale); free(wtext); free(map);
    free(clusters); free(ids); free(tp); free(gp); free(adv); free(offs);
    return 0;

fail:
    free(wlocale); free(wtext); free(map);
    free(clusters); free(ids); free(tp); free(gp); free(adv); free(offs);
    return -3;
}

void
ns_tb_glyphs_free(ns_tb_glyph *glyphs)
{
    free(glyphs);
}

/* ------------------------------------------------------------------ */
/* layout                                                              */
/* ------------------------------------------------------------------ */

ns_tb_layout *
ns_tb_layout_new(ns_tb_backend *tb, const ns_tb_font_desc *desc,
                 const char *text, size_t len,
                 float max_width, float max_height)
{
    ns_tb_layout *l;
    WCHAR *wfamily, *wlocale;
    IDWriteTextFormat *format = NULL;
    IDWriteTextLayout *layout = NULL;
    WCHAR *wtext = NULL;
    UINT32 wlen = 0, *map = NULL;
    size_t map_len = 0;
    ns_tb_font *font;
    const WCHAR *generic;
    HRESULT hr;

    if (!tb || !desc || !text) return NULL;
    font = ns_tb_font_match(tb, desc);
    if (!font) return NULL;

    wlocale = utf8_dup_w(desc->locale ? desc->locale : "zh-CN");
    if (!wlocale) goto fail;

    /* Always feed CreateTextFormat the actual matched Windows font face rather
     * than the raw comma-separated CSS font-family list. */
    const WCHAR *face_w = font->logfont.lfFaceName[0]
                              ? font->logfont.lfFaceName
                              : L"Microsoft YaHei";
    wfamily = NULL;

    hr = tb->factory->lpVtbl->CreateTextFormat(
             tb->factory,
             face_w,
             NULL, to_dw_weight(desc->weight ? desc->weight : 400),
             desc->style == NS_TB_STYLE_ITALIC ? DWRITE_FONT_STYLE_ITALIC
                                               : DWRITE_FONT_STYLE_NORMAL,
             DWRITE_FONT_STRETCH_NORMAL,
             desc->size_px > 0 ? desc->size_px : 14.0f,
             wlocale, &format);
    if (FAILED(hr)) goto fail;

    wtext = utf8_to_utf16(text, len, &wlen, &map, &map_len);
    if (!wtext) goto fail;
    hr = tb->factory->lpVtbl->CreateTextLayout(
             tb->factory, wtext, wlen, format,
             max_width > 0 ? max_width : 1e6f,
             max_height > 0 ? max_height : 1e6f, &layout);
    if (FAILED(hr)) goto fail;

    l = (ns_tb_layout *)calloc(1, sizeof *l);
    if (!l) goto fail;
    l->tb = tb;
    l->font = font;
    l->format = format;
    l->layout = layout;
    l->utf16 = wtext;
    l->utf16_len = wlen;
    l->u16_to_u8 = map;
    l->utf8 = (char *)malloc(len + 1);
    if (l->utf8) { memcpy(l->utf8, text, len); l->utf8[len] = 0; }
    l->utf8_len = len;

    free(wfamily); free(wlocale);
    return l;

fail:
    free(wfamily); free(wlocale); free(wtext); free(map);
    if (layout) layout->lpVtbl->Release(layout);
    if (format) format->lpVtbl->Release(format);
    ns_tb_font_release(font);
    return NULL;
}

static void
layout_invalidate_runs(ns_tb_layout *l)
{
    uint32_t i;
    if (!l) return;
    if (l->cached_runs) {
        for (i = 0; i < l->cached_run_count; i++) {
            free(l->cached_runs[i].glyph_indices);
            free(l->cached_runs[i].glyph_advances);
            free(l->cached_runs[i].glyph_offsets);
            free(l->cached_runs[i].cluster_map);
        }
        free(l->cached_runs);
        l->cached_runs = NULL;
    }
    l->cached_run_count = 0;
    l->cached_run_cap = 0;
    l->runs_cached = 0;
}

void
ns_tb_layout_release(ns_tb_layout *l)
{
    if (!l) return;
    layout_invalidate_runs(l);
    if (l->layout) l->layout->lpVtbl->Release(l->layout);
    if (l->format) l->format->lpVtbl->Release(l->format);
    ns_tb_font_release(l->font);
    free(l->utf16);
    free(l->u16_to_u8);
    free(l->utf8);
    ns_tb_glyphs_free(l->glyphs);
    free(l);
}

int
ns_tb_layout_metrics(ns_tb_layout *l, ns_tb_metrics *out)
{
    DWRITE_TEXT_METRICS m;
    DWRITE_HIT_TEST_METRICS hm;
    float px = 0.0f, py = 0.0f;
    HRESULT hr;
    if (!l || !out) return -1;
    hr = l->layout->lpVtbl->GetMetrics(l->layout, &m);
    if (FAILED(hr)) return -2;
    out->width = m.width;
    out->height = m.height;
    out->line_count = m.lineCount;
    out->baseline = 0.0f;
    hr = l->layout->lpVtbl->HitTestTextPosition(l->layout, 0, FALSE,
                                                &px, &py, &hm);
    if (SUCCEEDED(hr)) out->baseline = hm.top + hm.height * 0.8f;
    return 0;
}

int
ns_tb_layout_line_rect(ns_tb_layout *l, uint32_t line, ns_tb_rect *out)
{
    DWRITE_LINE_METRICS *lm;
    DWRITE_TEXT_METRICS m;
    UINT32 count = 0, i, maxlines;
    float y = 0.0f;
    HRESULT hr;
    if (!l || !out) return -1;
    hr = l->layout->lpVtbl->GetMetrics(l->layout, &m);
    if (FAILED(hr)) return -2;
    maxlines = m.lineCount ? m.lineCount : 1;
    lm = (DWRITE_LINE_METRICS *)calloc(maxlines, sizeof *lm);
    if (!lm) return -3;
    hr = l->layout->lpVtbl->GetLineMetrics(l->layout, lm, maxlines, &count);
    if (FAILED(hr) || line >= count) { free(lm); return -4; }
    for (i = 0; i < line; i++) y += lm[i].height;
    out->left = 0.0f;
    out->top = y;
    out->right = m.width;
    out->bottom = y + lm[line].height;
    free(lm);
    return 0;
}

void
ns_tb_lines_free(ns_tb_line_info *lines)
{
    free(lines);
}

uint32_t *
ns_tb_layout_utf8_map(ns_tb_layout *l, size_t *out_len)
{
    if (!l) return NULL;
    if (out_len) *out_len = (size_t)l->utf16_len + 1;
    return l->u16_to_u8;
}

const char *
ns_tb_layout_gdi_face(const ns_tb_layout *l)
{
    if (!l || !l->font) return "Microsoft YaHei";
    if (l->font->gdi_face[0]) return l->font->gdi_face;
    return l->font->family[0] ? l->font->family : "Microsoft YaHei";
}

int
ns_tb_layout_set_paragraph(ns_tb_layout *l, int alignment, int wrap,
                           int ellipsize)
{
    DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_LEADING;
    DWRITE_WORD_WRAPPING w = DWRITE_WORD_WRAPPING_WRAP;
    if (!l || !l->layout) return -1;
    layout_invalidate_runs(l);
    if (alignment == 1) a = DWRITE_TEXT_ALIGNMENT_CENTER;
    else if (alignment == 2) a = DWRITE_TEXT_ALIGNMENT_TRAILING;
    if (wrap == 3) w = DWRITE_WORD_WRAPPING_NO_WRAP;
    l->layout->lpVtbl->SetTextAlignment(l->layout, a);
    l->layout->lpVtbl->SetWordWrapping(l->layout, w);
    if (ellipsize != 0) {
        /* IDWriteTextLayout trimming needs a trimming sign; use the default
         * ellipsis sign that DirectWrite creates internally. */
        DWRITE_TRIMMING t;
        t.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        t.delimiter = 0;
        t.delimiterCount = 0;
        l->layout->lpVtbl->SetTrimming(l->layout, &t, NULL);
    }
    return 0;
}

int
ns_tb_layout_lines(ns_tb_layout *l, ns_tb_line_info **out_lines,
                   uint32_t *out_count)
{
    DWRITE_TEXT_METRICS m;
    DWRITE_LINE_METRICS *lm = NULL;
    ns_tb_line_info *out = NULL;
    ns_tb_font_metrics fm;
    UINT32 count = 0, i, maxlines, pos = 0;
    float y = 0.0f, ascent = 0.0f;
    HRESULT hr;
    if (!l || !out_lines || !out_count) return -1;
    *out_lines = NULL;
    *out_count = 0;
    hr = l->layout->lpVtbl->GetMetrics(l->layout, &m);
    if (FAILED(hr)) return -2;
    maxlines = m.lineCount ? m.lineCount : 1;
    lm = (DWRITE_LINE_METRICS *)calloc(maxlines, sizeof *lm);
    if (!lm) return -3;
    hr = l->layout->lpVtbl->GetLineMetrics(l->layout, lm, maxlines, &count);
    if (FAILED(hr) || count == 0) { free(lm); return -4; }
    if (ns_tb_font_get_metrics(l->font, &fm) == 0) ascent = fm.ascent;
    else ascent = l->font->size_px * 0.8f;

    out = (ns_tb_line_info *)calloc(count, sizeof *out);
    if (!out) { free(lm); return -5; }
    for (i = 0; i < count; i++) {
        out[i].utf16_start = pos;
        out[i].utf16_length = lm[i].length;
        out[i].trailing_ws = lm[i].trailingWhitespaceLength;
        out[i].top = y;
        out[i].height = lm[i].height;
        /* Exact DirectWrite line width (matches DrawGlyphRun advances). */
        if (count == 1) {
            out[i].width = m.width;
        } else {
            uint32_t vis_len = lm[i].length > lm[i].newlineLength
                                   ? (lm[i].length - lm[i].newlineLength)
                                   : 0;
            if (vis_len > lm[i].trailingWhitespaceLength)
                vis_len -= lm[i].trailingWhitespaceLength;
            else
                vis_len = 0;
            if (vis_len == 0) {
                out[i].width = 0.0f;
            } else {
                float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
                DWRITE_HIT_TEST_METRICS hm0, hm1;
                HRESULT hr0 = l->layout->lpVtbl->HitTestTextPosition(
                    l->layout, pos, FALSE, &x0, &y0, &hm0);
                HRESULT hr1 = l->layout->lpVtbl->HitTestTextPosition(
                    l->layout, pos + vis_len - 1, TRUE, &x1, &y1, &hm1);
                if (SUCCEEDED(hr0) && SUCCEEDED(hr1) && x1 > x0)
                    out[i].width = x1 - x0;
                else
                    out[i].width = m.width;
            }
        }
        /* DirectWrite centres the ascent within the line box when a custom
         * line spacing is in effect; using the natural ascent keeps the
         * baseline consistent with Pango's logical rectangle. */
        out[i].baseline = y + (lm[i].baseline > 0 ? lm[i].baseline : ascent);
        pos += lm[i].length;
        y += lm[i].height;
    }
    free(lm);
    *out_lines = out;
    *out_count = count;
    return 0;
}

int
ns_tb_layout_set_line_spacing(ns_tb_layout *l, float factor)
{
    ns_tb_font_metrics fm;
    float natural, height, baseline;
    HRESULT hr;
    if (!l || !l->layout) return -1;
    layout_invalidate_runs(l);
    if (factor <= 0.0f || (factor > 0.999f && factor < 1.001f)) {
        hr = l->layout->lpVtbl->SetLineSpacing(
                 l->layout, DWRITE_LINE_SPACING_METHOD_DEFAULT, 0.0f, 0.0f);
        return FAILED(hr) ? -2 : 0;
    }
    if (ns_tb_font_get_metrics(l->font, &fm) != 0) return -3;
    natural = fm.line_height > 0 ? fm.line_height
                                 : fm.ascent + fm.descent;
    height = natural * factor;
    baseline = fm.ascent + (height - natural) * 0.5f;
    if (baseline < fm.ascent) baseline = fm.ascent;
    hr = l->layout->lpVtbl->SetLineSpacing(
             l->layout, DWRITE_LINE_SPACING_METHOD_UNIFORM, height, baseline);
    return FAILED(hr) ? -2 : 0;
}

int
ns_tb_layout_apply_range_style(ns_tb_layout *l,
                               uint32_t u16_start, uint32_t u16_len,
                               const char *family, float size_px,
                               int weight, int style)
{
    DWRITE_TEXT_RANGE range;
    if (!l || !l->layout || u16_len == 0 || u16_start >= l->utf16_len)
        return -1;
    layout_invalidate_runs(l);
    if (u16_start + u16_len > l->utf16_len)
        u16_len = l->utf16_len - u16_start;
    range.startPosition = u16_start;
    range.length = u16_len;

    if (family && *family) {
        IDWriteFont *mf = NULL;
        int eff_w = weight > 0 ? weight : (l->font ? l->font->weight : 400);
        int eff_s = style >= 0 ? style : (l->font ? l->font->style : 0);
        if (match_css_family_list(l->tb, family, eff_w, eff_s, &mf) == 0 && mf) {
            LOGFONTW lf;
            BOOL is_sys = FALSE;
            ZeroMemory(&lf, sizeof lf);
            if (SUCCEEDED(l->tb->gdi->lpVtbl->ConvertFontToLOGFONT(
                              l->tb->gdi, mf, &lf, &is_sys)) &&
                lf.lfFaceName[0]) {
                l->layout->lpVtbl->SetFontFamilyName(l->layout, lf.lfFaceName, range);
            }
            mf->lpVtbl->Release(mf);
        }
    }
    if (size_px > 0.0f)
        l->layout->lpVtbl->SetFontSize(l->layout, size_px, range);
    if (weight > 0)
        l->layout->lpVtbl->SetFontWeight(l->layout, to_dw_weight(weight), range);
    if (style >= 0) {
        l->layout->lpVtbl->SetFontStyle(
            l->layout,
            style == NS_TB_STYLE_ITALIC ? DWRITE_FONT_STYLE_ITALIC
                                        : DWRITE_FONT_STYLE_NORMAL,
            range);
    }
    return 0;
}

int
ns_tb_layout_set_character_spacing(ns_tb_layout *l, float letter_spacing_px)
{
    IDWriteTextLayout1 *l1 = NULL;
    DWRITE_TEXT_RANGE range;
    HRESULT hr;
    if (!l || !l->layout) return -1;
    layout_invalidate_runs(l);
    if (l->utf16_len == 0) return 0;
    hr = l->layout->lpVtbl->QueryInterface(l->layout, &NS_IID_DWriteTextLayout1,
                                           (void **)&l1);
    if (FAILED(hr) || !l1) return -2;
    range.startPosition = 0;
    range.length = l->utf16_len;
    hr = l1->lpVtbl->SetCharacterSpacing(l1, 0.0f, letter_spacing_px, 0.0f, range);
    l1->lpVtbl->Release(l1);
    return FAILED(hr) ? -3 : 0;
}

/* ---- DirectWrite IDWriteTextRenderer COM bridge ----------------------- */

typedef struct {
    const IDWriteTextRendererVtbl *lpVtbl;
    ns_tb_layout                  *layout;
} ns_dw_renderer;

static HRESULT STDMETHODCALLTYPE
dw_rend_qi(IDWriteTextRenderer *This, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &NS_IID_IUnknown) ||
        IsEqualIID(riid, &NS_IID_DWritePixelSnapping) ||
        IsEqualIID(riid, &NS_IID_DWriteTextRenderer)) {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE
dw_rend_addref(IDWriteTextRenderer *This) { (void)This; return 1; }

static ULONG STDMETHODCALLTYPE
dw_rend_release(IDWriteTextRenderer *This) { (void)This; return 1; }

static HRESULT STDMETHODCALLTYPE
dw_rend_is_pixel_snapping_disabled(IDWriteTextRenderer *This,
                                   void *ctx, WINBOOL *disabled)
{
    (void)This; (void)ctx;
    if (disabled) *disabled = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dw_rend_get_current_transform(IDWriteTextRenderer *This,
                              void *ctx, DWRITE_MATRIX *m)
{
    (void)This; (void)ctx;
    if (m) {
        m->m11 = 1.0f; m->m12 = 0.0f;
        m->m21 = 0.0f; m->m22 = 1.0f;
        m->dx  = 0.0f; m->dy  = 0.0f;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dw_rend_get_pixels_per_dip(IDWriteTextRenderer *This,
                           void *ctx, FLOAT *ppd)
{
    (void)This; (void)ctx;
    if (ppd) *ppd = 1.0f;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dw_rend_draw_glyph_run(IDWriteTextRenderer *This,
                       void *ctx,
                       FLOAT baselineOriginX,
                       FLOAT baselineOriginY,
                       DWRITE_MEASURING_MODE mode,
                       const DWRITE_GLYPH_RUN *gr,
                       const DWRITE_GLYPH_RUN_DESCRIPTION *desc,
                       IUnknown *effect)
{
    ns_dw_renderer *r = (ns_dw_renderer *)This;
    ns_tb_layout *l;
    LOGFONTW lf;
    ns_tb_cached_run *slot;
    uint32_t gc;
    (void)ctx; (void)mode; (void)effect;

    if (!r || !r->layout || !gr || gr->glyphCount == 0 || !gr->fontFace)
        return S_OK;
    l = r->layout;

    ZeroMemory(&lf, sizeof lf);
    if (FAILED(l->tb->gdi->lpVtbl->ConvertFontFaceToLOGFONT(
                   l->tb->gdi, gr->fontFace, &lf))) {
        if (l->font)
            lf = l->font->logfont;
        else
            return S_OK;
    }
    lf.lfHeight = 0;
    lf.lfWidth = 0;
    {
        DWRITE_FONT_SIMULATIONS sims = gr->fontFace->lpVtbl->GetSimulations(gr->fontFace);
        if (sims & DWRITE_FONT_SIMULATIONS_BOLD)
            lf.lfWeight = FW_BOLD;
        if (sims & DWRITE_FONT_SIMULATIONS_OBLIQUE)
            lf.lfItalic = TRUE;
    }
    lf.lfQuality = CLEARTYPE_QUALITY;

    if (l->cached_run_count >= l->cached_run_cap) {
        uint32_t ncap = l->cached_run_cap ? (l->cached_run_cap * 2u) : 8u;
        ns_tb_cached_run *narr = (ns_tb_cached_run *)realloc(
            l->cached_runs, (size_t)ncap * sizeof *narr);
        if (!narr) return E_OUTOFMEMORY;
        l->cached_runs = narr;
        l->cached_run_cap = ncap;
    }

    gc = gr->glyphCount;
    slot = &l->cached_runs[l->cached_run_count];
    memset(slot, 0, sizeof *slot);
    slot->logfont      = lf;
    slot->font_em_size = gr->fontEmSize > 0.0f ? gr->fontEmSize : 14.0f;
    slot->baseline_x   = baselineOriginX;
    slot->baseline_y   = baselineOriginY;
    slot->glyph_count  = gc;
    slot->text_pos_u16 = desc ? desc->textPosition : 0;
    slot->text_len_u16 = desc ? desc->stringLength : 0;
    slot->is_rtl       = (gr->bidiLevel & 1) ? 1 : 0;
    slot->is_sideways  = gr->isSideways ? 1 : 0;

    if (gr->glyphIndices) {
        slot->glyph_indices = (uint16_t *)malloc((size_t)gc * sizeof(uint16_t));
        if (!slot->glyph_indices) return E_OUTOFMEMORY;
        memcpy(slot->glyph_indices, gr->glyphIndices, (size_t)gc * sizeof(uint16_t));
    }
    if (gr->glyphAdvances) {
        slot->glyph_advances = (float *)malloc((size_t)gc * sizeof(float));
        if (!slot->glyph_advances) {
            free(slot->glyph_indices);
            slot->glyph_indices = NULL;
            return E_OUTOFMEMORY;
        }
        memcpy(slot->glyph_advances, gr->glyphAdvances, (size_t)gc * sizeof(float));
    }
    if (gr->glyphOffsets) {
        slot->glyph_offsets = (ns_tb_glyph_offset *)malloc(
            (size_t)gc * sizeof(ns_tb_glyph_offset));
        if (slot->glyph_offsets) {
            uint32_t i;
            for (i = 0; i < gc; i++) {
                slot->glyph_offsets[i].advance_offset = gr->glyphOffsets[i].advanceOffset;
                slot->glyph_offsets[i].ascender_offset = gr->glyphOffsets[i].ascenderOffset;
            }
        }
    }
    if (desc && desc->clusterMap && desc->stringLength > 0) {
        slot->cluster_map = (uint16_t *)malloc(
            (size_t)desc->stringLength * sizeof(uint16_t));
        if (slot->cluster_map) {
            memcpy(slot->cluster_map, desc->clusterMap,
                   (size_t)desc->stringLength * sizeof(uint16_t));
        }
    }
    l->cached_run_count++;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
dw_rend_draw_underline(IDWriteTextRenderer *This, void *ctx,
                       FLOAT x, FLOAT y, const DWRITE_UNDERLINE *u, IUnknown *ef)
{ (void)This; (void)ctx; (void)x; (void)y; (void)u; (void)ef; return S_OK; }

static HRESULT STDMETHODCALLTYPE
dw_rend_draw_strikethrough(IDWriteTextRenderer *This, void *ctx,
                           FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH *s, IUnknown *ef)
{ (void)This; (void)ctx; (void)x; (void)y; (void)s; (void)ef; return S_OK; }

static HRESULT STDMETHODCALLTYPE
dw_rend_draw_inline_object(IDWriteTextRenderer *This, void *ctx,
                           FLOAT x, FLOAT y, IDWriteInlineObject *obj,
                           WINBOOL sw, WINBOOL rtl, IUnknown *ef)
{ (void)This; (void)ctx; (void)x; (void)y; (void)obj; (void)sw; (void)rtl; (void)ef; return S_OK; }

static const IDWriteTextRendererVtbl g_dw_renderer_vtbl = {
    dw_rend_qi,
    dw_rend_addref,
    dw_rend_release,
    dw_rend_is_pixel_snapping_disabled,
    dw_rend_get_current_transform,
    dw_rend_get_pixels_per_dip,
    dw_rend_draw_glyph_run,
    dw_rend_draw_underline,
    dw_rend_draw_strikethrough,
    dw_rend_draw_inline_object,
};

/* Collect DirectWrite glyph runs once per layout, then invoke `cb` AFTER
 * IDWriteTextLayout::Draw has returned (prevents 32-bit x86 SysWOW64
 * DirectWrite/GDI re-entrancy drops and avoids repeated COM shaping calls). */
int
ns_tb_layout_draw_runs(ns_tb_layout *l, ns_tb_draw_run_fn cb, void *user_data)
{
    uint32_t i;
    if (!l || !l->layout || !cb) return -1;

    if (!l->runs_cached) {
        ns_dw_renderer rend;
        HRESULT hr;
        layout_invalidate_runs(l);
        rend.lpVtbl = &g_dw_renderer_vtbl;
        rend.layout = l;
        hr = l->layout->lpVtbl->Draw(l->layout, NULL, (IDWriteTextRenderer *)&rend,
                                     0.0f, 0.0f);
        if (FAILED(hr)) {
            layout_invalidate_runs(l);
            return -2;
        }
        l->runs_cached = 1;
    }

    for (i = 0; i < l->cached_run_count; i++) {
        const ns_tb_cached_run *cr = &l->cached_runs[i];
        ns_tb_draw_run run;
        if (!cr->glyph_indices || cr->glyph_count == 0) continue;
        run.logfontw       = &cr->logfont;
        run.font_em_size   = cr->font_em_size;
        run.baseline_x     = cr->baseline_x;
        run.baseline_y     = cr->baseline_y;
        run.glyph_count    = cr->glyph_count;
        run.glyph_indices  = cr->glyph_indices;
        run.glyph_advances = cr->glyph_advances;
        run.glyph_offsets  = cr->glyph_offsets;
        run.cluster_map    = cr->cluster_map;
        run.text_pos_u16   = cr->text_pos_u16;
        run.text_len_u16   = cr->text_len_u16;
        run.is_rtl         = cr->is_rtl;
        run.is_sideways    = cr->is_sideways;
        cb(&run, user_data);
    }
    return 0;
}

int
ns_tb_layout_hit_test(ns_tb_layout *l, float x, float y,
                      size_t *out_offset, int *out_trailing)
{
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm;
    HRESULT hr;
    UINT32 pos;
    if (!l || !out_offset) return -1;
    hr = l->layout->lpVtbl->HitTestPoint(l->layout, x, y,
                                         &trailing, &inside, &hm);
    if (FAILED(hr)) return -2;
    /* Match Pango's pango_layout_xy_to_index contract: return the start byte
     * offset of the hit character/cluster in *out_offset, report the cluster's
     * Unicode codepoint count in *out_trailing when on the trailing half, and
     * return 1 if inside the layout (0 if outside, < 0 on error). */
    pos = hm.textPosition;
    if (pos > l->utf16_len) pos = l->utf16_len;
    *out_offset = l->u16_to_u8 ? l->u16_to_u8[pos] : (size_t)pos;
    if (out_trailing) {
        if (trailing && pos < l->utf16_len) {
            UINT32 clen = hm.length > 0 ? hm.length : 1u;
            UINT32 end_pos = pos + clen;
            if (end_pos > l->utf16_len) end_pos = l->utf16_len;
            int cps = 1;
            if (l->u16_to_u8) {
                UINT32 prev_u8 = l->u16_to_u8[pos];
                for (UINT32 k = pos + 1; k < end_pos; k++) {
                    if (l->u16_to_u8[k] != prev_u8) {
                        prev_u8 = l->u16_to_u8[k];
                        cps++;
                    }
                }
            } else {
                cps = (int)(end_pos - pos);
            }
            *out_trailing = cps > 0 ? cps : 1;
        } else {
            *out_trailing = 0;
        }
    }
    return inside ? 1 : 0;
}

int
ns_tb_layout_offset_to_x(ns_tb_layout *l, size_t offset,
                         int trailing, float *out_x)
{
    UINT32 pos = 0, i;
    float x = 0.0f, y = 0.0f;
    DWRITE_HIT_TEST_METRICS hm;
    HRESULT hr;
    if (!l || !out_x) return -1;
    if (l->u16_to_u8) {
        for (i = 0; i <= l->utf16_len; i++) {
            if (l->u16_to_u8[i] <= offset) pos = i;
            else break;
        }
    } else pos = (UINT32)offset;
    hr = l->layout->lpVtbl->HitTestTextPosition(l->layout, pos,
                                                trailing ? TRUE : FALSE,
                                                &x, &y, &hm);
    if (FAILED(hr)) return -2;
    *out_x = x;
    return 0;
}

/* ------------------------------------------------------------------ */
/* rasterization: GDI ETO_GLYPH_INDEX on a 32bpp DIB, then alpha-blend   */
/* ------------------------------------------------------------------ */

int
ns_tb_layout_draw(ns_tb_layout *l, ns_tb_backend *tb,
                  float origin_x, float origin_y,
                  uint32_t color_abgr,
                  uint8_t *bgra, int width, int height, int stride,
                  ns_tb_rect *out_dirty)
{
    HDC dc = NULL, memdc = NULL;
    BITMAPINFO bi;
    HBITMAP dib = NULL, old = NULL;
    HFONT hf = NULL;
    HFONT oldfont = NULL;
    void *bits = NULL;
    ns_tb_glyph *glyphs = NULL;
    uint32_t n = 0;
    WCHAR *wchars = NULL;
    int *dx = NULL, i, x, y;
    uint32_t nonwhite = 0;
    int ox, oy;
    unsigned char r, g, b, a;

    if (!l || !tb || !bgra || width <= 0 || height <= 0) return -1;

    if (l->glyphs) glyphs = l->glyphs, n = l->glyph_count;
    else if (ns_tb_shape(tb, l->font, l->utf8, l->utf8_len,
                         &glyphs, &n) == 0) {
        l->glyphs = glyphs;
        l->glyph_count = n;
    } else return -2;

    dc = GetDC(NULL);
    memdc = CreateCompatibleDC(dc);
    ReleaseDC(NULL, dc);
    if (!memdc) return -3;

    ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dib = CreateDIBSection(memdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dib || !bits) goto fail;
    old = (HBITMAP)SelectObject(memdc, dib);
    memset(bits, 0xff, (size_t)stride * height);

    hf = CreateFontIndirectW(&l->font->logfont);
    oldfont = (HFONT)SelectObject(memdc, hf);
    SetTextColor(memdc, RGB(0, 0, 0));
    SetBkColor(memdc, RGB(255, 255, 255));
    SetBkMode(memdc, OPAQUE);
    SetTextAlign(memdc, TA_LEFT | TA_TOP | TA_NOUPDATECP);

    wchars = (WCHAR *)calloc(n + 1, sizeof(WCHAR));
    dx = (int *)calloc(n + 1, sizeof(int));
    if (!wchars || !dx) goto fail;
    for (i = 0; i < (int)n; i++) {
        wchars[i] = (WCHAR)glyphs[i].glyph_id;
        dx[i] = (int)(glyphs[i].advance + glyphs[i].x_offset + 0.5f);
    }
    ox = (int)(origin_x + 0.5f);
    oy = (int)(origin_y + 0.5f);
    ExtTextOutW(memdc, ox, oy, ETO_GLYPH_INDEX | ETO_CLIPPED, NULL,
                wchars, (UINT)n, dx);
    GdiFlush();

    a = (unsigned char)(color_abgr >> 24);
    r = (unsigned char)(color_abgr & 0xff);
    g = (unsigned char)((color_abgr >> 8) & 0xff);
    b = (unsigned char)((color_abgr >> 16) & 0xff);
    if (a == 0) a = 255;

    for (y = 0; y < height; y++) {
        unsigned char *src = (unsigned char *)bits + (size_t)y * width * 4;
        unsigned char *dst = bgra + (size_t)y * stride;
        for (x = 0; x < width; x++) {
            unsigned char lum = (unsigned char)
                ((src[x*4] * 77u + src[x*4+1] * 150u + src[x*4+2] * 29u) >> 8);
            unsigned char cov = (unsigned char)(255u - lum);
            if (!cov) continue;
            nonwhite++;
            {
                uint32_t aa = ((uint32_t)cov * a) / 255u;
                uint32_t o = x * 4;
                dst[o]   = (unsigned char)((r * aa + dst[o]   * (255 - aa)) / 255);
                dst[o+1] = (unsigned char)((g * aa + dst[o+1] * (255 - aa)) / 255);
                dst[o+2] = (unsigned char)((b * aa + dst[o+2] * (255 - aa)) / 255);
                dst[o+3] = 255;
            }
        }
    }
    if (out_dirty) {
        out_dirty->left = origin_x;
        out_dirty->top = origin_y;
        out_dirty->right = (float)width;
        out_dirty->bottom = (float)height;
    }

    SelectObject(memdc, oldfont);
    DeleteObject(hf);
    SelectObject(memdc, old);
    DeleteObject(dib);
    DeleteDC(memdc);
    free(wchars); free(dx);
    return (int)nonwhite;

fail:
    if (hf) { SelectObject(memdc, oldfont); DeleteObject(hf); }
    if (dib) { if (old) SelectObject(memdc, old); DeleteObject(dib); }
    if (memdc) DeleteDC(memdc);
    free(wchars); free(dx);
    return -4;
}

/* ------------------------------------------------------------------ */
/* web fonts                                                           */
/* ------------------------------------------------------------------ */

int
ns_tb_register_font(ns_tb_backend *tb, const uint8_t *data, size_t len,
                    const char *css_family)
{
    ns_tb_webfont *wf;
    DWORD n = 1;
    void *mem;
    HANDLE h;

    if (!tb || !data || !len || !css_family) return -1;
    /* DirectWrite rejects WOFF/WOFF2 containers; require raw sfnt. */
    if (len >= 4 && (data[0] == 'w' && data[1] == 'O' &&
                     (data[2] == 'F' || data[2] == 'f')))
        return -2;

    mem = malloc(len);
    if (!mem) return -3;
    memcpy(mem, data, len);
    h = AddFontMemResourceEx(mem, (DWORD)len, NULL, &n);
    if (!h) { free(mem); return -4; }

    wf = (ns_tb_webfont *)calloc(1, sizeof *wf);
    if (!wf) { RemoveFontMemResourceEx(h); free(mem); return -5; }
    wf->family = _strdup(css_family);
    wf->mem = mem;
    wf->len = len;
    wf->handle = h;
    wf->next = tb->webfonts;
    tb->webfonts = wf;
    tb->generation++;
    return 0;
}

void
ns_tb_unregister_fonts(ns_tb_backend *tb)
{
    ns_tb_webfont *wf;
    if (!tb) return;
    wf = tb->webfonts;
    while (wf) {
        ns_tb_webfont *next = wf->next;
        if (wf->handle) RemoveFontMemResourceEx(wf->handle);
        free(wf->family);
        free(wf->mem);
        free(wf);
        wf = next;
    }
    tb->webfonts = NULL;
    tb->generation++;
}
