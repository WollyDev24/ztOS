// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "zrnmetrocore.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <libgen.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_PHOTOS 1024
#define THUMB_SIZE 240
#define VIEW_MAX_DIM 1920

enum { PAGE_GRID = 0, PAGE_VIEW = 1 };
enum {
	ACT_OPEN = 1,
	ACT_PREV,
	ACT_NEXT,
	ACT_ASK_DELETE,
	ACT_CONFIRM_DELETE,
	ACT_CANCEL_MENU,
	ACT_REFRESH,
};

struct photo_item {
	char path[PATH_MAX];
	char name[NAME_MAX + 1];
	time_t mtime;
	dev_t dev;
	ino_t ino;
	cairo_surface_t *thumb;
	bool thumb_failed;
};

static struct photo_item photos[MAX_PHOTOS];
static int n_photos;
static int cur_idx;
static int view_idx = -1;
static cairo_surface_t *view_surf;
static int view_orig_w, view_orig_h;
static bool view_failed;
static bool delete_menu;
static char grid_title[128] = "photos";
static char single_dir[PATH_MAX];
static bool single_dir_mode;

/* swipe tracking for PAGE_VIEW */
static bool swipe_active;
static int swipe_id;
static double swipe_x0, swipe_y0, swipe_x;

static bool is_image_ext(const char *name) {
	const char *dot = strrchr(name, '.');
	if (!dot) return false;
	static const char *const exts[] = {
		".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp",
		".tif", ".tiff", ".svg", ".ppm", ".pgm", NULL
	};
	for (int i = 0; exts[i]; i++) {
		if (strcasecmp(dot, exts[i]) == 0) return true;
	}
	return false;
}

static int photo_cmp(const void *a, const void *b) {
	const struct photo_item *x = a, *y = b;
	if (x->mtime != y->mtime) return (y->mtime > x->mtime) ? 1 : -1;
	return strcasecmp(x->name, y->name);
}

static cairo_surface_t *pixbuf_to_cairo(GdkPixbuf *pb) {
	if (!pb) return NULL;
	int w = gdk_pixbuf_get_width(pb);
	int h = gdk_pixbuf_get_height(pb);
	int n_ch = gdk_pixbuf_get_n_channels(pb);
	int src_stride = gdk_pixbuf_get_rowstride(pb);
	const guchar *src = gdk_pixbuf_get_pixels(pb);

	cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(surf);
		return NULL;
	}
	cairo_surface_flush(surf);
	unsigned char *dst = cairo_image_surface_get_data(surf);
	int dst_stride = cairo_image_surface_get_stride(surf);

	for (int y = 0; y < h; y++) {
		const guchar *s = src + y * src_stride;
		uint32_t *d = (uint32_t *)(dst + y * dst_stride);
		if (n_ch == 4) {
			for (int x = 0; x < w; x++) {
				unsigned r = s[0], g = s[1], b = s[2], a = s[3];
				if (a == 0) {
					d[x] = 0;
				} else if (a == 255) {
					d[x] = (0xffu << 24) | (r << 16) | (g << 8) | b;
				} else {
					r = (r * a + 127) / 255;
					g = (g * a + 127) / 255;
					b = (b * a + 127) / 255;
					d[x] = (a << 24) | (r << 16) | (g << 8) | b;
				}
				s += 4;
			}
		} else if (n_ch == 3) {
			for (int x = 0; x < w; x++) {
				d[x] = (0xffu << 24) | ((unsigned)s[0] << 16) | ((unsigned)s[1] << 8) | s[2];
				s += 3;
			}
		}
	}
	cairo_surface_mark_dirty(surf);
	return surf;
}

static void add_photo_file(const char *path, const char *name, const struct stat *st, bool force) {
	if (n_photos >= MAX_PHOTOS) return;
	if (!force && !is_image_ext(name)) return;
	for (int i = 0; i < n_photos; i++) {
		if (photos[i].dev == st->st_dev && photos[i].ino == st->st_ino) return;
	}
	struct photo_item *p = &photos[n_photos++];
	memset(p, 0, sizeof(*p));
	snprintf(p->path, sizeof(p->path), "%s", path);
	snprintf(p->name, sizeof(p->name), "%s", name);
	p->mtime = st->st_mtime;
	p->dev = st->st_dev;
	p->ino = st->st_ino;
}

static void scan_dir_depth(const char *dir_path, int depth) {
	DIR *dir = opendir(dir_path);
	if (!dir) return;
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL && n_photos < MAX_PHOTOS) {
		if (ent->d_name[0] == '.') continue;
		char full[PATH_MAX];
		snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
		struct stat st;
		if (stat(full, &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth > 0) scan_dir_depth(full, depth - 1);
		} else if (S_ISREG(st.st_mode)) {
			add_photo_file(full, ent->d_name, &st, false);
		}
	}
	closedir(dir);
}

static void clear_photos(void) {
	for (int i = 0; i < n_photos; i++) {
		if (photos[i].thumb) {
			cairo_surface_destroy(photos[i].thumb);
			photos[i].thumb = NULL;
		}
	}
	n_photos = 0;
	if (view_surf) {
		cairo_surface_destroy(view_surf);
		view_surf = NULL;
	}
	view_idx = -1;
	view_failed = false;
}

static void load_library(const char *select_path) {
	clear_photos();
	if (single_dir_mode) {
		scan_dir_depth(single_dir, 0);
	} else {
		const char *home = getenv("HOME");
		if (!home) home = ".";
		char p1[PATH_MAX], p2[PATH_MAX], p3[PATH_MAX];
		snprintf(p1, sizeof(p1), "%s/Pictures/ztCamera", home);
		snprintf(p2, sizeof(p2), "%s/Pictures", home);
		snprintf(p3, sizeof(p3), "%s/Downloads", home);
		scan_dir_depth(p1, 2);
		scan_dir_depth(p2, 2);
		scan_dir_depth(p3, 2);
	}
	if (select_path && select_path[0]) {
		struct stat st;
		if (stat(select_path, &st) == 0 && S_ISREG(st.st_mode)) {
			const char *slash = strrchr(select_path, '/');
			add_photo_file(select_path, slash ? slash + 1 : select_path, &st, true);
		}
	}
	if (n_photos > 1) {
		qsort(photos, (size_t)n_photos, sizeof(photos[0]), photo_cmp);
	}
	cur_idx = 0;
	if (select_path && select_path[0]) {
		struct stat target;
		if (stat(select_path, &target) == 0) {
			for (int i = 0; i < n_photos; i++) {
				if (photos[i].dev == target.st_dev && photos[i].ino == target.st_ino) {
					cur_idx = i;
					break;
				}
			}
		}
	}
}

static bool load_one_thumb(int idx) {
	struct photo_item *p = &photos[idx];
	if (p->thumb || p->thumb_failed) return false;

	int orig_w = 0, orig_h = 0;
	GdkPixbufFormat *fmt = gdk_pixbuf_get_file_info(p->path, &orig_w, &orig_h);
	GdkPixbuf *pb = NULL;
	if (fmt && orig_w > 0 && orig_h > 0) {
		int sw, sh;
		if (orig_w < orig_h) {
			sw = THUMB_SIZE;
			sh = (int)((double)orig_h * THUMB_SIZE / orig_w + 0.5);
		} else {
			sh = THUMB_SIZE;
			sw = (int)((double)orig_w * THUMB_SIZE / orig_h + 0.5);
		}
		if (sw < THUMB_SIZE) sw = THUMB_SIZE;
		if (sh < THUMB_SIZE) sh = THUMB_SIZE;
		pb = gdk_pixbuf_new_from_file_at_scale(p->path, sw, sh, FALSE, NULL);
	} else {
		pb = gdk_pixbuf_new_from_file_at_scale(p->path, THUMB_SIZE, THUMB_SIZE, TRUE, NULL);
	}
	if (!pb) {
		p->thumb_failed = true;
		return true;
	}
	GdkPixbuf *rot = gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	pb = rot ? rot : pb;

	int w = gdk_pixbuf_get_width(pb);
	int h = gdk_pixbuf_get_height(pb);
	int side = w < h ? w : h;
	int ox = (w - side) / 2;
	int oy = (h - side) / 2;
	GdkPixbuf *crop = gdk_pixbuf_new_subpixbuf(pb, ox, oy, side, side);
	GdkPixbuf *scaled = (side != THUMB_SIZE && crop)
		? gdk_pixbuf_scale_simple(crop, THUMB_SIZE, THUMB_SIZE, GDK_INTERP_BILINEAR)
		: NULL;
	cairo_surface_t *surf = pixbuf_to_cairo(scaled ? scaled : (crop ? crop : pb));
	if (scaled) g_object_unref(scaled);
	if (crop) g_object_unref(crop);
	g_object_unref(pb);

	if (surf) p->thumb = surf;
	else p->thumb_failed = true;
	return true;
}

static void thumb_step(void) {
	if (zmc.page != PAGE_GRID) {
		zmc_busy(false);
		zmc_on_frame(NULL);
		return;
	}
	int done = 0;
	for (int i = 0; i < n_photos && done < 4; i++) {
		if (!photos[i].thumb && !photos[i].thumb_failed) {
			load_one_thumb(i);
			done++;
		}
	}
	bool more = false;
	for (int i = 0; i < n_photos; i++) {
		if (!photos[i].thumb && !photos[i].thumb_failed) {
			more = true;
			break;
		}
	}
	if (done > 0) zmc_redraw();
	if (!more) {
		zmc_busy(false);
		zmc_on_frame(NULL);
	}
}

static void start_thumb_loader(void) {
	for (int i = 0; i < n_photos; i++) {
		if (!photos[i].thumb && !photos[i].thumb_failed) {
			zmc_busy(true);
			zmc_on_frame(thumb_step);
			return;
		}
	}
	zmc_busy(false);
	zmc_on_frame(NULL);
}

static void ensure_view_loaded(void) {
	if (cur_idx < 0 || cur_idx >= n_photos) return;
	if (view_idx == cur_idx && (view_surf || view_failed)) return;

	if (view_surf) {
		cairo_surface_destroy(view_surf);
		view_surf = NULL;
	}
	view_idx = cur_idx;
	view_failed = false;
	view_orig_w = 0;
	view_orig_h = 0;

	const char *path = photos[cur_idx].path;
	gdk_pixbuf_get_file_info(path, &view_orig_w, &view_orig_h);

	GdkPixbuf *pb = NULL;
	if (view_orig_w > VIEW_MAX_DIM || view_orig_h > VIEW_MAX_DIM) {
		pb = gdk_pixbuf_new_from_file_at_scale(path, VIEW_MAX_DIM, VIEW_MAX_DIM, TRUE, NULL);
	} else {
		pb = gdk_pixbuf_new_from_file(path, NULL);
	}
	if (!pb) {
		view_failed = true;
		return;
	}
	GdkPixbuf *rot = gdk_pixbuf_apply_embedded_orientation(pb);
	if (rot) {
		g_object_unref(pb);
		pb = rot;
	}
	if (view_orig_w == 0 || view_orig_h == 0) {
		view_orig_w = gdk_pixbuf_get_width(pb);
		view_orig_h = gdk_pixbuf_get_height(pb);
	}
	view_surf = pixbuf_to_cairo(pb);
	g_object_unref(pb);
	if (!view_surf) view_failed = true;
}

static double render_grid(cairo_t *cr) {
	double y = zmc_header(cr, grid_title);
	double pad = 16;
	double gap = 6;
	int cols = zmc_landscape() ? 5 : 3;

	if (n_photos == 0) {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x222222 : 0xdddddd);
		y = zmc_text(cr, "No photos yet", "Segoe UI", 24, pad, y + 20, zmc.width - 2 * pad);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		y = zmc_text(cr, "Take a photo with Camera or open an image from Files.",
			"Segoe UI", 16, pad, y + 8, zmc.width - 2 * pad);
		return y + 40;
	}

	double cell = floor((zmc.width - 2 * pad - (cols - 1) * gap) / cols);
	for (int i = 0; i < n_photos; i++) {
		int col = i % cols;
		int row = i / cols;
		double x = pad + col * (cell + gap);
		double cy = y + row * (cell + gap);

		if (photos[i].thumb) {
			zmc_picture(cr, photos[i].thumb, x, cy, cell);
		} else {
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe4e4e4 : 0x222222);
			cairo_rectangle(cr, x, cy, cell, cell);
			cairo_fill(cr);
		}
		zmc_add_hit(x, cy, cell, cell, ACT_OPEN, i);
	}

	int rows = (n_photos + cols - 1) / cols;
	return y + rows * (cell + gap) + 24;
}

static double render_view(cairo_t *cr) {
	if (cur_idx < 0 || cur_idx >= n_photos) {
		double y = zmc_header(cr, "photo");
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		zmc_text(cr, "No image selected.", "Segoe UI", 18, 16, y + 16, zmc.width - 32);
		return zmc.height;
	}

	ensure_view_loaded();
	double top = zmc_header_h() + 4;
	double bar_h = 92;
	double pad = 12;
	double avail_w = zmc.width - 2 * pad;
	double avail_h = zmc.height - top - bar_h - 28;
	if (avail_h < 80) avail_h = 80;

	/* caption line at top */
	char info[256];
	if (view_orig_w > 0 && view_orig_h > 0) {
		snprintf(info, sizeof(info), "%d / %d  ·  %s  (%dx%d)",
			cur_idx + 1, n_photos, photos[cur_idx].name, view_orig_w, view_orig_h);
	} else {
		snprintf(info, sizeof(info), "%d / %d  ·  %s",
			cur_idx + 1, n_photos, photos[cur_idx].name);
	}
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x555555 : 0xaaaaaa);
	zmc_text_line(cr, info, "Segoe UI", 14, 16, 16, zmc.width - 32);

	if (view_surf) {
		int sw = cairo_image_surface_get_width(view_surf);
		int sh = cairo_image_surface_get_height(view_surf);
		double scale = fmin(avail_w / sw, avail_h / sh);
		double dw = sw * scale;
		double dh = sh * scale;
		double dx = (zmc.width - dw) / 2.0;
		double dy = top + (avail_h - dh) / 2.0;

		cairo_save(cr);
		cairo_translate(cr, dx, dy);
		cairo_scale(cr, scale, scale);
		cairo_set_source_surface(cr, view_surf, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		zmc_text_centred(cr, "Cannot decode image", "Segoe UI", 18,
			zmc.width / 2.0, top + avail_h / 2.0);
	}

	double btn_y = zmc.height - bar_h + 14;
	double cx = zmc.width / 2.0;
	if (n_photos > 1) {
		zmc_round_button(cr, cx - 96, btn_y, "<", "prev", ACT_PREV, 0);
		zmc_round_button(cr, cx + 96, btn_y, ">", "next", ACT_NEXT, 0);
	}
	zmc_round_button(cr, cx, btn_y, "×", "delete", ACT_ASK_DELETE, 0);

	if (delete_menu) {
		static const char *const items[] = { "delete photo", "cancel" };
		zmc_menu(cr, zmc.height - 150, items, 2, ACT_CONFIRM_DELETE, ACT_CANCEL_MENU);
	}

	return zmc.height;
}

static double render(cairo_t *cr, int page) {
	if (page == PAGE_VIEW) return render_view(cr);
	return render_grid(cr);
}

static void delete_current_photo(void) {
	if (cur_idx < 0 || cur_idx >= n_photos) return;
	if (unlink(photos[cur_idx].path) != 0) return;

	if (photos[cur_idx].thumb) cairo_surface_destroy(photos[cur_idx].thumb);
	for (int i = cur_idx; i < n_photos - 1; i++) {
		photos[i] = photos[i + 1];
	}
	n_photos--;
	if (view_surf) {
		cairo_surface_destroy(view_surf);
		view_surf = NULL;
	}
	view_idx = -1;
	view_failed = false;

	if (n_photos == 0) {
		cur_idx = 0;
		zmc_go(PAGE_GRID, -1);
	} else if (cur_idx >= n_photos) {
		cur_idx = n_photos - 1;
	}
}

static void activate(int action, int arg) {
	switch (action) {
	case ACT_OPEN:
		if (arg >= 0 && arg < n_photos) {
			cur_idx = arg;
			delete_menu = false;
			zmc_busy(false);
			zmc_on_frame(NULL);
			zmc_go(PAGE_VIEW, 1);
		}
		break;
	case ACT_PREV:
		if (n_photos > 1) {
			cur_idx = (cur_idx - 1 + n_photos) % n_photos;
			delete_menu = false;
		}
		break;
	case ACT_NEXT:
		if (n_photos > 1) {
			cur_idx = (cur_idx + 1) % n_photos;
			delete_menu = false;
		}
		break;
	case ACT_ASK_DELETE:
		delete_menu = true;
		break;
	case ACT_CONFIRM_DELETE:
		delete_menu = false;
		if (arg == 0) delete_current_photo();
		break;
	case ACT_CANCEL_MENU:
		delete_menu = false;
		break;
	case ACT_REFRESH:
		load_library(NULL);
		start_thumb_loader();
		break;
	}
}

static void arrived(int page) {
	if (page == PAGE_GRID) start_thumb_loader();
}

static bool back(void) {
	if (delete_menu) {
		delete_menu = false;
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_VIEW) {
		zmc_go(PAGE_GRID, -1);
		return true;
	}
	return false;
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	(void)time;
	if (zmc.page != PAGE_VIEW || delete_menu || n_photos <= 1) return false;

	if (phase == 0) {
		if (y >= zmc_header_h() && y < zmc.height - 96) {
			swipe_active = true;
			swipe_id = id;
			swipe_x0 = swipe_x = x;
			swipe_y0 = y;
			return true;
		}
		return false;
	}
	if (!swipe_active || id != swipe_id) return false;
	if (phase == 1) {
		swipe_x = x;
		return true;
	}
	if (phase == 2) {
		double dx = x - swipe_x0;
		double dy = y - swipe_y0;
		swipe_active = false;
		if (fabs(dx) > 60 && fabs(dx) > fabs(dy) * 1.2) {
			cur_idx = (dx > 0)
				? (cur_idx - 1 + n_photos) % n_photos
				: (cur_idx + 1) % n_photos;
			zmc_redraw();
		}
		return true;
	}
	swipe_active = false;
	return true;
}

static const struct zmc_app app = {
	.app_id = "ztgallery",
	.title = "Gallery",
	.caps = "ZTGALLERY",
	.render = render,
	.activate = activate,
	.arrived = arrived,
	.back = back,
	.touch = touch,
};

int main(int argc, char **argv) {
	char target[PATH_MAX] = "";
	int first_page = PAGE_GRID;

	if (argc > 1 && argv[1] && argv[1][0]) {
		char *uri_path = NULL;
		if (strncmp(argv[1], "file://", 7) == 0) {
			uri_path = g_filename_from_uri(argv[1], NULL, NULL);
		}
		const char *raw = uri_path ? uri_path : argv[1];
		if (!realpath(raw, target)) {
			snprintf(target, sizeof(target), "%s", raw);
		}
		if (uri_path) g_free(uri_path);

		char tmp[PATH_MAX];
		snprintf(tmp, sizeof(tmp), "%s", target);
		char *dir = dirname(tmp);
		snprintf(single_dir, sizeof(single_dir), "%s", dir);
		single_dir_mode = true;

		char tmp2[PATH_MAX];
		snprintf(tmp2, sizeof(tmp2), "%s", single_dir);
		const char *base = basename(tmp2);
		if (base && base[0] && strcmp(base, "/") != 0) {
			snprintf(grid_title, sizeof(grid_title), "%s", base);
		}
		first_page = PAGE_VIEW;
	}

	load_library(target);
	if (first_page == PAGE_GRID) start_thumb_loader();

	int rc = zmc_run(&app, first_page);
	clear_photos();
	return rc;
}
