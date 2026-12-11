// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.h"
#include "fstab.h"
#include "ops.h"
#include "zrn_ui.h"

#include <math.h>
#include <png.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zrnui/platform.h>

#ifndef ZT_SIM
#include <fcntl.h>
#include <unistd.h>
static void zrn_diag_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void zrn_diag_log(const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    FILE *f = fopen("/tmp/ztrecovery.log", "a");
    if (f) {
        fprintf(f, "%s\n", msg);
        fclose(f);
    }
    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char kmsg[280];
        int n = snprintf(kmsg, sizeof(kmsg), "<6>ztrecovery: %s\n", msg);
        if (n > 0) (void)write(kfd, kmsg, (size_t)n);
        close(kfd);
    }
}

static void exec_twrp_fallback_on_failure(const char *reason) {
    zrn_diag_log("FATAL: %s — launching Classic TWRP fallback", reason);
    backend_release_for_exec();
    execl("/system/bin/twrp-recovery", "recovery", (char *)NULL);
    execl("/sbin/twrp-recovery", "recovery", (char *)NULL);
}
#else
static void zrn_diag_log(const char *fmt, ...) { (void)fmt; }
static void exec_twrp_fallback_on_failure(const char *reason) { (void)reason; }
#endif

static bool save_rgba_png(const char *path, const uint8_t *rgba, int w, int h, int stride) {
    if (!path || !rgba || w <= 0 || h <= 0) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png_ptr) { fclose(fp); return false; }
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) { png_destroy_write_struct(&png_ptr, NULL); fclose(fp); return false; }

    if (setjmp(png_jmpbuf(png_ptr))) {
        png_destroy_write_struct(&png_ptr, &info_ptr);
        fclose(fp);
        return false;
    }

    png_init_io(png_ptr, fp);
    png_set_IHDR(png_ptr, info_ptr, (png_uint_32)w, (png_uint_32)h, 8,
                 PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png_ptr, info_ptr);

    png_bytep *rows = malloc((size_t)h * sizeof(png_bytep));
    if (!rows) {
        png_destroy_write_struct(&png_ptr, &info_ptr);
        fclose(fp);
        return false;
    }
    for (int y = 0; y < h; y++) {
        rows[y] = (png_bytep)(rgba + (size_t)y * (size_t)stride);
    }
    png_write_image(png_ptr, rows);
    png_write_end(png_ptr, NULL);
    free(rows);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    fclose(fp);
    return true;
}

static void parse_wh(const char *s, int *w, int *h) {
    int pw = 0, ph = 0;
    if (s && sscanf(s, "%dx%d", &pw, &ph) == 2 && pw >= 240 && ph >= 320) {
        *w = pw;
        *h = ph;
    }
}

static ZKey map_key(ZtKeyCode k) {
    switch (k) {
    case ZT_KEY_BACK:      return Z_KEY_ESCAPE;
    case ZT_KEY_BACKSPACE: return Z_KEY_BACKSPACE;
    case ZT_KEY_UP:        return Z_KEY_UP;
    case ZT_KEY_DOWN:      return Z_KEY_DOWN;
    case ZT_KEY_LEFT:      return Z_KEY_LEFT;
    case ZT_KEY_RIGHT:     return Z_KEY_RIGHT;
    case ZT_KEY_ENTER:     return Z_KEY_ENTER;
    case ZT_KEY_TAB:       return Z_KEY_TAB;
    case ZT_KEY_DELETE:    return Z_KEY_DELETE;
    case ZT_KEY_VOL_UP:    return Z_KEY_UP;
    case ZT_KEY_VOL_DOWN:  return Z_KEY_DOWN;
    case ZT_KEY_POWER:     return Z_KEY_ENTER;
    default:               return Z_KEY_NONE;
    }
}

int main(int argc, char **argv) {
    int w_hint = 450;
    int h_hint = 925;
    bool headless = false;
    const char *screenshot_path = NULL;
    const char *mock_root = NULL;
    int tab = 0;
    const char *page_name = "main";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--headless") == 0) {
            headless = true;
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot_path = argv[++i];
        } else if (strcmp(argv[i], "--mock") == 0 && i + 1 < argc) {
            mock_root = argv[++i];
        } else if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            tab = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            page_name = argv[++i];
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            parse_wh(argv[++i], &w_hint, &h_hint);
        }
    }

    if (!backend_init(w_hint, h_hint, headless, mock_root)) {
        exec_twrp_fallback_on_failure("backend_init failed");
        return 1;
    }
    int fb_w = backend_fb_width();
    int fb_h = backend_fb_height();

    fstab_init(backend_mock_root());
    ops_init();

    ZConfig cfg;
    Zconfig_default(&cfg);
    cfg.font_directory = ZT_FONT_DIR;
    cfg.theme_file = ZT_THEME_FILE;
    cfg.renderer = Z_RENDERER_SOFTWARE;
    cfg.animations = headless ? Z_ANIMATIONS_OFF : Z_ANIMATIONS_ON;
    if (!Zinit_ex(&cfg)) {
        fprintf(stderr, "zrnui Zinit_ex failed: %s\n", Zget_error_message());
        zrn_diag_log("zrnui Zinit_ex failed: %s (fonts=%s theme=%s)",
                     Zget_error_message(), ZT_FONT_DIR, ZT_THEME_FILE);
        ops_shutdown();
        backend_shutdown();
        exec_twrp_fallback_on_failure("Zinit_ex failed");
        return 1;
    }

    const Zid root = Zroot_create();
    if (root == Z_INVALID_ID) {
        fprintf(stderr, "zrnui Zroot_create failed: %s\n", Zget_error_message());
        zrn_diag_log("zrnui Zroot_create failed: %s", Zget_error_message());
        Zshutdown();
        ops_shutdown();
        backend_shutdown();
        exec_twrp_fallback_on_failure("Zroot_create failed");
        return 1;
    }

    /* WP8.1 480pt reference width scaled cleanly to any physical framebuffer resolution */
    float density = (float)fb_w / 480.0f;
    int logical_w = 480;
    int logical_h = (int)lroundf((float)fb_h / density);
    zrn_diag_log("zrnui init: fb=%dx%d logical=%dx%d density=%.2f fonts=%s theme=%s",
                 fb_w, fb_h, logical_w, logical_h, density, ZT_FONT_DIR, ZT_THEME_FILE);
    Zroot_set_size(root, logical_w, logical_h);
    Zroot_set_density(root, density);
    Zroot_report_presenter(root, "software", false);

    zrn_ui_init(root);
    if (tab != 0 || strcmp(page_name, "main") != 0) {
        zrn_ui_jump_to(tab, page_name);
    }

    if (headless) {
        Zroot_tick(root, 16.0f);
        zrn_ui_tick(backend_millis());
        ZFrame frame = {0};
        if (Zroot_render(root, &frame) && screenshot_path) {
            if (!save_rgba_png(screenshot_path, frame.pixels, frame.width, frame.height, frame.stride)) {
                fprintf(stderr, "Failed writing screenshot %s\n", screenshot_path);
            }
        }
        Zroot_destroy(root);
        Zshutdown();
        ops_shutdown();
        backend_shutdown();
        return 0;
    }

    ZFrame last_frame = {0};
    bool running = true;
    uint32_t last_ms = backend_millis();

    bool logged_first_frame = false;

    while (running) {
        uint32_t now_ms = backend_millis();
        float dt_ms = (float)(now_ms - last_ms);
        if (dt_ms > 50.0f) dt_ms = 50.0f;
        last_ms = now_ms;

        InputEvent ev;
        while (backend_poll_event(&ev)) {
            if (ev.type == EV_QUIT) {
                running = false;
                break;
            }
            if (ev.type == EV_SCREENSHOT && last_frame.pixels) {
                save_rgba_png("/tmp/ztrecovery-shot.png", last_frame.pixels,
                              last_frame.width, last_frame.height, last_frame.stride);
                continue;
            }
            float lx = (float)ev.x / density;
            float ly = (float)ev.y / density;
            switch (ev.type) {
            case EV_TOUCH_DOWN:
                Zroot_inject_pointer(root, Z_POINTER_MOVE, lx, ly);
                Zroot_inject_pointer(root, Z_POINTER_DOWN, lx, ly);
                break;
            case EV_TOUCH_MOVE:
                Zroot_inject_pointer(root, Z_POINTER_MOVE, lx, ly);
                break;
            case EV_TOUCH_UP:
                Zroot_inject_pointer(root, Z_POINTER_UP, lx, ly);
                Zroot_inject_pointer(root, Z_POINTER_LEAVE, lx, ly);
                break;
            case EV_WHEEL:
                Zroot_inject_wheel(root, (float)ev.wheel_dy * 60.0f);
                break;
            case EV_KEY_DOWN: {
                ZKey zk = map_key(ev.key);
                if (zk != Z_KEY_NONE) {
                    Zroot_inject_key(root, zk, 0, true);
                    Zroot_inject_key(root, zk, 0, false);
                }
                break;
            }
            case EV_TEXT:
                if (ev.text[0]) Zroot_inject_text(root, ev.text);
                break;
            default:
                break;
            }
        }

        if (!running) break;

        zrn_ui_tick(now_ms);
        Zroot_tick(root, dt_ms > 0.0f ? dt_ms : 16.0f);
        if (!Zroot_is_valid(root)) break;

        if (Zroot_needs_render(root)) {
            if (Zroot_render(root, &last_frame) && last_frame.pixels) {
                backend_present_rgba(last_frame.pixels, last_frame.width, last_frame.height, last_frame.stride);
                if (!logged_first_frame) {
                    zrn_diag_log("first zrnui frame presented: %dx%d stride=%d",
                                 last_frame.width, last_frame.height, last_frame.stride);
                    logged_first_frame = true;
                }
            }
        } else {
            backend_sleep_ms(16);
        }
    }

    if (Zroot_is_valid(root)) Zroot_destroy(root);
    Zshutdown();
    ops_shutdown();
    backend_shutdown();
    return 0;
}
