// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_GFX_H
#define ZTRECOVERY_GFX_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FONT_LIGHT = 0,
    FONT_REGULAR,
    FONT_SEMIBOLD,
    FONT_MONO,
    FONT_COUNT
} FontId;

typedef enum {
    ICON_NONE = 0,
    ICON_INSTALL,
    ICON_OS,
    ICON_MANAGE,
    ICON_RESCUE,
    ICON_FOLDER,
    ICON_ZIP,
    ICON_IMG,
    ICON_WIPE,
    ICON_BACKUP,
    ICON_RESTORE,
    ICON_TERMINAL,
    ICON_LOG,
    ICON_USB,
    ICON_REBOOT,
    ICON_TWRP,
    ICON_LOCK,
    ICON_CHECK,
    ICON_WARN,
    ICON_CHEVRON_R,
    ICON_BACK,
    ICON_SIDELOAD,
    ICON_SLOT,
    ICON_SDCARD,
    ICON_ZTOS_LOGO,
} IconId;

typedef struct {
    uint32_t *pixels;
    int w;
    int h;
} GfxSurface;

bool gfx_init(int fb_w, int fb_h);
void gfx_shutdown(void);

float gfx_scale(void);
float gfx_width_pt(void);
float gfx_height_pt(void);
int gfx_px(float pt);

GfxSurface *gfx_main_surface(void);
GfxSurface *gfx_surface_create(int w, int h);
void gfx_surface_destroy(GfxSurface *s);
void gfx_set_target(GfxSurface *s); /* NULL -> main surface */

void gfx_push_clip_px(int x, int y, int w, int h);
void gfx_push_clip(float x, float y, float w, float h);
void gfx_pop_clip(void);

void gfx_clear(uint32_t argb);
void gfx_fill_rect_px(int x, int y, int w, int h, uint32_t argb);
void gfx_fill_rect(float x, float y, float w, float h, uint32_t argb);
void gfx_fill_rect_alpha(float x, float y, float w, float h, uint32_t rgb, float alpha);
void gfx_stroke_rect(float x, float y, float w, float h, float thickness, uint32_t argb);
void gfx_hline(float x, float y, float w, float thickness, uint32_t argb);
void gfx_vline(float x, float y, float h, float thickness, uint32_t argb);
void gfx_fill_circle(float cx, float cy, float r, uint32_t argb);

/* Blit a horizontal pixel band [y0_px, y1_px) from src onto current target
 * with horizontal offset dx_px, horizontal scale around left margin, and alpha [0..1]. */
void gfx_blit_band(const GfxSurface *src, int y0_px, int y1_px,
                   float dx_px, float scale_x, float pivot_x_px, float alpha);

/* Text measurement and rendering (coordinates in logical points). */
float gfx_text_width(FontId font, float pt_size, const char *text);
float gfx_line_height(FontId font, float pt_size);
void gfx_draw_text(FontId font, float pt_size, float x, float y, uint32_t argb, const char *text);
void gfx_draw_text_ellip(FontId font, float pt_size, float x, float y, float max_w, uint32_t argb, const char *text);
void gfx_draw_text_right(FontId font, float pt_size, float right_x, float y, uint32_t argb, const char *text);

/* Procedural crisp Metro vector icons (x, y, size in logical points). */
void gfx_draw_icon(IconId id, float x, float y, float size, uint32_t argb);

/* Utility color helpers. */
uint32_t gfx_blend_rgb(uint32_t bg, uint32_t fg, float alpha);
uint32_t gfx_with_alpha(uint32_t rgb, float alpha);

#endif /* ZTRECOVERY_GFX_H */
