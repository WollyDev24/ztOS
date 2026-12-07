// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "zrnmetrocore.h"

#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define BACKEND "/usr/local/libexec/ztyoutube-backend"
#define LOGIN_HELPER "/usr/local/libexec/ztyoutube-login"
#define MAX_VIDEOS 32

enum {
	PAGE_HOME = 0,
	PAGE_SUBS = 1,
	PAGE_SEARCH = 2,
	PAGE_ACCOUNT = 3,
	PAGE_WATCH = 4,
};

enum {
	ACT_NEXT_PIVOT = 1,
	ACT_OPEN_VIDEO,
	ACT_SEARCH_FOCUS,
	ACT_DO_SEARCH,
	ACT_CODE_START,
	ACT_BROWSER_LOGIN,
	ACT_LOGOUT,
	ACT_PLAY,
	ACT_REFRESH,
};

struct video_item {
	char id[24];
	char title[256];
	char channel[128];
	char duration[32];
	char thumb_path[512];
	cairo_surface_t *thumb;
};

struct feed_list {
	struct video_item items[MAX_VIDEOS];
	int count;
	bool loaded;
	bool loading;
	char status[160];
};

enum job_kind {
	JOB_NONE = 0,
	JOB_FEED_HOME,
	JOB_FEED_SUBS,
	JOB_SEARCH,
	JOB_CODE_START,
	JOB_CODE_POLL,
	JOB_PLAY,
	JOB_AUTH_STATUS,
	JOB_BROWSER_LOGIN,
};

static struct feed_list feeds[3]; /* 0=home, 1=subs, 2=search */
static int cur_video_feed = 0;
static int cur_video_idx = -1;

static char search_query[256];
static bool search_focused;

static char auth_kind[32] = "none";
static char auth_label[128] = "Not signed in";
static char tv_code[64];
static char tv_url[128];
static char tv_msg[160];
static bool tv_polling;
static int poll_ticks;

static char watch_status[160];
static bool play_loading;

/* active async backend job */
static enum job_kind cur_job;
static pid_t job_pid = -1;
static int job_fd = -1;
static char job_buf[65536];
static size_t job_len;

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
				d[x] = (a << 24) | (((r * a + 127) / 255) << 16) |
					(((g * a + 127) / 255) << 8) | ((b * a + 127) / 255);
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

static cairo_surface_t *load_thumb_file(const char *path) {
	if (!path || !path[0]) return NULL;
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, NULL);
	if (!pb) return NULL;
	cairo_surface_t *s = pixbuf_to_cairo(pb);
	g_object_unref(pb);
	return s;
}

static void clear_feed(struct feed_list *fl) {
	for (int i = 0; i < fl->count; i++) {
		if (fl->items[i].thumb) {
			cairo_surface_destroy(fl->items[i].thumb);
			fl->items[i].thumb = NULL;
		}
	}
	fl->count = 0;
}

static void parse_videos(struct feed_list *fl, char *buf) {
	clear_feed(fl);
	char *save = NULL;
	for (char *line = strtok_r(buf, "\n", &save); line && fl->count < MAX_VIDEOS;
	     line = strtok_r(NULL, "\n", &save)) {
		char *p1 = strchr(line, '\t');
		if (!p1) continue;
		*p1++ = 0;
		char *p2 = strchr(p1, '\t');
		if (!p2) continue;
		*p2++ = 0;
		char *p3 = strchr(p2, '\t');
		if (!p3) continue;
		*p3++ = 0;
		char *p4 = strchr(p3, '\t');
		if (!p4) continue;
		*p4++ = 0;

		struct video_item *v = &fl->items[fl->count++];
		memset(v, 0, sizeof(*v));
		snprintf(v->id, sizeof(v->id), "%s", line);
		snprintf(v->title, sizeof(v->title), "%s", p1);
		snprintf(v->channel, sizeof(v->channel), "%s", p2);
		snprintf(v->duration, sizeof(v->duration), "%s", p3);
		snprintf(v->thumb_path, sizeof(v->thumb_path), "%s", p4);
		v->thumb = load_thumb_file(v->thumb_path);
	}
	fl->loaded = true;
	fl->loading = false;
	if (fl->count == 0 && !fl->status[0]) {
		snprintf(fl->status, sizeof(fl->status), "No videos found.");
	}
}

static void on_job_fd(int fd, void *data);

static void spawn_job(enum job_kind kind, const char *arg1, const char *arg2) {
	if (cur_job == JOB_FEED_HOME) feeds[0].loading = false;
	else if (cur_job == JOB_FEED_SUBS) feeds[1].loading = false;
	else if (cur_job == JOB_SEARCH) feeds[2].loading = false;
	else if (cur_job == JOB_PLAY) play_loading = false;
	cur_job = JOB_NONE;
	if (job_fd >= 0) {
		zmc_watch_fd(job_fd, NULL, NULL);
		close(job_fd);
		job_fd = -1;
	}
	if (job_pid > 0) {
		kill(job_pid, SIGTERM);
		waitpid(job_pid, NULL, 0);
		job_pid = -1;
	}
	int pfd[2];
	if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) return;

	pid_t pid = fork();
	if (pid == 0) {
		close(pfd[0]);
		dup2(pfd[1], STDOUT_FILENO);
		close(pfd[1]);
		if (kind == JOB_BROWSER_LOGIN) {
			execl(LOGIN_HELPER, LOGIN_HELPER, (char *)NULL);
		} else if (arg2) {
			execl(BACKEND, BACKEND, arg1, arg2, (char *)NULL);
		} else {
			execl(BACKEND, BACKEND, arg1, (char *)NULL);
		}
		_exit(127);
	}
	close(pfd[1]);
	if (pid < 0) {
		close(pfd[0]);
		return;
	}
	cur_job = kind;
	job_pid = pid;
	job_fd = pfd[0];
	job_len = 0;
	job_buf[0] = 0;
	zmc_watch_fd(job_fd, on_job_fd, NULL);
	zmc_busy(true);
	fprintf(stderr, "ztyoutube: spawn kind=%d pid=%d fd=%d\n", (int)kind, (int)pid, job_fd);
}

static void launch_mpv(const char *vurl, const char *aurl, const char *title) {
	pid_t pid = fork();
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR | O_CLOEXEC);
		if (null >= 0) {
			dup2(null, STDIN_FILENO);
			dup2(null, STDOUT_FILENO);
			dup2(null, STDERR_FILENO);
			close(null);
		}
		char audio_arg[4200];
		char title_arg[300];
		snprintf(title_arg, sizeof(title_arg), "--force-media-title=%s", title && title[0] ? title : "YouTube");
		if (aurl && aurl[0]) {
			snprintf(audio_arg, sizeof(audio_arg), "--audio-file=%s", aurl);
			execlp("mpv", "mpv", "--force-window=yes", "--fs", "--vo=gpu", "--hwdec=auto-safe",
				"--framedrop=vo", "--vd-lavc-threads=4", "--cache=yes", "--demuxer-max-bytes=32M",
				"--script-opts=osc-layout=bottombar,osc-seekbarstyle=bar,osc-scalefullscreen=2.2,osc-scalewindowed=2.2,osc-hidetimeout=4000,osc-timems=no",
				"--ytdl=no", title_arg, audio_arg, vurl, (char *)NULL);
		} else {
			execlp("mpv", "mpv", "--force-window=yes", "--fs", "--vo=gpu", "--hwdec=auto-safe",
				"--framedrop=vo", "--vd-lavc-threads=4", "--cache=yes", "--demuxer-max-bytes=32M",
				"--script-opts=osc-layout=bottombar,osc-seekbarstyle=bar,osc-scalefullscreen=2.2,osc-scalewindowed=2.2,osc-hidetimeout=4000,osc-timems=no",
				"--ytdl=no", title_arg, vurl, (char *)NULL);
		}
		_exit(127);
	}
}

static void finish_job(void) {
	enum job_kind done_kind = cur_job;
	cur_job = JOB_NONE;
	zmc_busy(false);

	if (job_len > 0 && job_buf[job_len - 1] == '\n') job_buf[--job_len] = 0;

	if (done_kind == JOB_AUTH_STATUS) {
		char *tab = strchr(job_buf, '\t');
		if (tab) {
			*tab++ = 0;
			snprintf(auth_kind, sizeof(auth_kind), "%s", job_buf);
			snprintf(auth_label, sizeof(auth_label), "%s", tab);
		}
		if (zmc.page == PAGE_HOME && !feeds[0].loaded && !feeds[0].loading) {
			feeds[0].loading = true;
			spawn_job(JOB_FEED_HOME, "feed", "home");
		}
	} else if (done_kind == JOB_FEED_HOME) {
		feeds[0].status[0] = 0;
		parse_videos(&feeds[0], job_buf);
	} else if (done_kind == JOB_FEED_SUBS) {
		feeds[1].status[0] = 0;
		parse_videos(&feeds[1], job_buf);
	} else if (done_kind == JOB_SEARCH) {
		feeds[2].status[0] = 0;
		parse_videos(&feeds[2], job_buf);
	} else if (done_kind == JOB_CODE_START) {
		if (strncmp(job_buf, "CODE\t", 5) == 0) {
			char *c = job_buf + 5;
			char *u = strchr(c, '\t');
			if (u) {
				*u++ = 0;
				char *e = strchr(u, '\t');
				if (e) *e = 0;
				snprintf(tv_code, sizeof(tv_code), "%s", c);
				snprintf(tv_url, sizeof(tv_url), "%s", u);
				snprintf(tv_msg, sizeof(tv_msg), "Enter code on any device, waiting...");
				tv_polling = true;
				poll_ticks = 0;
			}
		} else if (strncmp(job_buf, "ERROR\t", 6) == 0) {
			snprintf(tv_msg, sizeof(tv_msg), "%s", job_buf + 6);
			tv_polling = false;
		} else {
			snprintf(tv_msg, sizeof(tv_msg), "Failed to request code.");
			tv_polling = false;
		}
	} else if (done_kind == JOB_CODE_POLL) {
		if (strncmp(job_buf, "OK\t", 3) == 0) {
			tv_polling = false;
			tv_code[0] = 0;
			snprintf(auth_kind, sizeof(auth_kind), "oauth");
			snprintf(auth_label, sizeof(auth_label), "%s", job_buf + 3);
			snprintf(tv_msg, sizeof(tv_msg), "Signed in!");
			feeds[0].loaded = false;
			feeds[0].loading = false;
			feeds[0].status[0] = 0;
			feeds[1].loaded = false;
			feeds[1].loading = false;
			feeds[1].status[0] = 0;
		} else if (strncmp(job_buf, "ERROR\t", 6) == 0) {
			tv_polling = false;
			snprintf(tv_msg, sizeof(tv_msg), "%s", job_buf + 6);
		}
	} else if (done_kind == JOB_BROWSER_LOGIN) {
		tv_polling = false;
		tv_code[0] = 0;
		feeds[0].loaded = false;
		feeds[0].loading = false;
		feeds[0].status[0] = 0;
		feeds[1].loaded = false;
		feeds[1].loading = false;
		feeds[1].status[0] = 0;
		spawn_job(JOB_AUTH_STATUS, "auth-status", NULL);
	} else if (done_kind == JOB_PLAY) {
		play_loading = false;
		if (strncmp(job_buf, "URL\t", 4) == 0) {
			char *vurl = job_buf + 4;
			char *aurl = strchr(vurl, '\t');
			if (aurl) {
				*aurl++ = 0;
				char *title = strchr(aurl, '\t');
				if (title) *title++ = 0;
				snprintf(watch_status, sizeof(watch_status), "Playing in mpv");
				launch_mpv(vurl, aurl, title ? title : "");
			}
		} else if (strncmp(job_buf, "ERROR\t", 6) == 0) {
			snprintf(watch_status, sizeof(watch_status), "%s", job_buf + 6);
		} else {
			snprintf(watch_status, sizeof(watch_status), "Could not resolve video stream.");
		}
	}
	if (cur_job == JOB_NONE) {
		if (zmc.page == PAGE_HOME && !feeds[0].loaded && !feeds[0].loading) {
			feeds[0].loading = true;
			spawn_job(JOB_FEED_HOME, "feed", "home");
		} else if (zmc.page == PAGE_SUBS && !feeds[1].loaded && !feeds[1].loading) {
			feeds[1].loading = true;
			spawn_job(JOB_FEED_SUBS, "feed", "subs");
		}
	}
	zmc_redraw();
}

static void tick(void);

static void on_job_fd(int fd, void *data) {
	(void)fd;
	(void)data;
	tick();
}

static void tick(void) {
	if (job_fd >= 0) {
		for (;;) {
			if (job_len + 1 >= sizeof(job_buf)) break;
			ssize_t n = read(job_fd, job_buf + job_len, sizeof(job_buf) - 1 - job_len);
			if (n > 0) {
				job_len += (size_t)n;
				job_buf[job_len] = 0;
			} else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
				break;
			} else {
				zmc_watch_fd(job_fd, NULL, NULL);
				close(job_fd);
				job_fd = -1;
				break;
			}
		}
	}
	if (job_pid > 0) {
		int st = 0;
		pid_t r = waitpid(job_pid, &st, WNOHANG);
		if (r == job_pid) {
			job_pid = -1;
			if (job_fd >= 0) {
				/* drain any trailing bytes */
				ssize_t n;
				while (job_len + 1 < sizeof(job_buf) &&
				       (n = read(job_fd, job_buf + job_len, sizeof(job_buf) - 1 - job_len)) > 0) {
					job_len += (size_t)n;
					job_buf[job_len] = 0;
				}
				zmc_watch_fd(job_fd, NULL, NULL);
				close(job_fd);
				job_fd = -1;
			}
			fprintf(stderr, "ztyoutube: finish kind=%d len=%zu\n", (int)cur_job, job_len);
			finish_job();
		}
	}
	if (tv_polling && cur_job == JOB_NONE) {
		if (++poll_ticks >= 50) { /* every 5s */
			poll_ticks = 0;
			spawn_job(JOB_CODE_POLL, "auth-code-poll", NULL);
		}
	}
}

static double render_feed(cairo_t *cr, double y, int fidx) {
	struct feed_list *fl = &feeds[fidx];
	double pad = 16;
	if (fl->loading) {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		return y + 12 + zmc_text(cr, "Loading videos...", "Segoe UI", 18, pad, y + 12, zmc.width - 2 * pad) + 24;
	}
	if (fl->count == 0) {
		const char *msg = fl->status[0] ? fl->status
			: (fidx == 1 && strcmp(auth_kind, "none") == 0)
			? "Sign in on the account tab to see your subscriptions."
			: "No videos loaded.";
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		y += 12 + zmc_text(cr, msg, "Segoe UI", 17, pad, y + 12, zmc.width - 2 * pad);
		return zmc_button(cr, pad, y + 16, 150, "refresh", ACT_REFRESH, fidx) + 24;
	}

	double tw = 120, th = 68;
	double tx = pad + tw + 12;
	double avail = zmc.width - tx - pad;
	for (int i = 0; i < fl->count; i++) {
		struct video_item *v = &fl->items[i];
		if (v->thumb) {
			int sw = cairo_image_surface_get_width(v->thumb);
			int sh = cairo_image_surface_get_height(v->thumb);
			double sx = tw / sw, sy = th / sh;
			cairo_save(cr);
			cairo_rectangle(cr, pad, y, tw, th);
			cairo_clip(cr);
			cairo_translate(cr, pad, y);
			cairo_scale(cr, sx, sy);
			cairo_set_source_surface(cr, v->thumb, 0, 0);
			cairo_paint(cr);
			cairo_restore(cr);
		} else {
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe0e0e0 : 0x222222);
			cairo_rectangle(cr, pad, y, tw, th);
			cairo_fill(cr);
		}
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		zmc_text_line(cr, v->title, "Segoe UI", 16, tx, y + 4, avail);
		char meta[192];
		if (v->duration[0]) snprintf(meta, sizeof(meta), "%s  ·  %s", v->channel, v->duration);
		else snprintf(meta, sizeof(meta), "%s", v->channel);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		zmc_text_line(cr, meta, "Segoe UI", 13, tx, y + 32, avail);

		zmc_add_hit(0, y - 4, zmc.width, th + 12, ACT_OPEN_VIDEO, (fidx << 8) | i);
		y += th + 14;
	}
	return y + 20;
}

static double render(cairo_t *cr, int page) {
	double pad = 16;
	if (page == PAGE_HOME) {
		zmc.pivot_after = "search";
		double y = zmc_pivot_next(cr, "home", "subscriptions", ACT_NEXT_PIVOT, PAGE_SUBS);
		return render_feed(cr, y, 0);
	}
	if (page == PAGE_SUBS) {
		zmc.pivot_after = "account";
		double y = zmc_pivot_next(cr, "subscriptions", "search", ACT_NEXT_PIVOT, PAGE_SEARCH);
		return render_feed(cr, y, 1);
	}
	if (page == PAGE_SEARCH) {
		zmc.pivot_after = "home";
		double y = zmc_pivot_next(cr, "search", "account", ACT_NEXT_PIVOT, PAGE_ACCOUNT);
		y = zmc_textbox(cr, y, "search youtube", search_query, search_focused, ACT_SEARCH_FOCUS, 0);
		y = zmc_button(cr, pad, y + 6, 150, "search", ACT_DO_SEARCH, 0) + 12;
		if (feeds[2].loaded || feeds[2].loading) {
			return render_feed(cr, y, 2);
		}
		return y + 20;
	}
	if (page == PAGE_ACCOUNT) {
		zmc.pivot_after = "subscriptions";
		double y = zmc_pivot_next(cr, "account", "home", ACT_NEXT_PIVOT, PAGE_HOME);
		y = zmc_field(cr, y, "status", auth_label);

		zmc_accent(cr);
		y += 10 + zmc_text(cr, "TV code sign-in (primary)", "Segoe UI Semibold", 15, pad, y + 10, 0);
		if (tv_code[0]) {
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x333333 : 0xcccccc);
			y += 4 + zmc_text(cr, tv_url[0] ? tv_url : "youtube.com/activate", "Segoe UI", 15, pad, y + 4, zmc.width - 2 * pad);
			zmc_accent(cr);
			y += 4 + zmc_text(cr, tv_code, "Segoe UI Semilight", 34, pad, y + 4, 0);
		}
		if (tv_msg[0]) {
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
			y += 4 + zmc_text(cr, tv_msg, "Segoe UI", 14, pad, y + 4, zmc.width - 2 * pad);
		}
		y = zmc_button(cr, pad, y + 8, 220, tv_code[0] ? "new TV code" : "sign in with TV code", ACT_CODE_START, 0);

		zmc_accent(cr);
		y += 18 + zmc_text(cr, "Browser sign-in (secondary)", "Segoe UI Semibold", 15, pad, y + 18, 0);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		y += 4 + zmc_text(cr, "Opens a Google login window and saves YouTube cookies.", "Segoe UI", 14, pad, y + 4, zmc.width - 2 * pad);
		y = zmc_button(cr, pad, y + 8, 220, "sign in with browser", ACT_BROWSER_LOGIN, 0);

		if (strcmp(auth_kind, "none") != 0) {
			y = zmc_button(cr, pad, y + 18, 160, "sign out", ACT_LOGOUT, 0);
		}
		return y + 32;
	}

	/* PAGE_WATCH */
	zmc.pivot_after = NULL;
	double y = zmc_header(cr, "watch");
	if (cur_video_idx < 0 || cur_video_idx >= feeds[cur_video_feed].count) {
		return y + 40;
	}
	struct video_item *v = &feeds[cur_video_feed].items[cur_video_idx];
	double vw = zmc.width - 2 * pad;
	double vh = floor(vw * 9.0 / 16.0);
	if (v->thumb) {
		int sw = cairo_image_surface_get_width(v->thumb);
		int sh = cairo_image_surface_get_height(v->thumb);
		cairo_save(cr);
		cairo_rectangle(cr, pad, y, vw, vh);
		cairo_clip(cr);
		cairo_translate(cr, pad, y);
		cairo_scale(cr, vw / sw, vh / sh);
		cairo_set_source_surface(cr, v->thumb, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		zmc_set_rgb(cr, 0x222222);
		cairo_rectangle(cr, pad, y, vw, vh);
		cairo_fill(cr);
	}
	y += vh + 14;
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
	y += zmc_text(cr, v->title, "Segoe UI Semilight", 21, pad, y, vw);
	char meta[192];
	if (v->duration[0]) snprintf(meta, sizeof(meta), "%s  ·  %s", v->channel, v->duration);
	else snprintf(meta, sizeof(meta), "%s", v->channel);
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
	y += 6 + zmc_text(cr, meta, "Segoe UI", 15, pad, y + 6, vw);

	if (watch_status[0]) {
		zmc_accent(cr);
		y += 8 + zmc_text(cr, watch_status, "Segoe UI", 14, pad, y + 8, vw);
	}
	y = zmc_button(cr, pad, y + 14, 180, play_loading ? "loading..." : "play video", ACT_PLAY, 0);
	return y + 32;
}

static void activate(int action, int arg) {
	switch (action) {
	case ACT_NEXT_PIVOT: {
		search_focused = false;
		zmc_keyboard(false);
		int next = (zmc.page + 1) % 4;
		zmc_go(next, 1);
		break;
	}
	case ACT_OPEN_VIDEO:
		cur_video_feed = (arg >> 8) & 3;
		cur_video_idx = arg & 0xff;
		watch_status[0] = 0;
		play_loading = false;
		zmc_go(PAGE_WATCH, 1);
		break;
	case ACT_SEARCH_FOCUS:
		search_focused = true;
		zmc_keyboard(true);
		break;
	case ACT_DO_SEARCH:
		search_focused = false;
		zmc_keyboard(false);
		if (search_query[0]) {
			feeds[2].loading = true;
			spawn_job(JOB_SEARCH, "search", search_query);
		}
		break;
	case ACT_CODE_START:
		snprintf(tv_msg, sizeof(tv_msg), "Requesting TV code...");
		spawn_job(JOB_CODE_START, "auth-code-start", NULL);
		break;
	case ACT_BROWSER_LOGIN:
		snprintf(tv_msg, sizeof(tv_msg), "Waiting for browser sign-in...");
		spawn_job(JOB_BROWSER_LOGIN, NULL, NULL);
		break;
	case ACT_LOGOUT:
		tv_polling = false;
		tv_code[0] = 0;
		tv_msg[0] = 0;
		snprintf(auth_kind, sizeof(auth_kind), "none");
		snprintf(auth_label, sizeof(auth_label), "Not signed in");
		feeds[0].loaded = false;
		feeds[1].loaded = false;
		spawn_job(JOB_AUTH_STATUS, "auth-logout", NULL);
		break;
	case ACT_PLAY:
		if (!play_loading && cur_video_idx >= 0 && cur_video_idx < feeds[cur_video_feed].count) {
			play_loading = true;
			snprintf(watch_status, sizeof(watch_status), "Resolving stream...");
			spawn_job(JOB_PLAY, "play", feeds[cur_video_feed].items[cur_video_idx].id);
		}
		break;
	case ACT_REFRESH:
		if (arg == 0) {
			feeds[0].loading = true;
			spawn_job(JOB_FEED_HOME, "feed", "home");
		} else if (arg == 1) {
			feeds[1].loading = true;
			spawn_job(JOB_FEED_SUBS, "feed", "subs");
		}
		break;
	}
}

static void text(const char *typed) {
	if (!search_focused || zmc.page != PAGE_SEARCH) return;
	size_t len = strlen(search_query);
	if (strcmp(typed, "\b") == 0) {
		while (len > 0 && (search_query[len - 1] & 0xc0) == 0x80) len--;
		if (len > 0) search_query[--len] = 0;
	} else if (strcmp(typed, "\n") == 0) {
		activate(ACT_DO_SEARCH, 0);
	} else if (len + strlen(typed) < sizeof(search_query)) {
		strcat(search_query, typed);
	}
}

static void arrived(int page) {
	if (page <= PAGE_ACCOUNT) zmc_pivot_changed();
	if (page == PAGE_HOME && !feeds[0].loaded && !feeds[0].loading && cur_job == JOB_NONE) {
		feeds[0].loading = true;
		spawn_job(JOB_FEED_HOME, "feed", "home");
	} else if (page == PAGE_SUBS && !feeds[1].loaded && !feeds[1].loading && cur_job == JOB_NONE) {
		feeds[1].loading = true;
		spawn_job(JOB_FEED_SUBS, "feed", "subs");
	}
}

static bool back(void) {
	if (search_focused) {
		search_focused = false;
		zmc_keyboard(false);
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_WATCH) {
		zmc_go(cur_video_feed, -1);
		return true;
	}
	if (zmc.page != PAGE_HOME) {
		zmc_go(PAGE_HOME, -1);
		return true;
	}
	return false;
}

static const struct zmc_app app = {
	.app_id = "ztyoutube",
	.title = "YouTube",
	.caps = "ZTYOUTUBE",
	.render = render,
	.activate = activate,
	.text = text,
	.arrived = arrived,
	.back = back,
};

int main(void) {
	zmc_every(100, tick);
	spawn_job(JOB_AUTH_STATUS, "auth-status", NULL);
	int rc = zmc_run(&app, PAGE_HOME);
	for (int i = 0; i < 3; i++) clear_feed(&feeds[i]);
	return rc;
}
