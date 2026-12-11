// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.h"
#include "fstab.h"
#include "gfx.h"
#include "metro.h"
#include "ops.h"
#include "ui_pages.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void exec_twrp_fallback_on_failure(const char *reason) {
    if (backend_is_sim()) return;
    FILE *f = fopen("/tmp/ztrecovery.log", "a");
    if (f) {
        fprintf(f, "FATAL: %s — launching Classic TWRP fallback\n", reason);
        fclose(f);
    }
    backend_release_for_exec();
    execl("/system/bin/twrp-recovery", "recovery", (char *)NULL);
    execl("/sbin/twrp-recovery", "recovery", (char *)NULL);
}

static void parse_wh(const char *s, int *w, int *h) {
    int pw = 0, ph = 0;
    if (s && sscanf(s, "%dx%d", &pw, &ph) == 2 && pw >= 240 && ph >= 320) {
        *w = pw;
        *h = ph;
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

    if (!gfx_init(fb_w, fb_h)) {
        backend_shutdown();
        exec_twrp_fallback_on_failure("gfx_init failed");
        return 1;
    }

    fstab_init(backend_mock_root());
    metro_init(fb_w, fb_h);
    ops_init();
    ui_init();

    if (tab != 0 || strcmp(page_name, "main") != 0) {
        ui_jump_to(tab, page_name);
    }

    if (headless) {
        ui_render(NULL);
        if (screenshot_path) {
            if (!backend_save_png(screenshot_path, gfx_main_surface()->pixels, fb_w, fb_h)) {
                fprintf(stderr, "Failed writing screenshot %s\n", screenshot_path);
                ops_shutdown();
                metro_shutdown();
                gfx_shutdown();
                backend_shutdown();
                return 1;
            }
        }
        ops_shutdown();
        metro_shutdown();
        gfx_shutdown();
        backend_shutdown();
        return 0;
    }

    bool running = true;
    bool dirty = true;
    uint32_t last_ms = backend_millis();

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
            if (ev.type == EV_SCREENSHOT) {
                backend_save_png("/tmp/ztrecovery-shot.png", gfx_main_surface()->pixels, fb_w, fb_h);
                continue;
            }
            if (ui_handle_event(&ev)) {
                dirty = true;
            }
        }

        if (ui_tick(now_ms, dt_ms)) {
            dirty = true;
        }

        if (dirty) {
            if (!metro_render_transition(now_ms)) {
                ui_render(NULL);
            }
            backend_present(gfx_main_surface()->pixels, fb_w, fb_h);
            dirty = g_metro.anim_active || ui_tick(now_ms, 0.0f);
        } else {
            backend_sleep_ms(16);
        }
    }

    ops_shutdown();
    metro_shutdown();
    gfx_shutdown();
    backend_shutdown();
    return 0;
}
