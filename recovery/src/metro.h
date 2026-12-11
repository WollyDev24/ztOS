// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_METRO_H
#define ZTRECOVERY_METRO_H

#include "gfx.h"
#include <stdbool.h>
#include <stdint.h>

#define METRO_MARGIN         16.0f
#define METRO_STATUS_H       22.0f
#define METRO_NAV_H          42.0f
#define METRO_PIVOT_HEADER_H 68.0f
#define METRO_SUB_HEADER_H   68.0f

#define ROW_OUT_MS           128
#define ROW_IN_MS            180
#define ROW_STAGGER_MS       33
#define GAP_MS               80
#define PRESS_IN_MS          90
#define PRESS_OUT_MS         200
#define PIVOT_SWITCH_PT      50.0f
#define PIVOT_FLICK_PT_MS    0.3f
#define PIVOT_SPRING_W       0.018f

#define METRO_MAX_HITS       160
#define METRO_MAX_ROWS       40

typedef enum {
    METRO_DARK = 0,
    METRO_LIGHT = 1,
} MetroThemeMode;

typedef struct {
    uint32_t accent;      /* 0x00RRGGBB */
    MetroThemeMode mode;
    char accent_name[32];
    char user_name[64];
} MetroTheme;

typedef enum {
    HIT_ITEM = 0,
    HIT_BUTTON,
    HIT_TILE,
    HIT_TOGGLE,
    HIT_SWIPE_CONFIRM,
    HIT_PIVOT_TAB,
    HIT_OSK_KEY,
} MetroHitKind;

typedef struct {
    float x, y, w, h;
    int action;
    int arg;
    MetroHitKind kind;
    char key_label[16];
} MetroHit;

typedef struct {
    float y0_pt;
    float y1_pt;
    int order;
} MetroRowBand;

typedef struct {
    MetroTheme theme;
    uint32_t bg;
    uint32_t fg;
    uint32_t dim;
    uint32_t subtle;
    uint32_t border;
    uint32_t accent;

    /* Active scroll & horizontal pivot gesture state */
    float scroll_y;
    float scroll_vel;
    float content_h;
    float view_top;
    float view_h;

    /* Pivot drag / spring */
    float pivot_dx;
    float pivot_vel;
    float pivot_target;
    bool pivot_animating;

    /* Press animation */
    bool pressing;
    int press_action;
    int press_arg;
    float press_x, press_y;
    uint32_t press_down_ms;
    uint32_t press_up_ms;
    bool press_releasing;

    /* Swipe-to-confirm drag */
    bool swipe_confirm_active;
    float swipe_confirm_frac;
    int swipe_confirm_action;

    /* Hit list & row bands for current layout */
    MetroHit hits[METRO_MAX_HITS];
    int n_hits;
    MetroRowBand rows[METRO_MAX_ROWS];
    int n_rows;

    /* Turnstile transition */
    bool anim_active;
    bool anim_back;
    uint32_t anim_start_ms;
    GfxSurface *surf_from;
    GfxSurface *surf_to;
    MetroRowBand out_rows[METRO_MAX_ROWS];
    int n_out_rows;
    MetroRowBand in_rows[METRO_MAX_ROWS];
    int n_in_rows;
} MetroState;

extern MetroState g_metro;

void metro_init(int fb_w, int fb_h);
void metro_shutdown(void);

/* Load ztOS accent & dark/light theme from config file(s). */
bool metro_parse_accent_str(const char *s, uint32_t *out_rgb);
void metro_load_theme_from_file(const char *user_conf_path, const char *metro_conf_path);
void metro_reload_theme(void);

/* Frame / layout helpers */
void metro_begin_layout(float view_top_pt, float view_h_pt);
void metro_add_hit(float x, float y, float w, float h, int action, int arg, MetroHitKind kind);
void metro_add_row(float y0_pt, float y1_pt);
const MetroHit *metro_hit_test(float x_pt, float y_pt);

/* Turnstile transition control */
void metro_capture_from_surface(void);
void metro_prepare_to_surface(void (*draw_fn)(void *ctx), void *ctx, bool going_back);
bool metro_render_transition(uint32_t now_ms);

/* Animation tick (returns true if still animating and needs another frame). */
bool metro_tick(uint32_t now_ms, float dt_ms);

/* Common Metro chrome & widgets */
void metro_draw_status_bar(const char *right_badge);
void metro_draw_navbar(int back_action, int home_action, int right_action,
                       bool can_go_back, bool terminal_active);
void metro_draw_pivot_header(const char *brand, const char **tabs, int n_tabs,
                             int active_tab, float drag_dx_pt, int tab_action_base);
void metro_draw_subpage_header(const char *caps, const char *title, int back_action);
void metro_draw_dots(float y, uint32_t now_ms);
void metro_draw_progress(float x, float y, float w, float frac);

float metro_section_label(float y, const char *text);
float metro_list_item(float y, const char *title, const char *subtitle, IconId icon,
                      uint32_t badge_rgb, const char *badge_text, int action, int arg);
void metro_tile(float x, float y, float w, float h, const char *title, const char *sub,
                IconId icon, uint32_t fill_rgb, int action, int arg);
void metro_button(float x, float y, float w, float h, const char *label,
                  bool primary, int action, int arg);
float metro_toggle(float y, const char *label, const char *sub, bool value, int action, int arg);
float metro_checkbox(float y, const char *label, const char *sub, bool checked,
                     bool locked, int action, int arg);
float metro_swipe_confirm(float y, const char *label, int confirm_action);

/* On-Screen Keyboard */
float metro_osk_height(bool shell_bar);
void metro_draw_osk(bool shell_bar, bool shift, bool symbols, int key_action_id);

#endif /* ZTRECOVERY_METRO_H */
