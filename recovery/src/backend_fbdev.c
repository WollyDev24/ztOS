// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static void fb_diag_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fb_diag_log(const char *fmt, ...) {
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

#define MAX_EVDEVS 24
#define EV_QUEUE_SZ 128

#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, arr) ((arr[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

typedef struct {
    int fd;
    bool is_touch;
    bool has_mt;
    bool has_keys;
    int abs_min_x, abs_max_x;
    int abs_min_y, abs_max_y;
    /* Current MT slot/contact state */
    int slot;
    bool down;
    bool pending_down;
    bool pending_move;
    bool pending_up;
    int raw_x, raw_y;
    int proto_a_count;
} EvDev;

typedef enum {
    PIX_VINFO = 0,
    PIX_BGRA8888,
    PIX_ABGR8888,
} FbPixMode;

static struct {
    int fb_fd;
    uint8_t *fb_map;
    size_t fb_map_len;
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    int fb_w;
    int fb_h;
    int page;
    bool double_buf;
    FbPixMode pix_mode;

    EvDev devs[MAX_EVDEVS];
    int n_devs;

    InputEvent q[EV_QUEUE_SZ];
    int q_head;
    int q_tail;
} g_fb = { .fb_fd = -1 };

uint32_t backend_millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

void backend_sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

static void q_push(const InputEvent *ev) {
    int next = (g_fb.q_tail + 1) % EV_QUEUE_SZ;
    if (next == g_fb.q_head) {
        g_fb.q_head = (g_fb.q_head + 1) % EV_QUEUE_SZ;
    }
    g_fb.q[g_fb.q_tail] = *ev;
    g_fb.q_tail = next;
}

static int map_axis(int val, int amin, int amax, int out_max) {
    if (amax <= amin) return 0;
    long long num = (long long)(val - amin) * (long long)(out_max - 1);
    long long den = (long long)(amax - amin);
    int res = (int)(num / den);
    if (res < 0) res = 0;
    if (res >= out_max) res = out_max - 1;
    return res;
}

static void open_evdevs(void) {
    g_fb.n_devs = 0;
    for (int i = 0; i < 32 && g_fb.n_devs < MAX_EVDEVS; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        unsigned long evbits[NBITS(EV_MAX)] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0) {
            close(fd);
            continue;
        }

        bool is_touch = false;
        bool has_mt = false;
        bool has_keys = false;
        int min_x = 0, max_x = g_fb.fb_w - 1;
        int min_y = 0, max_y = g_fb.fb_h - 1;

        if (TEST_BIT(EV_ABS, evbits)) {
            unsigned long absbits[NBITS(ABS_MAX)] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) >= 0) {
                struct input_absinfo ai;
                if (TEST_BIT(ABS_MT_POSITION_X, absbits) && TEST_BIT(ABS_MT_POSITION_Y, absbits)) {
                    is_touch = true;
                    has_mt = true;
                    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0) {
                        min_x = ai.minimum; max_x = ai.maximum;
                    }
                    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0) {
                        min_y = ai.minimum; max_y = ai.maximum;
                    }
                } else if (TEST_BIT(ABS_X, absbits) && TEST_BIT(ABS_Y, absbits)) {
                    is_touch = true;
                    if (ioctl(fd, EVIOCGABS(ABS_X), &ai) == 0) {
                        min_x = ai.minimum; max_x = ai.maximum;
                    }
                    if (ioctl(fd, EVIOCGABS(ABS_Y), &ai) == 0) {
                        min_y = ai.minimum; max_y = ai.maximum;
                    }
                }
            }
        }

        if (TEST_BIT(EV_KEY, evbits)) {
            unsigned long keybits[NBITS(KEY_MAX)] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) >= 0) {
                if (TEST_BIT(KEY_POWER, keybits) ||
                    TEST_BIT(KEY_VOLUMEUP, keybits) ||
                    TEST_BIT(KEY_VOLUMEDOWN, keybits) ||
                    TEST_BIT(KEY_HOME, keybits) ||
                    TEST_BIT(KEY_BACK, keybits)) {
                    has_keys = true;
                }
            }
        }

        if (!is_touch && !has_keys) {
            close(fd);
            continue;
        }

        EvDev *d = &g_fb.devs[g_fb.n_devs++];
        memset(d, 0, sizeof(*d));
        d->fd = fd;
        d->is_touch = is_touch;
        d->has_mt = has_mt;
        d->has_keys = has_keys;
        d->abs_min_x = min_x;
        d->abs_max_x = max_x;
        d->abs_min_y = min_y;
        d->abs_max_y = max_y;
    }
}

static FbPixMode detect_minui_pix_mode(char *prop_out, size_t cap) {
    prop_out[0] = '\0';
    FILE *fp = popen("getprop ro.minui.pixel_format 2>/dev/null", "r");
    if (fp) {
        if (fgets(prop_out, (int)cap, fp)) {
            size_t n = strlen(prop_out);
            while (n > 0 && (prop_out[n - 1] == '\n' || prop_out[n - 1] == '\r' || prop_out[n - 1] == ' ')) {
                prop_out[--n] = '\0';
            }
        }
        pclose(fp);
    }
    if (strcmp(prop_out, "ABGR_8888") == 0 ||
        strcmp(prop_out, "RGBA_8888") == 0 ||
        strcmp(prop_out, "RGBX_8888") == 0) {
        return PIX_ABGR8888;
    }
    if (strcmp(prop_out, "BGRA_8888") == 0 ||
        strcmp(prop_out, "ARGB_8888") == 0) {
        return PIX_BGRA8888;
    }
    return PIX_VINFO;
}

bool backend_init(int w_hint, int h_hint, bool headless, const char *mock_root) {
    (void)w_hint;
    (void)h_hint;
    (void)headless;
    (void)mock_root;

    const char *fb_paths[] = { "/dev/graphics/fb0", "/dev/fb0" };
    for (int attempt = 0; attempt < 30 && g_fb.fb_fd < 0; attempt++) {
        for (int i = 0; i < 2; i++) {
            g_fb.fb_fd = open(fb_paths[i], O_RDWR | O_CLOEXEC);
            if (g_fb.fb_fd >= 0) break;
        }
        if (g_fb.fb_fd < 0) backend_sleep_ms(100);
    }
    if (g_fb.fb_fd < 0) {
        fb_diag_log("cannot open framebuffer: %s", strerror(errno));
        return false;
    }

    if (ioctl(g_fb.fb_fd, FBIOGET_VSCREENINFO, &g_fb.vinfo) < 0 ||
        ioctl(g_fb.fb_fd, FBIOGET_FSCREENINFO, &g_fb.finfo) < 0) {
        fb_diag_log("fb ioctl failed: %s", strerror(errno));
        close(g_fb.fb_fd);
        g_fb.fb_fd = -1;
        return false;
    }

    /* Try enabling double buffering if driver booted with single-height yres_virtual */
    if (g_fb.vinfo.yres_virtual < g_fb.vinfo.yres * 2) {
        struct fb_var_screeninfo try_v = g_fb.vinfo;
        try_v.yres_virtual = try_v.yres * 2;
        try_v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
        if (ioctl(g_fb.fb_fd, FBIOPUT_VSCREENINFO, &try_v) == 0) {
            (void)ioctl(g_fb.fb_fd, FBIOGET_VSCREENINFO, &g_fb.vinfo);
            (void)ioctl(g_fb.fb_fd, FBIOGET_FSCREENINFO, &g_fb.finfo);
        } else {
            (void)ioctl(g_fb.fb_fd, FBIOGET_VSCREENINFO, &g_fb.vinfo);
        }
    }

    g_fb.fb_w = (int)g_fb.vinfo.xres;
    g_fb.fb_h = (int)g_fb.vinfo.yres;
    g_fb.fb_map_len = g_fb.finfo.smem_len;
    if (g_fb.fb_map_len == 0) {
        g_fb.fb_map_len = (size_t)g_fb.finfo.line_length * g_fb.vinfo.yres_virtual;
    }

    g_fb.fb_map = mmap(NULL, g_fb.fb_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, g_fb.fb_fd, 0);
    if (g_fb.fb_map == MAP_FAILED) {
        g_fb.fb_map = NULL;
        fb_diag_log("fb mmap failed: %s", strerror(errno));
        close(g_fb.fb_fd);
        g_fb.fb_fd = -1;
        return false;
    }

    g_fb.double_buf = (g_fb.vinfo.yres_virtual >= g_fb.vinfo.yres * 2) &&
                      ((size_t)g_fb.finfo.line_length * g_fb.vinfo.yres * 2 <= g_fb.fb_map_len);
    g_fb.page = 0;

    char minui_fmt[64];
    g_fb.pix_mode = detect_minui_pix_mode(minui_fmt, sizeof(minui_fmt));

    /* Unblank display before first frame */
    int unblank_rc = ioctl(g_fb.fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);

    open_evdevs();
    fb_diag_log("fb=%dx%d (virt=%dx%d bpp=%u line=%u rgb=%u/%u/%u db=%d unblank=%d minui=%s mode=%d) evdevs=%d",
                g_fb.fb_w, g_fb.fb_h, (int)g_fb.vinfo.xres_virtual, (int)g_fb.vinfo.yres_virtual,
                g_fb.vinfo.bits_per_pixel, g_fb.finfo.line_length,
                g_fb.vinfo.red.offset, g_fb.vinfo.green.offset, g_fb.vinfo.blue.offset,
                g_fb.double_buf ? 1 : 0, unblank_rc, minui_fmt[0] ? minui_fmt : "unset", (int)g_fb.pix_mode,
                g_fb.n_devs);
    return true;
}

void backend_release_for_exec(void) {
    for (int i = 0; i < g_fb.n_devs; i++) {
        if (g_fb.devs[i].fd >= 0) {
            close(g_fb.devs[i].fd);
            g_fb.devs[i].fd = -1;
        }
    }
    g_fb.n_devs = 0;
    if (g_fb.fb_map && g_fb.fb_map != MAP_FAILED) {
        munmap(g_fb.fb_map, g_fb.fb_map_len);
        g_fb.fb_map = NULL;
    }
    if (g_fb.fb_fd >= 0) {
        close(g_fb.fb_fd);
        g_fb.fb_fd = -1;
    }
}

void backend_shutdown(void) {
    backend_release_for_exec();
}

int backend_fb_width(void) { return g_fb.fb_w; }
int backend_fb_height(void) { return g_fb.fb_h; }

static inline uint32_t pack_channel(uint8_t c, const struct fb_bitfield *bf) {
    if (bf->length == 0) return 0;
    uint32_t v = c >> (8 - bf->length);
    return v << bf->offset;
}

static void fb_pan_page(int target_page, int cw, int ch, int bpp, uint8_t *dst_base) {
    /* Always call FBIOPAN_DISPLAY — Exynos DECON DSI command-mode panels only
     * commit the framebuffer to the OLED panel inside decon_pan_display(). */
    static bool logged_pan = false;
    if (g_fb.double_buf) {
        g_fb.vinfo.yoffset = (uint32_t)(target_page * g_fb.fb_h);
        int rc = ioctl(g_fb.fb_fd, FBIOPAN_DISPLAY, &g_fb.vinfo);
        if (!logged_pan) {
            fb_diag_log("first pan (db): target=%d yoffset=%u rc=%d errno=%d",
                        target_page, g_fb.vinfo.yoffset, rc, rc < 0 ? errno : 0);
            logged_pan = true;
        }
        if (rc == 0) {
            g_fb.page = target_page;
        } else {
            g_fb.double_buf = false;
            if (target_page != 0) {
                for (int y = 0; y < ch; y++) {
                    memcpy(g_fb.fb_map + (size_t)y * g_fb.finfo.line_length,
                           dst_base + (size_t)y * g_fb.finfo.line_length,
                           (size_t)cw * (size_t)(bpp / 8));
                }
            }
            g_fb.vinfo.yoffset = 0;
            (void)ioctl(g_fb.fb_fd, FBIOPAN_DISPLAY, &g_fb.vinfo);
        }
    } else {
        g_fb.vinfo.yoffset = 0;
        int rc = ioctl(g_fb.fb_fd, FBIOPAN_DISPLAY, &g_fb.vinfo);
        if (!logged_pan) {
            fb_diag_log("first pan (sb): yoffset=0 rc=%d errno=%d", rc, rc < 0 ? errno : 0);
            logged_pan = true;
        }
    }
}

void backend_present(const uint32_t *argb32, int w, int h) {
    if (!g_fb.fb_map || !argb32) return;
    int cw = w < g_fb.fb_w ? w : g_fb.fb_w;
    int ch = h < g_fb.fb_h ? h : g_fb.fb_h;
    int target_page = g_fb.double_buf ? (1 - g_fb.page) : 0;
    size_t y_off = (size_t)target_page * (size_t)g_fb.fb_h * (size_t)g_fb.finfo.line_length;
    uint8_t *dst_base = g_fb.fb_map + y_off;

    int bpp = (int)g_fb.vinfo.bits_per_pixel;
    if (bpp == 32) {
        bool fast_bgra = (g_fb.pix_mode == PIX_BGRA8888) ||
                         (g_fb.pix_mode == PIX_VINFO &&
                          g_fb.vinfo.red.offset == 16 &&
                          g_fb.vinfo.green.offset == 8 &&
                          g_fb.vinfo.blue.offset == 0);
        for (int y = 0; y < ch; y++) {
            const uint32_t *src = argb32 + (size_t)y * (size_t)w;
            uint32_t *dst = (uint32_t *)(dst_base + (size_t)y * g_fb.finfo.line_length);
            if (g_fb.pix_mode == PIX_ABGR8888) {
                for (int x = 0; x < cw; x++) {
                    uint32_t p = src[x];
                    /* Convert 0xAARRGGBB -> 0xAABBGGRR (bytes R,G,B,A in memory) */
                    dst[x] = (p & 0xFF00FF00u) | ((p & 0x000000FFu) << 16) | ((p & 0x00FF0000u) >> 16);
                }
            } else if (fast_bgra) {
                memcpy(dst, src, (size_t)cw * 4);
            } else {
                for (int x = 0; x < cw; x++) {
                    uint32_t p = src[x];
                    uint8_t a = (uint8_t)(p >> 24);
                    uint8_t r = (uint8_t)(p >> 16);
                    uint8_t g = (uint8_t)(p >> 8);
                    uint8_t b = (uint8_t)p;
                    dst[x] = pack_channel(r, &g_fb.vinfo.red) |
                             pack_channel(g, &g_fb.vinfo.green) |
                             pack_channel(b, &g_fb.vinfo.blue) |
                             pack_channel(a, &g_fb.vinfo.transp);
                }
            }
        }
    } else if (bpp == 16) {
        for (int y = 0; y < ch; y++) {
            const uint32_t *src = argb32 + (size_t)y * (size_t)w;
            uint16_t *dst = (uint16_t *)(dst_base + (size_t)y * g_fb.finfo.line_length);
            for (int x = 0; x < cw; x++) {
                uint32_t p = src[x];
                uint8_t r = (uint8_t)(p >> 16);
                uint8_t g = (uint8_t)(p >> 8);
                uint8_t b = (uint8_t)p;
                dst[x] = (uint16_t)(pack_channel(r, &g_fb.vinfo.red) |
                                    pack_channel(g, &g_fb.vinfo.green) |
                                    pack_channel(b, &g_fb.vinfo.blue));
            }
        }
    }

    fb_pan_page(target_page, cw, ch, bpp, dst_base);
}

void backend_present_rgba(const uint8_t *rgba, int w, int h, int stride) {
    if (!g_fb.fb_map || !rgba) return;
    int cw = w < g_fb.fb_w ? w : g_fb.fb_w;
    int ch = h < g_fb.fb_h ? h : g_fb.fb_h;
    int target_page = g_fb.double_buf ? (1 - g_fb.page) : 0;
    size_t y_off = (size_t)target_page * (size_t)g_fb.fb_h * (size_t)g_fb.finfo.line_length;
    uint8_t *dst_base = g_fb.fb_map + y_off;

    int bpp = (int)g_fb.vinfo.bits_per_pixel;
    if (bpp == 32) {
        bool fast_abgr = (g_fb.pix_mode == PIX_ABGR8888);
        bool fast_bgra = (g_fb.pix_mode == PIX_BGRA8888) ||
                         (g_fb.pix_mode == PIX_VINFO &&
                          g_fb.vinfo.red.offset == 16 &&
                          g_fb.vinfo.green.offset == 8 &&
                          g_fb.vinfo.blue.offset == 0);
        for (int y = 0; y < ch; y++) {
            const uint8_t *src = rgba + (size_t)y * (size_t)stride;
            uint32_t *dst = (uint32_t *)(dst_base + (size_t)y * g_fb.finfo.line_length);
            if (fast_abgr) {
                memcpy(dst, src, (size_t)cw * 4);
            } else if (fast_bgra) {
                for (int x = 0; x < cw; x++) {
                    uint32_t r = src[x * 4 + 0];
                    uint32_t g = src[x * 4 + 1];
                    uint32_t b = src[x * 4 + 2];
                    uint32_t a = src[x * 4 + 3];
                    dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
                }
            } else {
                for (int x = 0; x < cw; x++) {
                    uint8_t r = src[x * 4 + 0];
                    uint8_t g = src[x * 4 + 1];
                    uint8_t b = src[x * 4 + 2];
                    uint8_t a = src[x * 4 + 3];
                    dst[x] = pack_channel(r, &g_fb.vinfo.red) |
                             pack_channel(g, &g_fb.vinfo.green) |
                             pack_channel(b, &g_fb.vinfo.blue) |
                             pack_channel(a, &g_fb.vinfo.transp);
                }
            }
        }
    } else if (bpp == 16) {
        for (int y = 0; y < ch; y++) {
            const uint8_t *src = rgba + (size_t)y * (size_t)stride;
            uint16_t *dst = (uint16_t *)(dst_base + (size_t)y * g_fb.finfo.line_length);
            for (int x = 0; x < cw; x++) {
                dst[x] = (uint16_t)(pack_channel(src[x * 4 + 0], &g_fb.vinfo.red) |
                                    pack_channel(src[x * 4 + 1], &g_fb.vinfo.green) |
                                    pack_channel(src[x * 4 + 2], &g_fb.vinfo.blue));
            }
        }
    }

    fb_pan_page(target_page, cw, ch, bpp, dst_base);
}

static ZtKeyCode translate_key(int code) {
    switch (code) {
    case KEY_BACK:
    case KEY_ESC:        return ZT_KEY_BACK;
    case KEY_HOME:
    case KEY_HOMEPAGE:   return ZT_KEY_HOME;
    case KEY_VOLUMEUP:   return ZT_KEY_VOL_UP;
    case KEY_VOLUMEDOWN: return ZT_KEY_VOL_DOWN;
    case KEY_POWER:      return ZT_KEY_POWER;
    case KEY_UP:         return ZT_KEY_UP;
    case KEY_DOWN:       return ZT_KEY_DOWN;
    case KEY_LEFT:       return ZT_KEY_LEFT;
    case KEY_RIGHT:      return ZT_KEY_RIGHT;
    case KEY_ENTER:      return ZT_KEY_ENTER;
    default:             return ZT_KEY_NONE;
    }
}

static void pump_evdev(void) {
    uint32_t now = backend_millis();
    for (int i = 0; i < g_fb.n_devs; i++) {
        EvDev *d = &g_fb.devs[i];
        if (d->fd < 0) continue;
        struct input_event evs[64];
        ssize_t n = read(d->fd, evs, sizeof(evs));
        if (n <= 0) continue;
        int count = (int)(n / (ssize_t)sizeof(struct input_event));
        for (int k = 0; k < count; k++) {
            struct input_event *ie = &evs[k];
            if (ie->type == EV_ABS && d->is_touch) {
                if (ie->code == ABS_MT_SLOT) {
                    d->slot = ie->value;
                } else if (d->slot == 0) {
                    if (ie->code == ABS_MT_TRACKING_ID) {
                        if (ie->value >= 0) {
                            if (!d->down) d->pending_down = true;
                            d->down = true;
                        } else {
                            if (d->down) d->pending_up = true;
                            d->down = false;
                        }
                    } else if (ie->code == ABS_MT_POSITION_X || (!d->has_mt && ie->code == ABS_X)) {
                        d->raw_x = ie->value;
                        if (d->down) d->pending_move = true;
                    } else if (ie->code == ABS_MT_POSITION_Y || (!d->has_mt && ie->code == ABS_Y)) {
                        d->raw_y = ie->value;
                        if (d->down) d->pending_move = true;
                    }
                }
            } else if (ie->type == EV_KEY) {
                if (ie->code == BTN_TOUCH && d->is_touch && !d->has_mt) {
                    if (ie->value) {
                        if (!d->down) d->pending_down = true;
                        d->down = true;
                    } else {
                        if (d->down) d->pending_up = true;
                        d->down = false;
                    }
                } else {
                    ZtKeyCode zkey = translate_key(ie->code);
                    if (zkey != ZT_KEY_NONE && ie->value != 2) {
                        InputEvent out = {
                            .type = ie->value ? EV_KEY_DOWN : EV_KEY_UP,
                            .key = zkey,
                            .time_ms = now,
                        };
                        q_push(&out);
                    }
                }
            } else if (ie->type == EV_SYN && ie->code == SYN_MT_REPORT && d->is_touch) {
                /* Protocol A contact report */
                if (d->proto_a_count == 0) {
                    if (!d->down) d->pending_down = true;
                    d->down = true;
                }
                d->proto_a_count++;
            } else if (ie->type == EV_SYN && ie->code == SYN_REPORT && d->is_touch) {
                int sx = map_axis(d->raw_x, d->abs_min_x, d->abs_max_x, g_fb.fb_w);
                int sy = map_axis(d->raw_y, d->abs_min_y, d->abs_max_y, g_fb.fb_h);
                if (d->pending_down) {
                    InputEvent out = { .type = EV_TOUCH_DOWN, .x = sx, .y = sy, .time_ms = now };
                    q_push(&out);
                } else if (d->pending_move && d->down) {
                    InputEvent out = { .type = EV_TOUCH_MOVE, .x = sx, .y = sy, .time_ms = now };
                    q_push(&out);
                }
                if (d->pending_up) {
                    InputEvent out = { .type = EV_TOUCH_UP, .x = sx, .y = sy, .time_ms = now };
                    q_push(&out);
                }
                d->pending_down = false;
                d->pending_move = false;
                d->pending_up = false;
                d->proto_a_count = 0;
            }
        }
    }
}

bool backend_poll_event(InputEvent *out) {
    if (g_fb.q_head == g_fb.q_tail) {
        pump_evdev();
    }
    if (g_fb.q_head == g_fb.q_tail) return false;
    *out = g_fb.q[g_fb.q_head];
    g_fb.q_head = (g_fb.q_head + 1) % EV_QUEUE_SZ;
    return true;
}

static bool read_str(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return true;
}

void backend_battery_info(int *pct, bool *charging) {
    int p = -1;
    bool chg = false;
    char buf[64];

    if (read_str("/sys/class/power_supply/battery/capacity", buf, sizeof(buf))) {
        p = atoi(buf);
        if (read_str("/sys/class/power_supply/battery/status", buf, sizeof(buf))) {
            chg = (strcasecmp(buf, "Charging") == 0 || strcasecmp(buf, "Full") == 0);
        }
    } else {
        DIR *dir = opendir("/sys/class/power_supply");
        if (dir) {
            struct dirent *de;
            while ((de = readdir(dir)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char tp[256];
                snprintf(tp, sizeof(tp), "/sys/class/power_supply/%s/type", de->d_name);
                if (!read_str(tp, buf, sizeof(buf)) || strcasecmp(buf, "Battery") != 0) continue;
                snprintf(tp, sizeof(tp), "/sys/class/power_supply/%s/capacity", de->d_name);
                if (read_str(tp, buf, sizeof(buf))) p = atoi(buf);
                snprintf(tp, sizeof(tp), "/sys/class/power_supply/%s/status", de->d_name);
                if (read_str(tp, buf, sizeof(buf))) {
                    chg = (strcasecmp(buf, "Charging") == 0 || strcasecmp(buf, "Full") == 0);
                }
                break;
            }
            closedir(dir);
        }
    }

    if (pct) *pct = p;
    if (charging) *charging = chg;
}

void backend_haptic(int ms) {
    if (ms <= 0) return;
    if (ms > 120) ms = 120;
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", ms);

    int fd = open("/sys/class/timed_output/vibrator/enable", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, buf, strlen(buf));
        close(fd);
        return;
    }

    fd = open("/sys/class/leds/vibrator/duration", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, buf, strlen(buf));
        close(fd);
        fd = open("/sys/class/leds/vibrator/activate", O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            (void)write(fd, "1", 1);
            close(fd);
        }
    }
}

bool backend_is_sim(void) { return false; }
bool backend_is_headless(void) { return false; }
const char *backend_mock_root(void) { return NULL; }
