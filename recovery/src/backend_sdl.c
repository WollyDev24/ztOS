// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct {
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    int w;
    int h;
    bool headless;
    bool mouse_down;
    char mock_root[512];
} g_sdl;

uint32_t backend_millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

void backend_sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

bool backend_init(int w_hint, int h_hint, bool headless, const char *mock_root) {
    g_sdl.w = w_hint > 0 ? w_hint : 450;
    g_sdl.h = h_hint > 0 ? h_hint : 925;
    g_sdl.headless = headless;
    g_sdl.mouse_down = false;

    if (mock_root && mock_root[0]) {
        snprintf(g_sdl.mock_root, sizeof(g_sdl.mock_root), "%s", mock_root);
    } else {
        snprintf(g_sdl.mock_root, sizeof(g_sdl.mock_root), "/tmp/ztrecovery_sim_mock");
    }

    if (headless) {
        return true;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "ztrecovery-sim: SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    g_sdl.win = SDL_CreateWindow("ztRecovery Simulator",
                                 SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 g_sdl.w, g_sdl.h, SDL_WINDOW_SHOWN);
    if (!g_sdl.win) {
        fprintf(stderr, "ztrecovery-sim: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }

    g_sdl.ren = SDL_CreateRenderer(g_sdl.win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_sdl.ren) {
        g_sdl.ren = SDL_CreateRenderer(g_sdl.win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_sdl.ren) {
        fprintf(stderr, "ztrecovery-sim: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(g_sdl.win);
        SDL_Quit();
        return false;
    }

    g_sdl.tex = SDL_CreateTexture(g_sdl.ren, SDL_PIXELFORMAT_ARGB8888,
                                  SDL_TEXTUREACCESS_STREAMING, g_sdl.w, g_sdl.h);
    if (!g_sdl.tex) {
        fprintf(stderr, "ztrecovery-sim: SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(g_sdl.ren);
        SDL_DestroyWindow(g_sdl.win);
        SDL_Quit();
        return false;
    }

    SDL_StartTextInput();
    return true;
}

void backend_release_for_exec(void) {
    backend_shutdown();
}

void backend_shutdown(void) {
    if (!g_sdl.headless) {
        if (g_sdl.tex) { SDL_DestroyTexture(g_sdl.tex); g_sdl.tex = NULL; }
        if (g_sdl.ren) { SDL_DestroyRenderer(g_sdl.ren); g_sdl.ren = NULL; }
        if (g_sdl.win) { SDL_DestroyWindow(g_sdl.win); g_sdl.win = NULL; }
        SDL_Quit();
    }
}

int backend_fb_width(void) { return g_sdl.w; }
int backend_fb_height(void) { return g_sdl.h; }

void backend_present(const uint32_t *argb32, int w, int h) {
    if (g_sdl.headless || !g_sdl.tex || !g_sdl.ren) return;
    (void)h;
    SDL_UpdateTexture(g_sdl.tex, NULL, argb32, w * (int)sizeof(uint32_t));
    SDL_RenderClear(g_sdl.ren);
    SDL_RenderCopy(g_sdl.ren, g_sdl.tex, NULL, NULL);
    SDL_RenderPresent(g_sdl.ren);
}

void backend_present_rgba(const uint8_t *rgba, int w, int h, int stride) {
    if (g_sdl.headless || !g_sdl.tex || !g_sdl.ren || !rgba) return;
    int cw = w < g_sdl.w ? w : g_sdl.w;
    int ch = h < g_sdl.h ? h : g_sdl.h;
    void *pixels = NULL;
    int pitch = 0;
    if (SDL_LockTexture(g_sdl.tex, NULL, &pixels, &pitch) == 0) {
        for (int y = 0; y < ch; y++) {
            const uint8_t *src = rgba + (size_t)y * (size_t)stride;
            uint32_t *dst = (uint32_t *)((uint8_t *)pixels + (size_t)y * (size_t)pitch);
            for (int x = 0; x < cw; x++) {
                uint32_t r = src[x * 4 + 0];
                uint32_t g = src[x * 4 + 1];
                uint32_t b = src[x * 4 + 2];
                uint32_t a = src[x * 4 + 3];
                dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        SDL_UnlockTexture(g_sdl.tex);
        SDL_RenderClear(g_sdl.ren);
        SDL_RenderCopy(g_sdl.ren, g_sdl.tex, NULL, NULL);
        SDL_RenderPresent(g_sdl.ren);
    }
}

bool backend_poll_event(InputEvent *out) {
    if (g_sdl.headless) return false;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        uint32_t now = backend_millis();
        memset(out, 0, sizeof(*out));
        switch (ev.type) {
        case SDL_QUIT:
            out->type = EV_QUIT;
            out->time_ms = now;
            return true;
        case SDL_MOUSEBUTTONDOWN:
            if (ev.button.button == SDL_BUTTON_LEFT) {
                g_sdl.mouse_down = true;
                out->type = EV_TOUCH_DOWN;
                out->x = ev.button.x;
                out->y = ev.button.y;
                out->time_ms = now;
                return true;
            }
            break;
        case SDL_MOUSEMOTION:
            if (g_sdl.mouse_down) {
                out->type = EV_TOUCH_MOVE;
                out->x = ev.motion.x;
                out->y = ev.motion.y;
                out->time_ms = now;
                return true;
            }
            break;
        case SDL_MOUSEBUTTONUP:
            if (ev.button.button == SDL_BUTTON_LEFT && g_sdl.mouse_down) {
                g_sdl.mouse_down = false;
                out->type = EV_TOUCH_UP;
                out->x = ev.button.x;
                out->y = ev.button.y;
                out->time_ms = now;
                return true;
            }
            break;
        case SDL_MOUSEWHEEL:
            out->type = EV_WHEEL;
            out->wheel_dy = ev.wheel.y;
            out->time_ms = now;
            return true;
        case SDL_TEXTINPUT:
            out->type = EV_TEXT;
            snprintf(out->text, sizeof(out->text), "%s", ev.text.text);
            out->time_ms = now;
            return true;
        case SDL_KEYDOWN:
            if (ev.key.keysym.sym == SDLK_F12) {
                out->type = EV_SCREENSHOT;
                out->time_ms = now;
                return true;
            }
            out->type = EV_KEY_DOWN;
            out->time_ms = now;
            switch (ev.key.keysym.sym) {
            case SDLK_ESCAPE:    out->key = ZT_KEY_BACK; return true;
            case SDLK_BACKSPACE: out->key = ZT_KEY_BACKSPACE; return true;
            case SDLK_HOME:      out->key = ZT_KEY_HOME; return true;
            case SDLK_UP:        out->key = ZT_KEY_VOL_UP; return true;
            case SDLK_DOWN:      out->key = ZT_KEY_VOL_DOWN; return true;
            case SDLK_LEFT:      out->key = ZT_KEY_LEFT; return true;
            case SDLK_RIGHT:     out->key = ZT_KEY_RIGHT; return true;
            case SDLK_TAB:       out->key = ZT_KEY_TAB; return true;
            case SDLK_DELETE:    out->key = ZT_KEY_DELETE; return true;
            case SDLK_p:         out->key = ZT_KEY_POWER; return true;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:  out->key = ZT_KEY_ENTER; return true;
            default: break;
            }
            break;
        default:
            break;
        }
    }
    return false;
}

void backend_battery_info(int *pct, bool *charging) {
    if (pct) *pct = 86;
    if (charging) *charging = true;
}

void backend_haptic(int ms) {
    (void)ms;
}

bool backend_is_sim(void) { return true; }
bool backend_is_headless(void) { return g_sdl.headless; }
const char *backend_mock_root(void) { return g_sdl.mock_root; }
