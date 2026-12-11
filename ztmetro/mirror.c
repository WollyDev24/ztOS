/*
 * ztmetro/mirror.c — GPU-downscaled live screen stream + direct input over
 * $XDG_RUNTIME_DIR/ztmetro-mirror.sock (used by scripts/ztscrcpy.py).
 *
 * Included directly by ztmetro.c so it shares struct zt_server and its
 * touch/nav/keyboard dispatchers without an IPC round-trip.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <turbojpeg.h>

#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif

#define MIRROR_TOUCH_ID 950
#define MIRROR_MAGIC    0x5A544D31u /* "ZTM1" */

enum {
	MIRROR_PKT_CONFIG = 0x01, /* u16 max_dim, u8 quality, u8 max_fps */
	MIRROR_PKT_TOUCH  = 0x02, /* u8 action(0=down,1=move,2=up), u16 x_norm, u16 y_norm */
	MIRROR_PKT_NAV    = 0x03, /* u8 which(0=back,1=start,2=search,3=pwr,4=wake,5=vol+,6=vol-,7=switcher) */
	MIRROR_PKT_KEY    = 0x04, /* u8 state(0=up,1=down), u32 evdev_keycode, u8 mods(1=shift,2=ctrl,4=alt) */
	MIRROR_PKT_TEXT   = 0x05, /* u16 len, utf8[len] */
};

typedef void (*mirror_blit_fn)(GLint, GLint, GLint, GLint, GLint, GLint,
	GLint, GLint, GLbitfield, GLenum);

struct zt_mirror {
	struct zt_server *server;
	int listen_fd;
	int client_fd;
	struct wl_event_source *listen_src;
	struct wl_event_source *client_src;
	uint8_t rx_buf[512];
	size_t rx_len;

	uint16_t max_dim;
	uint8_t quality;
	uint8_t max_fps;
	uint32_t last_cap_ms;
	bool touch_down;

	/* GL downscale target */
	GLuint fbo;
	GLuint tex;
	int dst_w;
	int dst_h;
	bool blit_checked;
	mirror_blit_fn blit_fn;
	GLuint copy_tex;
	int copy_w;
	int copy_h;
	GLuint quad_prog;
	GLint quad_u_tex;

	/* Async TurboJPEG encoder + socket sender thread */
	pthread_mutex_t mu;
	pthread_cond_t cv;
	pthread_t thread;
	bool thread_started;
	int send_fd;
	uint8_t *slot_rgba;
	size_t slot_cap;
	int slot_w;
	int slot_h;
	uint8_t slot_quality;
	bool slot_ready;
	bool encoder_busy;
};

static struct zt_mirror g_mirror = {
	.listen_fd = -1,
	.client_fd = -1,
	.send_fd = -1,
	.max_dim = 960,
	.quality = 80,
	.max_fps = 60,
};

static bool mirror_active(void) {
	return g_mirror.client_fd >= 0;
}

static int mirror_send_all(int fd, const void *buf, size_t len) {
	const uint8_t *p = buf;
	size_t rem = len;
	while (rem > 0) {
		ssize_t n = send(fd, p, rem, MSG_NOSIGNAL);
		if (n > 0) {
			p += (size_t)n;
			rem -= (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			struct pollfd pfd = { .fd = fd, .events = POLLOUT };
			int pr = poll(&pfd, 1, 2000);
			if (pr > 0 && (pfd.revents & POLLOUT)) {
				continue;
			}
			if (pr < 0 && errno == EINTR) {
				continue;
			}
		}
		return -1;
	}
	return 0;
}

static void *mirror_encoder_thread(void *arg) {
	(void)arg;
	tjhandle tj = tjInitCompress();
	uint8_t *rgba_work = NULL;
	size_t rgba_cap = 0;
	unsigned char *jpeg_buf = NULL;
	size_t jpeg_cap = 0;

	for (;;) {
		pthread_mutex_lock(&g_mirror.mu);
		while (!g_mirror.slot_ready || g_mirror.send_fd < 0) {
			pthread_cond_wait(&g_mirror.cv, &g_mirror.mu);
		}
		int w = g_mirror.slot_w;
		int h = g_mirror.slot_h;
		uint8_t q = g_mirror.slot_quality;
		int fd = g_mirror.send_fd;
		size_t need = (size_t)w * (size_t)h * 4;
		if (rgba_cap < need) {
			uint8_t *next = realloc(rgba_work, need);
			if (!next) {
				g_mirror.slot_ready = false;
				pthread_mutex_unlock(&g_mirror.mu);
				continue;
			}
			rgba_work = next;
			rgba_cap = need;
		}
		memcpy(rgba_work, g_mirror.slot_rgba, need);
		g_mirror.slot_ready = false;
		g_mirror.encoder_busy = true;
		pthread_mutex_unlock(&g_mirror.mu);

		unsigned long jpeg_size = 0;
		bool ok = false;
		if (tj) {
			unsigned long max_sz = tjBufSize(w, h, TJSAMP_420);
			if (jpeg_cap < max_sz) {
				unsigned char *next = tjAlloc((int)max_sz);
				if (next) {
					if (jpeg_buf) tjFree(jpeg_buf);
					jpeg_buf = next;
					jpeg_cap = max_sz;
				}
			}
			if (jpeg_buf && jpeg_cap >= max_sz) {
				jpeg_size = (unsigned long)jpeg_cap;
				if (tjCompress2(tj, rgba_work, w, 0, h, TJPF_RGBA,
						&jpeg_buf, &jpeg_size, TJSAMP_420, q,
						TJFLAG_FASTDCT | TJFLAG_NOREALLOC) == 0) {
					ok = true;
				}
			}
		}

		if (ok && jpeg_size > 0) {
			uint8_t hdr[16];
			uint32_t magic = htonl(MIRROR_MAGIC);
			uint16_t ww = htons((uint16_t)w);
			uint16_t hh = htons((uint16_t)h);
			uint32_t flags = 0;
			uint32_t jlen = htonl((uint32_t)jpeg_size);
			memcpy(hdr + 0, &magic, 4);
			memcpy(hdr + 4, &ww, 2);
			memcpy(hdr + 6, &hh, 2);
			memcpy(hdr + 8, &flags, 4);
			memcpy(hdr + 12, &jlen, 4);

			if (mirror_send_all(fd, hdr, sizeof(hdr)) != 0 ||
					mirror_send_all(fd, jpeg_buf, (size_t)jpeg_size) != 0) {
				pthread_mutex_lock(&g_mirror.mu);
				if (g_mirror.send_fd == fd) {
					shutdown(g_mirror.send_fd, SHUT_RDWR);
					close(g_mirror.send_fd);
					g_mirror.send_fd = -1;
				}
				pthread_mutex_unlock(&g_mirror.mu);
			}
		}

		pthread_mutex_lock(&g_mirror.mu);
		g_mirror.encoder_busy = false;
		pthread_mutex_unlock(&g_mirror.mu);
	}
	return NULL;
}

static bool mirror_ascii_to_evdev(unsigned char c, uint32_t *kc, bool *shift) {
	if (c >= 'a' && c <= 'z') { *kc = KEY_A + (c - 'a'); *shift = false; return true; }
	if (c >= 'A' && c <= 'Z') { *kc = KEY_A + (c - 'A'); *shift = true; return true; }
	if (c >= '1' && c <= '9') { *kc = KEY_1 + (c - '1'); *shift = false; return true; }
	if (c == '0') { *kc = KEY_0; *shift = false; return true; }
	switch (c) {
	case ' ':  *kc = KEY_SPACE; *shift = false; return true;
	case '\n': case '\r': *kc = KEY_ENTER; *shift = false; return true;
	case '\t': *kc = KEY_TAB; *shift = false; return true;
	case '-':  *kc = KEY_MINUS; *shift = false; return true;
	case '_':  *kc = KEY_MINUS; *shift = true; return true;
	case '=':  *kc = KEY_EQUAL; *shift = false; return true;
	case '+':  *kc = KEY_EQUAL; *shift = true; return true;
	case '[':  *kc = KEY_LEFTBRACE; *shift = false; return true;
	case '{':  *kc = KEY_LEFTBRACE; *shift = true; return true;
	case ']':  *kc = KEY_RIGHTBRACE; *shift = false; return true;
	case '}':  *kc = KEY_RIGHTBRACE; *shift = true; return true;
	case '\\': *kc = KEY_BACKSLASH; *shift = false; return true;
	case '|':  *kc = KEY_BACKSLASH; *shift = true; return true;
	case ';':  *kc = KEY_SEMICOLON; *shift = false; return true;
	case ':':  *kc = KEY_SEMICOLON; *shift = true; return true;
	case '\'': *kc = KEY_APOSTROPHE; *shift = false; return true;
	case '"':  *kc = KEY_APOSTROPHE; *shift = true; return true;
	case '`':  *kc = KEY_GRAVE; *shift = false; return true;
	case '~':  *kc = KEY_GRAVE; *shift = true; return true;
	case ',':  *kc = KEY_COMMA; *shift = false; return true;
	case '<':  *kc = KEY_COMMA; *shift = true; return true;
	case '.':  *kc = KEY_DOT; *shift = false; return true;
	case '>':  *kc = KEY_DOT; *shift = true; return true;
	case '/':  *kc = KEY_SLASH; *shift = false; return true;
	case '?':  *kc = KEY_SLASH; *shift = true; return true;
	case '!':  *kc = KEY_1; *shift = true; return true;
	case '@':  *kc = KEY_2; *shift = true; return true;
	case '#':  *kc = KEY_3; *shift = true; return true;
	case '$':  *kc = KEY_4; *shift = true; return true;
	case '%':  *kc = KEY_5; *shift = true; return true;
	case '^':  *kc = KEY_6; *shift = true; return true;
	case '&':  *kc = KEY_7; *shift = true; return true;
	case '*':  *kc = KEY_8; *shift = true; return true;
	case '(':  *kc = KEY_9; *shift = true; return true;
	case ')':  *kc = KEY_0; *shift = true; return true;
	default:   return false;
	}
}

static void mirror_inject_text(struct zt_server *server, const char *text) {
	if (!server->screen_on || !text[0]) {
		return;
	}
	activity(server);
	if (server->auth_active) {
		auth_input(server, 0, text);
		return;
	}
	struct zt_text_input *ti;
	wl_list_for_each(ti, &server->text_inputs, link) {
		if (ti->input->current_enabled && ti->input->focused_surface &&
				ti->input->focused_surface == server->seat->keyboard_state.focused_surface) {
			wlr_text_input_v3_send_commit_string(ti->input, text);
			wlr_text_input_v3_send_done(ti->input);
			return;
		}
	}
	bool saved_ctrl = server->osk_ctrl;
	bool saved_alt = server->osk_alt;
	server->osk_ctrl = false;
	server->osk_alt = false;
	for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
		uint32_t kc = 0;
		bool shift = false;
		if (mirror_ascii_to_evdev(*p, &kc, &shift)) {
			vkbd_send(server, kc, shift);
		}
	}
	server->osk_ctrl = saved_ctrl;
	server->osk_alt = saved_alt;
}

static void mirror_inject_key(struct zt_server *server, uint8_t state, uint32_t keycode, uint8_t mods) {
	if (!server->screen_on) {
		return;
	}
	activity(server);
	if (server->auth_active) {
		if (state) {
			auth_input(server, keycode, "");
		}
		return;
	}
	struct xkb_keymap *keymap = server->vkbd.keymap;
	uint32_t depressed = 0;
	if (mods & 1) depressed |= 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
	if (mods & 2) depressed |= 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
	if (mods & 4) depressed |= 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT);
	struct wlr_keyboard_modifiers m = { .depressed = depressed };
	wlr_seat_set_keyboard(server->seat, &server->vkbd);
	wlr_seat_keyboard_notify_modifiers(server->seat, &m);
	wlr_seat_keyboard_notify_key(server->seat, now_ms(), keycode,
		state ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
	if (!state && mods) {
		struct wlr_keyboard_modifiers none = {0};
		wlr_seat_keyboard_notify_modifiers(server->seat, &none);
	}
}

static void mirror_disconnect(struct zt_server *server) {
	if (g_mirror.touch_down) {
		g_mirror.touch_down = false;
		touch_end(server, MIRROR_TOUCH_ID, now_ms(), true);
	}
	if (g_mirror.client_src) {
		wl_event_source_remove(g_mirror.client_src);
		g_mirror.client_src = NULL;
	}
	if (g_mirror.client_fd >= 0) {
		close(g_mirror.client_fd);
		g_mirror.client_fd = -1;
	}
	pthread_mutex_lock(&g_mirror.mu);
	if (g_mirror.send_fd >= 0) {
		shutdown(g_mirror.send_fd, SHUT_RDWR);
		close(g_mirror.send_fd);
		g_mirror.send_fd = -1;
	}
	g_mirror.slot_ready = false;
	pthread_mutex_unlock(&g_mirror.mu);
	g_mirror.rx_len = 0;
	wlr_log(WLR_INFO, "mirror: client disconnected");
}

static int mirror_dispatch_packets(struct zt_server *server) {
	size_t off = 0;
	while (off < g_mirror.rx_len) {
		uint8_t op = g_mirror.rx_buf[off];
		size_t avail = g_mirror.rx_len - off;
		if (op == MIRROR_PKT_CONFIG) {
			if (avail < 5) break;
			uint16_t raw_dim;
			memcpy(&raw_dim, g_mirror.rx_buf + off + 1, 2);
			uint16_t dim = ntohs(raw_dim);
			uint8_t q = g_mirror.rx_buf[off + 3];
			uint8_t fps = g_mirror.rx_buf[off + 4];
			g_mirror.max_dim = dim < 180 ? 180 : dim > 1440 ? 1440 : dim;
			g_mirror.quality = q < 20 ? 20 : q > 95 ? 95 : q;
			g_mirror.max_fps = fps < 1 ? 1 : fps > 60 ? 60 : fps;
			if (!server->screen_on) {
				screen_set(server, true);
			}
			activity(server);
			damage(server);
			off += 5;
		} else if (op == MIRROR_PKT_TOUCH) {
			if (avail < 6) break;
			uint8_t action = g_mirror.rx_buf[off + 1];
			uint16_t rx, ry;
			memcpy(&rx, g_mirror.rx_buf + off + 2, 2);
			memcpy(&ry, g_mirror.rx_buf + off + 4, 2);
			double px = (double)ntohs(rx) / 65535.0 * server->width;
			double py = (double)ntohs(ry) / 65535.0 * server->height;
			uint32_t t = now_ms();
			if (action == 0) {
				if (!server->screen_on) {
					screen_set(server, true);
				}
				g_mirror.touch_down = true;
				touch_begin(server, MIRROR_TOUCH_ID, px, py, t);
			} else if (action == 1) {
				if (g_mirror.touch_down) {
					touch_update(server, MIRROR_TOUCH_ID, px, py, t);
				}
			} else if (action == 2) {
				if (g_mirror.touch_down) {
					g_mirror.touch_down = false;
					touch_end(server, MIRROR_TOUCH_ID, t, false);
				}
			}
			off += 6;
		} else if (op == MIRROR_PKT_NAV) {
			if (avail < 2) break;
			uint8_t which = g_mirror.rx_buf[off + 1];
			activity(server);
			if (which == 0) nav_activate(server, NAV_BACK);
			else if (which == 1) nav_activate(server, NAV_START);
			else if (which == 2) nav_activate(server, NAV_SEARCH);
			else if (which == 3) screen_set(server, !server->screen_on);
			else if (which == 4) { screen_set(server, true); damage(server); }
			else if (which == 5) volume_step(server, 1);
			else if (which == 6) volume_step(server, -1);
			else if (which == 7) {
				if (server->switcher) switcher_close(server);
				else switcher_open(server);
			}
			off += 2;
		} else if (op == MIRROR_PKT_KEY) {
			if (avail < 7) break;
			uint8_t state = g_mirror.rx_buf[off + 1];
			uint32_t raw_kc;
			memcpy(&raw_kc, g_mirror.rx_buf + off + 2, 4);
			uint8_t mods = g_mirror.rx_buf[off + 6];
			mirror_inject_key(server, state, ntohl(raw_kc), mods);
			off += 7;
		} else if (op == MIRROR_PKT_TEXT) {
			if (avail < 3) break;
			uint16_t raw_len;
			memcpy(&raw_len, g_mirror.rx_buf + off + 1, 2);
			uint16_t len = ntohs(raw_len);
			if (len > 256) {
				return -1;
			}
			if (avail < 3u + len) break;
			char text[257];
			memcpy(text, g_mirror.rx_buf + off + 3, len);
			text[len] = '\0';
			mirror_inject_text(server, text);
			off += 3u + len;
		} else {
			return -1;
		}
	}
	if (off > 0) {
		memmove(g_mirror.rx_buf, g_mirror.rx_buf + off, g_mirror.rx_len - off);
		g_mirror.rx_len -= off;
	}
	return 0;
}

static int mirror_client_readable(int fd, uint32_t mask, void *data) {
	struct zt_server *server = data;
	if ((mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) && !(mask & WL_EVENT_READABLE)) {
		mirror_disconnect(server);
		return 0;
	}
	ssize_t n = recv(fd, g_mirror.rx_buf + g_mirror.rx_len,
		sizeof(g_mirror.rx_buf) - g_mirror.rx_len, MSG_DONTWAIT);
	if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
		mirror_disconnect(server);
		return 0;
	}
	if (n > 0) {
		g_mirror.rx_len += (size_t)n;
		if (mirror_dispatch_packets(server) < 0) {
			mirror_disconnect(server);
		}
	}
	return 0;
}

static int mirror_accept(int fd, uint32_t mask, void *data) {
	(void)mask;
	struct zt_server *server = data;
	int cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (cfd < 0) {
		return 0;
	}
	if (g_mirror.client_fd >= 0) {
		mirror_disconnect(server);
	}
	int sfd = fcntl(cfd, F_DUPFD_CLOEXEC, 0);
	if (sfd < 0) {
		close(cfd);
		return 0;
	}
	g_mirror.client_fd = cfd;
	g_mirror.rx_len = 0;
	g_mirror.max_dim = 960;
	g_mirror.quality = 80;
	g_mirror.max_fps = 60;
	g_mirror.last_cap_ms = 0;

	pthread_mutex_lock(&g_mirror.mu);
	g_mirror.send_fd = sfd;
	g_mirror.slot_ready = false;
	pthread_mutex_unlock(&g_mirror.mu);

	if (!g_mirror.thread_started) {
		g_mirror.thread_started = pthread_create(&g_mirror.thread, NULL,
			mirror_encoder_thread, NULL) == 0;
	}
	g_mirror.client_src = wl_event_loop_add_fd(server->loop, cfd,
		WL_EVENT_READABLE | WL_EVENT_HANGUP | WL_EVENT_ERROR,
		mirror_client_readable, server);
	if (!server->screen_on) {
		screen_set(server, true);
	}
	activity(server);
	damage(server);
	wlr_log(WLR_INFO, "mirror: client connected");
	return 0;
}

static void mirror_init(struct zt_server *server) {
	g_mirror.server = server;
	signal(SIGPIPE, SIG_IGN);
	pthread_mutex_init(&g_mirror.mu, NULL);
	pthread_cond_init(&g_mirror.cv, NULL);

	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char path[108];
	snprintf(path, sizeof(path), "%s/ztmetro-mirror.sock", runtime ? runtime : "/tmp");
	unlink(path);

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		wlr_log(WLR_ERROR, "mirror: socket failed: %s", strerror(errno));
		return;
	}
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 2) != 0) {
		wlr_log(WLR_ERROR, "mirror: bind/listen %s failed: %s", path, strerror(errno));
		close(fd);
		return;
	}
	chmod(path, 0600);
	g_mirror.listen_fd = fd;
	g_mirror.listen_src = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE,
		mirror_accept, server);
	wlr_log(WLR_INFO, "mirror: listening on %s", path);
}

static bool mirror_ensure_target(int dst_w, int dst_h) {
	if (g_mirror.fbo && g_mirror.dst_w == dst_w && g_mirror.dst_h == dst_h) {
		return true;
	}
	if (g_mirror.fbo) { glDeleteFramebuffers(1, &g_mirror.fbo); g_mirror.fbo = 0; }
	if (g_mirror.tex) { glDeleteTextures(1, &g_mirror.tex); g_mirror.tex = 0; }

	glGenTextures(1, &g_mirror.tex);
	glBindTexture(GL_TEXTURE_2D, g_mirror.tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, dst_w, dst_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, 0);

	glGenFramebuffers(1, &g_mirror.fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, g_mirror.fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_mirror.tex, 0);
	GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		glDeleteFramebuffers(1, &g_mirror.fbo); g_mirror.fbo = 0;
		glDeleteTextures(1, &g_mirror.tex); g_mirror.tex = 0;
		return false;
	}
	g_mirror.dst_w = dst_w;
	g_mirror.dst_h = dst_h;
	return true;
}

static bool mirror_blit_gles2(GLuint dst_fbo, int src_w, int src_h, int dst_w, int dst_h) {
	static const GLfloat corners[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	if (!g_mirror.quad_prog) {
		static const char *vs_src =
			"attribute vec2 pos;\n"
			"varying vec2 uv;\n"
			"void main() { uv = pos; gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0); }\n";
		static const char *fs_src =
			"precision mediump float;\n"
			"varying vec2 uv;\n"
			"uniform sampler2D tex;\n"
			"void main() { gl_FragColor = texture2D(tex, uv); }\n";
		GLuint vs = glCreateShader(GL_VERTEX_SHADER);
		glShaderSource(vs, 1, &vs_src, NULL);
		glCompileShader(vs);
		GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
		glShaderSource(fs, 1, &fs_src, NULL);
		glCompileShader(fs);
		GLuint prog = glCreateProgram();
		glAttachShader(prog, vs);
		glAttachShader(prog, fs);
		glBindAttribLocation(prog, 0, "pos");
		glLinkProgram(prog);
		glDeleteShader(vs);
		glDeleteShader(fs);
		g_mirror.quad_prog = prog;
		g_mirror.quad_u_tex = glGetUniformLocation(prog, "tex");
	}
	if (!g_mirror.copy_tex || g_mirror.copy_w != src_w || g_mirror.copy_h != src_h) {
		if (g_mirror.copy_tex) glDeleteTextures(1, &g_mirror.copy_tex);
		glGenTextures(1, &g_mirror.copy_tex);
		glBindTexture(GL_TEXTURE_2D, g_mirror.copy_tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, src_w, src_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		g_mirror.copy_w = src_w;
		g_mirror.copy_h = src_h;
	}
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g_mirror.copy_tex);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, src_w, src_h);

	glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
	glViewport(0, 0, dst_w, dst_h);
	glDisable(GL_BLEND);
	glUseProgram(g_mirror.quad_prog);
	glUniform1i(g_mirror.quad_u_tex, 0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glDisableVertexAttribArray(0);
	glBindTexture(GL_TEXTURE_2D, 0);
	return glGetError() == GL_NO_ERROR;
}

static void mirror_capture(struct zt_server *server, GLuint fbo, int src_w, int src_h, uint32_t now) {
	if (g_mirror.client_fd < 0 || src_w <= 0 || src_h <= 0) {
		return;
	}
	if (g_mirror.max_fps > 0 && g_mirror.max_fps < 60 &&
			(uint32_t)(now - g_mirror.last_cap_ms) < (1000u / g_mirror.max_fps)) {
		return;
	}
	if (pthread_mutex_trylock(&g_mirror.mu) != 0) {
		return;
	}
	if (g_mirror.send_fd < 0 || g_mirror.encoder_busy || g_mirror.slot_ready) {
		pthread_mutex_unlock(&g_mirror.mu);
		return;
	}

	int max_d = g_mirror.max_dim;
	int dst_w = src_w, dst_h = src_h;
	if (src_w >= src_h && src_w > max_d) {
		dst_w = max_d;
		dst_h = (int)((int64_t)src_h * max_d / src_w);
	} else if (src_h > src_w && src_h > max_d) {
		dst_h = max_d;
		dst_w = (int)((int64_t)src_w * max_d / src_h);
	}
	dst_w &= ~1;
	dst_h &= ~1;
	if (dst_w < 16) dst_w = 16;
	if (dst_h < 16) dst_h = 16;

	size_t need = (size_t)dst_w * (size_t)dst_h * 4;
	if (g_mirror.slot_cap < need) {
		uint8_t *next = realloc(g_mirror.slot_rgba, need);
		if (!next) {
			pthread_mutex_unlock(&g_mirror.mu);
			return;
		}
		g_mirror.slot_rgba = next;
		g_mirror.slot_cap = need;
	}

	GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	while (glGetError() != GL_NO_ERROR) {}

	bool captured = false;
	if (mirror_ensure_target(dst_w, dst_h)) {
		if (!g_mirror.blit_checked) {
			g_mirror.blit_checked = true;
			g_mirror.blit_fn = (mirror_blit_fn)eglGetProcAddress("glBlitFramebuffer");
		}
		bool blitted = false;
		if (g_mirror.blit_fn) {
			glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_mirror.fbo);
			g_mirror.blit_fn(0, 0, src_w, src_h, 0, 0, dst_w, dst_h,
				GL_COLOR_BUFFER_BIT, GL_LINEAR);
			blitted = glGetError() == GL_NO_ERROR;
		}
		if (!blitted) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo);
			blitted = mirror_blit_gles2(g_mirror.fbo, src_w, src_h, dst_w, dst_h);
		}
		if (blitted) {
			glBindFramebuffer(GL_FRAMEBUFFER, g_mirror.fbo);
			glViewport(0, 0, dst_w, dst_h);
			glReadPixels(0, 0, dst_w, dst_h, GL_RGBA, GL_UNSIGNED_BYTE, g_mirror.slot_rgba);
			captured = glGetError() == GL_NO_ERROR;
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, src_w, src_h);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	if (scissor) glEnable(GL_SCISSOR_TEST);
	while (glGetError() != GL_NO_ERROR) {}

	if (captured) {
		g_mirror.slot_w = dst_w;
		g_mirror.slot_h = dst_h;
		g_mirror.slot_quality = g_mirror.quality;
		g_mirror.slot_ready = true;
		g_mirror.last_cap_ms = now;
		pthread_cond_signal(&g_mirror.cv);
	}
	pthread_mutex_unlock(&g_mirror.mu);
	(void)server;
}
