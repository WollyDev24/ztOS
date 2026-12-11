// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "ipc.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define NUM_PIVOTS		3
#define NOTIFY_PAGE_SIZE	32
#define FILES_PAGE_SIZE		32
#define MAX_FILES		512

enum page {
	PAGE_DEVICES = 0,
	PAGE_MEDIA = 1,
	PAGE_NOTIFS = 2,
	PAGE_DEVICE = 3,
	PAGE_FILES = 4,
	PAGE_ADD_HOST = 5,
};

enum action {
	ACT_NEXT_PIVOT = 1,
	ACT_REFRESH,
	ACT_OPEN_DEVICE,
	ACT_OPEN_ADD_HOST,
	ACT_PAIR,
	ACT_ACCEPT_PAIR,
	ACT_REJECT_PAIR,
	ACT_CANCEL_PAIR,
	ACT_UNPAIR,
	ACT_PING,
	ACT_RING,
	ACT_OPEN_FILES,
	ACT_OPEN_MEDIA,
	ACT_PICK_PLAYER,
	ACT_PICK_MEDIA_DEV,
	ACT_MPRIS_PREV,
	ACT_MPRIS_PLAYPAUSE,
	ACT_MPRIS_NEXT,
	ACT_MPRIS_VOL,
	ACT_MPRIS_REFRESH,
	ACT_NOTIFY_MASTER,
	ACT_NOTIFY_APP,
	ACT_NOTIFY_PREV_PAGE,
	ACT_NOTIFY_NEXT_PAGE,
	ACT_FILE_PARENT,
	ACT_FILE_SHORTCUT,
	ACT_FILE_DIR,
	ACT_FILE_PICK,
	ACT_FILE_PREV_PAGE,
	ACT_FILE_NEXT_PAGE,
	ACT_HOST_FOCUS,
	ACT_HOST_ADD,
	ACT_HOST_ADD_USB,
	ACT_HOST_REMOVE,
};

struct ui_device {
	char id[64];
	char name[64];
	char type[32];
	char host[64];
	int port;
	int protocol_version;
	bool reachable;
	bool paired;
	char pair_state[32];
	char verification_key[16];
	int battery_charge;
	bool battery_charging;

	char players[ZTC_MAX_PLAYERS][64];
	int n_players;
	char active_player[64];
	char title[256];
	char artist[256];
	char album[256];
	char now_playing[256];
	bool is_playing;
	int volume;
	bool can_play;
	bool can_pause;
	bool can_go_next;
	bool can_go_previous;
};

struct ui_notify_app {
	char id[128];
	char name[128];
	bool enabled;
};

struct ui_transfer {
	int id;
	char device_id[64];
	char filename[256];
	bool upload;
	int64_t bytes;
	int64_t total;
	bool done;
	bool ok;
	char error[128];
};

struct file_item {
	char name[NAME_MAX + 1];
	bool directory;
	off_t size;
};

static char socket_path[512];
static int ipc_fd = -1;
static char ipc_in_buf[262144];
static size_t ipc_in_len = 0;
static bool daemon_connected = false;
static bool daemon_start_tried = false;

static char local_device_name[64] = "ztOS";
static char local_device_id[64] = "";
static int local_port = 1716;
static bool notify_forward = true;
static char hosts[ZTC_MAX_HOSTS][128];
static int n_hosts = 0;
static struct ui_device devices[ZTC_MAX_DEVICES];
static int n_devices = 0;
static struct ui_notify_app notify_apps[ZTC_MAX_NOTIFY_APPS];
static int n_notify_apps = 0;
static struct ui_transfer transfers[ZTC_MAX_TRANSFERS];
static int n_transfers = 0;

static char selected_device_id[64] = "";
static char media_device_id[64] = "";
static int notify_page = 0;
static int open_picker = 0;
static char toast_msg[256] = "";
static uint32_t toast_until = 0;

static char host_input[128] = "";
static bool host_focused = false;

static char file_home[1024] = "";
static char file_loc[1024] = "";
static struct file_item file_items[MAX_FILES];
static int n_file_items = 0;
static int files_page = 0;

/* ---- Helpers -------------------------------------------------------------- */

static void set_toast(const char *msg)
{
	ztc_strlcpy(toast_msg, msg, sizeof(toast_msg));
	toast_until = zmc_now_ms() + 3500;
}

static struct ui_device *find_ui_device(const char *id)
{
	if (!id || !id[0])
		return NULL;
	for (int i = 0; i < n_devices; i++) {
		if (!strcmp(devices[i].id, id))
			return &devices[i];
	}
	return NULL;
}

static struct ui_device *selected_media_device(void)
{
	struct ui_device *d = find_ui_device(media_device_id);
	if (d && d->paired && d->reachable)
		return d;
	for (int i = 0; i < n_devices; i++) {
		if (devices[i].paired && devices[i].reachable) {
			ztc_strlcpy(media_device_id, devices[i].id, sizeof(media_device_id));
			return &devices[i];
		}
	}
	for (int i = 0; i < n_devices; i++) {
		if (devices[i].paired)
			return &devices[i];
	}
	return NULL;
}

static void human_size(int64_t bytes, char out[48])
{
	const char *units[] = { "B", "KB", "MB", "GB" };
	double s = bytes < 0 ? 0 : (double)bytes;
	int u = 0;
	while (s >= 1024.0 && u < 3) {
		s /= 1024.0;
		u++;
	}
	if (u == 0)
		snprintf(out, 48, "%lld B", (long long)bytes);
	else
		snprintf(out, 48, "%.1f %s", s, units[u]);
}

/* ---- File browser --------------------------------------------------------- */

static int file_cmp(const void *a, const void *b)
{
	const struct file_item *x = a, *y = b;
	if (x->directory != y->directory)
		return y->directory - x->directory;
	return strcasecmp(x->name, y->name);
}

static void scan_files(const char *dir_path)
{
	ztc_strlcpy(file_loc, dir_path, sizeof(file_loc));
	n_file_items = 0;
	files_page = 0;
	DIR *dir = opendir(file_loc);
	if (!dir)
		return;
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL && n_file_items < MAX_FILES) {
		if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") || ent->d_name[0] == '.')
			continue;
		char p[1200];
		if (snprintf(p, sizeof(p), "%s/%s", file_loc, ent->d_name) >= (int)sizeof(p))
			continue;
		struct stat st;
		if (stat(p, &st) != 0)
			continue;
		if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
			continue;
		struct file_item *it = &file_items[n_file_items++];
		ztc_strlcpy(it->name, ent->d_name, sizeof(it->name));
		it->directory = S_ISDIR(st.st_mode);
		it->size = st.st_size;
	}
	closedir(dir);
	qsort(file_items, (size_t)n_file_items, sizeof(file_items[0]), file_cmp);
}

/* ---- IPC Client ----------------------------------------------------------- */

static void ipc_send_json(json_t *obj)
{
	if (ipc_fd < 0) {
		json_decref(obj);
		return;
	}
	char *raw = json_dumps(obj, JSON_COMPACT);
	json_decref(obj);
	if (!raw)
		return;
	size_t len = strlen(raw);
	char *msg = malloc(len + 2);
	if (!msg) {
		free(raw);
		return;
	}
	memcpy(msg, raw, len);
	msg[len] = '\n';
	msg[len + 1] = 0;
	free(raw);

	size_t off = 0;
	while (off < len + 1) {
		ssize_t nw = write(ipc_fd, msg + off, len + 1 - off);
		if (nw > 0)
			off += (size_t)nw;
		else if (nw < 0 && errno == EINTR)
			continue;
		else
			break;
	}
	free(msg);
}

static void ipc_cmd(const char *cmd, const char *device_id)
{
	json_t *o = json_object();
	json_object_set_new(o, "cmd", json_string(cmd));
	if (device_id && device_id[0])
		json_object_set_new(o, "device_id", json_string(device_id));
	ipc_send_json(o);
}

static void parse_state_event(json_t *st)
{
	if (!json_is_object(st))
		return;
	ztc_strlcpy(local_device_id, json_string_value(json_object_get(st, "device_id")), sizeof(local_device_id));
	const char *dn = json_string_value(json_object_get(st, "device_name"));
	if (dn && dn[0])
		ztc_strlcpy(local_device_name, dn, sizeof(local_device_name));
	local_port = (int)json_integer_value(json_object_get(st, "port"));
	notify_forward = json_boolean_value(json_object_get(st, "notify_forward"));

	n_hosts = 0;
	json_t *hs = json_object_get(st, "hosts");
	if (json_is_array(hs)) {
		size_t idx;
		json_t *val;
		json_array_foreach(hs, idx, val) {
			const char *h = json_string_value(val);
			if (h && h[0] && n_hosts < ZTC_MAX_HOSTS)
				ztc_strlcpy(hosts[n_hosts++], h, sizeof(hosts[0]));
		}
	}

	n_devices = 0;
	json_t *devs = json_object_get(st, "devices");
	if (json_is_array(devs)) {
		size_t idx;
		json_t *val;
		json_array_foreach(devs, idx, val) {
			if (n_devices >= ZTC_MAX_DEVICES)
				break;
			struct ui_device *d = &devices[n_devices++];
			memset(d, 0, sizeof(*d));
			ztc_strlcpy(d->id, json_string_value(json_object_get(val, "id")), sizeof(d->id));
			ztc_strlcpy(d->name, json_string_value(json_object_get(val, "name")), sizeof(d->name));
			ztc_strlcpy(d->type, json_string_value(json_object_get(val, "type")), sizeof(d->type));
			ztc_strlcpy(d->host, json_string_value(json_object_get(val, "host")), sizeof(d->host));
			d->port = (int)json_integer_value(json_object_get(val, "port"));
			d->protocol_version = (int)json_integer_value(json_object_get(val, "protocol_version"));
			d->reachable = json_boolean_value(json_object_get(val, "reachable"));
			d->paired = json_boolean_value(json_object_get(val, "paired"));
			ztc_strlcpy(d->pair_state, json_string_value(json_object_get(val, "pair_state")), sizeof(d->pair_state));
			ztc_strlcpy(d->verification_key, json_string_value(json_object_get(val, "verification_key")),
				    sizeof(d->verification_key));
			d->battery_charge = (int)json_integer_value(json_object_get(val, "battery_charge"));
			d->battery_charging = json_boolean_value(json_object_get(val, "battery_charging"));

			json_t *pls = json_object_get(val, "players");
			if (json_is_array(pls)) {
				size_t pi;
				json_t *pv;
				json_array_foreach(pls, pi, pv) {
					const char *pn = json_string_value(pv);
					if (pn && pn[0] && d->n_players < ZTC_MAX_PLAYERS)
						ztc_strlcpy(d->players[d->n_players++], pn, sizeof(d->players[0]));
				}
			}
			ztc_strlcpy(d->active_player, json_string_value(json_object_get(val, "active_player")),
				    sizeof(d->active_player));
			json_t *m = json_object_get(val, "mpris");
			if (json_is_object(m)) {
				ztc_strlcpy(d->title, json_string_value(json_object_get(m, "title")), sizeof(d->title));
				ztc_strlcpy(d->artist, json_string_value(json_object_get(m, "artist")), sizeof(d->artist));
				ztc_strlcpy(d->album, json_string_value(json_object_get(m, "album")), sizeof(d->album));
				ztc_strlcpy(d->now_playing, json_string_value(json_object_get(m, "now_playing")), sizeof(d->now_playing));
				d->is_playing = json_boolean_value(json_object_get(m, "is_playing"));
				d->volume = (int)json_integer_value(json_object_get(m, "volume"));
				d->can_play = json_boolean_value(json_object_get(m, "can_play"));
				d->can_pause = json_boolean_value(json_object_get(m, "can_pause"));
				d->can_go_next = json_boolean_value(json_object_get(m, "can_go_next"));
				d->can_go_previous = json_boolean_value(json_object_get(m, "can_go_previous"));
			}
		}
	}

	n_notify_apps = 0;
	json_t *na = json_object_get(st, "notify_apps");
	if (json_is_array(na)) {
		size_t idx;
		json_t *val;
		json_array_foreach(na, idx, val) {
			if (n_notify_apps >= ZTC_MAX_NOTIFY_APPS)
				break;
			struct ui_notify_app *a = &notify_apps[n_notify_apps++];
			memset(a, 0, sizeof(*a));
			ztc_strlcpy(a->id, json_string_value(json_object_get(val, "id")), sizeof(a->id));
			ztc_strlcpy(a->name, json_string_value(json_object_get(val, "name")), sizeof(a->name));
			a->enabled = json_boolean_value(json_object_get(val, "enabled"));
		}
	}

	n_transfers = 0;
	json_t *xfrs = json_object_get(st, "transfers");
	if (json_is_array(xfrs)) {
		size_t idx;
		json_t *val;
		json_array_foreach(xfrs, idx, val) {
			if (n_transfers >= ZTC_MAX_TRANSFERS)
				break;
			struct ui_transfer *t = &transfers[n_transfers++];
			memset(t, 0, sizeof(*t));
			t->id = (int)json_integer_value(json_object_get(val, "id"));
			ztc_strlcpy(t->device_id, json_string_value(json_object_get(val, "device_id")), sizeof(t->device_id));
			ztc_strlcpy(t->filename, json_string_value(json_object_get(val, "filename")), sizeof(t->filename));
			t->upload = json_boolean_value(json_object_get(val, "upload"));
			t->bytes = (int64_t)json_integer_value(json_object_get(val, "bytes"));
			t->total = (int64_t)json_integer_value(json_object_get(val, "total"));
			t->done = json_boolean_value(json_object_get(val, "done"));
			t->ok = json_boolean_value(json_object_get(val, "ok"));
			ztc_strlcpy(t->error, json_string_value(json_object_get(val, "error")), sizeof(t->error));
		}
	}
}

static void on_ipc_ready(int fd, void *data);

static void disconnect_ipc(void)
{
	if (ipc_fd >= 0) {
		zmc_watch_fd(ipc_fd, NULL, NULL);
		close(ipc_fd);
		ipc_fd = -1;
	}
	daemon_connected = false;
	ipc_in_len = 0;
}

static void resolve_daemon(char *out, size_t size)
{
	char exe[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n > 0) {
		exe[n] = 0;
		char *slash = strrchr(exe, '/');
		if (slash) {
			*slash = 0;
			snprintf(out, size, "%s/ztconnectd", exe);
			if (access(out, X_OK) == 0)
				return;
		}
	}
	const char *home = getenv("HOME");
	if (home && home[0]) {
		snprintf(out, size, "%s/.local/bin/ztconnectd", home);
		if (access(out, X_OK) == 0)
			return;
	}
	snprintf(out, size, "/usr/local/bin/ztconnectd");
}

static void start_daemon_once(void)
{
	if (daemon_start_tried)
		return;
	daemon_start_tried = true;
	if (fork() == 0) {
		char daemon_path[PATH_MAX];
		resolve_daemon(daemon_path, sizeof(daemon_path));
		execlp("sh", "sh", "-c",
		       "systemctl --user start ztconnectd.service >/dev/null 2>&1 || "
		       "exec \"$1\" >/dev/null 2>&1",
		       "_", daemon_path, (char *)NULL);
		_exit(127);
	}
}

static void try_connect_ipc(void)
{
	if (ipc_fd >= 0)
		return;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;
	struct sockaddr_un un;
	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	if (strlen(socket_path) >= sizeof(un.sun_path)) {
		close(fd);
		return;
	}
	snprintf(un.sun_path, sizeof(un.sun_path), "%s", socket_path);
	if (connect(fd, (struct sockaddr *)&un, sizeof(un)) < 0) {
		close(fd);
		start_daemon_once();
		return;
	}
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0)
		fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	ipc_fd = fd;
	daemon_connected = true;
	ipc_in_len = 0;
	zmc_watch_fd(ipc_fd, on_ipc_ready, NULL);
	ipc_cmd("get_state", NULL);
}

static void on_ipc_ready(int fd, void *data)
{
	(void)data;
	for (;;) {
		ssize_t nr = read(fd, ipc_in_buf + ipc_in_len, sizeof(ipc_in_buf) - 1 - ipc_in_len);
		if (nr > 0) {
			ipc_in_len += (size_t)nr;
			ipc_in_buf[ipc_in_len] = 0;
			char *nl;
			while ((nl = memchr(ipc_in_buf, '\n', ipc_in_len)) != NULL) {
				*nl = 0;
				json_error_t jerr;
				json_t *evt = json_loads(ipc_in_buf, 0, &jerr);
				if (evt && json_is_object(evt)) {
					const char *ev = json_string_value(json_object_get(evt, "event"));
					if (ev && !strcmp(ev, "state")) {
						parse_state_event(json_object_get(evt, "state"));
					} else if (ev && !strcmp(ev, "toast")) {
						const char *t = json_string_value(json_object_get(evt, "title"));
						const char *b = json_string_value(json_object_get(evt, "body"));
						char msg[256];
						snprintf(msg, sizeof(msg), "%s%s%s", t ? t : "",
							 (t && t[0] && b && b[0]) ? ": " : "", b ? b : "");
						set_toast(msg);
					}
					json_decref(evt);
				}
				size_t rem = ipc_in_len - (size_t)(nl - ipc_in_buf + 1);
				if (rem > 0)
					memmove(ipc_in_buf, nl + 1, rem);
				ipc_in_len = rem;
			}
			if (ipc_in_len >= sizeof(ipc_in_buf) - 1)
				ipc_in_len = 0;
		} else if (nr == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
			disconnect_ipc();
			zmc_redraw();
			return;
		} else {
			break;
		}
	}
	zmc_redraw();
}

static void tick(void)
{
	if (ipc_fd < 0)
		try_connect_ipc();
	if (toast_msg[0] && zmc_now_ms() >= toast_until) {
		toast_msg[0] = 0;
		zmc_redraw();
	}
}

/* ---- Rendering ------------------------------------------------------------ */

static double render_toast(cairo_t *cr, double y)
{
	if (!toast_msg[0])
		return y;
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	zmc_accent(cr);
	cairo_rectangle(cr, pad, y, cw, 36);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text_line(cr, toast_msg, FONT_SEMIBOLD, 13, pad + 10, y + 9, cw - 20);
	return y + 46;
}

static double render_devices_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	zmc.pivot_after = "notifications";
	double y = zmc_pivot_next(cr, "devices", "media", ACT_NEXT_PIVOT, PAGE_MEDIA);
	y = render_toast(cr, y);

	if (!daemon_connected) {
		y = zmc_field(cr, y, "daemon", "Connecting to ztconnectd...");
		y = zmc_button(cr, pad, y + 4, cw, "retry connection", ACT_REFRESH, 0) + 16;
		return y + 16;
	}

	char sub[128];
	snprintf(sub, sizeof(sub), "%s  •  port %d", local_device_name, local_port);
	y = zmc_field(cr, y, "this phone", sub);

	/* Pending incoming pair requests */
	for (int i = 0; i < n_devices; i++) {
		struct ui_device *d = &devices[i];
		if (strcmp(d->pair_state, "requested_by_peer") != 0)
			continue;
		zmc_accent(cr);
		y += zmc_text(cr, "PAIRING REQUEST", FONT_SEMIBOLD, 11.5, pad, y, cw) + 4;
		char det[128];
		snprintf(det, sizeof(det), "key %s — tap to accept or reject", d->verification_key);
		y = zmc_entry(cr, y, d->name, det, ACT_OPEN_DEVICE, i);
	}

	/* Paired devices */
	int n_paired = 0;
	for (int i = 0; i < n_devices; i++) {
		if (devices[i].paired)
			n_paired++;
	}
	zmc_accent(cr);
	y += zmc_text(cr, "paired devices", FONT_SEMIBOLD, 14, pad, y + 4, cw) + 8;
	if (n_paired == 0) {
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		y += zmc_text(cr, "No paired devices yet.", FONT_REGULAR, 13, pad, y, cw) + 12;
	} else {
		for (int i = 0; i < n_devices; i++) {
			struct ui_device *d = &devices[i];
			if (!d->paired)
				continue;
			char det[160];
			if (d->reachable && d->battery_charge >= 0) {
				snprintf(det, sizeof(det), "connected  •  %d%%%s  •  %s",
					 d->battery_charge, d->battery_charging ? " charging" : "", d->host);
			} else if (d->reachable) {
				snprintf(det, sizeof(det), "connected  •  %s", d->host);
			} else {
				snprintf(det, sizeof(det), "offline");
			}
			y = zmc_entry(cr, y, d->name, det, ACT_OPEN_DEVICE, i);
		}
	}

	/* Available devices */
	int n_avail = 0;
	for (int i = 0; i < n_devices; i++) {
		if (!devices[i].paired && strcmp(devices[i].pair_state, "requested_by_peer") != 0)
			n_avail++;
	}
	zmc_accent(cr);
	y += zmc_text(cr, "available devices", FONT_SEMIBOLD, 14, pad, y + 8, cw) + 8;
	if (n_avail == 0) {
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		y += zmc_text(cr, "No nearby devices found on the network.", FONT_REGULAR, 13, pad, y, cw) + 12;
	} else {
		for (int i = 0; i < n_devices; i++) {
			struct ui_device *d = &devices[i];
			if (d->paired || !strcmp(d->pair_state, "requested_by_peer"))
				continue;
			char det[160];
			if (!strcmp(d->pair_state, "requested"))
				snprintf(det, sizeof(det), "pairing requested  •  key %s", d->verification_key);
			else
				snprintf(det, sizeof(det), "%s  •  %s", d->type, d->host);
			y = zmc_entry(cr, y, d->name, det, ACT_OPEN_DEVICE, i);
		}
	}

	double gap = 10;
	double bw = (cw - gap) / 2.0;
	zmc_button(cr, pad, y + 10, bw, "refresh", ACT_REFRESH, 0);
	y = zmc_button(cr, pad + bw + gap, y + 10, bw, "add host / USB", ACT_OPEN_ADD_HOST, 0) + 20;
	return y;
}

static double render_media_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	zmc.pivot_after = "devices";
	double y = zmc_pivot_next(cr, "media", "notifications", ACT_NEXT_PIVOT, PAGE_NOTIFS);
	y = render_toast(cr, y);

	struct ui_device *dev = selected_media_device();
	if (!dev) {
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		y += zmc_text(cr, "Pair and connect a laptop to control its media playback.", FONT_REGULAR, 14, pad, y + 8, cw) + 24;
		return y;
	}

	/* Device selector when multiple paired devices exist */
	const char *dev_opts[ZTC_MAX_DEVICES];
	int dev_idxs[ZTC_MAX_DEVICES];
	int n_opts = 0, sel_dev = 0;
	for (int i = 0; i < n_devices; i++) {
		if (devices[i].paired) {
			if (!strcmp(devices[i].id, dev->id))
				sel_dev = n_opts;
			dev_opts[n_opts] = devices[i].name;
			dev_idxs[n_opts] = i;
			n_opts++;
		}
	}
	(void)dev_idxs;
	if (n_opts > 1) {
		y = zmc_picker(cr, y, "device", dev_opts, n_opts, sel_dev,
			       open_picker == ACT_PICK_MEDIA_DEV, ACT_PICK_MEDIA_DEV);
	} else {
		y = zmc_field(cr, y, "device", dev->name);
	}

	if (!dev->reachable) {
		y = zmc_field(cr, y, "status", "Device is offline");
		return y + 20;
	}

	if (dev->n_players == 0) {
		y = zmc_field(cr, y, "player", "No active media players");
		y = zmc_button(cr, pad, y + 8, cw, "refresh players", ACT_MPRIS_REFRESH, 0) + 20;
		return y;
	}

	const char *pl_opts[ZTC_MAX_PLAYERS];
	int sel_pl = 0;
	for (int i = 0; i < dev->n_players; i++) {
		pl_opts[i] = dev->players[i];
		if (!strcmp(dev->players[i], dev->active_player))
			sel_pl = i;
	}
	y = zmc_picker(cr, y, "player", pl_opts, dev->n_players, sel_pl,
		       open_picker == ACT_PICK_PLAYER, ACT_PICK_PLAYER);

	const char *track = dev->title[0] ? dev->title : (dev->now_playing[0] ? dev->now_playing : "Nothing playing");
	y = zmc_field(cr, y, "track", track);
	if (dev->artist[0])
		y = zmc_field(cr, y, "artist", dev->artist);
	if (dev->album[0])
		y = zmc_field(cr, y, "album", dev->album);

	double gap = 8;
	double bw = (cw - 2 * gap) / 3.0;
	zmc_button(cr, pad, y + 6, bw, "previous", ACT_MPRIS_PREV, 0);
	zmc_button(cr, pad + bw + gap, y + 6, bw, dev->is_playing ? "pause" : "play", ACT_MPRIS_PLAYPAUSE, 0);
	y = zmc_button(cr, pad + 2 * (bw + gap), y + 6, bw, "next", ACT_MPRIS_NEXT, 0) + 12;

	int vol = dev->volume >= 0 ? dev->volume : 50;
	zmc_slider(cr, pad, y, cw, vol, "volume", ACT_MPRIS_VOL);
	y += 58;

	y = zmc_button(cr, pad, y, cw, "refresh players", ACT_MPRIS_REFRESH, 0) + 20;
	return y;
}

static double render_notifs_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	zmc.pivot_after = "media";
	double y = zmc_pivot_next(cr, "notifications", "devices", ACT_NEXT_PIVOT, PAGE_DEVICES);
	y = render_toast(cr, y);

	y = zmc_switch(cr, y, "forward to laptop", notify_forward, ACT_NOTIFY_MASTER);
	cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
	y += zmc_text(cr, "Only selected apps below are sent to paired laptops.", FONT_REGULAR, 12.5, pad, y, cw) + 12;

	if (n_notify_apps == 0) {
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		y += zmc_text(cr, "No apps discovered yet.", FONT_REGULAR, 13, pad, y, cw) + 20;
		return y;
	}

	int start = notify_page * NOTIFY_PAGE_SIZE;
	if (start >= n_notify_apps) {
		notify_page = 0;
		start = 0;
	}
	int end = start + NOTIFY_PAGE_SIZE;
	if (end > n_notify_apps)
		end = n_notify_apps;

	if (n_notify_apps > NOTIFY_PAGE_SIZE) {
		char pg[64];
		int total_pages = (n_notify_apps + NOTIFY_PAGE_SIZE - 1) / NOTIFY_PAGE_SIZE;
		snprintf(pg, sizeof(pg), "page %d of %d (%d apps)", notify_page + 1, total_pages, n_notify_apps);
		y = zmc_field(cr, y, "app list", pg);
	}

	for (int i = start; i < end; i++) {
		/* zmc_switch passes action; encode index in arg? zmc_switch hardcodes arg=0,
		 * so we pass ACT_NOTIFY_APP + i (safe because i < 256). */
		y = zmc_switch(cr, y, notify_apps[i].name, notify_apps[i].enabled, ACT_NOTIFY_APP + 1000 + i);
	}

	if (n_notify_apps > NOTIFY_PAGE_SIZE) {
		double gap = 10;
		double bw = (cw - gap) / 2.0;
		double by = y + 8;
		if (notify_page > 0)
			zmc_button(cr, pad, by, bw, "previous page", ACT_NOTIFY_PREV_PAGE, 0);
		if (end < n_notify_apps)
			zmc_button(cr, pad + bw + gap, by, bw, "next page", ACT_NOTIFY_NEXT_PAGE, 0);
		y = by + 48;
	}
	return y + 16;
}

static double render_device_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	struct ui_device *d = find_ui_device(selected_device_id);
	double y = zmc_header(cr, d ? d->name : "device");
	y = render_toast(cr, y);

	if (!d) {
		y = zmc_field(cr, y, "status", "Device not found");
		return y + 20;
	}

	char st[64];
	if (d->paired)
		snprintf(st, sizeof(st), d->reachable ? "Paired & connected" : "Paired (offline)");
	else
		snprintf(st, sizeof(st), d->reachable ? "Connected (not paired)" : "Offline");
	y = zmc_field(cr, y, "status", st);

	if (d->host[0]) {
		char hp[96];
		snprintf(hp, sizeof(hp), "%s:%d", d->host, d->port);
		y = zmc_field(cr, y, "address", hp);
	}
	if (d->paired && d->battery_charge >= 0) {
		char bat[64];
		snprintf(bat, sizeof(bat), "%d%%%s", d->battery_charge, d->battery_charging ? " (charging)" : "");
		y = zmc_field(cr, y, "battery", bat);
	}

	if (!strcmp(d->pair_state, "none")) {
		if (d->reachable)
			y = zmc_button(cr, pad, y + 6, cw, "pair device", ACT_PAIR, 0) + 12;
	} else if (!strcmp(d->pair_state, "requested")) {
		y = zmc_field(cr, y, "verification key", d->verification_key);
		y = zmc_button(cr, pad, y + 6, cw, "cancel pairing", ACT_CANCEL_PAIR, 0) + 12;
	} else if (!strcmp(d->pair_state, "requested_by_peer")) {
		y = zmc_field(cr, y, "verification key", d->verification_key);
		double gap = 10, bw = (cw - gap) / 2.0;
		zmc_button(cr, pad, y + 6, bw, "accept", ACT_ACCEPT_PAIR, 0);
		y = zmc_button(cr, pad + bw + gap, y + 6, bw, "reject", ACT_REJECT_PAIR, 0) + 12;
	}

	if (d->paired) {
		if (d->reachable) {
			double gap = 10, bw = (cw - gap) / 2.0;
			zmc_button(cr, pad, y + 6, bw, "send ping", ACT_PING, 0);
			y = zmc_button(cr, pad + bw + gap, y + 6, bw, "send file", ACT_OPEN_FILES, 0) + 10;

			zmc_button(cr, pad, y, bw, "media control", ACT_OPEN_MEDIA, 0);
			y = zmc_button(cr, pad + bw + gap, y, bw, "ring device", ACT_RING, 0) + 12;
		}
		y = zmc_button(cr, pad, y + 4, cw, "unpair", ACT_UNPAIR, 0) + 16;
	}

	/* Recent transfers for this device */
	int shown = 0;
	for (int i = n_transfers - 1; i >= 0 && shown < 8; i--) {
		struct ui_transfer *t = &transfers[i];
		if (strcmp(t->device_id, d->id) != 0)
			continue;
		if (shown == 0) {
			zmc_accent(cr);
			y += zmc_text(cr, "transfers", FONT_SEMIBOLD, 14, pad, y + 4, cw) + 6;
		}
		shown++;
		char b1[48], b2[48], det[160];
		human_size(t->bytes, b1);
		human_size(t->total, b2);
		if (!t->done) {
			int pct = t->total > 0 ? (int)((t->bytes * 100) / t->total) : 0;
			snprintf(det, sizeof(det), "%s  •  %d%% (%s / %s)",
				 t->upload ? "sending" : "receiving", pct, b1, b2);
		} else if (t->ok) {
			snprintf(det, sizeof(det), "%s  •  %s", t->upload ? "sent" : "saved to Downloads", b2);
		} else {
			snprintf(det, sizeof(det), "failed: %s", t->error);
		}
		y = zmc_field(cr, y, t->filename, det);
	}

	return y + 16;
}

static double render_files_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	double y = zmc_header(cr, "send file");
	y = render_toast(cr, y);

	y = zmc_field(cr, y, "folder", file_loc);
	if (strcmp(file_loc, "/") != 0)
		y = zmc_entry(cr, y, "..", "parent folder", ACT_FILE_PARENT, 0);

	if (strcmp(file_loc, file_home) == 0) {
		static const char *const shortcuts[] = { "Downloads", "Pictures", "Documents" };
		for (int i = 0; i < 3; i++) {
			char p[1200];
			snprintf(p, sizeof(p), "%s/%s", file_home, shortcuts[i]);
			struct stat st;
			if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
				y = zmc_entry(cr, y, shortcuts[i], "shortcut", ACT_FILE_SHORTCUT, i);
		}
	}

	int start = files_page * FILES_PAGE_SIZE;
	if (start >= n_file_items) {
		files_page = 0;
		start = 0;
	}
	int end = start + FILES_PAGE_SIZE;
	if (end > n_file_items)
		end = n_file_items;

	for (int i = start; i < end; i++) {
		char det[64];
		if (file_items[i].directory)
			snprintf(det, sizeof(det), "folder");
		else
			human_size((int64_t)file_items[i].size, det);
		y = zmc_entry(cr, y, file_items[i].name, det,
			      file_items[i].directory ? ACT_FILE_DIR : ACT_FILE_PICK, i);
	}

	if (n_file_items > FILES_PAGE_SIZE) {
		double gap = 10, bw = (cw - gap) / 2.0;
		double by = y + 8;
		if (files_page > 0)
			zmc_button(cr, pad, by, bw, "previous page", ACT_FILE_PREV_PAGE, 0);
		if (end < n_file_items)
			zmc_button(cr, pad + bw + gap, by, bw, "next page", ACT_FILE_NEXT_PAGE, 0);
		y = by + 48;
	}
	return y + 16;
}

static double render_add_host_page(cairo_t *cr)
{
	double pad = ZMC_MARGIN;
	double cw = zmc.width - 2 * pad;
	double y = zmc_header(cr, "add host");
	y = render_toast(cr, y);

	y = zmc_textbox(cr, y, "laptop IP or hostname", host_input, host_focused, ACT_HOST_FOCUS, 0);
	y = zmc_button(cr, pad, y + 4, cw, "add host", ACT_HOST_ADD, 0) + 10;
	y = zmc_button(cr, pad, y, cw, "add USB laptop (172.16.42.2)", ACT_HOST_ADD_USB, 0) + 18;

	zmc_accent(cr);
	y += zmc_text(cr, "saved hosts (tap to remove)", FONT_SEMIBOLD, 14, pad, y, cw) + 8;
	if (n_hosts == 0) {
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		y += zmc_text(cr, "No manual hosts added.", FONT_REGULAR, 13, pad, y, cw) + 16;
	} else {
		for (int i = 0; i < n_hosts; i++)
			y = zmc_entry(cr, y, hosts[i], "tap to remove", ACT_HOST_REMOVE, i);
	}
	return y + 16;
}

static double render(cairo_t *cr, int page)
{
	switch (page) {
	case PAGE_DEVICES: return render_devices_page(cr);
	case PAGE_MEDIA: return render_media_page(cr);
	case PAGE_NOTIFS: return render_notifs_page(cr);
	case PAGE_DEVICE: return render_device_page(cr);
	case PAGE_FILES: return render_files_page(cr);
	case PAGE_ADD_HOST: return render_add_host_page(cr);
	default: return render_devices_page(cr);
	}
}

/* ---- Interaction ---------------------------------------------------------- */

static void activate(int action, int arg)
{
	if (action >= ACT_NOTIFY_APP + 1000 && action < ACT_NOTIFY_APP + 1000 + ZTC_MAX_NOTIFY_APPS) {
		int idx = action - (ACT_NOTIFY_APP + 1000);
		if (idx >= 0 && idx < n_notify_apps) {
			notify_apps[idx].enabled = !notify_apps[idx].enabled;
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("set_notify_app"));
			json_object_set_new(o, "app", json_string(notify_apps[idx].id));
			json_object_set_new(o, "enabled", json_boolean(notify_apps[idx].enabled));
			ipc_send_json(o);
		}
		return;
	}

	if (open_picker && action != open_picker)
		open_picker = 0;

	switch (action) {
	case ACT_NEXT_PIVOT:
		host_focused = false;
		zmc_keyboard(false);
		zmc_go((zmc.page + 1) % NUM_PIVOTS, 1);
		break;
	case ACT_REFRESH:
		ipc_cmd("refresh", NULL);
		if (ipc_fd < 0)
			try_connect_ipc();
		break;
	case ACT_OPEN_DEVICE:
		if (arg >= 0 && arg < n_devices) {
			ztc_strlcpy(selected_device_id, devices[arg].id, sizeof(selected_device_id));
			zmc_go(PAGE_DEVICE, 1);
		}
		break;
	case ACT_OPEN_ADD_HOST:
		host_focused = false;
		zmc_go(PAGE_ADD_HOST, 1);
		break;
	case ACT_PAIR:
		ipc_cmd("pair", selected_device_id);
		break;
	case ACT_ACCEPT_PAIR:
		ipc_cmd("accept_pair", selected_device_id);
		break;
	case ACT_REJECT_PAIR:
		ipc_cmd("reject_pair", selected_device_id);
		break;
	case ACT_CANCEL_PAIR:
		ipc_cmd("cancel_pair", selected_device_id);
		break;
	case ACT_UNPAIR:
		ipc_cmd("unpair", selected_device_id);
		break;
	case ACT_PING:
		ipc_cmd("ping", selected_device_id);
		set_toast("Ping sent");
		break;
	case ACT_RING:
		ipc_cmd("ring", selected_device_id);
		set_toast("Ringing device");
		break;
	case ACT_OPEN_FILES:
		if (!file_loc[0])
			scan_files(file_home);
		zmc_go(PAGE_FILES, 1);
		break;
	case ACT_OPEN_MEDIA:
		ztc_strlcpy(media_device_id, selected_device_id, sizeof(media_device_id));
		ipc_cmd("mpris_refresh", media_device_id);
		zmc_go(PAGE_MEDIA, -1);
		break;
	case ACT_PICK_MEDIA_DEV:
		if (arg < 0) {
			open_picker = (open_picker == ACT_PICK_MEDIA_DEV) ? 0 : ACT_PICK_MEDIA_DEV;
		} else {
			int cur = 0;
			for (int i = 0; i < n_devices; i++) {
				if (devices[i].paired) {
					if (cur == arg) {
						ztc_strlcpy(media_device_id, devices[i].id, sizeof(media_device_id));
						ipc_cmd("mpris_refresh", media_device_id);
						break;
					}
					cur++;
				}
			}
			open_picker = 0;
		}
		break;
	case ACT_PICK_PLAYER: {
		struct ui_device *md = selected_media_device();
		if (arg < 0) {
			open_picker = (open_picker == ACT_PICK_PLAYER) ? 0 : ACT_PICK_PLAYER;
		} else if (md && arg >= 0 && arg < md->n_players) {
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("mpris_select_player"));
			json_object_set_new(o, "device_id", json_string(md->id));
			json_object_set_new(o, "player", json_string(md->players[arg]));
			ipc_send_json(o);
			open_picker = 0;
		}
		break;
	}
	case ACT_MPRIS_PREV:
	case ACT_MPRIS_PLAYPAUSE:
	case ACT_MPRIS_NEXT: {
		struct ui_device *md = selected_media_device();
		if (md && md->active_player[0]) {
			const char *act = action == ACT_MPRIS_PREV ? "Previous" :
					  action == ACT_MPRIS_NEXT ? "Next" : "PlayPause";
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("mpris_cmd"));
			json_object_set_new(o, "device_id", json_string(md->id));
			json_object_set_new(o, "player", json_string(md->active_player));
			json_object_set_new(o, "action", json_string(act));
			ipc_send_json(o);
		}
		break;
	}
	case ACT_MPRIS_REFRESH: {
		struct ui_device *md = selected_media_device();
		if (md)
			ipc_cmd("mpris_refresh", md->id);
		break;
	}
	case ACT_NOTIFY_MASTER: {
		notify_forward = !notify_forward;
		json_t *o = json_object();
		json_object_set_new(o, "cmd", json_string("set_notify_forward"));
		json_object_set_new(o, "enabled", json_boolean(notify_forward));
		ipc_send_json(o);
		break;
	}
	case ACT_NOTIFY_PREV_PAGE:
		if (notify_page > 0)
			notify_page--;
		break;
	case ACT_NOTIFY_NEXT_PAGE:
		if ((notify_page + 1) * NOTIFY_PAGE_SIZE < n_notify_apps)
			notify_page++;
		break;
	case ACT_FILE_PARENT: {
		char parent[1024];
		ztc_strlcpy(parent, file_loc, sizeof(parent));
		char *slash = strrchr(parent, '/');
		if (slash && slash != parent)
			*slash = 0;
		else
			snprintf(parent, sizeof(parent), "/");
		scan_files(parent);
		break;
	}
	case ACT_FILE_SHORTCUT: {
		static const char *const shortcuts[] = { "Downloads", "Pictures", "Documents" };
		if (arg >= 0 && arg < 3) {
			char p[1200];
			snprintf(p, sizeof(p), "%s/%s", file_home, shortcuts[arg]);
			scan_files(p);
		}
		break;
	}
	case ACT_FILE_DIR:
		if (arg >= 0 && arg < n_file_items && file_items[arg].directory) {
			char p[1200];
			if (!strcmp(file_loc, "/"))
				snprintf(p, sizeof(p), "/%s", file_items[arg].name);
			else
				snprintf(p, sizeof(p), "%s/%s", file_loc, file_items[arg].name);
			scan_files(p);
		}
		break;
	case ACT_FILE_PICK:
		if (arg >= 0 && arg < n_file_items && !file_items[arg].directory) {
			char p[1200];
			if (!strcmp(file_loc, "/"))
				snprintf(p, sizeof(p), "/%s", file_items[arg].name);
			else
				snprintf(p, sizeof(p), "%s/%s", file_loc, file_items[arg].name);
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("share_file"));
			json_object_set_new(o, "device_id", json_string(selected_device_id));
			json_object_set_new(o, "path", json_string(p));
			ipc_send_json(o);
			set_toast("Sending file...");
			zmc_go(PAGE_DEVICE, -1);
		}
		break;
	case ACT_FILE_PREV_PAGE:
		if (files_page > 0)
			files_page--;
		break;
	case ACT_FILE_NEXT_PAGE:
		if ((files_page + 1) * FILES_PAGE_SIZE < n_file_items)
			files_page++;
		break;
	case ACT_HOST_FOCUS:
		host_focused = true;
		zmc_keyboard(true);
		break;
	case ACT_HOST_ADD:
		host_focused = false;
		zmc_keyboard(false);
		if (host_input[0]) {
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("add_host"));
			json_object_set_new(o, "host", json_string(host_input));
			ipc_send_json(o);
			host_input[0] = 0;
			set_toast("Host added");
		}
		break;
	case ACT_HOST_ADD_USB: {
		json_t *o = json_object();
		json_object_set_new(o, "cmd", json_string("add_host"));
		json_object_set_new(o, "host", json_string("172.16.42.2"));
		ipc_send_json(o);
		set_toast("Added 172.16.42.2");
		break;
	}
	case ACT_HOST_REMOVE:
		if (arg >= 0 && arg < n_hosts) {
			json_t *o = json_object();
			json_object_set_new(o, "cmd", json_string("remove_host"));
			json_object_set_new(o, "host", json_string(hosts[arg]));
			ipc_send_json(o);
		}
		break;
	}
}

static void slide(int action, int percent, bool done)
{
	if (action != ACT_MPRIS_VOL)
		return;
	struct ui_device *md = selected_media_device();
	if (!md || !md->active_player[0])
		return;
	md->volume = percent;
	if (!done)
		return;
	json_t *o = json_object();
	json_object_set_new(o, "cmd", json_string("mpris_cmd"));
	json_object_set_new(o, "device_id", json_string(md->id));
	json_object_set_new(o, "player", json_string(md->active_player));
	json_object_set_new(o, "action", json_string("setVolume"));
	json_object_set_new(o, "volume", json_integer(percent));
	ipc_send_json(o);
}

static void text(const char *typed)
{
	if (!host_focused || zmc.page != PAGE_ADD_HOST)
		return;
	size_t len = strlen(host_input);
	if (!strcmp(typed, "\b")) {
		while (len > 0 && (host_input[len - 1] & 0xc0) == 0x80)
			len--;
		if (len > 0)
			host_input[--len] = 0;
	} else if (!strcmp(typed, "\n")) {
		activate(ACT_HOST_ADD, 0);
	} else if (len + strlen(typed) < sizeof(host_input)) {
		strcat(host_input, typed);
	}
}

static void arrived(int page)
{
	if (page < NUM_PIVOTS)
		zmc_pivot_changed();
}

static bool back(void)
{
	if (open_picker) {
		open_picker = 0;
		zmc_redraw();
		return true;
	}
	if (host_focused) {
		host_focused = false;
		zmc_keyboard(false);
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_FILES) {
		zmc_go(PAGE_DEVICE, -1);
		return true;
	}
	if (zmc.page == PAGE_DEVICE || zmc.page == PAGE_ADD_HOST) {
		zmc_go(PAGE_DEVICES, -1);
		return true;
	}
	if (zmc.page != PAGE_DEVICES) {
		zmc_go(PAGE_DEVICES, -1);
		return true;
	}
	return false;
}

static const struct zmc_app app = {
	.app_id = "ztconnect",
	.title = "KDE Connect",
	.caps = "KDE CONNECT",
	.render = render,
	.activate = activate,
	.slide = slide,
	.text = text,
	.arrived = arrived,
	.back = back,
};

static void populate_sample_state(void)
{
	daemon_connected = true;
	ztc_strlcpy(local_device_name, "Galaxy S8", sizeof(local_device_name));
	local_port = 1716;
	n_hosts = 1;
	ztc_strlcpy(hosts[0], "172.16.42.2", sizeof(hosts[0]));

	n_devices = 2;
	memset(devices, 0, sizeof(devices));
	ztc_strlcpy(devices[0].id, "0123456789abcdef0123456789abcdef", sizeof(devices[0].id));
	ztc_strlcpy(devices[0].name, "ThinkPad X1", sizeof(devices[0].name));
	ztc_strlcpy(devices[0].type, "laptop", sizeof(devices[0].type));
	ztc_strlcpy(devices[0].host, "192.168.1.42", sizeof(devices[0].host));
	devices[0].port = 1716;
	devices[0].protocol_version = 8;
	devices[0].reachable = true;
	devices[0].paired = true;
	ztc_strlcpy(devices[0].pair_state, "paired", sizeof(devices[0].pair_state));
	devices[0].battery_charge = 84;
	devices[0].battery_charging = true;
	devices[0].n_players = 1;
	ztc_strlcpy(devices[0].players[0], "Spotify", sizeof(devices[0].players[0]));
	ztc_strlcpy(devices[0].active_player, "Spotify", sizeof(devices[0].active_player));
	ztc_strlcpy(devices[0].title, "Midnight City", sizeof(devices[0].title));
	ztc_strlcpy(devices[0].artist, "M83", sizeof(devices[0].artist));
	ztc_strlcpy(devices[0].album, "Hurry Up, We're Dreaming", sizeof(devices[0].album));
	devices[0].is_playing = true;
	devices[0].volume = 68;

	ztc_strlcpy(devices[1].id, "fedcba9876543210fedcba9876543210", sizeof(devices[1].id));
	ztc_strlcpy(devices[1].name, "Desktop PC", sizeof(devices[1].name));
	ztc_strlcpy(devices[1].type, "desktop", sizeof(devices[1].type));
	ztc_strlcpy(devices[1].host, "192.168.1.10", sizeof(devices[1].host));
	devices[1].port = 1716;
	devices[1].reachable = true;
	ztc_strlcpy(devices[1].pair_state, "requested_by_peer", sizeof(devices[1].pair_state));
	ztc_strlcpy(devices[1].verification_key, "A4F19C2E", sizeof(devices[1].verification_key));

	ztc_strlcpy(selected_device_id, devices[0].id, sizeof(selected_device_id));
	ztc_strlcpy(media_device_id, devices[0].id, sizeof(media_device_id));

	n_notify_apps = 3;
	ztc_strlcpy(notify_apps[0].id, "firefox", sizeof(notify_apps[0].id));
	ztc_strlcpy(notify_apps[0].name, "Firefox", sizeof(notify_apps[0].name));
	notify_apps[0].enabled = true;
	ztc_strlcpy(notify_apps[1].id, "discord", sizeof(notify_apps[1].id));
	ztc_strlcpy(notify_apps[1].name, "Discord", sizeof(notify_apps[1].name));
	notify_apps[1].enabled = true;
	ztc_strlcpy(notify_apps[2].id, "ztmessages", sizeof(notify_apps[2].id));
	ztc_strlcpy(notify_apps[2].name, "Messages", sizeof(notify_apps[2].name));
	notify_apps[2].enabled = false;

	n_transfers = 1;
	transfers[0].id = 1;
	ztc_strlcpy(transfers[0].device_id, devices[0].id, sizeof(transfers[0].device_id));
	ztc_strlcpy(transfers[0].filename, "screenshot.png", sizeof(transfers[0].filename));
	transfers[0].bytes = 245760;
	transfers[0].total = 245760;
	transfers[0].done = true;
	transfers[0].ok = true;
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);

	const char *home = getenv("HOME");
	ztc_strlcpy(file_home, home ? home : "/tmp", sizeof(file_home));
	scan_files(file_home);
	ztc_default_socket_path(socket_path, sizeof(socket_path));

	if (argc == 4 && !strcmp(argv[1], "--render-png")) {
		populate_sample_state();
		int pg = PAGE_DEVICES;
		if (!strcmp(argv[2], "media")) pg = PAGE_MEDIA;
		else if (!strcmp(argv[2], "notifications")) pg = PAGE_NOTIFS;
		else if (!strcmp(argv[2], "device")) pg = PAGE_DEVICE;
		else if (!strcmp(argv[2], "files")) pg = PAGE_FILES;
		else if (!strcmp(argv[2], "add_host")) pg = PAGE_ADD_HOST;
		return zmc_render_png(&app, pg, 640, argv[3]);
	}

	if (argc == 3 && !strcmp(argv[1], "--socket"))
		ztc_strlcpy(socket_path, argv[2], sizeof(socket_path));

	try_connect_ipc();
	zmc_every(2000, tick);
	int rc = zmc_run(&app, PAGE_DEVICES);
	disconnect_ipc();
	return rc;
}
