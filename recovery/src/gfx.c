// SPDX-License-Identifier: GPL-2.0-or-later
#include "gfx.h"
#include "backend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#define MAX_CLIP_STACK 16
#define GLYPH_CACHE_SIZE 1024

typedef struct {
    int x0, y0, x1, y1;
} ClipRect;

typedef struct {
    bool used;
    uint32_t cp;
    uint16_t px_size;
    uint8_t font_id;
    int w, h;
    int xoff, yoff;
    float advance;
    uint32_t last_use;
    uint8_t *alpha;
} GlyphEntry;

typedef struct {
    bool loaded;
    uint8_t *ttf_data;
    stbtt_fontinfo info;
    float ascent_norm;
    float descent_norm;
    float line_gap_norm;
} FontSlot;

static struct {
    GfxSurface main_surf;
    GfxSurface *target;
    float scale;
    ClipRect clip_stack[MAX_CLIP_STACK];
    int clip_sp;

    FontSlot fonts[FONT_COUNT];
    GlyphEntry glyphs[GLYPH_CACHE_SIZE];
    uint32_t use_clock;
} g_gfx;

static inline uint32_t alpha_blend_px(uint32_t dst, uint32_t src_rgb, uint8_t sa) {
    if (sa == 0) return dst;
    if (sa == 255) return 0xFF000000u | (src_rgb & 0x00FFFFFFu);
    uint32_t inv = 255u - sa;
    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t r = (sr * sa + dr * inv + 127u) / 255u;
    uint32_t g = (sg * sa + dg * inv + 127u) / 255u;
    uint32_t b = (sb * sa + db * inv + 127u) / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

uint32_t gfx_blend_rgb(uint32_t bg, uint32_t fg, float alpha) {
    if (alpha <= 0.0f) return 0xFF000000u | (bg & 0xFFFFFFu);
    if (alpha >= 1.0f) return 0xFF000000u | (fg & 0xFFFFFFu);
    return alpha_blend_px(0xFF000000u | (bg & 0xFFFFFFu), fg, (uint8_t)(alpha * 255.0f));
}

uint32_t gfx_with_alpha(uint32_t rgb, float alpha) {
    if (alpha <= 0.0f) return rgb & 0x00FFFFFFu;
    if (alpha >= 1.0f) return 0xFF000000u | (rgb & 0x00FFFFFFu);
    return ((uint32_t)(alpha * 255.0f) << 24) | (rgb & 0x00FFFFFFu);
}

static uint8_t *load_file_bytes(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 32 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    if (out_len) *out_len = (size_t)sz;
    return buf;
}

static bool load_font_candidates(FontId id, const char **paths, int n_paths) {
    for (int i = 0; i < n_paths; i++) {
        size_t len = 0;
        uint8_t *data = load_file_bytes(paths[i], &len);
        if (!data) continue;
        stbtt_fontinfo info;
        if (!stbtt_InitFont(&info, data, stbtt_GetFontOffsetForIndex(data, 0))) {
            free(data);
            continue;
        }
        int asc, desc, gap;
        stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
        float scale1 = stbtt_ScaleForPixelHeight(&info, 1.0f);
        g_gfx.fonts[id].loaded = true;
        g_gfx.fonts[id].ttf_data = data;
        g_gfx.fonts[id].info = info;
        g_gfx.fonts[id].ascent_norm = asc * scale1;
        g_gfx.fonts[id].descent_norm = desc * scale1;
        g_gfx.fonts[id].line_gap_norm = gap * scale1;
        return true;
    }
    return false;
}

bool gfx_init(int fb_w, int fb_h) {
    memset(&g_gfx, 0, sizeof(g_gfx));
    g_gfx.main_surf.w = fb_w;
    g_gfx.main_surf.h = fb_h;
    g_gfx.main_surf.pixels = calloc((size_t)fb_w * (size_t)fb_h, sizeof(uint32_t));
    if (!g_gfx.main_surf.pixels) return false;
    g_gfx.target = &g_gfx.main_surf;
    g_gfx.scale = (float)fb_w / 360.0f;
    g_gfx.clip_sp = 1;
    g_gfx.clip_stack[0] = (ClipRect){ 0, 0, fb_w, fb_h };

    const char *light_paths[] = {
        "/res/ztrecovery/fonts/selawkl.ttf",
        "os/fonts/selawik/selawkl.ttf",
        "../os/fonts/selawik/selawkl.ttf",
        "/usr/local/share/ztos/twrp-theme/fonts/selawkl.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-ExtraLight.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    const char *reg_paths[] = {
        "/res/ztrecovery/fonts/selawk.ttf",
        "os/fonts/selawik/selawk.ttf",
        "../os/fonts/selawik/selawk.ttf",
        "/usr/local/share/ztos/twrp-theme/fonts/selawk.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    const char *semi_paths[] = {
        "/res/ztrecovery/fonts/selawksb.ttf",
        "os/fonts/selawik/selawksb.ttf",
        "../os/fonts/selawik/selawksb.ttf",
        "/usr/local/share/ztos/twrp-theme/fonts/selawksb.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    };
    const char *mono_paths[] = {
        "/res/ztrecovery/fonts/DejaVuSansMono.ttf",
        "/twres/fonts/DroidSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/res/ztrecovery/fonts/selawk.ttf",
        "os/fonts/selawik/selawk.ttf",
        "../os/fonts/selawik/selawk.ttf",
    };

    load_font_candidates(FONT_LIGHT, light_paths, (int)(sizeof(light_paths) / sizeof(light_paths[0])));
    load_font_candidates(FONT_REGULAR, reg_paths, (int)(sizeof(reg_paths) / sizeof(reg_paths[0])));
    load_font_candidates(FONT_SEMIBOLD, semi_paths, (int)(sizeof(semi_paths) / sizeof(semi_paths[0])));
    load_font_candidates(FONT_MONO, mono_paths, (int)(sizeof(mono_paths) / sizeof(mono_paths[0])));

    return true;
}

void gfx_shutdown(void) {
    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        free(g_gfx.glyphs[i].alpha);
        g_gfx.glyphs[i].alpha = NULL;
    }
    for (int i = 0; i < FONT_COUNT; i++) {
        free(g_gfx.fonts[i].ttf_data);
        g_gfx.fonts[i].ttf_data = NULL;
        g_gfx.fonts[i].loaded = false;
    }
    free(g_gfx.main_surf.pixels);
    g_gfx.main_surf.pixels = NULL;
}

float gfx_scale(void) { return g_gfx.scale; }
float gfx_width_pt(void) { return (float)g_gfx.main_surf.w / g_gfx.scale; }
float gfx_height_pt(void) { return (float)g_gfx.main_surf.h / g_gfx.scale; }
int gfx_px(float pt) { return (int)lroundf(pt * g_gfx.scale); }

GfxSurface *gfx_main_surface(void) { return &g_gfx.main_surf; }

GfxSurface *gfx_surface_create(int w, int h) {
    if (w <= 0 || h <= 0) return NULL;
    GfxSurface *s = calloc(1, sizeof(GfxSurface));
    if (!s) return NULL;
    s->w = w;
    s->h = h;
    s->pixels = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!s->pixels) { free(s); return NULL; }
    return s;
}

void gfx_surface_destroy(GfxSurface *s) {
    if (!s) return;
    if (g_gfx.target == s) g_gfx.target = &g_gfx.main_surf;
    free(s->pixels);
    free(s);
}

void gfx_set_target(GfxSurface *s) {
    g_gfx.target = s ? s : &g_gfx.main_surf;
    g_gfx.clip_sp = 1;
    g_gfx.clip_stack[0] = (ClipRect){ 0, 0, g_gfx.target->w, g_gfx.target->h };
}

static inline ClipRect cur_clip(void) {
    return g_gfx.clip_stack[g_gfx.clip_sp - 1];
}

void gfx_push_clip_px(int x, int y, int w, int h) {
    if (g_gfx.clip_sp >= MAX_CLIP_STACK) return;
    ClipRect cur = cur_clip();
    ClipRect next = {
        .x0 = x > cur.x0 ? x : cur.x0,
        .y0 = y > cur.y0 ? y : cur.y0,
        .x1 = (x + w) < cur.x1 ? (x + w) : cur.x1,
        .y1 = (y + h) < cur.y1 ? (y + h) : cur.y1,
    };
    if (next.x1 < next.x0) next.x1 = next.x0;
    if (next.y1 < next.y0) next.y1 = next.y0;
    g_gfx.clip_stack[g_gfx.clip_sp++] = next;
}

void gfx_push_clip(float x, float y, float w, float h) {
    gfx_push_clip_px(gfx_px(x), gfx_px(y), gfx_px(w), gfx_px(h));
}

void gfx_pop_clip(void) {
    if (g_gfx.clip_sp > 1) g_gfx.clip_sp--;
}

void gfx_clear(uint32_t argb) {
    GfxSurface *t = g_gfx.target;
    uint32_t c = 0xFF000000u | (argb & 0xFFFFFFu);
    size_t n = (size_t)t->w * (size_t)t->h;
    for (size_t i = 0; i < n; i++) t->pixels[i] = c;
}

void gfx_fill_rect_px(int x, int y, int w, int h, uint32_t argb) {
    uint8_t a = (uint8_t)(argb >> 24);
    if (a == 0 || w <= 0 || h <= 0) return;
    ClipRect c = cur_clip();
    int x0 = x < c.x0 ? c.x0 : x;
    int y0 = y < c.y0 ? c.y0 : y;
    int x1 = (x + w) > c.x1 ? c.x1 : (x + w);
    int y1 = (y + h) > c.y1 ? c.y1 : (y + h);
    if (x0 >= x1 || y0 >= y1) return;

    GfxSurface *t = g_gfx.target;
    if (a == 255) {
        uint32_t solid = 0xFF000000u | (argb & 0xFFFFFFu);
        for (int py = y0; py < y1; py++) {
            uint32_t *row = t->pixels + (size_t)py * (size_t)t->w;
            for (int px = x0; px < x1; px++) row[px] = solid;
        }
    } else {
        for (int py = y0; py < y1; py++) {
            uint32_t *row = t->pixels + (size_t)py * (size_t)t->w;
            for (int px = x0; px < x1; px++) row[px] = alpha_blend_px(row[px], argb, a);
        }
    }
}

void gfx_fill_rect(float x, float y, float w, float h, uint32_t argb) {
    gfx_fill_rect_px(gfx_px(x), gfx_px(y), gfx_px(w), gfx_px(h), argb);
}

void gfx_fill_rect_alpha(float x, float y, float w, float h, uint32_t rgb, float alpha) {
    if (alpha <= 0.0f) return;
    gfx_fill_rect(x, y, w, h, gfx_with_alpha(rgb, alpha));
}

void gfx_stroke_rect(float x, float y, float w, float h, float thickness, uint32_t argb) {
    int t = gfx_px(thickness);
    if (t < 1) t = 1;
    int px = gfx_px(x), py = gfx_px(y), pw = gfx_px(w), ph = gfx_px(h);
    gfx_fill_rect_px(px, py, pw, t, argb);
    gfx_fill_rect_px(px, py + ph - t, pw, t, argb);
    gfx_fill_rect_px(px, py + t, t, ph - 2 * t, argb);
    gfx_fill_rect_px(px + pw - t, py + t, t, ph - 2 * t, argb);
}

void gfx_hline(float x, float y, float w, float thickness, uint32_t argb) {
    int t = gfx_px(thickness);
    if (t < 1) t = 1;
    gfx_fill_rect_px(gfx_px(x), gfx_px(y), gfx_px(w), t, argb);
}

void gfx_vline(float x, float y, float h, float thickness, uint32_t argb) {
    int t = gfx_px(thickness);
    if (t < 1) t = 1;
    gfx_fill_rect_px(gfx_px(x), gfx_px(y), t, gfx_px(h), argb);
}

void gfx_fill_circle(float cx, float cy, float r, uint32_t argb) {
    uint8_t base_a = (uint8_t)(argb >> 24);
    if (base_a == 0 || r <= 0.0f) return;
    float cx_px = cx * g_gfx.scale;
    float cy_px = cy * g_gfx.scale;
    float r_px = r * g_gfx.scale;
    ClipRect c = cur_clip();
    int x0 = (int)floorf(cx_px - r_px - 1.0f);
    int y0 = (int)floorf(cy_px - r_px - 1.0f);
    int x1 = (int)ceilf(cx_px + r_px + 1.0f);
    int y1 = (int)ceilf(cy_px + r_px + 1.0f);
    if (x0 < c.x0) x0 = c.x0;
    if (y0 < c.y0) y0 = c.y0;
    if (x1 > c.x1) x1 = c.x1;
    if (y1 > c.y1) y1 = c.y1;

    GfxSurface *t = g_gfx.target;
    for (int py = y0; py < y1; py++) {
        float dy = ((float)py + 0.5f) - cy_px;
        uint32_t *row = t->pixels + (size_t)py * (size_t)t->w;
        for (int px = x0; px < x1; px++) {
            float dx = ((float)px + 0.5f) - cx_px;
            float dist = sqrtf(dx * dx + dy * dy);
            float cov = r_px + 0.5f - dist;
            if (cov <= 0.0f) continue;
            if (cov > 1.0f) cov = 1.0f;
            uint8_t a = (uint8_t)((float)base_a * cov);
            row[px] = alpha_blend_px(row[px], argb, a);
        }
    }
}

void gfx_blit_band(const GfxSurface *src, int y0_px, int y1_px,
                   float dx_px, float scale_x, float pivot_x_px, float alpha) {
    if (!src || alpha <= 0.01f || scale_x <= 0.05f) return;
    ClipRect c = cur_clip();
    int sy0 = y0_px < 0 ? 0 : y0_px;
    int sy1 = y1_px > src->h ? src->h : y1_px;
    if (sy0 < c.y0) sy0 = c.y0;
    if (sy1 > c.y1) sy1 = c.y1;
    if (sy0 >= sy1) return;

    GfxSurface *t = g_gfx.target;
    int max_w = src->w < t->w ? src->w : t->w;
    uint8_t ua = (uint8_t)(alpha >= 1.0f ? 255 : (int)(alpha * 255.0f));
    float inv_sx = 1.0f / scale_x;

    int dst_x0 = c.x0;
    int dst_x1 = c.x1 < max_w ? c.x1 : max_w;

    for (int py = sy0; py < sy1; py++) {
        const uint32_t *srow = src->pixels + (size_t)py * (size_t)src->w;
        uint32_t *drow = t->pixels + (size_t)py * (size_t)t->w;
        if (fabsf(scale_x - 1.0f) < 0.002f) {
            int shift = (int)lroundf(dx_px);
            for (int x = dst_x0; x < dst_x1; x++) {
                int sx = x - shift;
                if (sx < 0 || sx >= src->w) continue;
                uint32_t sp = srow[sx];
                if ((sp & 0xFFFFFFu) == 0 && ua == 255) continue; /* OLED black fast skip */
                drow[x] = (ua == 255) ? sp : alpha_blend_px(drow[x], sp, ua);
            }
        } else {
            for (int x = dst_x0; x < dst_x1; x++) {
                int sx = (int)((((float)x - dx_px - pivot_x_px) * inv_sx) + pivot_x_px);
                if (sx < 0 || sx >= src->w) continue;
                uint32_t sp = srow[sx];
                drow[x] = (ua == 255) ? sp : alpha_blend_px(drow[x], sp, ua);
            }
        }
    }
}

static FontId resolve_font(FontId id) {
    if (id < FONT_COUNT && g_gfx.fonts[id].loaded) return id;
    if (g_gfx.fonts[FONT_REGULAR].loaded) return FONT_REGULAR;
    for (int i = 0; i < FONT_COUNT; i++) {
        if (g_gfx.fonts[i].loaded) return (FontId)i;
    }
    return id;
}

static const GlyphEntry *get_glyph(FontId font, int px_size, uint32_t cp) {
    FontId rf = resolve_font(font);
    if (!g_gfx.fonts[rf].loaded) return NULL;
    if (px_size < 6) px_size = 6;
    if (px_size > 240) px_size = 240;

    g_gfx.use_clock++;
    int empty_slot = -1;
    int lru_slot = 0;
    uint32_t oldest = UINT32_MAX;

    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        GlyphEntry *e = &g_gfx.glyphs[i];
        if (!e->used) {
            if (empty_slot < 0) empty_slot = i;
            continue;
        }
        if (e->font_id == (uint8_t)rf && e->px_size == (uint16_t)px_size && e->cp == cp) {
            e->last_use = g_gfx.use_clock;
            return e;
        }
        if (e->last_use < oldest) {
            oldest = e->last_use;
            lru_slot = i;
        }
    }

    int slot = empty_slot >= 0 ? empty_slot : lru_slot;
    GlyphEntry *e = &g_gfx.glyphs[slot];
    free(e->alpha);
    memset(e, 0, sizeof(*e));

    FontSlot *fs = &g_gfx.fonts[rf];
    float sc = stbtt_ScaleForPixelHeight(&fs->info, (float)px_size);
    int glyph_idx = stbtt_FindGlyphIndex(&fs->info, (int)cp);
    if (glyph_idx == 0 && cp != '?') {
        glyph_idx = stbtt_FindGlyphIndex(&fs->info, '?');
    }

    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&fs->info, glyph_idx, &adv, &lsb);

    int w = 0, h = 0, xoff = 0, yoff = 0;
    uint8_t *bmp = stbtt_GetGlyphBitmap(&fs->info, 0.0f, sc, glyph_idx, &w, &h, &xoff, &yoff);

    e->used = true;
    e->cp = cp;
    e->px_size = (uint16_t)px_size;
    e->font_id = (uint8_t)rf;
    e->w = w;
    e->h = h;
    e->xoff = xoff;
    e->yoff = yoff;
    e->advance = (float)adv * sc;
    e->last_use = g_gfx.use_clock;
    e->alpha = bmp;
    return e;
}

static uint32_t utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    if (!s || !*s) return 0;
    uint32_t c = s[0];
    if (c < 0x80) {
        *p += 1;
        return c;
    } else if ((c & 0xE0) == 0xC0 && s[1]) {
        *p += 2;
        return ((c & 0x1F) << 6) | (s[1] & 0x3F);
    } else if ((c & 0xF0) == 0xE0 && s[1] && s[2]) {
        *p += 3;
        return ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    } else if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        *p += 4;
        return ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    }
    *p += 1;
    return '?';
}

float gfx_line_height(FontId font, float pt_size) {
    FontId rf = resolve_font(font);
    if (!g_gfx.fonts[rf].loaded) return pt_size * 1.25f;
    FontSlot *fs = &g_gfx.fonts[rf];
    return pt_size * (fs->ascent_norm - fs->descent_norm + fs->line_gap_norm);
}

float gfx_text_width(FontId font, float pt_size, const char *text) {
    if (!text || !*text) return 0.0f;
    int px_size = gfx_px(pt_size);
    float w_px = 0.0f;
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (!cp) break;
        const GlyphEntry *g = get_glyph(font, px_size, cp);
        if (g) w_px += g->advance;
        else w_px += (float)px_size * 0.5f;
    }
    return w_px / g_gfx.scale;
}

void gfx_draw_text(FontId font, float pt_size, float x, float y, uint32_t argb, const char *text) {
    if (!text || !*text) return;
    uint8_t base_a = (uint8_t)(argb >> 24);
    if (base_a == 0) return;

    int px_size = gfx_px(pt_size);
    FontId rf = resolve_font(font);
    float ascent_px = g_gfx.fonts[rf].loaded
        ? g_gfx.fonts[rf].ascent_norm * (float)px_size
        : (float)px_size * 0.8f;

    float pen_x = x * g_gfx.scale;
    int baseline_y = (int)lroundf(y * g_gfx.scale + ascent_px);
    ClipRect c = cur_clip();
    GfxSurface *t = g_gfx.target;

    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (!cp) break;
        const GlyphEntry *g = get_glyph(font, px_size, cp);
        if (!g) { pen_x += (float)px_size * 0.5f; continue; }

        if (g->alpha && g->w > 0 && g->h > 0) {
            int gx = (int)lroundf(pen_x) + g->xoff;
            int gy = baseline_y + g->yoff;
            int x0 = gx < c.x0 ? c.x0 : gx;
            int y0 = gy < c.y0 ? c.y0 : gy;
            int x1 = (gx + g->w) > c.x1 ? c.x1 : (gx + g->w);
            int y1 = (gy + g->h) > c.y1 ? c.y1 : (gy + g->h);
            for (int py = y0; py < y1; py++) {
                const uint8_t *arow = g->alpha + (size_t)(py - gy) * (size_t)g->w;
                uint32_t *drow = t->pixels + (size_t)py * (size_t)t->w;
                for (int px = x0; px < x1; px++) {
                    uint8_t ga = arow[px - gx];
                    if (ga == 0) continue;
                    uint8_t sa = base_a == 255 ? ga : (uint8_t)(((uint32_t)ga * base_a + 127u) / 255u);
                    drow[px] = alpha_blend_px(drow[px], argb, sa);
                }
            }
        }
        pen_x += g->advance;
    }
}

void gfx_draw_text_ellip(FontId font, float pt_size, float x, float y, float max_w, uint32_t argb, const char *text) {
    if (!text || !*text) return;
    if (max_w <= 0.0f) return;
    if (gfx_text_width(font, pt_size, text) <= max_w) {
        gfx_draw_text(font, pt_size, x, y, argb, text);
        return;
    }
    char buf[512];
    size_t len = strlen(text);
    if (len >= sizeof(buf) - 4) len = sizeof(buf) - 5;
    memcpy(buf, text, len);
    buf[len] = '\0';
    while (len > 0) {
        /* step back one UTF-8 codepoint */
        len--;
        while (len > 0 && (((uint8_t)buf[len] & 0xC0) == 0x80)) len--;
        strcpy(buf + len, "...");
        if (gfx_text_width(font, pt_size, buf) <= max_w) break;
    }
    gfx_draw_text(font, pt_size, x, y, argb, buf);
}

void gfx_draw_text_right(FontId font, float pt_size, float right_x, float y, uint32_t argb, const char *text) {
    float w = gfx_text_width(font, pt_size, text);
    gfx_draw_text(font, pt_size, right_x - w, y, argb, text);
}

/* ---- Procedural Metro Icons (drawn on a 24x24 virtual grid) ---- */

static void draw_line_px(float x0, float y0, float x1, float y1, float thick, uint32_t argb) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float dist = sqrtf(dx * dx + dy * dy);
    int steps = (int)ceilf(dist * g_gfx.scale * 1.5f);
    if (steps < 1) steps = 1;
    float r = thick * 0.5f;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        gfx_fill_circle(x0 + dx * t, y0 + dy * t, r, argb);
    }
}

static void fill_triangle_aa(float ax, float ay, float bx, float by, float cx, float cy, uint32_t argb) {
    uint8_t base_a = (uint8_t)(argb >> 24);
    if (base_a == 0) return;

    float x0 = ax * g_gfx.scale, y0 = ay * g_gfx.scale;
    float x1 = bx * g_gfx.scale, y1 = by * g_gfx.scale;
    float x2 = cx * g_gfx.scale, y2 = cy * g_gfx.scale;

    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (fabsf(area) < 0.001f) return;
    if (area < 0.0f) {
        float tx = x1, ty = y1;
        x1 = x2; y1 = y2;
        x2 = tx; y2 = ty;
    }

    float minx = fminf(x0, fminf(x1, x2)), maxx = fmaxf(x0, fmaxf(x1, x2));
    float miny = fminf(y0, fminf(y1, y2)), maxy = fmaxf(y0, fmaxf(y1, y2));

    ClipRect c = cur_clip();
    int ix0 = (int)floorf(minx);
    int iy0 = (int)floorf(miny);
    int ix1 = (int)ceilf(maxx);
    int iy1 = (int)ceilf(maxy);
    if (ix0 < c.x0) ix0 = c.x0;
    if (iy0 < c.y0) iy0 = c.y0;
    if (ix1 > c.x1) ix1 = c.x1;
    if (iy1 > c.y1) iy1 = c.y1;

    GfxSurface *t = g_gfx.target;
    for (int py = iy0; py < iy1; py++) {
        uint32_t *row = t->pixels + (size_t)py * (size_t)t->w;
        for (int px = ix0; px < ix1; px++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++) {
                float ssy = (float)py + ((float)sy + 0.5f) * 0.25f;
                for (int sx = 0; sx < 4; sx++) {
                    float ssx = (float)px + ((float)sx + 0.5f) * 0.25f;
                    float e0 = (x1 - x0) * (ssy - y0) - (y1 - y0) * (ssx - x0);
                    float e1 = (x2 - x1) * (ssy - y1) - (y2 - y1) * (ssx - x1);
                    float e2 = (x0 - x2) * (ssy - y2) - (y0 - y2) * (ssx - x2);
                    if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) hits++;
                }
            }
            if (hits > 0) {
                uint8_t sa = (uint8_t)(((uint32_t)base_a * (uint32_t)hits + 8u) / 16u);
                row[px] = alpha_blend_px(row[px], argb, sa);
            }
        }
    }
}

void gfx_draw_icon(IconId id, float x, float y, float size, uint32_t argb) {
    if (id == ICON_NONE) return;
    float u = size / 24.0f;
    float st = 1.8f * u;
    if (st < 1.1f) st = 1.1f;

    switch (id) {
    case ICON_INSTALL:
    case ICON_ZIP:
        /* Down arrow into tray */
        draw_line_px(x + 12 * u, y + 3 * u, x + 12 * u, y + 15 * u, st, argb);
        draw_line_px(x + 7 * u, y + 10.5f * u, x + 12 * u, y + 15.5f * u, st, argb);
        draw_line_px(x + 17 * u, y + 10.5f * u, x + 12 * u, y + 15.5f * u, st, argb);
        gfx_fill_rect(x + 4 * u, y + 18 * u, 16 * u, st, argb);
        gfx_fill_rect(x + 4 * u, y + 14 * u, st, 4 * u, argb);
        gfx_fill_rect(x + 20 * u - st, y + 14 * u, st, 4 * u, argb);
        break;
    case ICON_SIDELOAD:
        draw_line_px(x + 4 * u, y + 12 * u, x + 19 * u, y + 12 * u, st, argb);
        draw_line_px(x + 14 * u, y + 7 * u, x + 19 * u, y + 12 * u, st, argb);
        draw_line_px(x + 14 * u, y + 17 * u, x + 19 * u, y + 12 * u, st, argb);
        gfx_fill_rect(x + 4 * u, y + 5 * u, st, 14 * u, argb);
        break;
    case ICON_OS:
    case ICON_SLOT:
        /* Classic 4-pane Metro grid */
        gfx_fill_rect(x + 3 * u, y + 3 * u, 8 * u, 8 * u, argb);
        gfx_fill_rect(x + 13 * u, y + 3 * u, 8 * u, 8 * u, argb);
        gfx_fill_rect(x + 3 * u, y + 13 * u, 8 * u, 8 * u, argb);
        gfx_fill_rect(x + 13 * u, y + 13 * u, 8 * u, 8 * u, argb);
        break;
    case ICON_MANAGE:
    case ICON_IMG:
        /* Stacked drive / partition bars */
        gfx_stroke_rect(x + 3 * u, y + 4 * u, 18 * u, 6.5f * u, st * 0.85f, argb);
        gfx_stroke_rect(x + 3 * u, y + 13.5f * u, 18 * u, 6.5f * u, st * 0.85f, argb);
        gfx_fill_rect(x + 16 * u, y + 6.5f * u, 2.5f * u, 1.8f * u, argb);
        gfx_fill_rect(x + 16 * u, y + 16 * u, 2.5f * u, 1.8f * u, argb);
        break;
    case ICON_FOLDER:
        gfx_fill_rect(x + 3 * u, y + 5 * u, 8 * u, 2.5f * u, argb);
        gfx_stroke_rect(x + 3 * u, y + 7 * u, 18 * u, 12 * u, st * 0.85f, argb);
        break;
    case ICON_SDCARD:
        gfx_stroke_rect(x + 5 * u, y + 3 * u, 14 * u, 18 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 8 * u, y + 6 * u, 2 * u, 4 * u, argb);
        gfx_fill_rect(x + 11.5f * u, y + 6 * u, 2 * u, 4 * u, argb);
        gfx_fill_rect(x + 15 * u, y + 6 * u, 2 * u, 4 * u, argb);
        break;
    case ICON_WIPE:
        gfx_fill_rect(x + 5 * u, y + 6 * u, 14 * u, st, argb);
        gfx_fill_rect(x + 9 * u, y + 3.5f * u, 6 * u, st, argb);
        gfx_stroke_rect(x + 6.5f * u, y + 7 * u, 11 * u, 13 * u, st * 0.85f, argb);
        draw_line_px(x + 10 * u, y + 10 * u, x + 10 * u, y + 17 * u, st * 0.8f, argb);
        draw_line_px(x + 14 * u, y + 10 * u, x + 14 * u, y + 17 * u, st * 0.8f, argb);
        break;
    case ICON_BACKUP:
        gfx_stroke_rect(x + 4 * u, y + 4 * u, 16 * u, 16 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 7 * u, y + 4 * u, 10 * u, 6 * u, argb);
        gfx_fill_rect(x + 8 * u, y + 14 * u, 8 * u, 6 * u, argb);
        break;
    case ICON_RESTORE:
        draw_line_px(x + 12 * u, y + 16 * u, x + 12 * u, y + 4 * u, st, argb);
        draw_line_px(x + 7 * u, y + 9 * u, x + 12 * u, y + 4 * u, st, argb);
        draw_line_px(x + 17 * u, y + 9 * u, x + 12 * u, y + 4 * u, st, argb);
        gfx_fill_rect(x + 4 * u, y + 18 * u, 16 * u, st, argb);
        break;
    case ICON_TERMINAL:
        gfx_stroke_rect(x + 3 * u, y + 4 * u, 18 * u, 16 * u, st * 0.85f, argb);
        draw_line_px(x + 7 * u, y + 9 * u, x + 11 * u, y + 12 * u, st * 0.85f, argb);
        draw_line_px(x + 7 * u, y + 15 * u, x + 11 * u, y + 12 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 13 * u, y + 14.5f * u, 5 * u, st * 0.85f, argb);
        break;
    case ICON_LOG:
        gfx_stroke_rect(x + 5 * u, y + 3 * u, 14 * u, 18 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 8 * u, y + 7.5f * u, 8 * u, st * 0.8f, argb);
        gfx_fill_rect(x + 8 * u, y + 11.5f * u, 8 * u, st * 0.8f, argb);
        gfx_fill_rect(x + 8 * u, y + 15.5f * u, 5 * u, st * 0.8f, argb);
        break;
    case ICON_USB:
        draw_line_px(x + 12 * u, y + 3 * u, x + 12 * u, y + 20 * u, st * 0.85f, argb);
        draw_line_px(x + 12 * u, y + 3 * u, x + 9 * u, y + 6 * u, st * 0.85f, argb);
        draw_line_px(x + 12 * u, y + 3 * u, x + 15 * u, y + 6 * u, st * 0.85f, argb);
        draw_line_px(x + 12 * u, y + 14 * u, x + 7 * u, y + 10 * u, st * 0.85f, argb);
        draw_line_px(x + 12 * u, y + 16 * u, x + 17 * u, y + 12 * u, st * 0.85f, argb);
        gfx_fill_circle(x + 12 * u, y + 20 * u, 2.2f * u, argb);
        break;
    case ICON_REBOOT:
    case ICON_RESCUE:
        /* Circular power / restart glyph */
        draw_line_px(x + 12 * u, y + 3 * u, x + 12 * u, y + 12 * u, st, argb);
        for (int s = 0; s < 18; s++) {
            float a0 = -0.95f + (float)s * (4.38f / 18.0f);
            float a1 = -0.95f + (float)(s + 1) * (4.38f / 18.0f);
            draw_line_px(x + 12 * u + cosf(a0) * 7.5f * u, y + 13 * u + sinf(a0) * 7.5f * u,
                         x + 12 * u + cosf(a1) * 7.5f * u, y + 13 * u + sinf(a1) * 7.5f * u,
                         st * 0.85f, argb);
        }
        break;
    case ICON_TWRP:
        gfx_stroke_rect(x + 3 * u, y + 3 * u, 18 * u, 18 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 7 * u, y + 7 * u, 10 * u, st, argb);
        gfx_fill_rect(x + 11 * u, y + 7 * u, st, 10 * u, argb);
        break;
    case ICON_LOCK:
        gfx_stroke_rect(x + 6 * u, y + 10 * u, 12 * u, 10 * u, st * 0.85f, argb);
        draw_line_px(x + 8.5f * u, y + 10 * u, x + 8.5f * u, y + 6 * u, st * 0.85f, argb);
        draw_line_px(x + 15.5f * u, y + 10 * u, x + 15.5f * u, y + 6 * u, st * 0.85f, argb);
        draw_line_px(x + 8.5f * u, y + 6 * u, x + 15.5f * u, y + 6 * u, st * 0.85f, argb);
        break;
    case ICON_CHECK:
        draw_line_px(x + 5 * u, y + 12.5f * u, x + 10 * u, y + 17.5f * u, st, argb);
        draw_line_px(x + 10 * u, y + 17.5f * u, x + 19 * u, y + 7 * u, st, argb);
        break;
    case ICON_WARN:
        draw_line_px(x + 12 * u, y + 4 * u, x + 3 * u, y + 20 * u, st * 0.85f, argb);
        draw_line_px(x + 12 * u, y + 4 * u, x + 21 * u, y + 20 * u, st * 0.85f, argb);
        draw_line_px(x + 3 * u, y + 20 * u, x + 21 * u, y + 20 * u, st * 0.85f, argb);
        gfx_fill_rect(x + 11.2f * u, y + 9.5f * u, st * 0.9f, 5.5f * u, argb);
        gfx_fill_circle(x + 12 * u, y + 17.2f * u, 1.1f * u, argb);
        break;
    case ICON_CHEVRON_R:
        draw_line_px(x + 9 * u, y + 6 * u, x + 15 * u, y + 12 * u, st * 0.9f, argb);
        draw_line_px(x + 9 * u, y + 18 * u, x + 15 * u, y + 12 * u, st * 0.9f, argb);
        break;
    case ICON_BACK:
        draw_line_px(x + 19 * u, y + 12 * u, x + 5 * u, y + 12 * u, st, argb);
        draw_line_px(x + 11 * u, y + 6 * u, x + 5 * u, y + 12 * u, st, argb);
        draw_line_px(x + 11 * u, y + 18 * u, x + 5 * u, y + 12 * u, st, argb);
        break;
    case ICON_ZTOS_LOGO: {
        /* Exact ztOS two-triangle Start logo from ztmetro/ztmetro.c (73.65 x 68.49) */
        float sc = size / 73.65f;
        float ox = x;
        float oy = y + (size - 68.49f * sc) * 0.5f;
        fill_triangle_aa(ox + 46.47f * sc, oy + 10.87f * sc,
                         ox + 0.0f * sc,   oy + 18.23f * sc,
                         ox + 0.0f * sc,   oy + 65.35f * sc, argb);
        fill_triangle_aa(ox + 73.65f * sc, oy + 68.49f * sc,
                         ox + 23.23f * sc, oy + 61.63f * sc,
                         ox + 73.64f * sc, oy + 0.0f * sc, argb);
        break;
    }
    default:
        break;
    }
}

/* ---- Pure-C minimal PNG writer (stored zlib deflate blocks) ---- */

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c ^= buf[i];
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return c ^ 0xFFFFFFFFu;
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool write_png_chunk(FILE *f, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    write_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, f) != 8) return false;
    uint32_t crc = crc32_update(0, (const uint8_t *)type, 4);
    if (len > 0 && data) {
        if (fwrite(data, 1, len, f) != len) return false;
        crc = crc32_update(crc, data, len);
    }
    uint8_t cbuf[4];
    write_be32(cbuf, crc);
    return fwrite(cbuf, 1, 4, f) == 4;
}

bool backend_save_png(const char *path, const uint32_t *argb32, int w, int h) {
    if (!path || !argb32 || w <= 0 || h <= 0) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;

    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (fwrite(sig, 1, 8, f) != 8) { fclose(f); return false; }

    uint8_t ihdr[13];
    write_be32(ihdr + 0, (uint32_t)w);
    write_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 2;  /* color type RGB */
    ihdr[10] = 0; /* compression */
    ihdr[11] = 0; /* filter */
    ihdr[12] = 0; /* interlace */
    if (!write_png_chunk(f, "IHDR", ihdr, 13)) { fclose(f); return false; }

    size_t row_bytes = 1 + (size_t)w * 3;
    size_t raw_len = row_bytes * (size_t)h;
    uint8_t *raw = malloc(raw_len);
    if (!raw) { fclose(f); return false; }

    uint32_t s1 = 1, s2 = 0;
    for (int y = 0; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row_bytes;
        dst[0] = 0; /* filter none */
        const uint32_t *src = argb32 + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            uint32_t p = src[x];
            dst[1 + x * 3 + 0] = (uint8_t)(p >> 16);
            dst[1 + x * 3 + 1] = (uint8_t)(p >> 8);
            dst[1 + x * 3 + 2] = (uint8_t)p;
        }
        for (size_t i = 0; i < row_bytes; i++) {
            s1 = (s1 + dst[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }
    uint32_t adler = (s2 << 16) | s1;

    size_t n_blocks = (raw_len + 65534) / 65535;
    size_t zlib_len = 2 + n_blocks * 5 + raw_len + 4;
    uint8_t *zbuf = malloc(zlib_len);
    if (!zbuf) { free(raw); fclose(f); return false; }

    size_t zpos = 0;
    zbuf[zpos++] = 0x78;
    zbuf[zpos++] = 0x01;
    size_t off = 0;
    while (off < raw_len) {
        size_t chunk = raw_len - off;
        if (chunk > 65535) chunk = 65535;
        bool last = (off + chunk == raw_len);
        zbuf[zpos++] = last ? 0x01 : 0x00;
        uint16_t clen = (uint16_t)chunk;
        uint16_t nlen = (uint16_t)~clen;
        zbuf[zpos++] = (uint8_t)(clen & 0xFF);
        zbuf[zpos++] = (uint8_t)(clen >> 8);
        zbuf[zpos++] = (uint8_t)(nlen & 0xFF);
        zbuf[zpos++] = (uint8_t)(nlen >> 8);
        memcpy(zbuf + zpos, raw + off, chunk);
        zpos += chunk;
        off += chunk;
    }
    write_be32(zbuf + zpos, adler);
    zpos += 4;

    bool ok = write_png_chunk(f, "IDAT", zbuf, (uint32_t)zpos) &&
              write_png_chunk(f, "IEND", NULL, 0);
    free(zbuf);
    free(raw);
    fclose(f);
    return ok;
}
