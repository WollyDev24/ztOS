// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <glib.h>
#include "zrnmetrocore.h"
#include "webview.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static struct webview *wv;
static char data_dir[512];
static char cookies_path[512];
static bool exporting;

static void on_exported(bool ok, void *user) {
	(void)user;
	exporting = false;
	if (ok) {
		zmc_quit();
	}
}

static void on_uri(void *user, const char *uri) {
	(void)user;
	if (!uri || exporting) return;
	if ((strncmp(uri, "https://www.youtube.com/", 24) == 0 ||
	     strncmp(uri, "https://m.youtube.com/", 22) == 0) &&
	    strstr(uri, "accounts.google.com") == NULL) {
		exporting = true;
		webview_export_cookies(wv, "https://www.youtube.com/", cookies_path, on_exported, NULL);
	}
}

static void on_ime(void *user, bool active, int caret_bottom) {
	(void)user;
	(void)caret_bottom;
	zmc_keyboard(active);
}

static double render(cairo_t *cr, int page) {
	(void)page;
	zmc_header(cr, "sign in");
	return zmc.height;
}

static void overlay(int page) {
	(void)page;
	if (!wv) return;
	int top = zmc_header_h();
	webview_composite(wv, 0, top, zmc.width, zmc.height - top);
}

static void arrived(int page) {
	(void)page;
	if (wv) return;
	int top = zmc_header_h();
	struct wv_delegate d = {
		.uri = on_uri,
		.ime = on_ime,
	};
	wv = webview_create(zmc.display, zmc.compositor, zmc.surface, data_dir, false, &d);
	if (!wv) return;
	webview_place(wv, 0, top, zmc.width, zmc.height - top, zmc.scale);
	webview_show(wv, true);
	webview_load(wv, "https://accounts.google.com/ServiceLogin?service=youtube&continue=https://www.youtube.com/");
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	if (!wv || (phase == 0 && y < zmc_header_h())) return false;
	int top = zmc_header_h();
	if (phase == 0) webview_touch_down(wv, id, x, y - top, time);
	else if (phase == 1) webview_touch_motion(wv, id, x, y - top, time);
	else if (phase == 2) webview_touch_up(wv, id, time);
	else webview_touch_cancel(wv);
	return true;
}

static void typed(const char *s) {
	if (wv) webview_key(wv, s);
}

static bool back(void) {
	if (wv && webview_can_go_back(wv)) {
		webview_back(wv);
		return true;
	}
	return false;
}

static void resized(void) {
	if (!wv) return;
	int top = zmc_header_h();
	webview_place(wv, 0, top, zmc.width, zmc.height - top, zmc.scale);
}

static void pump(void) {
	webview_pump();
}

static const struct zmc_app app = {
	.app_id = "ztyoutube-login",
	.title = "YouTube Sign In",
	.caps = "ZTYOUTUBE",
	.render = render,
	.arrived = arrived,
	.overlay = overlay,
	.touch = touch,
	.text = typed,
	.back = back,
	.resized = resized,
	.fixed = true,
};

int main(void) {
	const char *home = getenv("HOME");
	if (!home) home = ".";
	char base[512];
	snprintf(base, sizeof(base), "%s/.local/share/ztyoutube", home);
	g_mkdir_with_parents(base, 0755);
	snprintf(data_dir, sizeof(data_dir), "%s/webdata", base);
	snprintf(cookies_path, sizeof(cookies_path), "%s/cookies.txt", base);

	zmc_every(10, pump);
	int rc = zmc_run(&app, 0);
	if (wv) webview_destroy(wv);
	return rc;
}
