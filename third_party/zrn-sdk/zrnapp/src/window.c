/**
 * zrnapp - window.c
 * A Wayland window (xdg-shell, wl_shm or EGL) for a root, and the event loop of the app.
 */

#include "zrnapp.h"
#include <zrnui/platform.h>

#ifdef ZRNAPP_HAVE_WAYLAND

#include "app_id.h"
#include "egl_window.h"
#include "shell_theme.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"

typedef struct buffer {
	struct wl_buffer* buffer;
	uint8_t* data;
	size_t size;
	bool b_busy;
} buffer_t;

typedef struct window {
	struct wl_display* display;
	struct wl_registry* registry;
	struct wl_compositor* compositor;
	struct wl_shm* shm;
	struct xdg_wm_base* wm_base;
	struct wl_seat* seat;
	struct wl_pointer* pointer;
	struct wl_keyboard* keyboard;
	struct wl_touch* touch;
	struct wl_surface* surface;
	struct xdg_surface* xdg_surface;
	struct xdg_toplevel* toplevel;
	/** The fractional scaling (wp_viewporter + wp_fractional_scale_v1) when the compositor has it and the scale is fractional. */
	struct wp_viewporter* viewporter;
	struct wp_fractional_scale_manager_v1* scale_manager;
	struct wp_viewport* viewport;
	struct wp_fractional_scale_v1* fractional;
	buffer_t buffers[2];
	/** The OpenGL ES 2 renderer when the window has one: no wl_shm buffers then. */
	zrnapp_gl_t* gl;
	int buf_w, buf_h;
	Zid root;
	int scale;    /* the integer buffer scale: the ceiling of fscale while the fractional one goes through the viewport */
	float fscale; /* the real scale: device pixels per logical pixel, fractional through the viewport */
	float env_scale; /* ZRNAPP_SCALE when set: the override that wins over the preferred_scale of the compositor, 0 otherwise */
	/** The UI scale: the shell's preferred_scale, or ZRNAPP_SCALE as the debug override; the layout grid is the window divided by it. */
	float ui_scale;
	int width, height; /* logical */
	int pending_w, pending_h;
	bool b_configured;
	bool b_closed;
	struct xkb_context* xkb;
	struct xkb_keymap* keymap;
	struct xkb_state* xkb_state;
	int repeat_key; /* evdev key held, 0 none */
	float repeat_timer;
	bool b_repeating;
	/** The repeat of the compositor (wl_keyboard.repeat_info): the wait before the first repeat and between two, in ms; no interval is no repeat. */
	float repeat_delay, repeat_interval;
	/** The ZKey that the press of an evdev key sent, so that its release sends the same one whatever the modifiers are by then. */
	ZKey pressed_key[256];
	int touch_id;
	/** The shell's theme: an inotify on the directory of its config file (it is renamed over, so the file itself is not watched), -1 when not followed. */
	int theme_fd;
	char theme_path[512];
	/** The text box that has the keyboard now, Z_INVALID_ID when none; the bottom of it last told to the shell. */
	Zid osk_focus;
	/** Frames put on the screen so far: the animations stand still until the first two are out (the first paints are the slow
	 * ones, fonts and shaders warming up, and the page's entrance would be over before anyone sees it). */
	int frames_shown;
	/** ZTMETRO_ENTER_MS: when the shell uncovers this window after Start has turned away (CLOCK_MONOTONIC ms, 32 bits);
	 * the animations wait for it too, so the page's entrance is seen, not played behind the cover. 0 when not launched so. */
	uint32_t enter_at;
	int osk_told;
	/** The shell's own word on its keyboard ($XDG_RUNTIME_DIR/ztmetro-osk): an inotify on the runtime directory (-1 when not followed), the last height it gave while shown (0 none yet: the estimate from the config stands in), the inset applied now. */
	int osk_fd;
	char osk_path[300];
	float osk_real;
	float osk_applied;
	/** The frame callback of the last frame shown (wl_surface.frame): no new frame is drawn until the compositor
	 * says it showed the last one, so frames go out at the pace of the screen and none is drawn to be thrown away. */
	struct wl_callback* frame_cb;
	double frame_cb_at;
	/** ZRNAPP_NO_FRAME_CALLBACK: the old pacing (a frame every turn of the loop), for comparison. */
	bool b_no_frame_cb;
	/** ZRNUI_FRAME_LOG: a line per frame on stderr (the times of tick, paint and swap, what the renderer did). */
	bool b_frame_log;
	double last_frame_at;
	double tick_ms;
} window_t;

static ZInputPaneCallback g_pane_callback;
static void* g_pane_data;

static ZWindowTickCallback g_tick_callback;
static void* g_tick_data;

void Zwindow_on_input_pane(const ZInputPaneCallback callback, void* const user_data) {
	g_pane_callback = callback;
	g_pane_data = user_data;
}

void Zwindow_on_tick(const ZWindowTickCallback callback, void* const user_data) {
	g_tick_callback = callback;
	g_tick_data = user_data;
}

static window_t* g_window;
/** The last position of the pointer or the finger: a button or a lift carries no position of its own. */
static float g_px, g_py;

/* ---- buffers ---- */

static void buffer_release(void* data, struct wl_buffer* b) { (void)b; ((buffer_t*)data)->b_busy = false; }
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void buffers_free(window_t* const w) {
	for (int i = 0; i < 2; i++) {
		if (w->buffers[i].buffer) wl_buffer_destroy(w->buffers[i].buffer);
		if (w->buffers[i].data) munmap(w->buffers[i].data, w->buffers[i].size);
		memset(&w->buffers[i], 0, sizeof w->buffers[i]);
	}
}

/** One wl_shm buffer of the size, in a memfd of its own. false (nothing left behind) when the system or the compositor refuses. */
static bool buffer_make(buffer_t* const b, struct wl_shm* const shm, const int pw, const int ph) {
	const size_t size = (size_t)pw * (size_t)ph * 4;
	const int fd = memfd_create("zrnui", MFD_CLOEXEC);
	if (fd < 0) return false;
	if (ftruncate(fd, (off_t)size) < 0) { close(fd); return false; }
	void* const data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) { close(fd); return false; }
	struct wl_shm_pool* const pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	close(fd);
	if (!pool) { munmap(data, size); return false; }
	b->buffer = wl_shm_pool_create_buffer(pool, 0, pw, ph, pw * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	if (!b->buffer) { munmap(data, size); return false; }
	wl_buffer_add_listener(b->buffer, &buffer_listener, b);
	b->data = (uint8_t*)data;
	b->size = size;
	return true;
}

static bool buffers_make(window_t* const w, const int pw, const int ph) {
	buffers_free(w);
	w->buf_w = w->buf_h = 0; /* a failed attempt leaves no size behind that the next frame would trust */
	for (int i = 0; i < 2; i++) {
		if (buffer_make(&w->buffers[i], w->shm, pw, ph)) continue;
		buffers_free(w);
		Zreport_error(Z_ERROR_IO, "cannot create the wl_shm buffers of the window");
		return false;
	}
	w->buf_w = pw;
	w->buf_h = ph;
	return true;
}

static double now_ms(void);

static void frame_done(void* const d, struct wl_callback* const cb, const uint32_t time) {
	const auto w = (window_t*)d;
	(void)time;
	wl_callback_destroy(cb);
	if (w->frame_cb == cb) w->frame_cb = nullptr;
}
static const struct wl_callback_listener frame_listener = { .done = frame_done };

/* One frame on the GPU: painted only when something changed, then swapped; not while the compositor has not shown the last one. */
static void present_gl(window_t* const w) {
	const int pw = (int)((float)w->width * w->fscale + 0.5f), ph = (int)((float)w->height * w->fscale + 0.5f);
	if (w->frame_cb) {
		/* a compositor that hides the window (the screen off) sends no done: after 50 ms the frame goes out anyway, so a
		 * compositor that never sends it costs smoothness, not the app */
		if (now_ms() - w->frame_cb_at < 50.0) return;
		wl_callback_destroy(w->frame_cb);
		w->frame_cb = nullptr;
	}
	const double t0 = w->b_frame_log ? now_ms() : 0;
	const double tl = t0;
	if (!zrnapp_gl_paint(w->gl, w->root, pw, ph)) return;
	const double t1 = w->b_frame_log ? now_ms() : 0;
	if (!w->b_no_frame_cb) {
		w->frame_cb = wl_surface_frame(w->surface);
		wl_callback_add_listener(w->frame_cb, &frame_listener, w);
		w->frame_cb_at = now_ms();
	}
	zrnapp_gl_swap(w->gl);
	w->frames_shown++;
	if (!w->b_frame_log) return;
	const double t2 = now_ms();
	ZRenderStats st;
	Zrender_take_stats(&st);
	fprintf(stderr, "zrnui-frame dt=%.1f tick=%.2f paint=%.2f swap=%.2f draws=%u quads=%u glyphs=%u images=%u upKB=%u layers=%u/%u raster=%.1f layerms=%.1f alloc=%.1f bd=%u bdms=%.2f by=%s\n",
		w->last_frame_at > 0 ? t0 - w->last_frame_at : 0.0, w->tick_ms, t1 - tl, t2 - t1, st.draws, st.quads, st.glyph_uploads,
		st.image_uploads, st.upload_kb, st.layer_paints, st.layer_draws, (double)st.raster_ms, (double)st.layer_ms, (double)st.alloc_ms, st.backdrop_passes, (double)st.backdrop_ms, st.layout_by ? st.layout_by : "-");
	w->last_frame_at = t0;
}

/** @param b_force a commit is due although nothing changed: the first one, and the one the compositor waits for after a configure */
static void present(window_t* const w, const bool b_force) {
	ZFrame f = {};
	if (w->gl) { present_gl(w); return; }
	buffer_t* b = nullptr;
	int i, x, y;
	const int pw = (int)((float)w->width * w->fscale + 0.5f), ph = (int)((float)w->height * w->fscale + 0.5f);
	bool b_forced = b_force;
	if (pw != w->buf_w || ph != w->buf_h) {
		if (!buffers_make(w, pw, ph)) return;
		w->buffers[0].b_busy = w->buffers[1].b_busy = false;
		b_forced = true; /* blank buffers */
	}
	/* nothing new to show: no copy and no commit (the compositor keeps the last buffer) */
	if (!b_forced && !Zroot_needs_render(w->root)) return;
	for (i = 0; i < 2; i++) if (!w->buffers[i].b_busy) { b = &w->buffers[i]; break; }
	if (!b) return; /* both still with the compositor: next round */
	/* Zroot_render says whether it drew something new; the frame is filled either way, and is not when the root is gone or memory is out */
	const bool b_changed = Zroot_render(w->root, &f);
	if (!f.pixels || (!b_changed && !b_forced)) return;
	for (y = 0; y < ph && y < f.height; y++) {
		const uint8_t* src = f.pixels + (size_t)y * (size_t)f.stride;
		uint8_t* const dst = b->data + (size_t)y * (size_t)pw * 4;
		for (x = 0; x < pw && x < f.width; x++) {
			dst[x * 4 + 0] = src[x * 4 + 2];
			dst[x * 4 + 1] = src[x * 4 + 1];
			dst[x * 4 + 2] = src[x * 4 + 0];
			dst[x * 4 + 3] = 255;
		}
	}
	b->b_busy = true;
	wl_surface_attach(w->surface, b->buffer, 0, 0);
	wl_surface_damage_buffer(w->surface, 0, 0, pw, ph);
	wl_surface_commit(w->surface);
	w->frames_shown++;
}

/* ---- the theme of the shell ---- */

/** Gives the root the theme and the accent the shell's config file says; what it does not say stays as it is. */
static void theme_apply(window_t* const w) {
	zrnapp_shell_theme_t t;
	zrnapp_shell_theme_read(w->theme_path, &t);
	if (t.b_has_theme) Zroot_set_theme(w->root, t.theme);
	if (t.b_has_accent) Zroot_set_accent_color(w->root, t.accent);
	Zset_frosted_diffusion_enabled(t.b_frost);
}

/** Reads the theme once and watches the directory of the file for the shell writing it again. */
static void theme_follow(window_t* const w) {
	w->theme_fd = -1;
	if (!zrnapp_shell_theme_path(w->theme_path, sizeof w->theme_path)) return;
	/* the first one is the theme the app opens in: no cross-fade from the default */
	const ZAnimations animations = Zroot_get_animations(w->root);
	Zroot_set_animations(w->root, Z_ANIMATIONS_OFF);
	theme_apply(w);
	Zroot_set_animations(w->root, animations);
	char dir[sizeof w->theme_path];
	snprintf(dir, sizeof dir, "%s", w->theme_path);
	char* const slash = strrchr(dir, '/');
	if (!slash) return;
	if (slash == dir) slash[1] = '\0';
	else *slash = '\0';
	w->theme_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (w->theme_fd < 0) return;
	if (inotify_add_watch(w->theme_fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE) < 0) {
		close(w->theme_fd);
		w->theme_fd = -1;
	}
}

/** Drains the inotify events; the theme is read again when one is about the config file. */
static void theme_events(window_t* const w) {
	const char* const slash = strrchr(w->theme_path, '/');
	const char* const name = slash ? slash + 1 : w->theme_path;
	alignas(struct inotify_event) char buffer[4096];
	bool b_changed = false;
	for (;;) {
		const ssize_t n = read(w->theme_fd, buffer, sizeof buffer);
		if (n <= 0) break;
		for (ssize_t at = 0; at < n;) {
			const struct inotify_event* const ev = (const struct inotify_event*)(buffer + at);
			if (ev->len > 0 && strcmp(ev->name, name) == 0) b_changed = true;
			at += (ssize_t)sizeof *ev + ev->len;
		}
	}
	if (b_changed) theme_apply(w);
}

/* ---- the keyboard (InputPane) ---- */

/** A line down the control pipe of the shell ($XDG_RUNTIME_DIR/ztmetro.ctl), as ZrnMetroCore's apps ask for the keyboard. */
static void osk_tell(const char* const line) {
	const char* const runtime = getenv("XDG_RUNTIME_DIR");
	char path[300];
	if (!runtime) return;
	snprintf(path, sizeof path, "%s/ztmetro.ctl", runtime);
	const int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	if (write(fd, line, strlen(line)) < 0) {}
	close(fd);
}

static bool is_text_box(const Zid e) {
	return Zelement_is_a(e, Z_CLASS_TEXT_BOX) || Zelement_is_a(e, Z_CLASS_PASSWORD_BOX) || Zelement_is_a(e, Z_CLASS_AUTO_SUGGEST_BOX);
}

/** The bottom of an element in the window: its bounds, up the parents. */
static float bottom_in_window(Zid e) {
	const ZRect own = Zelement_get_bounds(e);
	float y = own.y + own.height;
	for (e = Zelement_get_parent(e); e != Z_INVALID_ID; e = Zelement_get_parent(e)) y += Zelement_get_bounds(e).y;
	return y;
}

/** The height to give the root: what the shell last published, else the estimate from its config. */
static float osk_height(window_t* const w) {
	if (w->osk_real > 0) return w->osk_real;
	zrnapp_shell_theme_t t;
	if (!w->theme_path[0]) zrnapp_shell_theme_path(w->theme_path, sizeof w->theme_path);
	zrnapp_shell_theme_read(w->theme_path, &t);
	return t.keyboard_height;
}

static void osk_apply(window_t* const w, const float height) {
	w->osk_applied = height;
	Zroot_set_input_pane_height(w->root, height);
	if (g_pane_callback) g_pane_callback(height, g_pane_data);
}

/** Reads the shell's file; while a text box has the keyboard, a new height is applied at once. */
static void osk_file_read(window_t* const w) {
	float h;
	bool b_visible;
	if (!zrnapp_shell_osk_read(w->osk_path, &h, &b_visible) || !b_visible || h <= 0) return;
	w->osk_real = h;
	if (w->osk_focus != Z_INVALID_ID && h != w->osk_applied) {
		osk_apply(w, h);
		w->osk_told = -1;	/* the box moved: tell the shell its bottom again */
	}
}

/** Watches the runtime directory for the shell renaming its keyboard file over (no polling). */
static void osk_file_follow(window_t* const w) {
	w->osk_fd = -1;
	if (!zrnapp_shell_osk_path(w->osk_path, sizeof w->osk_path)) return;
	osk_file_read(w);
	const char* const runtime = getenv("XDG_RUNTIME_DIR");
	w->osk_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (w->osk_fd < 0) return;
	if (inotify_add_watch(w->osk_fd, runtime, IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
		close(w->osk_fd);
		w->osk_fd = -1;
	}
}

static void osk_file_events(window_t* const w) {
	alignas(struct inotify_event) char buffer[4096];
	bool b_changed = false;
	for (;;) {
		const ssize_t n = read(w->osk_fd, buffer, sizeof buffer);
		if (n <= 0) break;
		for (ssize_t at = 0; at < n;) {
			const struct inotify_event* const ev = (const struct inotify_event*)(buffer + at);
			if (ev->len > 0 && strcmp(ev->name, "ztmetro-osk") == 0) b_changed = true;
			at += (ssize_t)sizeof *ev + ev->len;
		}
	}
	if (b_changed) osk_file_read(w);
}

/** Follows the focus: a text box gets the shell's keyboard and the root shrinks above it; leaving it puts the keyboard away. */
static void osk_follow(window_t* const w) {
	const Zid focus = Zroot_get_focus(w->root);
	const Zid box = focus != Z_INVALID_ID && is_text_box(focus) ? focus : Z_INVALID_ID;
	if (box == Z_INVALID_ID) {
		if (w->osk_focus == Z_INVALID_ID) return;
		w->osk_focus = Z_INVALID_ID;
		w->osk_told = -1;
		osk_tell("osk hide\n");
		osk_apply(w, 0);
		return;
	}
	const bool b_new = w->osk_focus == Z_INVALID_ID;
	w->osk_focus = box;
	if (b_new) osk_apply(w, osk_height(w));
	/* where the box ends after the root shrank: above the keyboard, so the shell lifts nothing */
	Zroot_update_layout(w->root);
	const int bottom = (int)(bottom_in_window(box) + 0.5f);
	if (!b_new && bottom == w->osk_told) return;
	w->osk_told = bottom;
	char line[48];
	/* "resize": this window shrinks its root above the keyboard itself, so the shell must not lift it as well */
	snprintf(line, sizeof line, "osk show %d resize\n", bottom);
	osk_tell(line);
}

/* ---- scaling ---- */

/** Adopts a scale: the UI scale itself (the layout grid is the window divided by it, and
 * Zroot_set_scale is what the painter multiplies by); the buffer is drawn at the integer
 * ceiling, a fractional one goes through the viewport (the buffer of the ceiling squeezed
 * into the logical size, the compositor samples it at its own factor); without a viewport
 * only the integer scale works. The scale belongs to the shell: preferred_scale, or ZRNAPP_SCALE as a debug override. */
static void apply_scale(window_t* const w, const float fscale) {
	w->fscale = fscale;
	w->scale = (int)fscale;
	if ((float)w->scale < fscale) w->scale++;
	if (w->viewport) wp_viewport_set_destination(w->viewport, w->width, w->height);
	else w->fscale = (float)w->scale; /* the compositor has no wp_viewporter: only the integer scale works */
	if (!w->viewport && w->scale > 1 && w->surface) wl_surface_set_buffer_scale(w->surface, w->scale);
	/* the density is what fills the buffer: the preferred_scale of the shell. The logical size
	 * the shell gives already has its scale applied (a 1080p phone at 2.65 shows 407 x 837),
	 * so the UI scale stays 1 and the layout grid is the logical size itself; the env
	 * overrides it only as a debug override */
	if (w->env_scale > 0) w->ui_scale = w->env_scale;
	else w->ui_scale = 1.0f;
	Zroot_set_density(w->root, w->fscale);
	Zroot_set_scale(w->root, w->ui_scale);
	Zroot_invalidate(w->root); /* the buffers of the new size are blank */
}

static float scale_of_env(const char* const env) {
	const float f = env && *env ? strtof(env, nullptr) : 0.0f;
	return f > 0 ? f : 0.0f;
}

static void preferred_scale(void* const d, struct wp_fractional_scale_v1* s, const uint32_t scale) {
	const auto w = (window_t*)d;
	const float f = (float)scale / 120.0f; /* in 1/120 of a scale of 1: 180 is 1.5 */
	(void)s;
	/* the compositor owns the scale of a mobile shell; the environment only overrides it */
	if (w->env_scale <= 0 && f > 0 && f != w->fscale) apply_scale(w, f);
}

static const struct wp_fractional_scale_v1_listener fractional_listener = { preferred_scale };

/* ---- xdg-shell ---- */

static void wm_ping(void* d, struct xdg_wm_base* b, const uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_base_listener = { .ping = wm_ping };

static void surface_configure(void* const d, struct xdg_surface* s, const uint32_t serial) {
	const auto w = (window_t*)d;
	xdg_surface_ack_configure(s, serial);
	if (w->pending_w > 0 && w->pending_h > 0 && (w->pending_w != w->width || w->pending_h != w->height)) {
		w->width = w->pending_w;
		w->height = w->pending_h;
		Zroot_set_size(w->root, w->width, w->height);
	}
	w->b_configured = true;
	if (w->viewport) wp_viewport_set_destination(w->viewport, w->width, w->height); /* the logical size of the resize */
	Zroot_set_scale(w->root, w->ui_scale);
	Zroot_set_density(w->root, w->fscale);
	present(w, true);
}
static const struct xdg_surface_listener xdg_surface_listener = { .configure = surface_configure };

static void toplevel_configure(void* const d, struct xdg_toplevel* t, const int32_t w_, const int32_t h_, struct wl_array* states) {
	const auto w = (window_t*)d;
	(void)t; (void)states;
	w->pending_w = w_;
	w->pending_h = h_;
}
static void toplevel_close(void* d, struct xdg_toplevel* t) { (void)t; ((window_t*)d)->b_closed = true; }
static const struct xdg_toplevel_listener toplevel_listener = { .configure = toplevel_configure, .close = toplevel_close };

/* ---- pointer and touch ---- */

static void ptr_enter(void* const d, struct wl_pointer* p, const uint32_t s, struct wl_surface* sf, const wl_fixed_t x, const wl_fixed_t y) {
	(void)p; (void)s; (void)sf;
	g_px = (float)wl_fixed_to_double(x);
	g_py = (float)wl_fixed_to_double(y);
	Zroot_inject_pointer(((window_t*)d)->root, Z_POINTER_MOVE, g_px, g_py);
}
static void ptr_leave(void* d, struct wl_pointer* p, const uint32_t s, struct wl_surface* sf) { (void)p; (void)s; (void)sf; Zroot_inject_pointer(((window_t*)d)->root, Z_POINTER_LEAVE, 0, 0); }
static void ptr_motion(void* const d, const struct wl_pointer* p, const uint32_t t, const wl_fixed_t x, const wl_fixed_t y) {
	(void)p; (void)t;
	Zroot_inject_pointer(((window_t*)d)->root, Z_POINTER_MOVE, (float)wl_fixed_to_double(x), (float)wl_fixed_to_double(y));
}
static void ptr_motion_track(void* const d, struct wl_pointer* p, const uint32_t t, const wl_fixed_t x, const wl_fixed_t y) {
	g_px = (float)wl_fixed_to_double(x);
	g_py = (float)wl_fixed_to_double(y);
	ptr_motion(d, p, t, x, y);
}
static void ptr_button(void* const d, struct wl_pointer* p, const uint32_t serial, const uint32_t t, const uint32_t button, const uint32_t state) {
	(void)p; (void)serial; (void)t;
	if (button != 0x110) return; /* BTN_LEFT */
	Zroot_inject_pointer(((window_t*)d)->root, state == WL_POINTER_BUTTON_STATE_PRESSED ? Z_POINTER_DOWN : Z_POINTER_UP, g_px, g_py);
}
static void ptr_axis(void* const d, struct wl_pointer* p, const uint32_t t, const uint32_t axis, const wl_fixed_t v) {
	(void)p; (void)t;
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) Zroot_inject_wheel(((window_t*)d)->root, (float)-wl_fixed_to_double(v) / 10.0f);
}
static void ptr_frame(void* d, struct wl_pointer* p) { (void)d; (void)p; }
static void ptr_axis_source(void* d, struct wl_pointer* p, const uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void* d, struct wl_pointer* p, const uint32_t t, const uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void* d, struct wl_pointer* p, const uint32_t a, const int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener pointer_listener = {
	.enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion_track, .button = ptr_button, .axis = ptr_axis,
	.frame = ptr_frame, .axis_source = ptr_axis_source, .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_discrete
};

static void touch_down(void* const d, struct wl_touch* t, const uint32_t serial, const uint32_t time, struct wl_surface* s, const int32_t id, const wl_fixed_t x, const wl_fixed_t y) {
	const auto w = (window_t*)d;
	(void)t; (void)serial; (void)time; (void)s;
	if (w->touch_id >= 0) return;
	w->touch_id = id;
	g_px = (float)wl_fixed_to_double(x);
	g_py = (float)wl_fixed_to_double(y);
	Zroot_inject_pointer(w->root, Z_POINTER_MOVE, g_px, g_py);
	Zroot_inject_pointer(w->root, Z_POINTER_DOWN, g_px, g_py);
}
static void touch_up(void* const d, struct wl_touch* t, const uint32_t serial, const uint32_t time, const int32_t id) {
	const auto w = (window_t*)d;
	(void)t; (void)serial; (void)time;
	if (id != w->touch_id) return;
	w->touch_id = -1;
	Zroot_inject_pointer(w->root, Z_POINTER_UP, g_px, g_py);
	Zroot_inject_pointer(w->root, Z_POINTER_LEAVE, 0, 0);
}
static void touch_motion(void* const d, struct wl_touch* t, const uint32_t time, const int32_t id, const wl_fixed_t x, const wl_fixed_t y) {
	const auto w = (window_t*)d;
	(void)t; (void)time;
	if (id != w->touch_id) return;
	g_px = (float)wl_fixed_to_double(x);
	g_py = (float)wl_fixed_to_double(y);
	Zroot_inject_pointer(w->root, Z_POINTER_MOVE, g_px, g_py);
}
static void touch_frame(void* d, struct wl_touch* t) { (void)d; (void)t; }
static void touch_cancel(void* const d, struct wl_touch* t) {
	auto w = (window_t*)d;
	(void)t;
	if (w->touch_id >= 0) Zroot_inject_pointer(w->root, Z_POINTER_UP, -1000, -1000);
	w->touch_id = -1;
}
static void touch_shape(void* d, struct wl_touch* t, const int32_t i, const wl_fixed_t a, const wl_fixed_t b) { (void)d; (void)t; (void)i; (void)a; (void)b; }
static void touch_orientation(void* d, struct wl_touch* t, const int32_t i, const wl_fixed_t o) { (void)d; (void)t; (void)i; (void)o; }
static const struct wl_touch_listener touch_listener = {
	.down = touch_down, .up = touch_up, .motion = touch_motion, .frame = touch_frame, .cancel = touch_cancel,
	.shape = touch_shape, .orientation = touch_orientation
};

/* ---- keyboard ---- */

static void kb_keymap(void* const d, struct wl_keyboard* k, const uint32_t format, const int32_t fd, const uint32_t size) {
	auto w = (window_t*)d;
	(void)k;
	if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
	char* map = (char*)mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	if (w->xkb_state) xkb_state_unref(w->xkb_state);
	if (w->keymap) xkb_keymap_unref(w->keymap);
	w->keymap = xkb_keymap_new_from_string(w->xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size);
	w->xkb_state = w->keymap ? xkb_state_new(w->keymap) : nullptr;
}
static void kb_enter(void* d, struct wl_keyboard* k, const uint32_t s, struct wl_surface* sf, struct wl_array* keys) { (void)d; (void)k; (void)s; (void)sf; (void)keys; }
static void kb_leave(void* d, struct wl_keyboard* k, const uint32_t s, struct wl_surface* sf) { (void)k; (void)s; (void)sf; ((window_t*)d)->repeat_key = 0; }

static ZKey map_key(const xkb_keysym_t sym, const bool b_ctrl) {
	switch (sym) {
		case XKB_KEY_BackSpace: return Z_KEY_BACKSPACE;
		case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: return Z_KEY_TAB;
		case XKB_KEY_Return: case XKB_KEY_KP_Enter: return Z_KEY_ENTER;
		case XKB_KEY_Escape: return Z_KEY_ESCAPE;
		case XKB_KEY_space: return Z_KEY_SPACE;
		case XKB_KEY_Page_Up: return Z_KEY_PAGE_UP;
		case XKB_KEY_Page_Down: return Z_KEY_PAGE_DOWN;
		case XKB_KEY_End: return Z_KEY_END;
		case XKB_KEY_Home: return Z_KEY_HOME;
		case XKB_KEY_Left: return Z_KEY_LEFT;
		case XKB_KEY_Up: return Z_KEY_UP;
		case XKB_KEY_Right: return Z_KEY_RIGHT;
		case XKB_KEY_Down: return Z_KEY_DOWN;
		case XKB_KEY_Delete: return Z_KEY_DELETE;
		default: break;
	}
	if (b_ctrl) {
		if (sym == XKB_KEY_a || sym == XKB_KEY_A) return Z_KEY_A;
		if (sym == XKB_KEY_c || sym == XKB_KEY_C) return Z_KEY_C;
		if (sym == XKB_KEY_v || sym == XKB_KEY_V) return Z_KEY_V;
		if (sym == XKB_KEY_x || sym == XKB_KEY_X) return Z_KEY_X;
	}
	return Z_KEY_NONE;
}

static int modifiers(window_t* const w) {
	int m = 0;
	if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= Z_MOD_SHIFT;
	if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) m |= Z_MOD_CTRL;
	if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= Z_MOD_ALT;
	return m;
}

static ZKey key_press(window_t* const w, const uint32_t evdev) {
	const xkb_keycode_t code = evdev + 8;
	const xkb_keysym_t sym = xkb_state_key_get_one_sym(w->xkb_state, code);
	const int mods = modifiers(w);
	const ZKey key = map_key(sym, (mods & Z_MOD_CTRL) != 0);
	if (key != Z_KEY_NONE) {
		const bool b_handled = Zroot_inject_key(w->root, key, mods, 1);
		/* Back on the first page of a Frame leaves the app, as on Windows Phone */
		if (key == Z_KEY_ESCAPE && !b_handled && Zelement_is_a(Zroot_get_visual(w->root), Z_CLASS_FRAME)) w->b_closed = true;
	}
	if (!(mods & (Z_MOD_CTRL | Z_MOD_ALT))) {
		char text[16];
		const int n = xkb_state_key_get_utf8(w->xkb_state, code, text, sizeof text);
		if (n > 0 && (unsigned char)text[0] >= 0x20 && text[0] != 0x7f) Zroot_inject_text(w->root, text);
	}
	return key;
}

static void kb_key(void* const d, struct wl_keyboard* k, const uint32_t serial, const uint32_t time, const uint32_t key, const uint32_t state) {
	const auto w = (window_t*)d;
	(void)k; (void)serial; (void)time;
	if (!w->xkb_state) return;
	if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		const ZKey sent = key_press(w, key);
		if (key < 256) w->pressed_key[key] = sent;
		if (w->repeat_interval > 0 && xkb_keymap_key_repeats(w->keymap, key + 8)) {
			w->repeat_key = (int)key;
			w->repeat_timer = 0;
			w->b_repeating = false;
		}
	} else {
		const ZKey kk = key < 256 ? w->pressed_key[key] : Z_KEY_NONE;
		if (key < 256) w->pressed_key[key] = Z_KEY_NONE;
		if (kk != Z_KEY_NONE) Zroot_inject_key(w->root, kk, modifiers(w), 0);
		if (w->repeat_key == (int)key) w->repeat_key = 0;
	}
}
static void kb_modifiers(void* const d, struct wl_keyboard* k, const uint32_t serial, const uint32_t depressed, const uint32_t latched, const uint32_t locked, const uint32_t group) {
	const auto w = (window_t*)d;
	(void)k; (void)serial;
	if (w->xkb_state) xkb_state_update_mask(w->xkb_state, depressed, latched, locked, 0, 0, group);
}
static void kb_repeat_info(void* const d, struct wl_keyboard* k, const int32_t rate, const int32_t delay) {
	const auto w = (window_t*)d;
	(void)k;
	w->repeat_interval = rate > 0 ? 1000.0f / (float)rate : 0.0f; /* a rate of 0 is no repeat */
	w->repeat_delay = (float)delay;
}
static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = kb_keymap, .enter = kb_enter, .leave = kb_leave, .key = kb_key, .modifiers = kb_modifiers, .repeat_info = kb_repeat_info
};

/* ---- seat and registry ---- */

static void seat_caps(void* const d, struct wl_seat* s, const uint32_t caps) {
	const auto w = (window_t*)d;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !w->pointer) { w->pointer = wl_seat_get_pointer(s); wl_pointer_add_listener(w->pointer, &pointer_listener, w); }
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !w->keyboard) { w->keyboard = wl_seat_get_keyboard(s); wl_keyboard_add_listener(w->keyboard, &keyboard_listener, w); }
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !w->touch) { w->touch = wl_seat_get_touch(s); wl_touch_add_listener(w->touch, &touch_listener, w); }
}
static void seat_name(void* d, struct wl_seat* s, const char* n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void reg_global(void* const d, struct wl_registry* r, const uint32_t name, const char* const iface, const uint32_t version) {
	const auto w = (window_t*)d;
	if (!strcmp(iface, wl_compositor_interface.name)) { if (version >= 4) w->compositor = (struct wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4); } /* wl_surface.damage_buffer needs 4 */
	else if (!strcmp(iface, wl_shm_interface.name)) w->shm = (struct wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wp_viewporter_interface.name)) w->viewporter = (struct wp_viewporter*)wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name)) w->scale_manager = (struct wp_fractional_scale_manager_v1*)wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name)) w->wm_base = (struct xdg_wm_base*)wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !w->seat) {
		w->seat = (struct wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, version < 5 ? version : 5);
		wl_seat_add_listener(w->seat, &seat_listener, w);
	}
}
static void reg_remove(void* d, struct wl_registry* r, const uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener registry_listener = { .global = reg_global, .global_remove = reg_remove };

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/** Releases what the registry and the seat gave: an object that is not destroyed stays in the connection (and in memory) of the process. */
static void window_release_globals(window_t* const w) {
	if (w->pointer) { if (wl_pointer_get_version(w->pointer) >= 3) wl_pointer_release(w->pointer); else wl_pointer_destroy(w->pointer); }
	if (w->keyboard) { if (wl_keyboard_get_version(w->keyboard) >= 3) wl_keyboard_release(w->keyboard); else wl_keyboard_destroy(w->keyboard); }
	if (w->touch) { if (wl_touch_get_version(w->touch) >= 3) wl_touch_release(w->touch); else wl_touch_destroy(w->touch); }
	if (w->seat) { if (wl_seat_get_version(w->seat) >= 5) wl_seat_release(w->seat); else wl_seat_destroy(w->seat); }
	if (w->scale_manager) wp_fractional_scale_manager_v1_destroy(w->scale_manager);
	if (w->viewporter) wp_viewporter_destroy(w->viewporter);
	if (w->wm_base) xdg_wm_base_destroy(w->wm_base);
	if (w->shm) wl_shm_destroy(w->shm);
	if (w->compositor) wl_compositor_destroy(w->compositor);
	if (w->registry) wl_registry_destroy(w->registry);
}

void Zwindow_quit(void) { if (g_window) g_window->b_closed = true; }

bool Zwindow_run_ex(const Zid root, const ZWindowOptions* const options) {
	window_t w;
	const char* scale_env = getenv("ZRNAPP_SCALE");
	double last;
	bool b_ok;
	int root_width = 0, root_height = 0;
	if (!Zroot_get_size(root, &root_width, &root_height)) { Zreport_error(Z_ERROR_INVALID_ID, "invalid root handle"); return false; }
	memset(&w, 0, sizeof w);
	w.root = root;
	/* The size of the window is not the business of the app: on a phone it is always fullscreen,
	 * the compositor gives it in the first configure (480 x 800 of the grid until then). */
	w.width = root_width > 0 ? root_width : 480;
	w.height = root_height > 0 ? root_height : 800;
	if (root_width <= 0) Zroot_set_size(root, w.width, w.height);
	w.touch_id = -1;
	w.theme_fd = -1;
	w.osk_fd = -1;
	w.osk_focus = Z_INVALID_ID;
	w.osk_told = -1;
	w.repeat_delay = 500.0f; /* until the compositor says (wl_keyboard.repeat_info, version 4) */
	w.repeat_interval = 33.0f;
	w.b_no_frame_cb = getenv("ZRNAPP_NO_FRAME_CALLBACK") != nullptr;
	{
		const char* const log = getenv("ZRNUI_FRAME_LOG");
		w.b_frame_log = log && *log && *log != '0';
	}
	w.env_scale = scale_of_env(scale_env);
	/* only the numbers now; the surface is not created yet, apply_scale runs on it after */
	w.fscale = w.env_scale > 0 ? w.env_scale : 1.0f;
	w.scale = (int)w.fscale;
	if ((float)w.scale < w.fscale) w.scale++;
	w.ui_scale = w.env_scale > 0 ? w.env_scale : 1.0f;
	w.display = wl_display_connect(nullptr);
	if (!w.display) { Zreport_error(Z_ERROR_IO, "no Wayland display (is WAYLAND_DISPLAY set?)"); return false; }
	w.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	if (!w.xkb) { Zreport_error(Z_ERROR_OUT_OF_MEMORY, "cannot create the xkb context"); wl_display_disconnect(w.display); return false; }
	w.registry = wl_display_get_registry(w.display);
	wl_registry_add_listener(w.registry, &registry_listener, &w);
	wl_display_roundtrip(w.display);
	if (!w.compositor || !w.shm || !w.wm_base) {
		Zreport_error(Z_ERROR_IO, "the compositor lacks wl_compositor (version 4), wl_shm or xdg_wm_base");
		window_release_globals(&w);
		xkb_context_unref(w.xkb);
		wl_display_disconnect(w.display);
		return false;
	}
	g_window = &w;
	xdg_wm_base_add_listener(w.wm_base, &wm_base_listener, &w);
	w.surface = wl_compositor_create_surface(w.compositor);
	if (w.viewporter && w.scale_manager && (w.env_scale <= 0 || w.env_scale != (float)w.scale)) {
		/* the viewport: a fractional scale (of the environment or, without it, the preferred_scale
		 * of the compositor, the owner of the scale on a mobile shell) goes through it */
		w.viewport = wp_viewporter_get_viewport(w.viewporter, w.surface);
		w.fractional = wp_fractional_scale_manager_v1_get_fractional_scale(w.scale_manager, w.surface);
		wp_fractional_scale_v1_add_listener(w.fractional, &fractional_listener, &w);
	}
	apply_scale(&w, w.fscale);
	w.xdg_surface = xdg_wm_base_get_xdg_surface(w.wm_base, w.surface);
	xdg_surface_add_listener(w.xdg_surface, &xdg_surface_listener, &w);
	w.toplevel = xdg_surface_get_toplevel(w.xdg_surface);
	xdg_toplevel_add_listener(w.toplevel, &toplevel_listener, &w);
	char app_id[256];
	/* the program's own id first, then the one the launcher gave (ZRNAPP_APP_ID), then the executable's name */
	const char* const own_id = options && options->app_id && *options->app_id ? options->app_id : nullptr;
	zrnapp_choose_app_id(own_id ? own_id : zrnapp_take_launcher_app_id(), zrnapp_program_path(), app_id, sizeof app_id);
	/* the title is shown to people, the app id is read by the shell: the title falls back to the app id, never the other way */
	xdg_toplevel_set_title(w.toplevel, options && options->title && *options->title ? options->title : app_id);
	xdg_toplevel_set_app_id(w.toplevel, app_id);
	/* before the first commit: no configure can arrive (and draw) while the program roundtrips on the connection */
	if (options && options->on_connect) options->on_connect(w.display, options->user_data);
	wl_surface_commit(w.surface);
	/* The GPU when asked or when it can: the software painter and wl_shm stay as the safe mode. */
	b_ok = true;
	const ZRenderer renderer = Zroot_get_renderer(root);
	if (renderer != Z_RENDERER_SOFTWARE) {
		w.gl = zrnapp_gl_create(w.display, w.surface, (int)(w.width * w.fscale + 0.5f), (int)(w.height * w.fscale + 0.5f));
		if (!w.gl && renderer == Z_RENDERER_GPU) {
			char message[300];
			snprintf(message, sizeof message, "no OpenGL ES 2 window (Z_RENDERER_GPU): %s", Zget_error_message());
			Zreport_error(Z_ERROR_IO, message);
			b_ok = false;
			w.b_closed = true;
		}
	}
	Zroot_report_presenter(root, w.gl ? "gles2" : "software", w.gl != nullptr);
	if (!options || !options->b_keep_theme) theme_follow(&w);
	osk_file_follow(&w);
	/* a first page that went into the Frame before this window existed swings in now */
	Zroot_start_intro(root);
	last = now_ms();
	if (const char* const enter = getenv("ZTMETRO_ENTER_MS")) {
		const uint32_t at = (uint32_t)strtoul(enter, nullptr, 10);
		const int32_t ahead = (int32_t)(at - (uint32_t)last);
		/* a stale or absurd stamp (an app started again by hand from a launched shell) holds nothing */
		if (ahead > 0 && ahead < 3000) w.enter_at = at;
	}
	while (!w.b_closed) {
		struct pollfd pfd[3];
		double t, dt;
		while (wl_display_prepare_read(w.display) != 0) wl_display_dispatch_pending(w.display);
		/* a full socket (a slow compositor) is not the end: the loop waits until it can be written to */
		const bool b_flush_failed = wl_display_flush(w.display) < 0;
		if (b_flush_failed && errno != EAGAIN) { wl_display_cancel_read(w.display); break; }
		pfd[0].fd = wl_display_get_fd(w.display);
		pfd[0].events = (short)(POLLIN | (b_flush_failed ? POLLOUT : 0));
		pfd[0].revents = 0;
		pfd[1].fd = w.theme_fd;	/* (a negative fd is skipped by poll) */
		pfd[1].events = POLLIN;
		pfd[1].revents = 0;
		pfd[2].fd = w.osk_fd;
		pfd[2].events = POLLIN;
		pfd[2].revents = 0;
		/* a frame waits for the done of the last one (it comes on the display fd); otherwise the loop wakes at least every 16 ms for the ticks */
		const int ready = poll(pfd, 3, w.frame_cb ? 50 : 16);
		if (ready > 0 && (pfd[0].revents & POLLIN)) {
			if (wl_display_read_events(w.display) < 0) break;
		} else {
			wl_display_cancel_read(w.display);
		}
		if (ready > 0 && w.theme_fd >= 0 && (pfd[1].revents & POLLIN)) theme_events(&w);
		if (ready > 0 && w.osk_fd >= 0 && (pfd[2].revents & POLLIN)) osk_file_events(&w);
		wl_display_dispatch_pending(w.display);
		if (!Zroot_get_size(root, nullptr, nullptr)) break;
		t = now_ms();
		dt = t - last;
		last = t;
		/* a long frame (a page built, a list laid out) does not jump the animations ahead: at most two frames of 60 Hz
		 * of animation time pass in one, so a turnstile or a fling is seen whole instead of skipping its first part */
		if (w.enter_at && (int32_t)((uint32_t)t - w.enter_at) >= 0) w.enter_at = 0;
		if (dt > 0) Zroot_tick(root, w.frames_shown < 2 || w.enter_at ? 0.0f : (float)(dt < 33.0 ? dt : 33.0));
		if (g_tick_callback) g_tick_callback((float)dt, g_tick_data);
		if (w.b_frame_log) w.tick_ms = now_ms() - t;
		if (w.repeat_key) {
			w.repeat_timer += (float)dt;
			if (!w.b_repeating && w.repeat_timer >= w.repeat_delay) { w.b_repeating = true; w.repeat_timer = 0; key_press(&w, (uint32_t)w.repeat_key); }
			else if (w.b_repeating && w.repeat_timer >= w.repeat_interval) { w.repeat_timer -= w.repeat_interval; key_press(&w, (uint32_t)w.repeat_key); }
		}
		osk_follow(&w);
		if (w.b_configured) present(&w, false);
	}
	if (w.osk_focus != Z_INVALID_ID) osk_tell("osk hide\n");
	if (w.frame_cb) wl_callback_destroy(w.frame_cb);
	g_window = nullptr;
	if (w.theme_fd >= 0) close(w.theme_fd);
	if (w.osk_fd >= 0) close(w.osk_fd);
	buffers_free(&w);
	const bool b_was_gpu = w.gl != nullptr;
	if (w.gl) zrnapp_gl_destroy(w.gl);
	Zroot_report_presenter(root, b_was_gpu ? "gles2" : "software", false);
	if (w.xkb_state) xkb_state_unref(w.xkb_state);
	if (w.keymap) xkb_keymap_unref(w.keymap);
	xkb_context_unref(w.xkb);
	xdg_toplevel_destroy(w.toplevel);
	xdg_surface_destroy(w.xdg_surface);
	if (w.fractional) wp_fractional_scale_v1_destroy(w.fractional);
	if (w.viewport) wp_viewport_destroy(w.viewport);
	wl_surface_destroy(w.surface);
	window_release_globals(&w);
	wl_display_disconnect(w.display);
	return b_ok;
}

#else

bool Zwindow_run_ex(const Zid root, const ZWindowOptions* const options) {
	(void)root; (void)options;
	Zreport_error(Z_ERROR_IO, "zrnapp was built without Wayland support (wayland-client and xkbcommon were not found)");
	return false;
}

void Zwindow_quit(void) {}

void Zwindow_on_input_pane(const ZInputPaneCallback callback, void* const user_data) { (void)callback; (void)user_data; }

void Zwindow_on_tick(const ZWindowTickCallback callback, void* const user_data) { (void)callback; (void)user_data; }

#endif

bool Zwindow_run(const Zid root, const char* const title) {
	const ZWindowOptions options = { .title = title };
	return Zwindow_run_ex(root, &options);
}

