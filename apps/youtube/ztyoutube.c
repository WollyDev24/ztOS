// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "zrnmetrocore.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <math.h>
#include <mpv/client.h>
#include <mpv/render_gl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define BACKEND "/usr/local/libexec/ztyoutube-backend"
#define LOGIN_HELPER "/usr/local/libexec/ztyoutube-login"

static void resolve_helper(const char *name, const char *fallback, char *out, size_t size) {
	char exe[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n > 0) {
		exe[n] = 0;
		char *slash = strrchr(exe, '/');
		if (slash) {
			*slash = 0;
			snprintf(out, size, "%s/%s", exe, name);
			if (access(out, X_OK) == 0) return;
			snprintf(out, size, "%s/../libexec/%s", exe, name);
			if (access(out, X_OK) == 0) return;
		}
	}
	snprintf(out, size, "%s", fallback);
}
#define MAX_VIDEOS 64
#define NUM_PIVOTS 5

enum {
	PAGE_HOME = 0,
	PAGE_SUBS = 1,
	PAGE_SEARCH = 2,
	PAGE_LIBRARY = 3,
	PAGE_ACCOUNT = 4,
	PAGE_WATCH = 5,
};

enum {
	FEED_HOME = 0,
	FEED_SUBS = 1,
	FEED_SEARCH = 2,
	FEED_LIBRARY = 3,
	FEED_UPNEXT = 4,
	NUM_FEEDS = 5,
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
	ACT_SEEK_BACK,
	ACT_SEEK_FWD,
	ACT_SEEK_PCT,
	ACT_FULLSCREEN,
	ACT_DOWNLOAD,
	ACT_DOWNLOAD_CANCEL,
	ACT_DOWNLOAD_DELETE,
};

struct video_item {
	char id[24];
	char title[256];
	char channel[128];
	char duration[32];
	char thumb_path[512];
	cairo_surface_t *thumb;
	bool downloaded;
	char local_path[512];
	char size_label[32];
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
	JOB_FEED_LIBRARY,
	JOB_CODE_START,
	JOB_CODE_POLL,
	JOB_PLAY,
	JOB_WATCH_INFO,
	JOB_AUTH_STATUS,
	JOB_BROWSER_LOGIN,
	JOB_DOWNLOAD_DELETE,
};

static struct feed_list feeds[NUM_FEEDS];
static int cur_return_page = PAGE_HOME;
static struct video_item active_video;
static bool has_active_video;
static bool auto_play_local;
static char confirm_delete_vid[24];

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
static char watch_views[64];
static bool play_loading;
static bool mpv_active;
static bool mpv_paused;
static double mpv_pos;
static double mpv_dur;
static int mpv_poll_ticks;

static mpv_handle *mpv_ctx;
static mpv_render_context *mpv_gl;
static GLuint mpv_fbo;
static GLuint mpv_tex;
static int mpv_fbo_w;
static int mpv_fbo_h;
static int mpv_wake_pipe[2] = { -1, -1 };
static bool mpv_need_render;
static bool mpv_has_frame;
static bool mpv_fullscreen;

static bool hud_visible = true;
static bool hud_dirty = true;
static int hud_ticks;
static cairo_surface_t *hud_sf;
static unsigned hud_rev;
static cairo_surface_t *fs_sf;
static cairo_surface_t *time_sf;
static unsigned time_rev;
static bool time_dirty = true;

static double watch_stage_y = 128;
static double watch_stage_w = 480;
static double watch_stage_h = 270;
static double touch_down_x, touch_down_y;
static double touch_last_x, touch_last_y;
static uint32_t touch_down_ms;
static bool touch_stage_own;

/* active async backend job */
static enum job_kind cur_job;
static pid_t job_pid = -1;
static int job_fd = -1;
static char job_buf[65536];
static size_t job_len;

/* independent background download job */
static bool dl_active;
static pid_t dl_pid = -1;
static int dl_fd = -1;
static char dl_vid[24];
static char dl_title[256];
static int dl_pct;
static char dl_status[160];
static char dl_line_buf[2048];
static size_t dl_line_len;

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
		if (strncmp(line, "META\t", 5) == 0) {
			snprintf(watch_views, sizeof(watch_views), "%s", line + 5);
			continue;
		}
		if (strncmp(line, "ERROR\t", 6) == 0) {
			snprintf(fl->status, sizeof(fl->status), "%s", line + 6);
			continue;
		}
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
		char *p5 = strchr(p4, '\t');
		char *p6 = NULL;
		char *p7 = NULL;
		if (p5) {
			*p5++ = 0;
			p6 = strchr(p5, '\t');
			if (p6) {
				*p6++ = 0;
				p7 = strchr(p6, '\t');
				if (p7) *p7++ = 0;
			}
		}

		struct video_item *v = &fl->items[fl->count++];
		memset(v, 0, sizeof(*v));
		snprintf(v->id, sizeof(v->id), "%s", line);
		snprintf(v->title, sizeof(v->title), "%s", p1);
		snprintf(v->channel, sizeof(v->channel), "%s", p2);
		snprintf(v->duration, sizeof(v->duration), "%s", p3);
		snprintf(v->thumb_path, sizeof(v->thumb_path), "%s", p4);
		if (p5) v->downloaded = (p5[0] == '1');
		if (p6) snprintf(v->local_path, sizeof(v->local_path), "%s", p6);
		if (p7) snprintf(v->size_label, sizeof(v->size_label), "%s", p7);
		v->thumb = load_thumb_file(v->thumb_path);
	}
	fl->loaded = true;
	fl->loading = false;
	if (fl->count == 0 && !fl->status[0] && fl != &feeds[FEED_LIBRARY]) {
		snprintf(fl->status, sizeof(fl->status), "No videos found.");
	}
}

static void on_job_fd(int fd, void *data);

static void apply_item_dl(struct video_item *v, bool downloaded, const char *local_path, const char *thumb_path, const char *size_label) {
	v->downloaded = downloaded;
	if (downloaded) {
		snprintf(v->local_path, sizeof(v->local_path), "%s", local_path ? local_path : "");
		snprintf(v->size_label, sizeof(v->size_label), "%s", size_label ? size_label : "");
		if (thumb_path && thumb_path[0]) {
			snprintf(v->thumb_path, sizeof(v->thumb_path), "%s", thumb_path);
			if (!v->thumb) v->thumb = load_thumb_file(v->thumb_path);
		}
	} else {
		v->local_path[0] = 0;
		v->size_label[0] = 0;
	}
}

static void sync_download_state(const char *vid, bool downloaded, const char *local_path, const char *thumb_path, const char *size_label) {
	if (!vid || !vid[0]) return;
	if (has_active_video && strcmp(active_video.id, vid) == 0) {
		apply_item_dl(&active_video, downloaded, local_path, thumb_path, size_label);
	}
	for (int f = 0; f < NUM_FEEDS; f++) {
		for (int i = 0; i < feeds[f].count; i++) {
			if (strcmp(feeds[f].items[i].id, vid) == 0) {
				apply_item_dl(&feeds[f].items[i], downloaded, local_path, thumb_path, size_label);
			}
		}
	}
}

static void spawn_job(enum job_kind kind, const char *arg1, const char *arg2) {
	if (cur_job == JOB_FEED_HOME) feeds[FEED_HOME].loading = false;
	else if (cur_job == JOB_FEED_SUBS) feeds[FEED_SUBS].loading = false;
	else if (cur_job == JOB_SEARCH) feeds[FEED_SEARCH].loading = false;
	else if (cur_job == JOB_FEED_LIBRARY) feeds[FEED_LIBRARY].loading = false;
	else if (cur_job == JOB_WATCH_INFO) feeds[FEED_UPNEXT].loading = false;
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
		char helper[PATH_MAX];
		close(pfd[0]);
		dup2(pfd[1], STDOUT_FILENO);
		close(pfd[1]);
		if (kind == JOB_BROWSER_LOGIN) {
			resolve_helper("ztyoutube-login", LOGIN_HELPER, helper, sizeof(helper));
			execl(helper, helper, (char *)NULL);
		} else if (arg2) {
			resolve_helper("ztyoutube-backend", BACKEND, helper, sizeof(helper));
			execl(helper, helper, arg1, arg2, (char *)NULL);
		} else {
			resolve_helper("ztyoutube-backend", BACKEND, helper, sizeof(helper));
			execl(helper, helper, arg1, (char *)NULL);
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
	zmc_redraw();
	fprintf(stderr, "ztyoutube: spawn kind=%d pid=%d fd=%d\n", (int)kind, (int)pid, job_fd);
}

static void poll_download(void);

static void on_dl_fd(int fd, void *data) {
	(void)fd;
	(void)data;
	poll_download();
}

static void cancel_download(void) {
	if (dl_fd >= 0) {
		zmc_watch_fd(dl_fd, NULL, NULL);
		close(dl_fd);
		dl_fd = -1;
	}
	if (dl_pid > 0) {
		if (kill(-dl_pid, SIGTERM) != 0) kill(dl_pid, SIGTERM);
		waitpid(dl_pid, NULL, 0);
		dl_pid = -1;
	}
	if (has_active_video && strcmp(active_video.id, dl_vid) == 0) {
		snprintf(watch_status, sizeof(watch_status), "Download cancelled");
	}
	dl_active = false;
	dl_vid[0] = 0;
	dl_title[0] = 0;
	dl_pct = 0;
	dl_status[0] = 0;
	dl_line_len = 0;
	zmc_redraw();
}

static void spawn_download(const struct video_item *v) {
	if (!v || !v->id[0] || dl_active) return;
	int pfd[2];
	if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) return;

	pid_t pid = fork();
	if (pid == 0) {
		char helper[PATH_MAX];
		resolve_helper("ztyoutube-backend", BACKEND, helper, sizeof(helper));
		setpgid(0, 0);
		close(pfd[0]);
		dup2(pfd[1], STDOUT_FILENO);
		close(pfd[1]);
		execl(helper, helper, "download", v->id, v->title, v->channel, v->duration, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	if (pid < 0) {
		close(pfd[0]);
		return;
	}
	dl_active = true;
	dl_pid = pid;
	dl_fd = pfd[0];
	snprintf(dl_vid, sizeof(dl_vid), "%s", v->id);
	snprintf(dl_title, sizeof(dl_title), "%s", v->title);
	dl_pct = 0;
	snprintf(dl_status, sizeof(dl_status), "Starting download...");
	dl_line_len = 0;
	dl_line_buf[0] = 0;
	zmc_watch_fd(dl_fd, on_dl_fd, NULL);
	if (has_active_video && strcmp(active_video.id, v->id) == 0) {
		snprintf(watch_status, sizeof(watch_status), "%s", dl_status);
	}
	zmc_redraw();
}

static void handle_dl_line(char *line) {
	if (!line || !line[0]) return;
	if (strncmp(line, "PROGRESS\t", 9) == 0) {
		char *p = line + 9;
		char *msg = strchr(p, '\t');
		if (msg) {
			*msg++ = 0;
			int pct = atoi(p);
			if (pct < 0) pct = 0;
			if (pct > 100) pct = 100;
			dl_pct = pct;
			snprintf(dl_status, sizeof(dl_status), "%s", msg);
			if (has_active_video && strcmp(active_video.id, dl_vid) == 0) {
				snprintf(watch_status, sizeof(watch_status), "%s", dl_status);
			}
			if (!mpv_fullscreen) zmc_redraw();
		}
	} else if (strncmp(line, "OK\t", 3) == 0) {
		char *vid = line + 3;
		char *fpath = strchr(vid, '\t');
		if (fpath) {
			*fpath++ = 0;
			char *thumb = strchr(fpath, '\t');
			char *sz = NULL;
			if (thumb) {
				*thumb++ = 0;
				sz = strchr(thumb, '\t');
				if (sz) *sz++ = 0;
			}
			sync_download_state(vid, true, fpath, thumb ? thumb : "", sz ? sz : "");
			feeds[FEED_LIBRARY].loaded = false;
			if (has_active_video && strcmp(active_video.id, vid) == 0) {
				snprintf(watch_status, sizeof(watch_status), "Saved to Library");
			}
			if (zmc.page == PAGE_LIBRARY && cur_job == JOB_NONE && !feeds[FEED_LIBRARY].loading) {
				feeds[FEED_LIBRARY].loading = true;
				spawn_job(JOB_FEED_LIBRARY, "downloads-list", NULL);
			} else if (!mpv_fullscreen) {
				zmc_redraw();
			}
		}
	} else if (strncmp(line, "ERROR\t", 6) == 0) {
		snprintf(dl_status, sizeof(dl_status), "%s", line + 6);
		if (has_active_video && strcmp(active_video.id, dl_vid) == 0) {
			snprintf(watch_status, sizeof(watch_status), "Download failed: %s", dl_status);
		}
		if (!mpv_fullscreen) zmc_redraw();
	}
}

static void drain_dl_fd(void) {
	if (dl_fd < 0) return;
	for (;;) {
		if (dl_line_len + 1 >= sizeof(dl_line_buf)) {
			dl_line_buf[dl_line_len] = 0;
			handle_dl_line(dl_line_buf);
			dl_line_len = 0;
		}
		ssize_t n = read(dl_fd, dl_line_buf + dl_line_len, sizeof(dl_line_buf) - 1 - dl_line_len);
		if (n > 0) {
			dl_line_len += (size_t)n;
			dl_line_buf[dl_line_len] = 0;
			char *start = dl_line_buf;
			char *nl;
			while ((nl = strchr(start, '\n')) != NULL) {
				*nl = 0;
				handle_dl_line(start);
				start = nl + 1;
			}
			size_t rem = strlen(start);
			if (rem > 0 && start != dl_line_buf) memmove(dl_line_buf, start, rem);
			dl_line_len = rem;
			dl_line_buf[dl_line_len] = 0;
		} else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			break;
		} else {
			zmc_watch_fd(dl_fd, NULL, NULL);
			close(dl_fd);
			dl_fd = -1;
			break;
		}
	}
}

static void poll_download(void) {
	drain_dl_fd();
	if (dl_pid > 0) {
		int st = 0;
		pid_t r = waitpid(dl_pid, &st, WNOHANG);
		if (r == dl_pid) {
			dl_pid = -1;
			drain_dl_fd();
			if (dl_line_len > 0) {
				dl_line_buf[dl_line_len] = 0;
				handle_dl_line(dl_line_buf);
				dl_line_len = 0;
			}
			if (dl_fd >= 0) {
				zmc_watch_fd(dl_fd, NULL, NULL);
				close(dl_fd);
				dl_fd = -1;
			}
			dl_active = false;
			dl_vid[0] = 0;
			dl_title[0] = 0;
			dl_pct = 0;
			if (!mpv_fullscreen) zmc_redraw();
		}
	}
}

static void *mpv_get_proc(void *ctx, const char *name) {
	(void)ctx;
	return (void *)eglGetProcAddress(name);
}

static void on_mpv_render_update(void *ctx) {
	(void)ctx;
	if (mpv_wake_pipe[1] >= 0) {
		char b = 'u';
		ssize_t r = write(mpv_wake_pipe[1], &b, 1);
		(void)r;
	}
}

static void on_mpv_wake(int fd, void *data) {
	(void)data;
	char buf[64];
	while (read(fd, buf, sizeof(buf)) > 0) {}
	mpv_need_render = true;
	if (zmc.page == PAGE_WATCH) zmc_present();
}

static bool mpv_ensure_init(void) {
	if (mpv_ctx) return true;
	if (mpv_wake_pipe[0] < 0) {
		if (pipe2(mpv_wake_pipe, O_CLOEXEC | O_NONBLOCK) == 0) {
			zmc_watch_fd(mpv_wake_pipe[0], on_mpv_wake, NULL);
		}
	}
	mpv_ctx = mpv_create();
	if (!mpv_ctx) return false;
	mpv_set_option_string(mpv_ctx, "vo", "libmpv");
	mpv_set_option_string(mpv_ctx, "profile", "fast");
	mpv_set_option_string(mpv_ctx, "hwdec", "auto-safe");
	mpv_set_option_string(mpv_ctx, "ao", "pipewire,pulse,alsa");
	mpv_set_option_string(mpv_ctx, "ytdl", "no");
	mpv_set_option_string(mpv_ctx, "keep-open", "yes");
	mpv_set_option_string(mpv_ctx, "cache", "yes");
	mpv_set_option_string(mpv_ctx, "demuxer-max-bytes", "32M");
	mpv_set_option_string(mpv_ctx, "demuxer-readahead-secs", "20");
	mpv_set_option_string(mpv_ctx, "video-sync", "audio");
	mpv_set_option_string(mpv_ctx, "framedrop", "vo");
	mpv_set_option_string(mpv_ctx, "vd-lavc-fast", "yes");
	mpv_set_option_string(mpv_ctx, "vd-lavc-threads", "4");
	if (mpv_initialize(mpv_ctx) < 0) {
		mpv_terminate_destroy(mpv_ctx);
		mpv_ctx = NULL;
		return false;
	}
	return true;
}

static bool mpv_ensure_gl(void) {
	if (mpv_gl) return true;
	if (!mpv_ctx || !zmc_gpu_ready()) return false;
	mpv_opengl_init_params gl_init = { .get_proc_address = mpv_get_proc };
	mpv_render_param params[] = {
		{ MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_OPENGL },
		{ MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init },
		{ MPV_RENDER_PARAM_INVALID, NULL },
	};
	if (mpv_render_context_create(&mpv_gl, mpv_ctx, params) < 0) {
		fprintf(stderr, "ztyoutube: mpv_render_context_create failed\n");
		return false;
	}
	mpv_render_context_set_update_callback(mpv_gl, on_mpv_render_update, NULL);
	return true;
}

static void mpv_ensure_fbo(int w, int h) {
	if (w < 64) w = 64;
	if (h < 64) h = 64;
	if (mpv_fbo && mpv_fbo_w == w && mpv_fbo_h == h) return;
	if (!mpv_tex) glGenTextures(1, &mpv_tex);
	if (!mpv_fbo) glGenFramebuffers(1, &mpv_fbo);
	glBindTexture(GL_TEXTURE_2D, mpv_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, mpv_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mpv_tex, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	mpv_fbo_w = w;
	mpv_fbo_h = h;
}

static void set_shell_orient(bool landscape) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char path[256];
	snprintf(path, sizeof(path), "%s/ztmetro.ctl", rt && rt[0] ? rt : "/tmp");
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	const char *cmd = landscape ? "bars off\norient 90\n" : "bars on\norient auto\n";
	ssize_t r = write(fd, cmd, strlen(cmd));
	(void)r;
	close(fd);
}

static void mpv_stop(void) {
	if (mpv_fullscreen) set_shell_orient(false);
	if (mpv_ctx) {
		const char *cmd[] = { "stop", NULL };
		mpv_command_async(mpv_ctx, 0, cmd);
	}
	mpv_active = false;
	mpv_has_frame = false;
	mpv_fullscreen = false;
	mpv_paused = false;
	mpv_pos = 0;
	mpv_dur = 0;
	hud_visible = true;
	hud_dirty = true;
}

static void launch_mpv(const char *vurl, const char *aurl, const char *title, const char *ua) {
	if (!mpv_ensure_init()) {
		snprintf(watch_status, sizeof(watch_status), "Failed to init libmpv");
		return;
	}
	int pause_flag = 0;
	mpv_set_property(mpv_ctx, "pause", MPV_FORMAT_FLAG, &pause_flag);
	if (ua && ua[0]) mpv_set_property_string(mpv_ctx, "user-agent", ua);
	if (title && title[0]) mpv_set_property_string(mpv_ctx, "force-media-title", title);
	if (aurl && aurl[0]) {
		mpv_node item = { .format = MPV_FORMAT_STRING, .u.string = (char *)aurl };
		mpv_node_list list = { .num = 1, .values = &item };
		mpv_node arr = { .format = MPV_FORMAT_NODE_ARRAY, .u.list = &list };
		mpv_set_property(mpv_ctx, "audio-files", MPV_FORMAT_NODE, &arr);
	} else {
		mpv_node_list list = { .num = 0, .values = NULL };
		mpv_node arr = { .format = MPV_FORMAT_NODE_ARRAY, .u.list = &list };
		mpv_set_property(mpv_ctx, "audio-files", MPV_FORMAT_NODE, &arr);
	}
	const char *cmd[] = { "loadfile", vurl, "replace", NULL };
	mpv_command_async(mpv_ctx, 0, cmd);
	mpv_active = true;
	mpv_paused = false;
	mpv_has_frame = false;
	mpv_need_render = true;
	mpv_pos = 0;
	mpv_dur = 0;
	hud_visible = true;
	hud_ticks = 35;
	hud_dirty = true;
	zmc_present();
}

static void finish_job(void) {
	enum job_kind done_kind = cur_job;
	cur_job = JOB_NONE;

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
		feeds[FEED_HOME].status[0] = 0;
		parse_videos(&feeds[FEED_HOME], job_buf);
	} else if (done_kind == JOB_FEED_SUBS) {
		feeds[FEED_SUBS].status[0] = 0;
		parse_videos(&feeds[FEED_SUBS], job_buf);
	} else if (done_kind == JOB_SEARCH) {
		feeds[FEED_SEARCH].status[0] = 0;
		parse_videos(&feeds[FEED_SEARCH], job_buf);
	} else if (done_kind == JOB_FEED_LIBRARY) {
		feeds[FEED_LIBRARY].status[0] = 0;
		parse_videos(&feeds[FEED_LIBRARY], job_buf);
	} else if (done_kind == JOB_WATCH_INFO) {
		feeds[FEED_UPNEXT].status[0] = 0;
		parse_videos(&feeds[FEED_UPNEXT], job_buf);
	} else if (done_kind == JOB_DOWNLOAD_DELETE) {
		if (strncmp(job_buf, "OK\t", 3) == 0) {
			const char *vid = job_buf + 3;
			sync_download_state(vid, false, "", "", "");
			feeds[FEED_LIBRARY].loaded = false;
			if (has_active_video && strcmp(active_video.id, vid) == 0) {
				snprintf(watch_status, sizeof(watch_status), "Removed from Library");
			}
		} else if (strncmp(job_buf, "ERROR\t", 6) == 0) {
			snprintf(watch_status, sizeof(watch_status), "%s", job_buf + 6);
		}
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
				char *ua = NULL;
				if (title) {
					*title++ = 0;
					ua = strchr(title, '\t');
					if (ua) *ua++ = 0;
				}
				snprintf(watch_status, sizeof(watch_status), "Buffering video...");
				launch_mpv(vurl, aurl, title ? title : "", ua ? ua : "");
				zmc_redraw();
			}
		} else if (strncmp(job_buf, "ERROR\t", 6) == 0) {
			snprintf(watch_status, sizeof(watch_status), "%s", job_buf + 6);
			zmc_redraw();
		} else {
			snprintf(watch_status, sizeof(watch_status), "Could not resolve video stream.");
			zmc_redraw();
		}
	}
	if (cur_job == JOB_NONE) {
		if (zmc.page == PAGE_HOME && !feeds[FEED_HOME].loaded && !feeds[FEED_HOME].loading) {
			feeds[FEED_HOME].loading = true;
			spawn_job(JOB_FEED_HOME, "feed", "home");
		} else if (zmc.page == PAGE_SUBS && !feeds[FEED_SUBS].loaded && !feeds[FEED_SUBS].loading) {
			feeds[FEED_SUBS].loading = true;
			spawn_job(JOB_FEED_SUBS, "feed", "subs");
		} else if (zmc.page == PAGE_LIBRARY && !feeds[FEED_LIBRARY].loaded && !feeds[FEED_LIBRARY].loading) {
			feeds[FEED_LIBRARY].loading = true;
			spawn_job(JOB_FEED_LIBRARY, "downloads-list", NULL);
		} else if (zmc.page == PAGE_WATCH && has_active_video && !feeds[FEED_UPNEXT].loaded && !feeds[FEED_UPNEXT].loading) {
			feeds[FEED_UPNEXT].loading = true;
			spawn_job(JOB_WATCH_INFO, "watch-info", active_video.id);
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
	poll_download();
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
	if (zmc.page == PAGE_WATCH && mpv_ctx && mpv_active) {
		while (mpv_ctx) {
			mpv_event *ev = mpv_wait_event(mpv_ctx, 0);
			if (ev->event_id == MPV_EVENT_NONE) break;
			if (ev->event_id == MPV_EVENT_END_FILE) {
				mpv_event_end_file *ef = (mpv_event_end_file *)ev->data;
				if (mpv_fullscreen) set_shell_orient(false);
				mpv_active = false;
				mpv_fullscreen = false;
				hud_visible = true;
				hud_dirty = true;
				if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) {
					snprintf(watch_status, sizeof(watch_status), "Playback error: %s",
						mpv_error_string(ef->error));
				} else {
					snprintf(watch_status, sizeof(watch_status), "Playback ended");
				}
				zmc_redraw();
			}
		}
		if (hud_visible && !mpv_paused && mpv_has_frame && hud_ticks > 0) {
			if (--hud_ticks == 0) {
				hud_visible = false;
				zmc_present();
			}
		}
		if (++mpv_poll_ticks >= 5) {
			mpv_poll_ticks = 0;
			double pos = mpv_pos, dur = mpv_dur;
			int pflag = mpv_paused ? 1 : 0;
			mpv_get_property(mpv_ctx, "pause", MPV_FORMAT_FLAG, &pflag);
			mpv_get_property(mpv_ctx, "time-pos", MPV_FORMAT_DOUBLE, &pos);
			mpv_get_property(mpv_ctx, "duration", MPV_FORMAT_DOUBLE, &dur);
			bool paused = (pflag != 0);
			if (paused != mpv_paused) {
				mpv_paused = paused;
				hud_dirty = true;
			}
			if ((int)pos != (int)mpv_pos || (int)dur != (int)mpv_dur) {
				mpv_pos = pos;
				mpv_dur = dur;
				time_dirty = true;
				if (mpv_has_frame) zmc_present();
				else zmc_redraw();
			} else if (hud_dirty) {
				if (mpv_has_frame) zmc_present();
				else zmc_redraw();
			}
		}
	}
}

static void draw_downloaded_icon(cairo_t *cr, double cx, double cy, double r, bool with_ring) {
	cairo_save(cr);
	if (with_ring) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
		cairo_arc(cr, cx, cy, r + 1.5, 0, 2 * M_PI);
		cairo_fill(cr);
	}
	zmc_accent(cr);
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	cairo_fill(cr);

	cairo_set_source_rgb(cr, 1, 1, 1);
	double lw = r * 0.19;
	if (lw < 1.5) lw = 1.5;
	cairo_set_line_width(cr, lw);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

	/* downward arrow */
	cairo_move_to(cr, cx, cy - r * 0.46);
	cairo_line_to(cr, cx, cy + r * 0.16);
	cairo_move_to(cr, cx - r * 0.34, cy - r * 0.14);
	cairo_line_to(cr, cx, cy + r * 0.18);
	cairo_line_to(cr, cx + r * 0.34, cy - r * 0.14);
	/* tray line */
	cairo_move_to(cr, cx - r * 0.38, cy + r * 0.42);
	cairo_line_to(cr, cx + r * 0.38, cy + r * 0.42);
	cairo_stroke(cr);
	cairo_restore(cr);
}

static void draw_download_outline_icon(cairo_t *cr, double cx, double cy, double r) {
	cairo_save(cr);
	double lw = r * 0.20;
	if (lw < 1.6) lw = 1.6;
	cairo_set_line_width(cr, lw);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

	cairo_move_to(cr, cx, cy - r * 0.52);
	cairo_line_to(cr, cx, cy + r * 0.16);
	cairo_move_to(cr, cx - r * 0.36, cy - r * 0.14);
	cairo_line_to(cr, cx, cy + r * 0.18);
	cairo_line_to(cr, cx + r * 0.36, cy - r * 0.14);
	cairo_move_to(cr, cx - r * 0.48, cy + r * 0.26);
	cairo_line_to(cr, cx - r * 0.48, cy + r * 0.50);
	cairo_line_to(cr, cx + r * 0.48, cy + r * 0.50);
	cairo_line_to(cr, cx + r * 0.48, cy + r * 0.26);
	cairo_stroke(cr);
	cairo_restore(cr);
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
			: (fidx == FEED_LIBRARY)
			? "No downloaded videos yet. Open any video and tap download."
			: (fidx == FEED_SUBS && strcmp(auth_kind, "none") == 0)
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
		if (v->downloaded) {
			draw_downloaded_icon(cr, pad + tw - 13, y + th - 13, 10.5, true);
		}
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		zmc_text_line(cr, v->title, "Segoe UI", 16, tx, y + 2, avail);
		char meta[192];
		if (v->duration[0]) snprintf(meta, sizeof(meta), "%s  ·  %s", v->channel, v->duration);
		else snprintf(meta, sizeof(meta), "%s", v->channel);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
		zmc_text_line(cr, meta, "Segoe UI", 13, tx, y + 27, avail);
		if (v->downloaded) {
			draw_downloaded_icon(cr, tx + 7, y + 55, 7.0, false);
			char dlbl[64];
			if (v->size_label[0]) snprintf(dlbl, sizeof(dlbl), "Downloaded · %s", v->size_label);
			else snprintf(dlbl, sizeof(dlbl), "Downloaded");
			zmc_accent(cr);
			zmc_text_line(cr, dlbl, "Segoe UI Semibold", 12, tx + 19, y + 47, avail - 19);
		}

		zmc_add_hit(0, y - 4, zmc.width, th + 12, ACT_OPEN_VIDEO, (fidx << 8) | i);
		y += th + 14;
	}
	return y + 20;
}

static void draw_player_hud(cairo_t *cr, double sx, double sy, double vw, double vh, bool add_hits) {
	struct video_item *v = &active_video;
	/* subtle dark scrim so white Metro transport icons pop */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.36);
	cairo_rectangle(cr, sx, sy, vw, vh);
	cairo_fill(cr);

	/* top-right quality / status pill */
	const char *badge;
	if (play_loading) {
		badge = "LOADING";
	} else if (v->downloaded) {
		badge = mpv_active ? (mpv_paused ? "PAUSED · OFFLINE" : "PLAYING · OFFLINE") : "OFFLINE · 720p";
	} else {
		badge = mpv_active ? (mpv_paused ? "PAUSED · 720p" : "PLAYING · 720p") : "720p H.264";
	}
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
	cairo_rectangle(cr, sx + vw - 116, sy + 10, 104, 22);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text(cr, badge, "Segoe UI Semibold", 11, sx + vw - 108, sy + 13, 0);

	/* centered Metro transport buttons: [-10s]  [Play/Pause]  [+10s] */
	double cx = sx + vw / 2.0;
	double cy = sy + vh / 2.0;
	double main_r = 28.0, side_r = 20.0, gap = 64.0;

	/* -10s ring */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
	cairo_arc(cr, cx - gap, cy, side_r, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 2.0);
	cairo_arc(cr, cx - gap, cy, side_r, 0, 2 * M_PI);
	cairo_stroke(cr);
	zmc_text(cr, "-10", "Segoe UI Semibold", 12, cx - gap - 11, cy - 8, 0);
	if (add_hits) zmc_add_hit(cx - gap - side_r - 6, cy - side_r - 6, 2 * (side_r + 6), 2 * (side_r + 6), ACT_SEEK_BACK, 0);

	/* center Play / Pause ring */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
	cairo_arc(cr, cx, cy, main_r, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 2.5);
	cairo_arc(cr, cx, cy, main_r, 0, 2 * M_PI);
	cairo_stroke(cr);
	if (mpv_active && !mpv_paused) {
		cairo_rectangle(cr, cx - 8, cy - 11, 5, 22);
		cairo_rectangle(cr, cx + 3, cy - 11, 5, 22);
		cairo_fill(cr);
	} else {
		cairo_move_to(cr, cx - 7, cy - 12);
		cairo_line_to(cr, cx + 13, cy);
		cairo_line_to(cr, cx - 7, cy + 12);
		cairo_close_path(cr);
		cairo_fill(cr);
	}
	if (add_hits) zmc_add_hit(cx - main_r - 6, cy - main_r - 6, 2 * (main_r + 6), 2 * (main_r + 6), ACT_PLAY, 0);

	/* +10s ring */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
	cairo_arc(cr, cx + gap, cy, side_r, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, 2.0);
	cairo_arc(cr, cx + gap, cy, side_r, 0, 2 * M_PI);
	cairo_stroke(cr);
	zmc_text(cr, "+10", "Segoe UI Semibold", 12, cx + gap - 12, cy - 8, 0);
	if (add_hits) zmc_add_hit(cx + gap - side_r - 6, cy - side_r - 6, 2 * (side_r + 6), 2 * (side_r + 6), ACT_SEEK_FWD, 0);

	if (add_hits) {
		/* bottom timecode + fullscreen icon (overlay draws live time_sf & progress bar) */
		char tcode[64];
		int ipos = (int)mpv_pos, idur = (int)mpv_dur;
		if (mpv_active && idur > 0) {
			snprintf(tcode, sizeof(tcode), "%d:%02d / %d:%02d", ipos / 60, ipos % 60, idur / 60, idur % 60);
		} else if (v->duration[0]) {
			snprintf(tcode, sizeof(tcode), "0:00 / %s", v->duration);
		} else {
			snprintf(tcode, sizeof(tcode), "0:00");
		}
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, tcode, "Segoe UI Semibold", 12, sx + 12, sy + vh - 28, 0);
	}

	/* fullscreen corner icon */
	double fx = sx + vw - 28, fy = sy + vh - 26;
	cairo_set_line_width(cr, 2.0);
	cairo_move_to(cr, fx, fy + 5); cairo_line_to(cr, fx, fy); cairo_line_to(cr, fx + 5, fy);
	cairo_move_to(cr, fx + 11, fy); cairo_line_to(cr, fx + 16, fy); cairo_line_to(cr, fx + 16, fy + 5);
	cairo_move_to(cr, fx, fy + 11); cairo_line_to(cr, fx, fy + 16); cairo_line_to(cr, fx + 5, fy + 16);
	cairo_move_to(cr, fx + 11, fy + 16); cairo_line_to(cr, fx + 16, fy + 16); cairo_line_to(cr, fx + 16, fy + 11);
	cairo_stroke(cr);
	if (add_hits) {
		zmc_add_hit(sx + vw - 48, sy + vh - 40, 48, 36, ACT_FULLSCREEN, 0);
		/* Metro accent progress bar at bottom of stage (tap to seek) */
		double bar_h = 4.0;
		double bar_y = sy + vh - bar_h;
		cairo_set_source_rgba(cr, 1, 1, 1, 0.30);
		cairo_rectangle(cr, sx, bar_y, vw, bar_h);
		cairo_fill(cr);
		double frac = (mpv_active && mpv_dur > 0.1) ? (mpv_pos / mpv_dur) : 0.0;
		if (frac < 0) frac = 0;
		if (frac > 1) frac = 1;
		zmc_accent(cr);
		cairo_rectangle(cr, sx, bar_y, vw * frac, bar_h);
		cairo_fill(cr);
		if (mpv_active && mpv_dur > 0.1) {
			cairo_arc(cr, sx + vw * frac, bar_y + bar_h / 2.0, 6.0, 0, 2 * M_PI);
			cairo_fill(cr);
		}
		for (int s = 0; s < 10; s++) {
			double rx = sx + (vw - 48.0) * s / 10.0;
			double rw = (vw - 48.0) / 10.0;
			zmc_add_hit(rx, sy + vh - 24, rw, 26, ACT_SEEK_PCT, s * 10 + 5);
		}
	}
}

static double render(cairo_t *cr, int page) {
	double pad = 16;
	if (page == PAGE_HOME) {
		zmc.pivot_after = "search";
		double y = zmc_pivot_next(cr, "home", "subscriptions", ACT_NEXT_PIVOT, PAGE_SUBS);
		return render_feed(cr, y, FEED_HOME);
	}
	if (page == PAGE_SUBS) {
		zmc.pivot_after = "library";
		double y = zmc_pivot_next(cr, "subscriptions", "search", ACT_NEXT_PIVOT, PAGE_SEARCH);
		return render_feed(cr, y, FEED_SUBS);
	}
	if (page == PAGE_SEARCH) {
		zmc.pivot_after = "account";
		double y = zmc_pivot_next(cr, "search", "library", ACT_NEXT_PIVOT, PAGE_LIBRARY);
		y = zmc_textbox(cr, y, "search youtube", search_query, search_focused, ACT_SEARCH_FOCUS, 0);
		y = zmc_button(cr, pad, y + 6, 150, "search", ACT_DO_SEARCH, 0) + 12;
		if (feeds[FEED_SEARCH].loaded || feeds[FEED_SEARCH].loading) {
			return render_feed(cr, y, FEED_SEARCH);
		}
		return y + 20;
	}
	if (page == PAGE_LIBRARY) {
		zmc.pivot_after = "home";
		double y = zmc_pivot_next(cr, "library", "account", ACT_NEXT_PIVOT, PAGE_ACCOUNT);
		if (dl_active) {
			double cw = zmc.width - 2 * pad;
			double ch = 82;
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x1c1c1c);
			cairo_rectangle(cr, pad, y, cw, ch);
			cairo_fill(cr);
			zmc_accent(cr);
			cairo_rectangle(cr, pad, y, 4, ch);
			cairo_fill(cr);
			draw_download_outline_icon(cr, pad + 24, y + 24, 10.0);
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
			zmc_text_line(cr, dl_title[0] ? dl_title : dl_vid, "Segoe UI Semibold", 15, pad + 42, y + 10, cw - 130);
			zmc_accent(cr);
			zmc_text_line(cr, dl_status[0] ? dl_status : "Downloading...", "Segoe UI", 13, pad + 42, y + 32, cw - 130);
			/* cancel pill */
			double cbx = pad + cw - 78, cby = y + 14, cbw = 68, cbh = 30;
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xd2d2d2 : 0x2c2c2c);
			cairo_rectangle(cr, cbx, cby, cbw, cbh);
			cairo_fill(cr);
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
			zmc_text(cr, "cancel", "Segoe UI Semibold", 12, cbx + 14, cby + 7, 0);
			zmc_add_hit(cbx, cby, cbw, cbh, ACT_DOWNLOAD_CANCEL, 0);
			/* progress bar */
			double pbx = pad + 14, pby = y + ch - 12, pbw = cw - 28;
			zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xcccccc : 0x333333);
			cairo_rectangle(cr, pbx, pby, pbw, 4);
			cairo_fill(cr);
			zmc_accent(cr);
			cairo_rectangle(cr, pbx, pby, pbw * (dl_pct / 100.0), 4);
			cairo_fill(cr);
			y += ch + 14;
		}
		if (feeds[FEED_LIBRARY].count > 0) {
			char sum[64];
			snprintf(sum, sizeof(sum), "%d downloaded · offline ready", feeds[FEED_LIBRARY].count);
			zmc_accent(cr);
			y += zmc_text(cr, sum, "Segoe UI Semibold", 13, pad, y, zmc.width - 2 * pad) + 10;
		}
		return render_feed(cr, y, FEED_LIBRARY);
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
	if (!has_active_video) {
		return y + 40;
	}
	struct video_item *v = &active_video;
	double vw = zmc.width;
	double vh = floor(vw * 9.0 / 16.0);
	double stage_y = y;
	watch_stage_y = stage_y;
	watch_stage_w = vw;
	watch_stage_h = vh;

	/* 16:9 edge-to-edge Metro video stage (thumbnail fallback until libmpv renders) */
	if (v->thumb) {
		int sw = cairo_image_surface_get_width(v->thumb);
		int sh = cairo_image_surface_get_height(v->thumb);
		cairo_save(cr);
		cairo_rectangle(cr, 0, stage_y, vw, vh);
		cairo_clip(cr);
		cairo_translate(cr, 0, stage_y);
		cairo_scale(cr, vw / sw, vh / sh);
		cairo_set_source_surface(cr, v->thumb, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		zmc_set_rgb(cr, 0x161616);
		cairo_rectangle(cr, 0, stage_y, vw, vh);
		cairo_fill(cr);
	}
	draw_player_hud(cr, 0, stage_y, vw, vh, true);

	/* Title + channel + views */
	y = stage_y + vh + 14;
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
	y += zmc_text(cr, v->title, "Segoe UI Semilight", 20, pad, y, zmc.width - 2 * pad);
	char meta[224];
	if (watch_views[0] && v->duration[0]) {
		snprintf(meta, sizeof(meta), "%s  ·  %s  ·  %s", v->channel, watch_views, v->duration);
	} else if (watch_views[0]) {
		snprintf(meta, sizeof(meta), "%s  ·  %s", v->channel, watch_views);
	} else if (v->duration[0]) {
		snprintf(meta, sizeof(meta), "%s  ·  %s", v->channel, v->duration);
	} else {
		snprintf(meta, sizeof(meta), "%s", v->channel);
	}
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x999999);
	y += 6 + zmc_text(cr, meta, "Segoe UI", 14, pad, y + 6, zmc.width - 2 * pad);

	if (watch_status[0]) {
		zmc_accent(cr);
		y += 8 + zmc_text(cr, watch_status, "Segoe UI", 13, pad, y + 8, zmc.width - 2 * pad);
	}

	/* Metro action strip */
	y += 14;
	double bw = (zmc.width - 2 * pad - 24) / 4.0;
	double bh = 38.0;
	const char *act_labels[4] = {
		play_loading ? "..." : (mpv_active && !mpv_paused ? "pause" : "play"),
		"-10s",
		"+10s",
		"player"
	};
	int act_ids[4] = { ACT_PLAY, ACT_SEEK_BACK, ACT_SEEK_FWD, ACT_FULLSCREEN };
	for (int b = 0; b < 4; b++) {
		double bx = pad + b * (bw + 8);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, bx, y, bw, bh);
		cairo_fill(cr);
		if (b == 0) {
			zmc_accent(cr);
			cairo_rectangle(cr, bx, y, bw, 3);
			cairo_fill(cr);
		}
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		zmc_text(cr, act_labels[b], "Segoe UI Semibold", 13, bx + 10, y + 10, 0);
		zmc_add_hit(bx, y, bw, bh, act_ids[b], 0);
	}
	y += bh + 10;

	/* Download / Offline control row */
	double dlw = zmc.width - 2 * pad;
	double dlh = 40.0;
	bool this_downloading = dl_active && strcmp(dl_vid, v->id) == 0;
	if (this_downloading) {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, pad, y, dlw, dlh);
		cairo_fill(cr);
		double ar = ((zmc.accent >> 16) & 0xff) / 255.0;
		double ag = ((zmc.accent >> 8) & 0xff) / 255.0;
		double ab = (zmc.accent & 0xff) / 255.0;
		cairo_set_source_rgba(cr, ar, ag, ab, 0.35);
		cairo_rectangle(cr, pad, y, dlw * (dl_pct / 100.0), dlh);
		cairo_fill(cr);
		zmc_accent(cr);
		cairo_rectangle(cr, pad, y, dlw, 3);
		cairo_fill(cr);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		draw_download_outline_icon(cr, pad + 20, y + 20, 9.0);
		zmc_text_line(cr, dl_status[0] ? dl_status : "Downloading...", "Segoe UI Semibold", 13, pad + 38, y + 11, dlw - 118);
		double cbx = pad + dlw - 72;
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xd0d0d0 : 0x333333);
		cairo_rectangle(cr, cbx, y + 6, 64, dlh - 12);
		cairo_fill(cr);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		zmc_text(cr, "cancel", "Segoe UI Semibold", 12, cbx + 12, y + 12, 0);
		zmc_add_hit(cbx, y, 72, dlh, ACT_DOWNLOAD_CANCEL, 0);
	} else if (v->downloaded) {
		double rw = 104.0;
		double lw = dlw - rw - 8.0;
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, pad, y, lw, dlh);
		cairo_fill(cr);
		zmc_accent(cr);
		cairo_rectangle(cr, pad, y, lw, 3);
		cairo_fill(cr);
		draw_downloaded_icon(cr, pad + 20, y + 20, 9.5, false);
		char dtxt[64];
		if (v->size_label[0]) snprintf(dtxt, sizeof(dtxt), "downloaded · %s", v->size_label);
		else snprintf(dtxt, sizeof(dtxt), "downloaded");
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		zmc_text_line(cr, dtxt, "Segoe UI Semibold", 13, pad + 38, y + 11, lw - 46);
		zmc_add_hit(pad, y, lw, dlh, ACT_PLAY, 0);

		double rx = pad + lw + 8.0;
		bool armed = (strcmp(confirm_delete_vid, v->id) == 0);
		if (armed) zmc_set_rgb(cr, 0xb82525);
		else zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, rx, y, rw, dlh);
		cairo_fill(cr);
		zmc_set_rgb(cr, (armed || zmc.theme != ZMC_THEME_LIGHT) ? 0xffffff : 0x111111);
		zmc_text(cr, armed ? "confirm?" : "remove", "Segoe UI Semibold", 13, rx + 18, y + 11, 0);
		zmc_add_hit(rx, y, rw, dlh, ACT_DOWNLOAD_DELETE, 0);
	} else if (dl_active) {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, pad, y, dlw, dlh);
		cairo_fill(cr);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x666666 : 0x888888);
		draw_download_outline_icon(cr, pad + 20, y + 20, 9.0);
		zmc_text_line(cr, "download in progress...", "Segoe UI", 13, pad + 38, y + 11, dlw - 48);
	} else {
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xe5e5e5 : 0x222222);
		cairo_rectangle(cr, pad, y, dlw, dlh);
		cairo_fill(cr);
		zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0x111111 : 0xffffff);
		draw_download_outline_icon(cr, pad + 20, y + 20, 9.0);
		zmc_text(cr, "download for offline", "Segoe UI Semibold", 13, pad + 38, y + 11, 0);
		zmc_add_hit(pad, y, dlw, dlh, ACT_DOWNLOAD, 0);
	}
	y += dlh + 18;

	/* Divider + Up Next list */
	zmc_set_rgb(cr, zmc.theme == ZMC_THEME_LIGHT ? 0xdddddd : 0x262626);
	cairo_rectangle(cr, pad, y, zmc.width - 2 * pad, 1);
	cairo_fill(cr);
	y += 12;
	zmc_accent(cr);
	y += zmc_text(cr, "up next", "Segoe UI Semilight", 18, pad, y, 0) + 8;
	return render_feed(cr, y, FEED_UPNEXT);
}

static void activate(int action, int arg) {
	switch (action) {
	case ACT_NEXT_PIVOT: {
		search_focused = false;
		zmc_keyboard(false);
		int next = (zmc.page + 1) % NUM_PIVOTS;
		zmc_go(next, 1);
		break;
	}
	case ACT_OPEN_VIDEO: {
		int fidx = (arg >> 8) & 0xff;
		int idx = arg & 0xff;
		if (fidx >= 0 && fidx < NUM_FEEDS && idx >= 0 && idx < feeds[fidx].count) {
			mpv_stop();
			if (fidx != FEED_UPNEXT) cur_return_page = fidx;
			if (active_video.thumb) {
				cairo_surface_destroy(active_video.thumb);
				active_video.thumb = NULL;
			}
			active_video = feeds[fidx].items[idx];
			if (active_video.thumb) cairo_surface_reference(active_video.thumb);
			has_active_video = true;
			confirm_delete_vid[0] = 0;
			auto_play_local = (fidx == FEED_LIBRARY && active_video.downloaded && active_video.local_path[0] != 0);
			watch_status[0] = 0;
			watch_views[0] = 0;
			play_loading = false;
			feeds[FEED_UPNEXT].loaded = false;
			feeds[FEED_UPNEXT].loading = false;
			clear_feed(&feeds[FEED_UPNEXT]);
			zmc_go(PAGE_WATCH, 1);
		}
		break;
	}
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
		if (mpv_active && mpv_ctx) {
			mpv_paused = !mpv_paused;
			int pflag = mpv_paused ? 1 : 0;
			mpv_set_property_async(mpv_ctx, 0, "pause", MPV_FORMAT_FLAG, &pflag);
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
			break;
		}
		if (!play_loading && has_active_video) {
			if (active_video.downloaded && active_video.local_path[0] && access(active_video.local_path, R_OK) == 0) {
				snprintf(watch_status, sizeof(watch_status), "Playing from Library (offline)");
				launch_mpv(active_video.local_path, "", active_video.title, "");
			} else {
				play_loading = true;
				snprintf(watch_status, sizeof(watch_status), "Resolving stream...");
				spawn_job(JOB_PLAY, "play", active_video.id);
			}
		}
		break;
	case ACT_SEEK_BACK:
		if (mpv_active && mpv_ctx) {
			const char *cmd[] = { "seek", "-10", "relative", NULL };
			mpv_command_async(mpv_ctx, 0, cmd);
			if (mpv_pos > 10) mpv_pos -= 10;
			else mpv_pos = 0;
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
		}
		break;
	case ACT_SEEK_FWD:
		if (mpv_active && mpv_ctx) {
			const char *cmd[] = { "seek", "10", "relative", NULL };
			mpv_command_async(mpv_ctx, 0, cmd);
			mpv_pos += 10;
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
		}
		break;
	case ACT_SEEK_PCT:
		if (mpv_active && mpv_ctx && mpv_dur > 0.1) {
			char pct[16];
			snprintf(pct, sizeof(pct), "%d", arg);
			const char *cmd[] = { "seek", pct, "absolute-percent", NULL };
			mpv_command_async(mpv_ctx, 0, cmd);
			mpv_pos = mpv_dur * arg / 100.0;
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
		}
		break;
	case ACT_FULLSCREEN:
		if (mpv_active) {
			mpv_fullscreen = !mpv_fullscreen;
			set_shell_orient(mpv_fullscreen);
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
		} else {
			activate(ACT_PLAY, 0);
		}
		break;
	case ACT_DOWNLOAD:
		if (has_active_video && !dl_active && !active_video.downloaded) {
			confirm_delete_vid[0] = 0;
			spawn_download(&active_video);
		}
		break;
	case ACT_DOWNLOAD_CANCEL:
		if (dl_active) cancel_download();
		break;
	case ACT_DOWNLOAD_DELETE:
		if (has_active_video && active_video.downloaded) {
			if (strcmp(confirm_delete_vid, active_video.id) != 0) {
				snprintf(confirm_delete_vid, sizeof(confirm_delete_vid), "%s", active_video.id);
				snprintf(watch_status, sizeof(watch_status), "Tap confirm to delete downloaded video");
			} else {
				confirm_delete_vid[0] = 0;
				mpv_stop();
				snprintf(watch_status, sizeof(watch_status), "Removing download...");
				spawn_job(JOB_DOWNLOAD_DELETE, "download-delete", active_video.id);
			}
		}
		break;
	case ACT_REFRESH:
		if (arg == FEED_HOME) {
			feeds[FEED_HOME].loading = true;
			spawn_job(JOB_FEED_HOME, "feed", "home");
		} else if (arg == FEED_SUBS) {
			feeds[FEED_SUBS].loading = true;
			spawn_job(JOB_FEED_SUBS, "feed", "subs");
		} else if (arg == FEED_LIBRARY) {
			feeds[FEED_LIBRARY].loading = true;
			spawn_job(JOB_FEED_LIBRARY, "downloads-list", NULL);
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
	if (page < NUM_PIVOTS) zmc_pivot_changed();
	if (page == PAGE_HOME && !feeds[FEED_HOME].loaded && !feeds[FEED_HOME].loading && cur_job == JOB_NONE) {
		feeds[FEED_HOME].loading = true;
		spawn_job(JOB_FEED_HOME, "feed", "home");
	} else if (page == PAGE_SUBS && !feeds[FEED_SUBS].loaded && !feeds[FEED_SUBS].loading && cur_job == JOB_NONE) {
		feeds[FEED_SUBS].loading = true;
		spawn_job(JOB_FEED_SUBS, "feed", "subs");
	} else if (page == PAGE_LIBRARY && !feeds[FEED_LIBRARY].loaded && !feeds[FEED_LIBRARY].loading && cur_job == JOB_NONE) {
		feeds[FEED_LIBRARY].loading = true;
		spawn_job(JOB_FEED_LIBRARY, "downloads-list", NULL);
	} else if (page == PAGE_WATCH && has_active_video) {
		if (auto_play_local) {
			auto_play_local = false;
			if (active_video.local_path[0] && access(active_video.local_path, R_OK) == 0) {
				snprintf(watch_status, sizeof(watch_status), "Playing from Library (offline)");
				launch_mpv(active_video.local_path, "", active_video.title, "");
			}
		}
		if (!feeds[FEED_UPNEXT].loaded && !feeds[FEED_UPNEXT].loading && cur_job == JOB_NONE) {
			feeds[FEED_UPNEXT].loading = true;
			spawn_job(JOB_WATCH_INFO, "watch-info", active_video.id);
		}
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
		if (mpv_fullscreen) {
			mpv_fullscreen = false;
			set_shell_orient(false);
			hud_visible = true;
			hud_ticks = 35;
			hud_dirty = true;
			zmc_present();
			return true;
		}
		mpv_stop();
		zmc_go(cur_return_page, -1);
		return true;
	}
	if (zmc.page != PAGE_HOME) {
		zmc_go(PAGE_HOME, -1);
		return true;
	}
	return false;
}

static void make_quad(double lx, double ly, double lw, double lh, bool rot, double c[4][3]) {
	if (!rot) {
		c[0][0] = lx;      c[0][1] = ly;      c[0][2] = 0;
		c[1][0] = lx + lw; c[1][1] = ly;      c[1][2] = 0;
		c[2][0] = lx;      c[2][1] = ly + lh; c[2][2] = 0;
		c[3][0] = lx + lw; c[3][1] = ly + lh; c[3][2] = 0;
	} else {
		c[0][0] = zmc.width - ly;        c[0][1] = lx;      c[0][2] = 0;
		c[1][0] = zmc.width - ly;        c[1][1] = lx + lw; c[1][2] = 0;
		c[2][0] = zmc.width - (ly + lh); c[2][1] = lx;      c[2][2] = 0;
		c[3][0] = zmc.width - (ly + lh); c[3][1] = lx + lw; c[3][2] = 0;
	}
}

static void overlay(int page) {
	if (page != PAGE_WATCH || !mpv_ctx || !mpv_active) return;
	if (!mpv_ensure_gl()) return;

	bool rot = mpv_fullscreen && !zmc_landscape();
	double sw = mpv_fullscreen ? (rot ? zmc.height : zmc.width) : watch_stage_w;
	double sh = mpv_fullscreen ? (rot ? zmc.width : zmc.height) : watch_stage_h;
	double sx = 0, sy = mpv_fullscreen ? 0 : (watch_stage_y - zmc.scroll);
	if (!mpv_fullscreen && (sy + sh <= watch_stage_y || sy >= zmc.height)) return;

	double vid_w = sw, vid_h = sh, ox = 0, oy = 0;
	if (mpv_fullscreen) {
		vid_h = floor(sw * 9.0 / 16.0);
		if (vid_h > sh) {
			vid_h = sh;
			vid_w = floor(sh * 16.0 / 9.0);
		}
		ox = (sw - vid_w) / 2.0;
		oy = (sh - vid_h) / 2.0;
	}

	int fw = mpv_fullscreen ? 1280 : 854;
	int fh = (int)(fw * vid_h / vid_w);
	if (fh < 64) fh = 64;
	uint64_t uflags = mpv_render_context_update(mpv_gl);
	bool did_render = false;
	if ((uflags & MPV_RENDER_UPDATE_FRAME) || fw != mpv_fbo_w || fh != mpv_fbo_h) {
		mpv_ensure_fbo(fw, fh);
		mpv_opengl_fbo fbo = { .fbo = (int)mpv_fbo, .w = mpv_fbo_w, .h = mpv_fbo_h, .internal_format = GL_RGBA };
		int flip_y = 0;
		int no_block = 0;
		mpv_render_param rparams[] = {
			{ MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
			{ MPV_RENDER_PARAM_FLIP_Y, &flip_y },
			{ MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &no_block },
			{ MPV_RENDER_PARAM_INVALID, NULL },
		};
		mpv_render_context_render(mpv_gl, rparams);
		zmc_gpu_gl_restore();
		mpv_need_render = false;
		if (uflags & MPV_RENDER_UPDATE_FRAME) {
			mpv_has_frame = true;
			did_render = true;
		}
	}
	if (!mpv_has_frame) return;

	if (!mpv_fullscreen) {
		zmc_gpu_clip(0, watch_stage_y, zmc.width, zmc.height - watch_stage_y);
	} else {
		zmc_gpu_rect(0, 0, zmc.width, zmc.height, 0, 0, 0);
	}
	double vcorners[4][3];
	make_quad(sx + ox, sy + oy, vid_w, vid_h, rot, vcorners);
	zmc_gpu_gl_tex((unsigned)mpv_tex, vcorners, 1.0);

	if (hud_visible) {
		if (!hud_sf) {
			hud_sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 400, 144);
			hud_dirty = true;
		}
		if (hud_dirty && hud_sf) {
			cairo_t *cr = cairo_create(hud_sf);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_rgba(cr, 0, 0, 0, 0);
			cairo_paint(cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
			cairo_scale(cr, 2.0, 2.0);
			double cx = 100.0, cy = 36.0, main_r = 28.0, side_r = 20.0, gap = 64.0;
			/* -10s */
			cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
			cairo_arc(cr, cx - gap, cy, side_r, 0, 2 * M_PI);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 2.0);
			cairo_arc(cr, cx - gap, cy, side_r, 0, 2 * M_PI);
			cairo_stroke(cr);
			zmc_text(cr, "-10", "Segoe UI Semibold", 12, cx - gap - 11, cy - 8, 0);
			/* Play / Pause */
			cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
			cairo_arc(cr, cx, cy, main_r, 0, 2 * M_PI);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 2.5);
			cairo_arc(cr, cx, cy, main_r, 0, 2 * M_PI);
			cairo_stroke(cr);
			if (mpv_active && !mpv_paused) {
				cairo_rectangle(cr, cx - 8, cy - 11, 5, 22);
				cairo_rectangle(cr, cx + 3, cy - 11, 5, 22);
				cairo_fill(cr);
			} else {
				cairo_move_to(cr, cx - 7, cy - 12);
				cairo_line_to(cr, cx + 13, cy);
				cairo_line_to(cr, cx - 7, cy + 12);
				cairo_close_path(cr);
				cairo_fill(cr);
			}
			/* +10s */
			cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
			cairo_arc(cr, cx + gap, cy, side_r, 0, 2 * M_PI);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 2.0);
			cairo_arc(cr, cx + gap, cy, side_r, 0, 2 * M_PI);
			cairo_stroke(cr);
			zmc_text(cr, "+10", "Segoe UI Semibold", 12, cx + gap - 12, cy - 8, 0);
			cairo_destroy(cr);
			hud_rev++;
			hud_dirty = false;
		}
		if (hud_sf) {
			double trc[4][3];
			make_quad(sx + (sw - 200.0) / 2.0, sy + (sh - 72.0) / 2.0, 200.0, 72.0, rot, trc);
			zmc_gpu_quad(hud_sf, hud_rev, trc, 1.0);
		}
		if (!fs_sf) {
			fs_sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 72, 72);
			if (fs_sf) {
				cairo_t *cr = cairo_create(fs_sf);
				cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
				cairo_set_source_rgba(cr, 0, 0, 0, 0);
				cairo_paint(cr);
				cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
				cairo_scale(cr, 2.0, 2.0);
				cairo_set_source_rgba(cr, 0, 0, 0, 0.50);
				cairo_rectangle(cr, 4, 4, 28, 28);
				cairo_fill(cr);
				cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_set_line_width(cr, 2.0);
				double fx = 10, fy = 10;
				cairo_move_to(cr, fx, fy + 5); cairo_line_to(cr, fx, fy); cairo_line_to(cr, fx + 5, fy);
				cairo_move_to(cr, fx + 11, fy); cairo_line_to(cr, fx + 16, fy); cairo_line_to(cr, fx + 16, fy + 5);
				cairo_move_to(cr, fx, fy + 11); cairo_line_to(cr, fx, fy + 16); cairo_line_to(cr, fx + 5, fy + 16);
				cairo_move_to(cr, fx + 11, fy + 16); cairo_line_to(cr, fx + 16, fy + 16); cairo_line_to(cr, fx + 16, fy + 11);
				cairo_stroke(cr);
				cairo_destroy(cr);
			}
		}
		if (fs_sf) {
			double fsc[4][3];
			make_quad(sx + sw - 38.0, sy + sh - 38.0, 36.0, 36.0, rot, fsc);
			zmc_gpu_quad(fs_sf, 1, fsc, 1.0);
		}
		if (!time_sf) {
			time_sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 280, 48);
			time_dirty = true;
		}
		if (time_dirty && time_sf) {
			char tcode[64];
			int ipos = (int)mpv_pos, idur = (int)mpv_dur;
			if (mpv_active && idur > 0) snprintf(tcode, sizeof(tcode), "%d:%02d / %d:%02d", ipos / 60, ipos % 60, idur / 60, idur % 60);
			else snprintf(tcode, sizeof(tcode), "%d:%02d", ipos / 60, ipos % 60);
			cairo_t *cr = cairo_create(time_sf);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_rgba(cr, 0, 0, 0, 0);
			cairo_paint(cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
			cairo_scale(cr, 2.0, 2.0);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.50);
			cairo_rectangle(cr, 0, 0, 112, 22);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			zmc_text(cr, tcode, "Segoe UI Semibold", 12, 6, 3, 0);
			cairo_destroy(cr);
			time_rev++;
			time_dirty = false;
		}
		if (time_sf) {
			double tcorners[4][3];
			make_quad(sx + 12, sy + sh - 30, 140, 24, rot, tcorners);
			zmc_gpu_quad(time_sf, time_rev, tcorners, 1.0);
		}
		double frac = (mpv_active && mpv_dur > 0.1) ? (mpv_pos / mpv_dur) : 0.0;
		if (frac < 0) frac = 0;
		if (frac > 1) frac = 1;
		double ar = ((zmc.accent >> 16) & 0xff) / 255.0;
		double ag = ((zmc.accent >> 8) & 0xff) / 255.0;
		double ab = (zmc.accent & 0xff) / 255.0;
		if (rot) {
			zmc_gpu_rect(0, 0, 4.0, sw, 0.25, 0.25, 0.25);
			zmc_gpu_rect(0, 0, 4.0, sw * frac, ar, ag, ab);
		} else {
			zmc_gpu_rect(sx, sy + sh - 4.0, sw, 4.0, 0.25, 0.25, 0.25);
			zmc_gpu_rect(sx, sy + sh - 4.0, sw * frac, 4.0, ar, ag, ab);
		}
	} else if (mpv_dur > 0.1) {
		double frac = mpv_pos / mpv_dur;
		if (frac < 0) frac = 0;
		if (frac > 1) frac = 1;
		double ar = ((zmc.accent >> 16) & 0xff) / 255.0;
		double ag = ((zmc.accent >> 8) & 0xff) / 255.0;
		double ab = (zmc.accent & 0xff) / 255.0;
		if (rot) zmc_gpu_rect(0, 0, 3.0, sw * frac, ar, ag, ab);
		else zmc_gpu_rect(sx, sy + sh - 3.0, sw * frac, 3.0, ar, ag, ab);
	}
	if (!mpv_fullscreen) zmc_gpu_gl_restore();
	if (did_render) mpv_render_context_report_swap(mpv_gl);
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	(void)id; (void)time;
	if (zmc.page != PAGE_WATCH || !mpv_active || !mpv_has_frame) {
		touch_stage_own = false;
		return false;
	}
	if (mpv_fullscreen) {
		bool rot = !zmc_landscape();
		double lx = rot ? y : x;
		double ly = rot ? (zmc.width - x) : y;
		double lw = rot ? zmc.height : zmc.width;
		double lh = rot ? zmc.width : zmc.height;
		if (phase == 0) {
			touch_down_x = touch_last_x = lx;
			touch_down_y = touch_last_y = ly;
			touch_down_ms = time;
			return true;
		}
		if (phase == 1) {
			touch_last_x = lx;
			touch_last_y = ly;
			return true;
		}
		if (phase == 2 && (time - touch_down_ms >= 25) && hypot(touch_last_x - touch_down_x, touch_last_y - touch_down_y) < 20) {
			double tx = touch_last_x, ty = touch_last_y;
			if (!hud_visible) {
				hud_visible = true;
				hud_ticks = 35;
				hud_dirty = true;
				zmc_present();
			} else if (ty >= lh - 44 && tx >= lw - 52) {
				activate(ACT_FULLSCREEN, 0);
			} else if (ty >= lh - 32 && tx < lw - 52) {
				int pct = (int)(tx * 100.0 / (lw - 52.0));
				if (pct < 0) pct = 0;
				if (pct > 99) pct = 99;
				activate(ACT_SEEK_PCT, pct);
			} else if (fabs(ty - lh / 2.0) <= 44) {
				double cx = lw / 2.0;
				if (fabs(tx - (cx - 64)) <= 32) activate(ACT_SEEK_BACK, 0);
				else if (fabs(tx - cx) <= 36) activate(ACT_PLAY, 0);
				else if (fabs(tx - (cx + 64)) <= 32) activate(ACT_SEEK_FWD, 0);
				else { hud_visible = false; zmc_present(); }
			} else {
				hud_visible = false;
				zmc_present();
			}
		}
		return true;
	}
	double sy = watch_stage_y - zmc.scroll;
	if (phase == 0 && !hud_visible && y >= watch_stage_y && y >= sy && y <= sy + watch_stage_h) {
		touch_stage_own = true;
		touch_down_x = touch_last_x = x;
		touch_down_y = touch_last_y = y;
		touch_down_ms = time;
		return true;
	}
	if (touch_stage_own) {
		if (phase == 1) {
			touch_last_x = x;
			touch_last_y = y;
		} else {
			if (phase == 2 && (time - touch_down_ms >= 25) && hypot(touch_last_x - touch_down_x, touch_last_y - touch_down_y) < 20) {
				hud_visible = true;
				hud_ticks = 35;
				hud_dirty = true;
				zmc_present();
			}
			touch_stage_own = false;
		}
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
	.overlay = overlay,
	.touch = touch,
	.overlay_above_header = true,
};

int main(void) {
	zmc_every(100, tick);
	spawn_job(JOB_AUTH_STATUS, "auth-status", NULL);
	int rc = zmc_run(&app, PAGE_HOME);
	if (mpv_fullscreen) set_shell_orient(false);
	if (mpv_gl) mpv_render_context_free(mpv_gl);
	if (mpv_ctx) mpv_terminate_destroy(mpv_ctx);
	if (hud_sf) cairo_surface_destroy(hud_sf);
	if (fs_sf) cairo_surface_destroy(fs_sf);
	if (time_sf) cairo_surface_destroy(time_sf);
	if (mpv_wake_pipe[0] >= 0) close(mpv_wake_pipe[0]);
	if (mpv_wake_pipe[1] >= 0) close(mpv_wake_pipe[1]);
	if (dl_fd >= 0) close(dl_fd);
	if (dl_pid > 0) {
		if (kill(-dl_pid, SIGTERM) != 0) kill(dl_pid, SIGTERM);
		waitpid(dl_pid, NULL, 0);
	}
	for (int i = 0; i < NUM_FEEDS; i++) clear_feed(&feeds[i]);
	if (active_video.thumb) cairo_surface_destroy(active_video.thumb);
	return rc;
}
