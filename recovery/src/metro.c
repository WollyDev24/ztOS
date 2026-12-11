// SPDX-License-Identifier: GPL-2.0-or-later
#include "metro.h"
#include "backend.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

MetroState g_metro;

static const struct {
    const char *name;
    uint32_t color;
} ZTOS_ACCENTS[] = {
    { "lime",    0xA4C400 },
    { "green",   0x60A917 },
    { "emerald", 0x008A00 },
    { "teal",    0x00ABA9 },
    { "cyan",    0x1BA1E2 },
    { "cobalt",  0x0050EF },
    { "indigo",  0x6A00FF },
    { "violet",  0xAA00FF },
    { "pink",    0xF472D0 },
    { "magenta", 0xD80073 },
    { "crimson", 0xA20025 },
    { "red",     0xE51400 },
    { "orange",  0xFA6800 },
    { "amber",   0xF0A30A },
    { "yellow",  0xE3C800 },
    { "brown",   0x825A2C },
    { "olive",   0x6D8764 },
    { "steel",   0x647687 },
    { "mauve",   0x76608A },
    { "taupe",   0x87794E },
};

static void apply_palette(void) {
    g_metro.accent = 0xFF000000u | (g_metro.theme.accent & 0xFFFFFFu);
    if (g_metro.theme.mode == METRO_LIGHT) {
        g_metro.bg     = 0xFFFFFFFFu;
        g_metro.fg     = 0xFF000000u;
        g_metro.dim    = 0xFF666666u;
        g_metro.subtle = 0xFFEAEAEAu;
        g_metro.border = 0xFFAAAAAAu;
    } else {
        g_metro.bg     = 0xFF000000u;
        g_metro.fg     = 0xFFFFFFFFu;
        g_metro.dim    = 0xFF9A9A9Au;
        g_metro.subtle = 0xFF171717u;
        g_metro.border = 0xFF424242u;
    }
}

void metro_init(int fb_w, int fb_h) {
    memset(&g_metro, 0, sizeof(g_metro));
    g_metro.theme.accent = 0x0050EFu;
    snprintf(g_metro.theme.accent_name, sizeof(g_metro.theme.accent_name), "cobalt");
    g_metro.theme.mode = METRO_DARK;
    apply_palette();

    g_metro.surf_from = gfx_surface_create(fb_w, fb_h);
    g_metro.surf_to   = gfx_surface_create(fb_w, fb_h);

    metro_reload_theme();
}

void metro_shutdown(void) {
    gfx_surface_destroy(g_metro.surf_from);
    gfx_surface_destroy(g_metro.surf_to);
    g_metro.surf_from = NULL;
    g_metro.surf_to = NULL;
}

bool metro_parse_accent_str(const char *s, uint32_t *out_rgb) {
    if (!s || !*s) return false;
    char low[64];
    size_t n = strlen(s);
    if (n >= sizeof(low)) n = sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)s[i]);
    low[n] = '\0';

    for (size_t i = 0; i < sizeof(ZTOS_ACCENTS) / sizeof(ZTOS_ACCENTS[0]); i++) {
        if (strcmp(low, ZTOS_ACCENTS[i].name) == 0) {
            if (out_rgb) *out_rgb = ZTOS_ACCENTS[i].color;
            return true;
        }
    }

    const char *hx = low[0] == '#' ? low + 1 : low;
    if (strlen(hx) == 6) {
        char *end = NULL;
        unsigned long v = strtoul(hx, &end, 16);
        if (end && *end == '\0') {
            if (out_rgb) *out_rgb = (uint32_t)(v & 0xFFFFFFu);
            return true;
        }
    }
    return false;
}

static void trim_ws(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') start++;
    if (start > 0) memmove(s, s + start, len - start + 1);
}

void metro_load_theme_from_file(const char *user_conf_path, const char *metro_conf_path) {
    char user[64] = {0};
    if (user_conf_path && user_conf_path[0]) {
        FILE *uf = fopen(user_conf_path, "r");
        if (uf) {
            char line[256];
            while (fgets(line, sizeof(line), uf)) {
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = '\0';
                char *k = line, *v = eq + 1;
                trim_ws(k);
                trim_ws(v);
                if (strcmp(k, "ZTOS_USER") == 0) {
                    size_t vl = strlen(v);
                    if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') || (v[0] == '\'' && v[vl - 1] == '\''))) {
                        v[vl - 1] = '\0';
                        v++;
                    }
                    snprintf(user, sizeof(user), "%s", v);
                    break;
                }
            }
            fclose(uf);
        }
    }
    if (user[0]) {
        snprintf(g_metro.theme.user_name, sizeof(g_metro.theme.user_name), "%s", user);
    }

    const char *candidates[4];
    char user_cfg_buf[512] = {0};
    int nc = 0;
    if (metro_conf_path && metro_conf_path[0]) {
        candidates[nc++] = metro_conf_path;
    } else {
        if (user[0]) {
            snprintf(user_cfg_buf, sizeof(user_cfg_buf), "/data/home/%s/.config/ztmetro/config", user);
            candidates[nc++] = user_cfg_buf;
        }
        candidates[nc++] = "/data/home/zerone/.config/ztmetro/config";
        candidates[nc++] = "/cache/ztrecovery.conf";
    }

    for (int i = 0; i < nc; i++) {
        FILE *f = fopen(candidates[i], "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *hash = strchr(line, '#');
            /* Keep '#' if it's part of a hex color value after '=' */
            char *eq = strchr(line, '=');
            if (!eq) continue;
            if (hash && hash < eq) continue;
            *eq = '\0';
            char *k = line, *v = eq + 1;
            trim_ws(k);
            trim_ws(v);
            if (strcmp(k, "accent") == 0) {
                uint32_t c = 0;
                if (metro_parse_accent_str(v, &c)) {
                    g_metro.theme.accent = c;
                    snprintf(g_metro.theme.accent_name, sizeof(g_metro.theme.accent_name), "%s", v);
                }
            } else if (strcmp(k, "theme") == 0) {
                if (strcasecmp(v, "light") == 0) g_metro.theme.mode = METRO_LIGHT;
                else if (strcasecmp(v, "dark") == 0) g_metro.theme.mode = METRO_DARK;
            }
        }
        fclose(f);
        break;
    }
    apply_palette();
}

void metro_reload_theme(void) {
    const char *mock = backend_mock_root();
    if (mock && mock[0]) {
        char uconf[512], mconf[512];
        snprintf(uconf, sizeof(uconf), "%s/data/etc/ztos/user.conf", mock);
        snprintf(mconf, sizeof(mconf), "%s/data/home/zerone/.config/ztmetro/config", mock);
        metro_load_theme_from_file(uconf, mconf);
    } else {
        metro_load_theme_from_file("/data/etc/ztos/user.conf", NULL);
    }
}

void metro_begin_layout(float view_top_pt, float view_h_pt) {
    g_metro.n_hits = 0;
    g_metro.n_rows = 0;
    g_metro.view_top = view_top_pt;
    g_metro.view_h = view_h_pt;
}

void metro_add_hit(float x, float y, float w, float h, int action, int arg, MetroHitKind kind) {
    if (g_metro.n_hits >= METRO_MAX_HITS) return;
    MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
    memset(hit, 0, sizeof(*hit));
    hit->x = x;
    hit->y = y;
    hit->w = w;
    hit->h = h;
    hit->action = action;
    hit->arg = arg;
    hit->kind = kind;
}

void metro_add_row(float y0_pt, float y1_pt) {
    if (g_metro.n_rows >= METRO_MAX_ROWS) return;
    if (y1_pt < g_metro.view_top - 40.0f || y0_pt > g_metro.view_top + g_metro.view_h + 40.0f) return;
    MetroRowBand *r = &g_metro.rows[g_metro.n_rows++];
    r->y0_pt = y0_pt;
    r->y1_pt = y1_pt;
    r->order = g_metro.n_rows - 1;
}

const MetroHit *metro_hit_test(float x_pt, float y_pt) {
    for (int i = g_metro.n_hits - 1; i >= 0; i--) {
        const MetroHit *h = &g_metro.hits[i];
        if (x_pt >= h->x && x_pt <= h->x + h->w &&
            y_pt >= h->y && y_pt <= h->y + h->h) {
            return h;
        }
    }
    return NULL;
}

static void press_offset(int action, int arg, float x, float y, float w, float h,
                         float *out_dx, float *out_dy, float *out_alpha) {
    *out_dx = 0.0f;
    *out_dy = 0.0f;
    *out_alpha = 1.0f;
    if (!g_metro.pressing && !g_metro.press_releasing) return;
    if (g_metro.press_action != action || g_metro.press_arg != arg) return;

    uint32_t now = backend_millis();
    float k = 0.0f;
    if (g_metro.pressing) {
        float t = (float)(now - g_metro.press_down_ms) / (float)PRESS_IN_MS;
        if (t > 1.0f) t = 1.0f;
        k = 1.0f - (1.0f - t) * (1.0f - t);
    } else if (g_metro.press_releasing) {
        float t = (float)(now - g_metro.press_up_ms) / (float)PRESS_OUT_MS;
        if (t >= 1.0f) {
            g_metro.press_releasing = false;
            return;
        }
        k = (1.0f - t) * (1.0f - t);
    }

    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float rx = (g_metro.press_x - cx) / (w > 1.0f ? w * 0.5f : 1.0f);
    float ry = (g_metro.press_y - cy) / (h > 1.0f ? h * 0.5f : 1.0f);
    *out_dx = rx * 2.5f * k;
    *out_dy = (1.5f + ry * 1.5f) * k;
    *out_alpha = 1.0f - 0.14f * k;
}

void metro_capture_from_surface(void) {
    GfxSurface *main_s = gfx_main_surface();
    if (!g_metro.surf_from || !main_s || !main_s->pixels) return;
    memcpy(g_metro.surf_from->pixels, main_s->pixels,
           (size_t)main_s->w * (size_t)main_s->h * sizeof(uint32_t));
    int n = g_metro.n_rows < METRO_MAX_ROWS ? g_metro.n_rows : METRO_MAX_ROWS;
    memcpy(g_metro.out_rows, g_metro.rows, (size_t)n * sizeof(MetroRowBand));
    g_metro.n_out_rows = n;
}

void metro_prepare_to_surface(void (*draw_fn)(void *ctx), void *ctx, bool going_back) {
    if (!g_metro.surf_to || !draw_fn) return;
    gfx_set_target(g_metro.surf_to);
    draw_fn(ctx);
    gfx_set_target(NULL);

    int n = g_metro.n_rows < METRO_MAX_ROWS ? g_metro.n_rows : METRO_MAX_ROWS;
    memcpy(g_metro.in_rows, g_metro.rows, (size_t)n * sizeof(MetroRowBand));
    g_metro.n_in_rows = n;

    g_metro.anim_active = true;
    g_metro.anim_back = going_back;
    g_metro.anim_start_ms = backend_millis();
}

static float ease_out_cubic(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}

static float ease_in_quad(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t;
}

bool metro_render_transition(uint32_t now_ms) {
    if (!g_metro.anim_active) return false;
    uint32_t elapsed = now_ms - g_metro.anim_start_ms;

    uint32_t out_total = (uint32_t)ROW_OUT_MS +
        (uint32_t)((g_metro.n_out_rows > 0 ? g_metro.n_out_rows - 1 : 0) * ROW_STAGGER_MS);
    if (out_total > 340) out_total = 340;
    uint32_t in_start = out_total + (uint32_t)GAP_MS;
    uint32_t in_total = (uint32_t)ROW_IN_MS +
        (uint32_t)((g_metro.n_in_rows > 0 ? g_metro.n_in_rows - 1 : 0) * ROW_STAGGER_MS);
    if (in_total > 420) in_total = 420;

    if (elapsed >= in_start + in_total) {
        g_metro.anim_active = false;
        return false;
    }

    gfx_clear(g_metro.bg);
    float w_px = (float)gfx_main_surface()->w;
    float pivot_x = (float)gfx_px(METRO_MARGIN);
    float dir = g_metro.anim_back ? 1.0f : -1.0f;

    /* Status bar and bottom navbar stay pinned during transition */
    int status_h_px = gfx_px(METRO_STATUS_H);
    int nav_top_px = gfx_main_surface()->h - gfx_px(METRO_NAV_H);
    const GfxSurface *chrome_surf = elapsed < in_start ? g_metro.surf_from : g_metro.surf_to;
    gfx_blit_band(chrome_surf, 0, status_h_px, 0.0f, 1.0f, 0.0f, 1.0f);
    gfx_blit_band(chrome_surf, nav_top_px, gfx_main_surface()->h, 0.0f, 1.0f, 0.0f, 1.0f);

    if (elapsed < out_total) {
        for (int i = 0; i < g_metro.n_out_rows; i++) {
            MetroRowBand *r = &g_metro.out_rows[i];
            int y0 = gfx_px(r->y0_pt);
            int y1 = gfx_px(r->y1_pt);
            if (y0 < status_h_px) y0 = status_h_px;
            if (y1 > nav_top_px) y1 = nav_top_px;
            if (y1 <= y0) continue;
            int idx = g_metro.anim_back ? (g_metro.n_out_rows - 1 - i) : i;
            float t = ((float)elapsed - (float)(idx * ROW_STAGGER_MS)) / (float)ROW_OUT_MS;
            float e = ease_in_quad(t);
            float dx = dir * e * (w_px * 0.28f);
            float sx = 1.0f - 0.14f * e;
            float alpha = 1.0f - e;
            gfx_blit_band(g_metro.surf_from, y0, y1, dx, sx, pivot_x, alpha);
        }
    } else if (elapsed >= in_start) {
        uint32_t rel = elapsed - in_start;
        for (int i = 0; i < g_metro.n_in_rows; i++) {
            MetroRowBand *r = &g_metro.in_rows[i];
            int y0 = gfx_px(r->y0_pt);
            int y1 = gfx_px(r->y1_pt);
            if (y0 < status_h_px) y0 = status_h_px;
            if (y1 > nav_top_px) y1 = nav_top_px;
            if (y1 <= y0) continue;
            float t = ((float)rel - (float)(i * ROW_STAGGER_MS)) / (float)ROW_IN_MS;
            float e = ease_out_cubic(t);
            float dx = (-dir) * (1.0f - e) * (w_px * 0.24f);
            float sx = 0.88f + 0.12f * e;
            float alpha = e;
            gfx_blit_band(g_metro.surf_to, y0, y1, dx, sx, pivot_x, alpha);
        }
    }

    return true;
}

bool metro_tick(uint32_t now_ms, float dt_ms) {
    bool active = g_metro.anim_active;

    if (g_metro.press_releasing) {
        if (now_ms - g_metro.press_up_ms >= (uint32_t)PRESS_OUT_MS) {
            g_metro.press_releasing = false;
        } else {
            active = true;
        }
    }

    if (g_metro.pivot_animating) {
        float x = g_metro.pivot_dx - g_metro.pivot_target;
        float k = PIVOT_SPRING_W;
        /* Critically damped spring step */
        float acc = -k * k * x - 2.0f * k * g_metro.pivot_vel;
        g_metro.pivot_vel += acc * dt_ms;
        g_metro.pivot_dx += g_metro.pivot_vel * dt_ms;
        if (fabsf(g_metro.pivot_dx - g_metro.pivot_target) < 0.4f && fabsf(g_metro.pivot_vel) < 0.02f) {
            g_metro.pivot_dx = g_metro.pivot_target;
            g_metro.pivot_vel = 0.0f;
            g_metro.pivot_animating = false;
        } else {
            active = true;
        }
    }

    /* Inertial vertical scroll coasting + overscroll clamp */
    float max_scroll = g_metro.content_h - g_metro.view_h;
    if (max_scroll < 0.0f) max_scroll = 0.0f;

    if (fabsf(g_metro.scroll_vel) > 0.01f) {
        g_metro.scroll_y += g_metro.scroll_vel * dt_ms;
        g_metro.scroll_vel *= expf(-0.006f * dt_ms);
        if (fabsf(g_metro.scroll_vel) <= 0.01f) g_metro.scroll_vel = 0.0f;
        active = true;
    }

    if (g_metro.scroll_y < 0.0f) {
        g_metro.scroll_y *= expf(-0.018f * dt_ms);
        if (fabsf(g_metro.scroll_y) < 0.4f) g_metro.scroll_y = 0.0f;
        else active = true;
    } else if (g_metro.scroll_y > max_scroll) {
        float over = g_metro.scroll_y - max_scroll;
        over *= expf(-0.018f * dt_ms);
        g_metro.scroll_y = max_scroll + (fabsf(over) < 0.4f ? 0.0f : over);
        if (over != 0.0f && fabsf(over) >= 0.4f) active = true;
    }

    return active;
}

void metro_draw_status_bar(const char *right_badge) {
    float w = gfx_width_pt();
    gfx_fill_rect(0.0f, 0.0f, w, METRO_STATUS_H, g_metro.bg);

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clk[16];
    snprintf(clk, sizeof(clk), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);

    int pct = -1;
    bool chg = false;
    backend_battery_info(&pct, &chg);
    char bat[48];
    if (pct >= 0) {
        snprintf(bat, sizeof(bat), "%s%s%d%%%s",
                 right_badge && right_badge[0] ? right_badge : "",
                 right_badge && right_badge[0] ? "   " : "",
                 pct, chg ? "+" : "");
    } else {
        snprintf(bat, sizeof(bat), "%s", right_badge ? right_badge : "");
    }

    gfx_draw_text_right(FONT_SEMIBOLD, 10.5f, w - METRO_MARGIN, 4.5f, g_metro.fg, clk);
    if (bat[0]) {
        float clk_w = gfx_text_width(FONT_SEMIBOLD, 10.5f, clk);
        gfx_draw_text_right(FONT_REGULAR, 10.5f, w - METRO_MARGIN - clk_w - 12.0f, 4.5f, g_metro.dim, bat);
    }
}

void metro_draw_navbar(int back_action, int home_action, int right_action,
                       bool can_go_back, bool terminal_active) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = h - METRO_NAV_H;
    float third = w / 3.0f;

    gfx_fill_rect(0.0f, top, w, METRO_NAV_H, g_metro.bg);
    uint32_t div_col = (g_metro.theme.mode == METRO_LIGHT) ? 0xFFE0E0E0u : 0xFF1A1A1Au;
    gfx_hline(0.0f, top, w, 1.0f, div_col);

    int acts[3] = { can_go_back ? back_action : 0, home_action, right_action };
    IconId icons[3] = { ICON_BACK, ICON_ZTOS_LOGO, ICON_TERMINAL };
    float sizes[3] = { 20.0f, 18.0f, 19.0f };

    bool press_on = (g_metro.pressing || g_metro.press_releasing);
    for (int i = 0; i < 3; i++) {
        float x0 = (float)i * third;
        float cx = x0 + third * 0.5f;
        float cy = top + METRO_NAV_H * 0.5f;
        bool is_pressed = press_on && acts[i] != 0 && g_metro.press_action == acts[i];

        uint32_t col = g_metro.fg;
        if (i == 0 && !can_go_back) {
            col = gfx_with_alpha(g_metro.fg, 0.30f);
        } else if (is_pressed || (i == 2 && terminal_active)) {
            col = g_metro.accent;
        }

        if (acts[i] != 0) {
            metro_add_hit(x0, top, third, METRO_NAV_H, acts[i], 0, HIT_ITEM);
        }
        gfx_draw_icon(icons[i], cx - sizes[i] * 0.5f, cy - sizes[i] * 0.5f, sizes[i], col);
    }
}

void metro_draw_pivot_header(const char *brand, const char **tabs, int n_tabs,
                             int active_tab, float drag_dx_pt, int tab_action_base) {
    float w = gfx_width_pt();
    float header_top = METRO_STATUS_H;
    float header_h = METRO_PIVOT_HEADER_H;
    gfx_fill_rect(0.0f, header_top, w, header_h, g_metro.bg);
    metro_add_row(header_top, header_top + header_h);

    if (brand && brand[0]) {
        gfx_draw_text(FONT_SEMIBOLD, 11.0f, METRO_MARGIN, header_top + 2.0f, g_metro.accent, brand);
    }

    /* Chained text-width pivot spacing matching zrnmetrocore.c (16pt gap between titles). */
    const float title_size = 38.0f;
    const float title_gap = 16.0f;
    float base_x = METRO_MARGIN + drag_dx_pt * 0.55f;
    float ty = header_top + 16.0f;

    float widths[8] = {0};
    for (int i = 0; i < n_tabs && i < 8; i++) {
        widths[i] = gfx_text_width(FONT_LIGHT, title_size, tabs[i]);
    }

    gfx_push_clip(0.0f, header_top + 14.0f, w, header_h - 14.0f);

    /* Preceding tab on the left so dragging right reveals it smoothly */
    int prev_tab = (active_tab + n_tabs - 1) % n_tabs;
    float prev_x = base_x - (widths[prev_tab] + title_gap);
    if (prev_x + widths[prev_tab] > 0.0f) {
        float alpha = 0.34f;
        if (drag_dx_pt > 8.0f) {
            float boost = drag_dx_pt / 90.0f;
            if (boost > 1.0f) boost = 1.0f;
            alpha = 0.34f + 0.66f * boost;
        }
        gfx_draw_text(FONT_LIGHT, title_size, prev_x, ty, gfx_with_alpha(g_metro.fg, alpha), tabs[prev_tab]);
        metro_add_hit(prev_x - 4.0f, ty, widths[prev_tab] + 8.0f, 44.0f, tab_action_base, prev_tab, HIT_PIVOT_TAB);
    }

    /* Active tab followed by subsequent tabs chained left-to-right */
    float tx = base_x;
    for (int k = 0; k < n_tabs; k++) {
        int idx = (active_tab + k) % n_tabs;
        bool is_active = (k == 0);
        float alpha = is_active ? 1.0f : 0.34f;
        if (k == 1 && drag_dx_pt < -8.0f) {
            float boost = (-drag_dx_pt) / 90.0f;
            if (boost > 1.0f) boost = 1.0f;
            alpha = 0.34f + 0.66f * boost;
        }
        gfx_draw_text(FONT_LIGHT, title_size, tx, ty, gfx_with_alpha(g_metro.fg, alpha), tabs[idx]);
        if (!is_active && tx < w && tx + widths[idx] > METRO_MARGIN) {
            metro_add_hit(tx - 4.0f, ty, widths[idx] + 8.0f, 44.0f, tab_action_base, idx, HIT_PIVOT_TAB);
        }
        tx += widths[idx] + title_gap;
    }

    gfx_pop_clip();
}

void metro_draw_subpage_header(const char *caps, const char *title, int back_action) {
    float w = gfx_width_pt();
    float top = METRO_STATUS_H;
    gfx_fill_rect(0.0f, top, w, METRO_SUB_HEADER_H, g_metro.bg);
    metro_add_row(top, top + METRO_SUB_HEADER_H);

    if (back_action != 0) {
        gfx_draw_icon(ICON_BACK, METRO_MARGIN - 2.0f, top + 3.0f, 16.0f, g_metro.fg);
        if (caps && caps[0]) {
            gfx_draw_text(FONT_SEMIBOLD, 11.0f, METRO_MARGIN + 20.0f, top + 4.0f, g_metro.accent, caps);
        }
        metro_add_hit(0.0f, top, w * 0.7f, 30.0f, back_action, 0, HIT_ITEM);
    } else if (caps && caps[0]) {
        gfx_draw_text(FONT_SEMIBOLD, 11.0f, METRO_MARGIN, top + 4.0f, g_metro.accent, caps);
    }

    if (title && title[0]) {
        gfx_draw_text_ellip(FONT_LIGHT, 34.0f, METRO_MARGIN, top + 21.0f, w - 2.0f * METRO_MARGIN, g_metro.fg, title);
    }
}

void metro_draw_dots(float y, uint32_t now_ms) {
    float w = gfx_width_pt();
    const int n_dots = 5;
    const float period = 1900.0f;
    for (int i = 0; i < n_dots; i++) {
        float phase = fmodf(((float)now_ms - (float)i * 150.0f) + period * 10.0f, period) / period;
        if (phase > 0.78f) continue;
        float t = phase / 0.78f;
        /* WP8.1 slow-in-middle cubic curve */
        float u = (t - 0.5f) * 2.0f;
        float pos = 0.5f + 0.5f * (u * u * u * 0.78f + u * 0.22f);
        float x = -8.0f + pos * (w + 16.0f);
        float a = 1.0f;
        if (t < 0.12f) a = t / 0.12f;
        else if (t > 0.88f) a = (1.0f - t) / 0.12f;
        gfx_fill_rect_alpha(x - 2.0f, y, 4.0f, 4.0f, g_metro.accent, a);
    }
}

void metro_draw_progress(float x, float y, float w, float frac) {
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    gfx_fill_rect(x, y, w, 4.5f, g_metro.subtle);
    if (frac > 0.0f) {
        gfx_fill_rect(x, y, w * frac, 4.5f, g_metro.accent);
    }
}

float metro_section_label(float y, const char *text) {
    float w = gfx_width_pt();
    gfx_draw_text_ellip(FONT_SEMIBOLD, 11.5f, METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, g_metro.accent, text);
    metro_add_row(y - 2.0f, y + 20.0f);
    return y + 22.0f;
}

float metro_list_item(float y, const char *title, const char *subtitle, IconId icon,
                      uint32_t badge_rgb, const char *badge_text, int action, int arg) {
    float w = gfx_width_pt();
    float has_sub = (subtitle && subtitle[0]);
    float h = has_sub ? 56.0f : 42.0f;

    float dx = 0.0f, dy = 0.0f, alpha = 1.0f;
    if (action != 0) {
        press_offset(action, arg, METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, h, &dx, &dy, &alpha);
        metro_add_hit(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, h, action, arg, HIT_ITEM);
    }
    metro_add_row(y, y + h);

    float tx = METRO_MARGIN + dx;
    float ty = y + 6.0f + dy;
    float max_tw = w - 2.0f * METRO_MARGIN;

    if (icon != ICON_NONE) {
        gfx_fill_rect(tx, ty + 2.0f, 34.0f, 34.0f, badge_rgb ? (0xFF000000u | badge_rgb) : g_metro.subtle);
        gfx_draw_icon(icon, tx + 6.0f, ty + 8.0f, 22.0f, g_metro.fg);
        tx += 44.0f;
        max_tw -= 44.0f;
    }

    if (badge_text && badge_text[0]) {
        float bw = gfx_text_width(FONT_SEMIBOLD, 10.0f, badge_text) + 12.0f;
        float bx = w - METRO_MARGIN - bw + dx;
        gfx_fill_rect(bx, ty + 4.0f, bw, 18.0f, badge_rgb ? (0xFF000000u | badge_rgb) : g_metro.accent);
        gfx_draw_text(FONT_SEMIBOLD, 10.0f, bx + 6.0f, ty + 7.5f, 0xFFFFFFFFu, badge_text);
        max_tw -= (bw + 8.0f);
    }

    gfx_draw_text_ellip(FONT_REGULAR, 17.5f, tx, ty, max_tw, gfx_with_alpha(g_metro.fg, alpha), title);
    if (has_sub) {
        gfx_draw_text_ellip(FONT_REGULAR, 12.5f, tx, ty + 22.0f, max_tw, gfx_with_alpha(g_metro.dim, alpha), subtitle);
    }

    return y + h + 2.0f;
}

void metro_tile(float x, float y, float w, float h, const char *title, const char *sub,
                IconId icon, uint32_t fill_rgb, int action, int arg) {
    float dx = 0.0f, dy = 0.0f, alpha = 1.0f;
    if (action != 0) {
        press_offset(action, arg, x, y, w, h, &dx, &dy, &alpha);
        metro_add_hit(x, y, w, h, action, arg, HIT_TILE);
    }
    metro_add_row(y, y + h);

    uint32_t bg_col = fill_rgb ? gfx_with_alpha(fill_rgb, alpha) : gfx_with_alpha(g_metro.accent, alpha);
    gfx_fill_rect(x + dx, y + dy, w, h, bg_col);
    if (icon != ICON_NONE) {
        gfx_draw_icon(icon, x + dx + w * 0.5f - 16.0f, y + dy + h * 0.38f - 16.0f, 32.0f, 0xFFFFFFFFu);
    }
    if (title && title[0]) {
        gfx_draw_text_ellip(FONT_SEMIBOLD, 12.5f, x + dx + 10.0f, y + dy + h - (sub && sub[0] ? 33.0f : 22.0f),
                            w - 20.0f, 0xFFFFFFFFu, title);
    }
    if (sub && sub[0]) {
        gfx_draw_text_ellip(FONT_REGULAR, 10.5f, x + dx + 10.0f, y + dy + h - 18.0f,
                            w - 20.0f, 0xDDEEEEEEu, sub);
    }
}

void metro_button(float x, float y, float w, float h, const char *label,
                  bool primary, int action, int arg) {
    bool is_pressed = ((g_metro.pressing || g_metro.press_releasing) &&
                       g_metro.press_action == action && g_metro.press_arg == arg);
    metro_add_hit(x, y, w, h, action, arg, HIT_BUTTON);
    metro_add_row(y, y + h);

    if (primary || is_pressed) {
        gfx_fill_rect(x, y, w, h, g_metro.accent);
        float tw = gfx_text_width(FONT_SEMIBOLD, 14.0f, label);
        gfx_draw_text(FONT_SEMIBOLD, 14.0f, x + (w - tw) * 0.5f, y + (h - 16.0f) * 0.5f, 0xFFFFFFFFu, label);
    } else {
        gfx_stroke_rect(x, y, w, h, 2.0f, g_metro.fg);
        float tw = gfx_text_width(FONT_SEMIBOLD, 14.0f, label);
        gfx_draw_text(FONT_SEMIBOLD, 14.0f, x + (w - tw) * 0.5f, y + (h - 16.0f) * 0.5f, g_metro.fg, label);
    }
}

float metro_toggle(float y, const char *label, const char *sub, bool value, int action, int arg) {
    float w = gfx_width_pt();
    float h = (sub && sub[0]) ? 54.0f : 42.0f;
    metro_add_hit(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, h, action, arg, HIT_TOGGLE);
    metro_add_row(y, y + h);

    float sw_w = 46.0f, sw_h = 20.0f;
    float sw_x = w - METRO_MARGIN - sw_w;
    float sw_y = y + 10.0f;

    gfx_draw_text_ellip(FONT_REGULAR, 16.5f, METRO_MARGIN, y + 6.0f, sw_x - METRO_MARGIN - 12.0f, g_metro.fg, label);
    if (sub && sub[0]) {
        gfx_draw_text_ellip(FONT_REGULAR, 12.0f, METRO_MARGIN, y + 27.0f, sw_x - METRO_MARGIN - 12.0f, g_metro.dim, sub);
    }

    gfx_stroke_rect(sw_x, sw_y, sw_w, sw_h, 2.0f, g_metro.fg);
    if (value) {
        gfx_fill_rect(sw_x + 3.0f, sw_y + 3.0f, sw_w - 15.0f, sw_h - 6.0f, g_metro.accent);
        gfx_fill_rect(sw_x + sw_w - 10.0f, sw_y - 2.0f, 10.0f, sw_h + 4.0f, g_metro.fg);
    } else {
        gfx_fill_rect(sw_x + 3.0f, sw_y + 3.0f, sw_w - 15.0f, sw_h - 6.0f, g_metro.subtle);
        gfx_fill_rect(sw_x, sw_y - 2.0f, 10.0f, sw_h + 4.0f, g_metro.fg);
    }
    return y + h + 4.0f;
}

float metro_checkbox(float y, const char *label, const char *sub, bool checked,
                     bool locked, int action, int arg) {
    float w = gfx_width_pt();
    float h = (sub && sub[0]) ? 52.0f : 40.0f;
    if (!locked && action != 0) {
        metro_add_hit(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, h, action, arg, HIT_ITEM);
    }
    metro_add_row(y, y + h);

    float bx = METRO_MARGIN;
    float by = y + 9.0f;
    if (locked) {
        gfx_stroke_rect(bx, by, 22.0f, 22.0f, 1.5f, g_metro.dim);
        gfx_draw_icon(ICON_LOCK, bx + 3.0f, by + 3.0f, 16.0f, g_metro.dim);
    } else if (checked) {
        gfx_fill_rect(bx, by, 22.0f, 22.0f, g_metro.accent);
        gfx_draw_icon(ICON_CHECK, bx + 3.0f, by + 3.0f, 16.0f, 0xFFFFFFFFu);
    } else {
        gfx_stroke_rect(bx, by, 22.0f, 22.0f, 2.0f, g_metro.fg);
    }

    float tx = METRO_MARGIN + 34.0f;
    uint32_t tcol = locked ? g_metro.dim : g_metro.fg;
    gfx_draw_text_ellip(FONT_REGULAR, 16.5f, tx, y + 6.0f, w - tx - METRO_MARGIN, tcol, label);
    if (sub && sub[0]) {
        gfx_draw_text_ellip(FONT_REGULAR, 12.0f, tx, y + 27.0f, w - tx - METRO_MARGIN, g_metro.dim, sub);
    }
    return y + h + 4.0f;
}

float metro_swipe_confirm(float y, const char *label, int confirm_action) {
    float w = gfx_width_pt();
    float track_w = w - 2.0f * METRO_MARGIN;
    float track_h = 46.0f;
    float handle_w = 56.0f;

    metro_add_hit(METRO_MARGIN, y, track_w, track_h, confirm_action, 0, HIT_SWIPE_CONFIRM);
    metro_add_row(y, y + track_h);

    float frac = g_metro.swipe_confirm_active && g_metro.swipe_confirm_action == confirm_action
        ? g_metro.swipe_confirm_frac : 0.0f;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    gfx_fill_rect(METRO_MARGIN, y, track_w, track_h, g_metro.subtle);
    gfx_stroke_rect(METRO_MARGIN, y, track_w, track_h, 1.5f, g_metro.border);

    float fill_w = handle_w + frac * (track_w - handle_w);
    gfx_fill_rect(METRO_MARGIN, y, fill_w, track_h, gfx_with_alpha(g_metro.accent, 0.35f + 0.65f * frac));

    gfx_draw_text_ellip(FONT_SEMIBOLD, 13.5f, METRO_MARGIN + handle_w + 14.0f, y + 14.0f,
                        track_w - handle_w - 22.0f, g_metro.fg, label);

    float hx = METRO_MARGIN + frac * (track_w - handle_w);
    gfx_fill_rect(hx, y, handle_w, track_h, g_metro.accent);
    gfx_draw_icon(ICON_CHEVRON_R, hx + 16.0f, y + 11.0f, 24.0f, 0xFFFFFFFFu);

    return y + track_h + 10.0f;
}

/* ---- Metro On-Screen Keyboard ---- */

float metro_osk_height(bool shell_bar) {
    return shell_bar ? 210.0f : 176.0f;
}

void metro_draw_osk(bool shell_bar, bool shift, bool symbols, int key_action_id) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float total_h = metro_osk_height(shell_bar);
    float top = h - METRO_NAV_H - total_h;

    gfx_fill_rect(0.0f, top, w, total_h, 0xFF101010u);
    gfx_hline(0.0f, top, w, 1.0f, 0xFF2B2B2Bu);

    float y = top + 4.0f;
    if (shell_bar) {
        static const char *skeys[] = { "/", "-", "|", ".", "~", "Tab", "Ctrl+C" };
        int n = 7;
        float gap = 4.0f;
        float kw = (w - 8.0f - (float)(n - 1) * gap) / (float)n;
        for (int i = 0; i < n; i++) {
            float kx = 4.0f + (float)i * (kw + gap);
            gfx_fill_rect(kx, y, kw, 28.0f, 0xFF222222u);
            float tw = gfx_text_width(FONT_MONO, 11.5f, skeys[i]);
            gfx_draw_text(FONT_MONO, 11.5f, kx + (kw - tw) * 0.5f, y + 7.5f, 0xFFDDDDDDu, skeys[i]);
            if (g_metro.n_hits < METRO_MAX_HITS) {
                MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
                *hit = (MetroHit){ kx, y, kw, 28.0f, key_action_id, 100 + i, HIT_OSK_KEY, "" };
                snprintf(hit->key_label, sizeof(hit->key_label), "%s", skeys[i]);
            }
        }
        y += 34.0f;
    }

    static const char *r1_alpha = "qwertyuiop";
    static const char *r2_alpha = "asdfghjkl";
    static const char *r3_alpha = "zxcvbnm";

    static const char *r1_sym = "1234567890";
    static const char *r2_sym = "-/:;()$&@";
    static const char *r3_sym = ".,?!'\"_";

    const char *r1 = symbols ? r1_sym : r1_alpha;
    const char *r2 = symbols ? r2_sym : r2_alpha;
    const char *r3 = symbols ? r3_sym : r3_alpha;

    float gap = 4.0f;
    float key_h = 38.0f;

    /* Row 1: 10 keys */
    float kw1 = (w - 8.0f - 9.0f * gap) / 10.0f;
    for (int i = 0; i < 10; i++) {
        float kx = 4.0f + (float)i * (kw1 + gap);
        char lbl[2] = { (!symbols && shift) ? (char)toupper((unsigned char)r1[i]) : r1[i], '\0' };
        gfx_fill_rect(kx, y, kw1, key_h, 0xFF282828u);
        float tw = gfx_text_width(FONT_REGULAR, 17.0f, lbl);
        gfx_draw_text(FONT_REGULAR, 17.0f, kx + (kw1 - tw) * 0.5f, y + 9.0f, 0xFFFFFFFFu, lbl);
        if (g_metro.n_hits < METRO_MAX_HITS) {
            MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
            *hit = (MetroHit){ kx, y, kw1, key_h, key_action_id, (unsigned char)lbl[0], HIT_OSK_KEY, "" };
            snprintf(hit->key_label, sizeof(hit->key_label), "%s", lbl);
        }
    }
    y += key_h + 4.0f;

    /* Row 2: 9 keys centered */
    int n2 = (int)strlen(r2);
    float total_r2 = (float)n2 * kw1 + (float)(n2 - 1) * gap;
    float start_x2 = (w - total_r2) * 0.5f;
    for (int i = 0; i < n2; i++) {
        float kx = start_x2 + (float)i * (kw1 + gap);
        char lbl[2] = { (!symbols && shift) ? (char)toupper((unsigned char)r2[i]) : r2[i], '\0' };
        gfx_fill_rect(kx, y, kw1, key_h, 0xFF282828u);
        float tw = gfx_text_width(FONT_REGULAR, 17.0f, lbl);
        gfx_draw_text(FONT_REGULAR, 17.0f, kx + (kw1 - tw) * 0.5f, y + 9.0f, 0xFFFFFFFFu, lbl);
        if (g_metro.n_hits < METRO_MAX_HITS) {
            MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
            *hit = (MetroHit){ kx, y, kw1, key_h, key_action_id, (unsigned char)lbl[0], HIT_OSK_KEY, "" };
            snprintf(hit->key_label, sizeof(hit->key_label), "%s", lbl);
        }
    }
    y += key_h + 4.0f;

    /* Row 3: Shift + 7 keys + Backspace */
    int n3 = (int)strlen(r3);
    float side_w = kw1 * 1.45f;
    float kx = 4.0f;
    gfx_fill_rect(kx, y, side_w, key_h, shift ? g_metro.accent : 0xFF1D1D1Du);
    const char *sh_lbl = symbols ? "#+=" : "SH";
    float tw = gfx_text_width(FONT_SEMIBOLD, 13.0f, sh_lbl);
    gfx_draw_text(FONT_SEMIBOLD, 13.0f, kx + (side_w - tw) * 0.5f, y + 12.0f, 0xFFFFFFFFu, sh_lbl);
    if (g_metro.n_hits < METRO_MAX_HITS) {
        MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
        *hit = (MetroHit){ kx, y, side_w, key_h, key_action_id, 200, HIT_OSK_KEY, "SHIFT" };
    }

    float mid_area = w - 8.0f - 2.0f * side_w - 2.0f * gap;
    float kw3 = (mid_area - (float)(n3 - 1) * gap) / (float)n3;
    float mx = 4.0f + side_w + gap;
    for (int i = 0; i < n3; i++) {
        float cx = mx + (float)i * (kw3 + gap);
        char lbl[2] = { (!symbols && shift) ? (char)toupper((unsigned char)r3[i]) : r3[i], '\0' };
        gfx_fill_rect(cx, y, kw3, key_h, 0xFF282828u);
        float w3 = gfx_text_width(FONT_REGULAR, 17.0f, lbl);
        gfx_draw_text(FONT_REGULAR, 17.0f, cx + (kw3 - w3) * 0.5f, y + 9.0f, 0xFFFFFFFFu, lbl);
        if (g_metro.n_hits < METRO_MAX_HITS) {
            MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
            *hit = (MetroHit){ cx, y, kw3, key_h, key_action_id, (unsigned char)lbl[0], HIT_OSK_KEY, "" };
            snprintf(hit->key_label, sizeof(hit->key_label), "%s", lbl);
        }
    }

    float bx = w - 4.0f - side_w;
    gfx_fill_rect(bx, y, side_w, key_h, 0xFF1D1D1Du);
    tw = gfx_text_width(FONT_SEMIBOLD, 13.0f, "DEL");
    gfx_draw_text(FONT_SEMIBOLD, 13.0f, bx + (side_w - tw) * 0.5f, y + 12.0f, 0xFFFFFFFFu, "DEL");
    if (g_metro.n_hits < METRO_MAX_HITS) {
        MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
        *hit = (MetroHit){ bx, y, side_w, key_h, key_action_id, '\b', HIT_OSK_KEY, "DEL" };
    }
    y += key_h + 4.0f;

    /* Row 4: &123 + Space + Enter */
    float sym_w = kw1 * 2.0f;
    float ent_w = kw1 * 2.2f;
    float sp_w = w - 8.0f - sym_w - ent_w - 2.0f * gap;

    gfx_fill_rect(4.0f, y, sym_w, key_h, symbols ? g_metro.accent : 0xFF1D1D1Du);
    const char *slbl = symbols ? "abc" : "&123";
    tw = gfx_text_width(FONT_SEMIBOLD, 13.0f, slbl);
    gfx_draw_text(FONT_SEMIBOLD, 13.0f, 4.0f + (sym_w - tw) * 0.5f, y + 12.0f, 0xFFFFFFFFu, slbl);
    if (g_metro.n_hits < METRO_MAX_HITS) {
        MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
        *hit = (MetroHit){ 4.0f, y, sym_w, key_h, key_action_id, 201, HIT_OSK_KEY, "SYM" };
    }

    float sx = 4.0f + sym_w + gap;
    gfx_fill_rect(sx, y, sp_w, key_h, 0xFF282828u);
    tw = gfx_text_width(FONT_REGULAR, 13.0f, "space");
    gfx_draw_text(FONT_REGULAR, 13.0f, sx + (sp_w - tw) * 0.5f, y + 12.0f, 0xFFAAAAAAu, "space");
    if (g_metro.n_hits < METRO_MAX_HITS) {
        MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
        *hit = (MetroHit){ sx, y, sp_w, key_h, key_action_id, ' ', HIT_OSK_KEY, " " };
    }

    float ex = sx + sp_w + gap;
    gfx_fill_rect(ex, y, ent_w, key_h, g_metro.accent);
    tw = gfx_text_width(FONT_SEMIBOLD, 13.0f, "enter");
    gfx_draw_text(FONT_SEMIBOLD, 13.0f, ex + (ent_w - tw) * 0.5f, y + 12.0f, 0xFFFFFFFFu, "enter");
    if (g_metro.n_hits < METRO_MAX_HITS) {
        MetroHit *hit = &g_metro.hits[g_metro.n_hits++];
        *hit = (MetroHit){ ex, y, ent_w, key_h, key_action_id, '\n', HIT_OSK_KEY, "ENTER" };
    }
}
