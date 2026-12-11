// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_BACKEND_H
#define ZTRECOVERY_BACKEND_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    EV_NONE = 0,
    EV_TOUCH_DOWN,
    EV_TOUCH_MOVE,
    EV_TOUCH_UP,
    EV_KEY_DOWN,
    EV_KEY_UP,
    EV_TEXT,
    EV_WHEEL,
    EV_SCREENSHOT,
    EV_QUIT,
} InputEventType;

typedef enum {
    ZT_KEY_NONE = 0,
    ZT_KEY_BACK,
    ZT_KEY_BACKSPACE,
    ZT_KEY_HOME,
    ZT_KEY_VOL_UP,
    ZT_KEY_VOL_DOWN,
    ZT_KEY_POWER,
    ZT_KEY_UP,
    ZT_KEY_DOWN,
    ZT_KEY_LEFT,
    ZT_KEY_RIGHT,
    ZT_KEY_ENTER,
    ZT_KEY_TAB,
    ZT_KEY_DELETE,
} ZtKeyCode;

typedef struct {
    InputEventType type;
    int x;
    int y;
    int wheel_dy;
    ZtKeyCode key;
    char text[32];
    uint32_t time_ms;
} InputEvent;

/* Initialize display & input backend.
 * In simulator mode, headless=true skips SDL window creation. */
bool backend_init(int w_hint, int h_hint, bool headless, const char *mock_root);
void backend_shutdown(void);

/* Release framebuffer and evdev descriptors before exec()-ing Classic TWRP. */
void backend_release_for_exec(void);

int backend_fb_width(void);
int backend_fb_height(void);

/* Present an ARGB8888 (0xAARRGGBB) buffer of size w*h to display. */
void backend_present(const uint32_t *argb32, int w, int h);

/* Present an RGBA8888 (R, G, B, A byte order) buffer with row stride in bytes. */
void backend_present_rgba(const uint8_t *rgba, int w, int h, int stride);

/* Poll next input event (returns false when queue is empty). */
bool backend_poll_event(InputEvent *out);

/* Monotonic milliseconds clock. */
uint32_t backend_millis(void);

/* Sleep for ms milliseconds. */
void backend_sleep_ms(int ms);

/* System status & feedback. */
void backend_battery_info(int *pct, bool *charging);
void backend_haptic(int ms);
bool backend_is_sim(void);
bool backend_is_headless(void);
const char *backend_mock_root(void);

/* Write ARGB8888 buffer as an uncompressed/deflated PNG file (zero external deps). */
bool backend_save_png(const char *path, const uint32_t *argb32, int w, int h);

#endif /* ZTRECOVERY_BACKEND_H */
