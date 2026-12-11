// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "daemon_dbus.h"
#include "daemon_proto.h"
#include "daemon_tls.h"
#include "ipc.h"

#define MAX_CONNS		64
#define MAX_IPC_CLIENTS		16
#define MAX_ACTIVE_NOTIFS	64
#define MAX_REMOTE_NOTIFS	64
#define MAX_SELF_NOTIFS		64
#define INBUF_MAX		262144
#define PRETLS_MAX		16384
#define OUTBUF_MAX		2097152

enum pair_state {
	PAIR_NONE = 0,
	PAIR_REQUESTED,
	PAIR_REQUESTED_BY_PEER,
	PAIR_PAIRED,
};

enum conn_state {
	CONN_UNUSED = 0,
	CONN_OUT_CONNECTING,
	CONN_OUT_PRETLS_FLUSH,
	CONN_IN_PRETLS,
	CONN_TLS_HANDSHAKE,
	CONN_ENC_IDENTITY,
	CONN_ACTIVE,
};

struct conn {
	enum conn_state state;
	int fd;
	bool is_outgoing;
	bool is_tls_server;
	SSL *ssl;
	bool want_write;
	X509 *peer_cert;
	char peer_ip[64];
	int peer_port;
	char device_id[64];
	char pre_name[64];
	int pre_proto;
	int64_t deadline_ms;

	char *in_buf;
	size_t in_len;
	size_t in_cap;
	char *out_buf;
	size_t out_len;
	size_t out_cap;
};

struct remote_notif {
	char remote_id[128];
	uint32_t local_id;
};

struct mpris_state {
	char title[256];
	char artist[256];
	char album[256];
	char now_playing[256];
	bool is_playing;
	int volume;
	int64_t pos;
	int64_t length;
	bool can_play;
	bool can_pause;
	bool can_go_next;
	bool can_go_previous;
};

struct device {
	bool used;
	char id[64];
	char name[64];
	char type[32];
	char host[64];
	int port;
	int protocol_version;
	enum pair_state pair_state;
	int64_t pair_timestamp;
	int64_t pair_deadline_ms;
	char verification_key[16];
	int64_t last_seen_ms;
	int64_t last_connect_attempt_ms;

	int battery_charge;
	bool battery_charging;

	char players[ZTC_MAX_PLAYERS][64];
	int n_players;
	char active_player[64];
	struct mpris_state mpris;

	struct remote_notif remote_notifs[MAX_REMOTE_NOTIFS];
	int n_remote_notifs;

	X509 *peer_cert;
	struct conn *conn;
};

struct active_notif {
	bool used;
	uint32_t local_id;
	char id_str[64];
	char app_name[128];
	char title[256];
	char text[512];
	bool silent;
	int64_t time_ms;
};

struct transfer {
	bool used;
	int id;
	char device_id[64];
	char filename[256];
	char dest_path[600];
	bool upload;
	int64_t bytes;
	int64_t total;
	bool done;
	bool ok;
	bool notified;
	char error[128];
};

struct ipc_client {
	int fd;
	char in_buf[8192];
	size_t in_len;
	char *out_buf;
	size_t out_len;
	size_t out_cap;
};

struct daemon {
	struct ztc_tls tls;
	struct ztc_dbus *dbus;
	char socket_path[512];
	char download_dir[512];
	int base_port;
	int tcp_port;
	int udp_fd;
	int tcp_fd;
	int ipc_fd;
	int wake_pipe[2];
	bool no_dbus;
	volatile sig_atomic_t running;

	struct conn conns[MAX_CONNS];
	struct device devices[ZTC_MAX_DEVICES];
	struct ipc_client ipc_clients[MAX_IPC_CLIENTS];

	struct ztc_notify_app notify_apps[ZTC_MAX_NOTIFY_APPS];
	int n_notify_apps;
	struct active_notif active_notifs[MAX_ACTIVE_NOTIFS];
	uint32_t self_posted_ids[MAX_SELF_NOTIFS];
	int self_posted_pos;

	pthread_mutex_t transfers_mu;
	struct transfer transfers[ZTC_MAX_TRANSFERS];
	int next_transfer_id;
	bool transfer_dirty;
	int64_t last_transfer_broadcast_ms;

	bool state_dirty;
	int64_t last_discovery_ms;
	int64_t last_battery_ms;
	int last_bat_charge;
	bool last_bat_charging;
	int64_t last_boot_mono_delta_ms;
};

static struct daemon *g_daemon = NULL;

static void on_signal(int sig)
{
	(void)sig;
	if (g_daemon)
		g_daemon->running = 0;
}

static int64_t now_mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int64_t now_boot_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int64_t now_real_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void enable_keepalive(int fd)
{
	int yes = 1;
	setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof(yes));
#ifdef TCP_KEEPIDLE
	int idle = 10, intvl = 5, cnt = 3;
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
}

static const char *pair_state_str(enum pair_state st)
{
	switch (st) {
	case PAIR_REQUESTED: return "requested";
	case PAIR_REQUESTED_BY_PEER: return "requested_by_peer";
	case PAIR_PAIRED: return "paired";
	default: return "none";
	}
}

static void wake_main(struct daemon *d)
{
	char b = 1;
	ssize_t r = write(d->wake_pipe[1], &b, 1);
	(void)r;
}

static void record_self_notif(struct daemon *d, uint32_t id)
{
	if (!id)
		return;
	d->self_posted_ids[d->self_posted_pos] = id;
	d->self_posted_pos = (d->self_posted_pos + 1) % MAX_SELF_NOTIFS;
}

static bool is_self_notif(struct daemon *d, uint32_t id)
{
	if (!id)
		return false;
	for (int i = 0; i < MAX_SELF_NOTIFS; i++) {
		if (d->self_posted_ids[i] == id)
			return true;
	}
	return false;
}

static void post_local_notify(struct daemon *d, const char *summary, const char *body)
{
	uint32_t id = 0;
	if (ztc_dbus_notify(d->dbus, "KDE Connect", "ztconnect", summary, body, &id))
		record_self_notif(d, id);
}

/* ---- IPC serialization & broadcasting ------------------------------------- */

static void ipc_queue_raw(struct ipc_client *c, const char *data, size_t len)
{
	if (c->fd < 0 || c->out_len + len > OUTBUF_MAX)
		return;
	if (c->out_len + len > c->out_cap) {
		size_t ncap = c->out_cap ? c->out_cap * 2 : 16384;
		while (ncap < c->out_len + len)
			ncap *= 2;
		char *nb = realloc(c->out_buf, ncap);
		if (!nb)
			return;
		c->out_buf = nb;
		c->out_cap = ncap;
	}
	memcpy(c->out_buf + c->out_len, data, len);
	c->out_len += len;
}

static json_t *build_state_json(struct daemon *d)
{
	json_t *st = json_object();
	json_object_set_new(st, "device_id", json_string(d->tls.device_id));
	json_object_set_new(st, "device_name", json_string(d->tls.device_name));
	json_object_set_new(st, "port", json_integer(d->tcp_port));
	json_object_set_new(st, "notify_forward", json_boolean(d->tls.notify_forward));

	json_t *hosts = json_array();
	for (int i = 0; i < d->tls.n_hosts; i++)
		json_array_append_new(hosts, json_string(d->tls.hosts[i]));
	json_object_set_new(st, "hosts", hosts);

	json_t *devs = json_array();
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (!dev->used)
			continue;
		bool reachable = dev->conn && dev->conn->state == CONN_ACTIVE;
		json_t *o = json_object();
		json_object_set_new(o, "id", json_string(dev->id));
		json_object_set_new(o, "name", json_string(dev->name));
		json_object_set_new(o, "type", json_string(dev->type[0] ? dev->type : "unknown"));
		json_object_set_new(o, "host", json_string(dev->host));
		json_object_set_new(o, "port", json_integer(dev->port));
		json_object_set_new(o, "protocol_version", json_integer(dev->protocol_version));
		json_object_set_new(o, "reachable", json_boolean(reachable));
		json_object_set_new(o, "paired", json_boolean(dev->pair_state == PAIR_PAIRED));
		json_object_set_new(o, "pair_state", json_string(pair_state_str(dev->pair_state)));
		json_object_set_new(o, "verification_key", json_string(dev->verification_key));
		json_object_set_new(o, "battery_charge", json_integer(dev->battery_charge));
		json_object_set_new(o, "battery_charging", json_boolean(dev->battery_charging));

		json_t *players = json_array();
		for (int p = 0; p < dev->n_players; p++)
			json_array_append_new(players, json_string(dev->players[p]));
		json_object_set_new(o, "players", players);
		json_object_set_new(o, "active_player", json_string(dev->active_player));

		json_t *mpris = json_object();
		json_object_set_new(mpris, "title", json_string(dev->mpris.title));
		json_object_set_new(mpris, "artist", json_string(dev->mpris.artist));
		json_object_set_new(mpris, "album", json_string(dev->mpris.album));
		json_object_set_new(mpris, "now_playing", json_string(dev->mpris.now_playing));
		json_object_set_new(mpris, "is_playing", json_boolean(dev->mpris.is_playing));
		json_object_set_new(mpris, "volume", json_integer(dev->mpris.volume));
		json_object_set_new(mpris, "pos", json_integer((json_int_t)dev->mpris.pos));
		json_object_set_new(mpris, "length", json_integer((json_int_t)dev->mpris.length));
		json_object_set_new(mpris, "can_play", json_boolean(dev->mpris.can_play));
		json_object_set_new(mpris, "can_pause", json_boolean(dev->mpris.can_pause));
		json_object_set_new(mpris, "can_go_next", json_boolean(dev->mpris.can_go_next));
		json_object_set_new(mpris, "can_go_previous", json_boolean(dev->mpris.can_go_previous));
		json_object_set_new(o, "mpris", mpris);

		json_array_append_new(devs, o);
	}
	json_object_set_new(st, "devices", devs);

	json_t *napps = json_array();
	for (int i = 0; i < d->n_notify_apps; i++) {
		json_t *a = json_object();
		json_object_set_new(a, "id", json_string(d->notify_apps[i].key));
		json_object_set_new(a, "name", json_string(d->notify_apps[i].name));
		json_object_set_new(a, "enabled", json_boolean(d->notify_apps[i].enabled));
		json_array_append_new(napps, a);
	}
	json_object_set_new(st, "notify_apps", napps);

	json_t *xfrs = json_array();
	pthread_mutex_lock(&d->transfers_mu);
	for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
		struct transfer *t = &d->transfers[i];
		if (!t->used)
			continue;
		json_t *x = json_object();
		json_object_set_new(x, "id", json_integer(t->id));
		json_object_set_new(x, "device_id", json_string(t->device_id));
		json_object_set_new(x, "filename", json_string(t->filename));
		json_object_set_new(x, "upload", json_boolean(t->upload));
		json_object_set_new(x, "bytes", json_integer((json_int_t)t->bytes));
		json_object_set_new(x, "total", json_integer((json_int_t)t->total));
		json_object_set_new(x, "done", json_boolean(t->done));
		json_object_set_new(x, "ok", json_boolean(t->ok));
		json_object_set_new(x, "error", json_string(t->error));
		json_array_append_new(xfrs, x);
	}
	pthread_mutex_unlock(&d->transfers_mu);
	json_object_set_new(st, "transfers", xfrs);

	return st;
}

static void ipc_send_event(struct daemon *d, struct ipc_client *target, json_t *evt_obj)
{
	char *raw = json_dumps(evt_obj, JSON_COMPACT);
	if (!raw)
		return;
	size_t len = strlen(raw);
	char *line = malloc(len + 2);
	if (!line) {
		free(raw);
		return;
	}
	memcpy(line, raw, len);
	line[len] = '\n';
	line[len + 1] = 0;
	free(raw);

	if (target) {
		ipc_queue_raw(target, line, len + 1);
	} else {
		for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
			if (d->ipc_clients[i].fd >= 0)
				ipc_queue_raw(&d->ipc_clients[i], line, len + 1);
		}
	}
	free(line);
}

static void broadcast_state(struct daemon *d, struct ipc_client *target)
{
	json_t *evt = json_object();
	json_object_set_new(evt, "event", json_string("state"));
	json_object_set_new(evt, "state", build_state_json(d));
	ipc_send_event(d, target, evt);
	json_decref(evt);
	if (!target)
		d->state_dirty = false;
}

static void broadcast_toast(struct daemon *d, const char *title, const char *body)
{
	json_t *evt = json_object();
	json_object_set_new(evt, "event", json_string("toast"));
	json_object_set_new(evt, "title", json_string(title ? title : ""));
	json_object_set_new(evt, "body", json_string(body ? body : ""));
	ipc_send_event(d, NULL, evt);
	json_decref(evt);
}

/* ---- Device management ---------------------------------------------------- */

static void save_paired_devices(struct daemon *d)
{
	json_t *root = json_object();
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (!dev->used || dev->pair_state != PAIR_PAIRED)
			continue;
		json_t *o = json_object();
		json_object_set_new(o, "name", json_string(dev->name));
		json_object_set_new(o, "type", json_string(dev->type[0] ? dev->type : "unknown"));
		json_object_set_new(o, "last_host", json_string(dev->host));
		json_object_set_new(o, "port", json_integer(dev->port));
		json_object_set_new(o, "protocol_version", json_integer(dev->protocol_version));
		json_object_set_new(root, dev->id, o);
	}
	ztc_tls_save_devices_json(&d->tls, root);
	json_decref(root);
}

static void load_paired_devices(struct daemon *d)
{
	json_t *root = ztc_tls_load_devices_json(&d->tls);
	const char *id;
	json_t *val;
	int slot = 0;
	json_object_foreach(root, id, val) {
		if (!ztc_valid_device_id(id) || !ztc_tls_is_trusted(&d->tls, id))
			continue;
		if (slot >= ZTC_MAX_DEVICES)
			break;
		struct device *dev = &d->devices[slot++];
		memset(dev, 0, sizeof(*dev));
		dev->used = true;
		ztc_strlcpy(dev->id, id, sizeof(dev->id));
		ztc_sanitize_device_name(json_string_value(json_object_get(val, "name")),
					 dev->name, sizeof(dev->name));
		ztc_strlcpy(dev->type, json_string_value(json_object_get(val, "type")), sizeof(dev->type));
		ztc_strlcpy(dev->host, json_string_value(json_object_get(val, "last_host")), sizeof(dev->host));
		dev->port = (int)json_integer_value(json_object_get(val, "port"));
		if (dev->port <= 0)
			dev->port = d->base_port;
		dev->protocol_version = (int)json_integer_value(json_object_get(val, "protocol_version"));
		if (dev->protocol_version <= 0)
			dev->protocol_version = ZTC_PROTO_VERSION;
		dev->pair_state = PAIR_PAIRED;
		dev->battery_charge = -1;
		dev->mpris.volume = -1;
		dev->peer_cert = ztc_tls_load_trusted_cert(&d->tls, id);
	}
	json_decref(root);
}

static struct device *find_device(struct daemon *d, const char *id)
{
	if (!id || !id[0])
		return NULL;
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		if (d->devices[i].used && !strcmp(d->devices[i].id, id))
			return &d->devices[i];
	}
	return NULL;
}

static struct device *find_or_create_device(struct daemon *d, const char *id)
{
	struct device *dev = find_device(d, id);
	if (dev)
		return dev;
	int slot = -1;
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		if (!d->devices[i].used) {
			slot = i;
			break;
		}
	}
	/* Evict oldest unreachable unpaired device if full */
	if (slot < 0) {
		int64_t oldest = INT64_MAX;
		for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
			struct device *cand = &d->devices[i];
			if (cand->pair_state != PAIR_PAIRED && !cand->conn && cand->last_seen_ms < oldest) {
				oldest = cand->last_seen_ms;
				slot = i;
			}
		}
	}
	if (slot < 0)
		return NULL;
	dev = &d->devices[slot];
	memset(dev, 0, sizeof(*dev));
	dev->used = true;
	ztc_strlcpy(dev->id, id, sizeof(dev->id));
	ztc_strlcpy(dev->name, "Device", sizeof(dev->name));
	ztc_strlcpy(dev->type, "unknown", sizeof(dev->type));
	dev->battery_charge = -1;
	dev->mpris.volume = -1;
	dev->pair_state = ztc_tls_is_trusted(&d->tls, id) ? PAIR_PAIRED : PAIR_NONE;
	if (dev->pair_state == PAIR_PAIRED)
		dev->peer_cert = ztc_tls_load_trusted_cert(&d->tls, id);
	return dev;
}

/* ---- Connection management ------------------------------------------------ */

static bool conn_queue_bytes(struct conn *c, const char *data, size_t len)
{
	if (!c || c->state == CONN_UNUSED || c->out_len + len > OUTBUF_MAX)
		return false;
	if (c->out_len + len > c->out_cap) {
		size_t ncap = c->out_cap ? c->out_cap * 2 : 16384;
		while (ncap < c->out_len + len)
			ncap *= 2;
		char *nb = realloc(c->out_buf, ncap);
		if (!nb)
			return false;
		c->out_buf = nb;
		c->out_cap = ncap;
	}
	memcpy(c->out_buf + c->out_len, data, len);
	c->out_len += len;
	return true;
}

static bool send_packet_conn(struct conn *c, const char *type, json_t *body_take_ref,
			     int64_t payload_size, int payload_port)
{
	if (!c || c->state != CONN_ACTIVE) {
		if (body_take_ref)
			json_decref(body_take_ref);
		return false;
	}
	char *pkt = ztc_packet_serialize(type, body_take_ref, payload_size, payload_port);
	if (!pkt)
		return false;
	bool ok = conn_queue_bytes(c, pkt, strlen(pkt));
	free(pkt);
	return ok;
}

static bool send_packet_device(struct device *dev, const char *type, json_t *body_take_ref,
			       int64_t payload_size, int payload_port)
{
	if (!dev || !dev->conn || dev->conn->state != CONN_ACTIVE) {
		if (body_take_ref)
			json_decref(body_take_ref);
		return false;
	}
	return send_packet_conn(dev->conn, type, body_take_ref, payload_size, payload_port);
}

static void conn_close(struct daemon *d, struct conn *c)
{
	if (!c || c->state == CONN_UNUSED)
		return;
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		if (d->devices[i].used && d->devices[i].conn == c) {
			d->devices[i].conn = NULL;
			d->state_dirty = true;
		}
	}
	if (c->ssl) {
		SSL_free(c->ssl);
		c->ssl = NULL;
	}
	if (c->fd >= 0) {
		close(c->fd);
		c->fd = -1;
	}
	if (c->peer_cert) {
		X509_free(c->peer_cert);
		c->peer_cert = NULL;
	}
	free(c->in_buf);
	free(c->out_buf);
	memset(c, 0, sizeof(*c));
	c->fd = -1;
}

static struct conn *alloc_conn(struct daemon *d)
{
	for (int i = 0; i < MAX_CONNS; i++) {
		if (d->conns[i].state == CONN_UNUSED) {
			memset(&d->conns[i], 0, sizeof(d->conns[i]));
			d->conns[i].fd = -1;
			return &d->conns[i];
		}
	}
	return NULL;
}

static bool has_active_or_pending_conn(struct daemon *d, const char *device_id)
{
	for (int i = 0; i < MAX_CONNS; i++) {
		struct conn *c = &d->conns[i];
		if (c->state != CONN_UNUSED && !strcmp(c->device_id, device_id))
			return true;
	}
	return false;
}

/* ---- Battery & Notifications helpers -------------------------------------- */

static void send_battery_to_device(struct daemon *d, struct device *dev)
{
	int charge = 0;
	bool charging = false;
	if (!ztc_read_local_battery(&charge, &charging)) {
		charge = 100;
		charging = false;
	}
	d->last_bat_charge = charge;
	d->last_bat_charging = charging;
	json_t *body = json_object();
	json_object_set_new(body, "currentCharge", json_integer(charge));
	json_object_set_new(body, "isCharging", json_boolean(charging));
	json_object_set_new(body, "thresholdEvent", json_integer(0));
	send_packet_device(dev, "kdeconnect.battery", body, -1, 0);
}

static void broadcast_battery(struct daemon *d, bool force)
{
	int charge = 0;
	bool charging = false;
	if (!ztc_read_local_battery(&charge, &charging)) {
		charge = 100;
		charging = false;
	}
	if (!force && charge == d->last_bat_charge && charging == d->last_bat_charging)
		return;
	d->last_bat_charge = charge;
	d->last_bat_charging = charging;
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (dev->used && dev->pair_state == PAIR_PAIRED && dev->conn && dev->conn->state == CONN_ACTIVE)
			send_battery_to_device(d, dev);
	}
}

static void send_active_notif_to_device(struct device *dev, const struct active_notif *n)
{
	json_t *body = json_object();
	json_object_set_new(body, "id", json_string(n->id_str));
	json_object_set_new(body, "appName", json_string(n->app_name));
	json_object_set_new(body, "title", json_string(n->title));
	json_object_set_new(body, "text", json_string(n->text));
	char ticker[800];
	if (n->title[0] && n->text[0])
		snprintf(ticker, sizeof(ticker), "%s: %s", n->title, n->text);
	else
		snprintf(ticker, sizeof(ticker), "%s", n->title[0] ? n->title : n->text);
	json_object_set_new(body, "ticker", json_string(ticker));
	json_object_set_new(body, "isClearable", json_boolean(true));
	json_object_set_new(body, "silent", json_boolean(n->silent));
	char ts[32];
	snprintf(ts, sizeof(ts), "%lld", (long long)n->time_ms);
	json_object_set_new(body, "time", json_string(ts));
	send_packet_device(dev, "kdeconnect.notification", body, -1, 0);
}

static void on_device_paired_connected(struct daemon *d, struct device *dev)
{
	if (dev->pair_state != PAIR_PAIRED)
		return;
	send_battery_to_device(d, dev);
	json_t *breq = json_object();
	json_object_set_new(breq, "request", json_boolean(true));
	send_packet_device(dev, "kdeconnect.battery.request", breq, -1, 0);

	json_t *mreq = json_object();
	json_object_set_new(mreq, "requestPlayerList", json_boolean(true));
	send_packet_device(dev, "kdeconnect.mpris.request", mreq, -1, 0);

	json_t *nreq = json_object();
	json_object_set_new(nreq, "request", json_boolean(true));
	send_packet_device(dev, "kdeconnect.notification.request", nreq, -1, 0);
}

/* ---- File transfers (worker threads) -------------------------------------- */

static struct transfer *alloc_transfer(struct daemon *d, const char *device_id, const char *filename,
				       const char *dest_path, bool upload, int64_t total)
{
	pthread_mutex_lock(&d->transfers_mu);
	int slot = -1;
	for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
		if (!d->transfers[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		/* Reuse oldest completed transfer */
		for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
			if (d->transfers[i].done) {
				slot = i;
				break;
			}
		}
	}
	if (slot < 0)
		slot = 0;
	struct transfer *t = &d->transfers[slot];
	memset(t, 0, sizeof(*t));
	t->used = true;
	t->id = ++d->next_transfer_id;
	ztc_strlcpy(t->device_id, device_id, sizeof(t->device_id));
	ztc_strlcpy(t->filename, filename, sizeof(t->filename));
	if (dest_path)
		ztc_strlcpy(t->dest_path, dest_path, sizeof(t->dest_path));
	t->upload = upload;
	t->total = total;
	d->transfer_dirty = true;
	pthread_mutex_unlock(&d->transfers_mu);
	return t;
}

struct dl_args {
	struct daemon *d;
	int transfer_id;
	char host[64];
	int port;
	int64_t total;
	char dest_path[600];
	X509 *pinned_cert;
};

static struct transfer *find_transfer_locked(struct daemon *d, int tid)
{
	for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
		if (d->transfers[i].used && d->transfers[i].id == tid)
			return &d->transfers[i];
	}
	return NULL;
}

static void *download_thread(void *arg)
{
	struct dl_args *a = arg;
	struct daemon *d = a->d;
	char part_path[620];
	snprintf(part_path, sizeof(part_path), "%s.part", a->dest_path);

	int fd = -1;
	SSL *ssl = NULL;
	FILE *out = NULL;
	bool ok = false;
	char err_msg[128] = "";

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)a->port);
	if (inet_pton(AF_INET, a->host, &sa.sin_addr) != 1) {
		snprintf(err_msg, sizeof(err_msg), "Invalid host address");
		goto cleanup;
	}
	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		snprintf(err_msg, sizeof(err_msg), "Socket error");
		goto cleanup;
	}
	struct timeval tv = { .tv_sec = 15, .tv_usec = 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		snprintf(err_msg, sizeof(err_msg), "Connect failed: %s", strerror(errno));
		goto cleanup;
	}

	ssl = SSL_new(d->tls.client_ctx);
	if (!ssl) {
		snprintf(err_msg, sizeof(err_msg), "SSL init failed");
		goto cleanup;
	}
	SSL_set_fd(ssl, fd);
	if (SSL_connect(ssl) != 1) {
		snprintf(err_msg, sizeof(err_msg), "TLS handshake failed");
		goto cleanup;
	}
	X509 *peer = SSL_get1_peer_certificate(ssl);
	bool cert_ok = peer && a->pinned_cert && ztc_tls_certs_equal(peer, a->pinned_cert);
	if (peer)
		X509_free(peer);
	if (!cert_ok) {
		snprintf(err_msg, sizeof(err_msg), "Peer certificate mismatch");
		goto cleanup;
	}

	out = fopen(part_path, "wb");
	if (!out) {
		snprintf(err_msg, sizeof(err_msg), "Cannot write file: %s", strerror(errno));
		goto cleanup;
	}

	char buf[65536];
	int64_t received = 0;
	int64_t last_wake_bytes = 0;
	for (;;) {
		int want = sizeof(buf);
		if (a->total >= 0) {
			int64_t rem = a->total - received;
			if (rem <= 0)
				break;
			if (rem < want)
				want = (int)rem;
		}
		int n = SSL_read(ssl, buf, want);
		if (n > 0) {
			if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) {
				snprintf(err_msg, sizeof(err_msg), "Disk write error");
				goto cleanup;
			}
			received += n;
			if (received - last_wake_bytes >= 65536) {
				last_wake_bytes = received;
				pthread_mutex_lock(&d->transfers_mu);
				struct transfer *t = find_transfer_locked(d, a->transfer_id);
				if (t) {
					t->bytes = received;
					d->transfer_dirty = true;
				}
				pthread_mutex_unlock(&d->transfers_mu);
				wake_main(d);
			}
		} else {
			int err = SSL_get_error(ssl, n);
			if (err == SSL_ERROR_ZERO_RETURN || n == 0)
				break;
			snprintf(err_msg, sizeof(err_msg), "TLS read error");
			goto cleanup;
		}
	}

	fclose(out);
	out = NULL;
	if (a->total >= 0 && received != a->total) {
		snprintf(err_msg, sizeof(err_msg), "Incomplete transfer (%lld/%lld)",
			 (long long)received, (long long)a->total);
		goto cleanup;
	}
	if (rename(part_path, a->dest_path) != 0) {
		snprintf(err_msg, sizeof(err_msg), "Rename failed");
		goto cleanup;
	}
	ok = true;

cleanup:
	if (out)
		fclose(out);
	if (!ok)
		unlink(part_path);
	if (ssl) {
		SSL_shutdown(ssl);
		SSL_free(ssl);
	}
	if (fd >= 0)
		close(fd);
	if (a->pinned_cert)
		X509_free(a->pinned_cert);

	pthread_mutex_lock(&d->transfers_mu);
	struct transfer *t = find_transfer_locked(d, a->transfer_id);
	if (t) {
		if (ok)
			t->bytes = t->total >= 0 ? t->total : t->bytes;
		t->done = true;
		t->ok = ok;
		if (!ok)
			ztc_strlcpy(t->error, err_msg[0] ? err_msg : "Failed", sizeof(t->error));
		d->transfer_dirty = true;
	}
	pthread_mutex_unlock(&d->transfers_mu);
	wake_main(d);
	free(a);
	return NULL;
}

struct ul_args {
	struct daemon *d;
	int transfer_id;
	int listen_fd;
	int file_fd;
	int64_t total;
	X509 *pinned_cert;
};

static void *upload_thread(void *arg)
{
	struct ul_args *a = arg;
	struct daemon *d = a->d;
	int client_fd = -1;
	SSL *ssl = NULL;
	bool ok = false;
	char err_msg[128] = "";

	struct pollfd pfd = { .fd = a->listen_fd, .events = POLLIN };
	int pr = poll(&pfd, 1, 30000);
	if (pr <= 0) {
		snprintf(err_msg, sizeof(err_msg), pr == 0 ? "Timed out waiting for peer" : "Accept poll error");
		goto cleanup;
	}
	client_fd = accept4(a->listen_fd, NULL, NULL, SOCK_CLOEXEC);
	if (client_fd < 0) {
		snprintf(err_msg, sizeof(err_msg), "Accept failed");
		goto cleanup;
	}
	struct timeval tv = { .tv_sec = 20, .tv_usec = 0 };
	setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	ssl = SSL_new(d->tls.server_ctx);
	if (!ssl) {
		snprintf(err_msg, sizeof(err_msg), "SSL init failed");
		goto cleanup;
	}
	SSL_set_fd(ssl, client_fd);
	if (SSL_accept(ssl) != 1) {
		snprintf(err_msg, sizeof(err_msg), "TLS handshake failed");
		goto cleanup;
	}
	X509 *peer = SSL_get1_peer_certificate(ssl);
	bool cert_ok = peer && a->pinned_cert && ztc_tls_certs_equal(peer, a->pinned_cert);
	if (peer)
		X509_free(peer);
	if (!cert_ok) {
		snprintf(err_msg, sizeof(err_msg), "Peer certificate mismatch");
		goto cleanup;
	}

	char buf[65536];
	int64_t sent = 0;
	int64_t last_wake = 0;
	for (;;) {
		ssize_t nr = read(a->file_fd, buf, sizeof(buf));
		if (nr == 0)
			break;
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			snprintf(err_msg, sizeof(err_msg), "File read error");
			goto cleanup;
		}
		size_t off = 0;
		while (off < (size_t)nr) {
			int nw = SSL_write(ssl, buf + off, (int)((size_t)nr - off));
			if (nw <= 0) {
				snprintf(err_msg, sizeof(err_msg), "TLS write error");
				goto cleanup;
			}
			off += (size_t)nw;
		}
		sent += nr;
		if (sent - last_wake >= 65536) {
			last_wake = sent;
			pthread_mutex_lock(&d->transfers_mu);
			struct transfer *t = find_transfer_locked(d, a->transfer_id);
			if (t) {
				t->bytes = sent;
				d->transfer_dirty = true;
			}
			pthread_mutex_unlock(&d->transfers_mu);
			wake_main(d);
		}
	}
	ok = true;

cleanup:
	if (ssl) {
		SSL_shutdown(ssl);
		SSL_free(ssl);
	}
	if (client_fd >= 0)
		close(client_fd);
	if (a->listen_fd >= 0)
		close(a->listen_fd);
	if (a->file_fd >= 0)
		close(a->file_fd);
	if (a->pinned_cert)
		X509_free(a->pinned_cert);

	pthread_mutex_lock(&d->transfers_mu);
	struct transfer *t = find_transfer_locked(d, a->transfer_id);
	if (t) {
		if (ok)
			t->bytes = a->total;
		t->done = true;
		t->ok = ok;
		if (!ok)
			ztc_strlcpy(t->error, err_msg[0] ? err_msg : "Failed", sizeof(t->error));
		d->transfer_dirty = true;
	}
	pthread_mutex_unlock(&d->transfers_mu);
	wake_main(d);
	free(a);
	return NULL;
}

static bool start_file_upload(struct daemon *d, struct device *dev, const char *path, char *err, size_t err_sz)
{
	if (!dev || dev->pair_state != PAIR_PAIRED || !dev->conn || dev->conn->state != CONN_ACTIVE) {
		snprintf(err, err_sz, "Device not paired or connected");
		return false;
	}
	struct stat st;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
		snprintf(err, err_sz, "File not found");
		return false;
	}
	int ffd = open(path, O_RDONLY | O_CLOEXEC);
	if (ffd < 0) {
		snprintf(err, err_sz, "Cannot open file: %s", strerror(errno));
		return false;
	}

	int lfd = -1, lport = 0;
	for (int port = ZTC_PAYLOAD_PORT_MIN; port <= ZTC_PAYLOAD_PORT_MAX; port++) {
		int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		int yes = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof(sa));
		sa.sin_family = AF_INET;
		sa.sin_addr.s_addr = htonl(INADDR_ANY);
		sa.sin_port = htons((uint16_t)port);
		if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(fd, 4) == 0) {
			lfd = fd;
			lport = port;
			break;
		}
		close(fd);
	}
	if (lfd < 0) {
		close(ffd);
		snprintf(err, err_sz, "No payload port available");
		return false;
	}

	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	int64_t total = (int64_t)st.st_size;
	int64_t mtime_ms = (int64_t)st.st_mtime * 1000LL;

	struct transfer *t = alloc_transfer(d, dev->id, base, path, true, total);
	int tid = t->id;

	json_t *body = json_object();
	json_object_set_new(body, "filename", json_string(base));
	json_object_set_new(body, "numberOfFiles", json_integer(1));
	json_object_set_new(body, "totalPayloadSize", json_integer((json_int_t)total));
	json_object_set_new(body, "creationTime", json_integer((json_int_t)mtime_ms));
	json_object_set_new(body, "lastModified", json_integer((json_int_t)mtime_ms));

	if (!send_packet_device(dev, "kdeconnect.share.request", body, total, lport)) {
		close(lfd);
		close(ffd);
		pthread_mutex_lock(&d->transfers_mu);
		struct transfer *tf = find_transfer_locked(d, tid);
		if (tf) {
			tf->done = true;
			tf->ok = false;
			ztc_strlcpy(tf->error, "Failed to send packet", sizeof(tf->error));
		}
		pthread_mutex_unlock(&d->transfers_mu);
		snprintf(err, err_sz, "Failed to send packet");
		return false;
	}

	struct ul_args *ua = calloc(1, sizeof(*ua));
	ua->d = d;
	ua->transfer_id = tid;
	ua->listen_fd = lfd;
	ua->file_fd = ffd;
	ua->total = total;
	ua->pinned_cert = dev->peer_cert ? X509_dup(dev->peer_cert) : ztc_tls_load_trusted_cert(&d->tls, dev->id);

	pthread_t th;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&th, &attr, upload_thread, ua) != 0) {
		pthread_attr_destroy(&attr);
		if (ua->pinned_cert) X509_free(ua->pinned_cert);
		free(ua);
		close(lfd);
		close(ffd);
		snprintf(err, err_sz, "Thread creation failed");
		return false;
	}
	pthread_attr_destroy(&attr);
	d->state_dirty = true;
	return true;
}

/* ---- KDE Connect packet dispatch ------------------------------------------ */

static void handle_pair_packet(struct daemon *d, struct device *dev, json_t *body)
{
	bool wants_pair = json_boolean_value(json_object_get(body, "pair"));
	if (wants_pair) {
		switch (dev->pair_state) {
		case PAIR_REQUESTED:
			dev->pair_state = PAIR_PAIRED;
			dev->pair_deadline_ms = 0;
			dev->verification_key[0] = 0;
			if (dev->peer_cert)
				ztc_tls_save_trusted_cert(&d->tls, dev->id, dev->peer_cert);
			save_paired_devices(d);
			on_device_paired_connected(d, dev);
			post_local_notify(d, "Device paired", dev->name);
			d->state_dirty = true;
			break;
		case PAIR_REQUESTED_BY_PEER:
			break;
		case PAIR_PAIRED: {
			json_t *tsj = json_object_get(body, "timestamp");
			if (!tsj) {
				/* Pairing accept from a device we already trust */
				break;
			}
			/* Peer lost trust and is requesting fresh pairing */
			dev->pair_state = PAIR_NONE;
			ztc_tls_remove_trusted_cert(&d->tls, dev->id);
			save_paired_devices(d);
		}
			/* fallthrough */
		case PAIR_NONE: {
			json_t *tsj = json_object_get(body, "timestamp");
			if (!json_is_integer(tsj))
				return;
			int64_t ts = (int64_t)json_integer_value(tsj);
			int64_t now_s = (int64_t)time(NULL);
			if (llabs(ts - now_s) > 1800) {
				fprintf(stderr, "ztconnectd: rejecting pair request from %s (clock skew)\n", dev->id);
				return;
			}
			dev->pair_timestamp = ts;
			dev->pair_state = PAIR_REQUESTED_BY_PEER;
			dev->pair_deadline_ms = now_mono_ms() + 30000;
			ztc_verification_key(d->tls.local_cert, dev->peer_cert, ts, dev->verification_key);
			char msg[160];
			snprintf(msg, sizeof(msg), "%s wants to pair (key: %s)", dev->name, dev->verification_key);
			post_local_notify(d, "Pairing request", msg);
			broadcast_toast(d, "Pairing request", msg);
			d->state_dirty = true;
			break;
		}
		}
	} else {
		enum pair_state prev = dev->pair_state;
		dev->pair_state = PAIR_NONE;
		dev->pair_deadline_ms = 0;
		dev->verification_key[0] = 0;
		if (prev == PAIR_PAIRED) {
			ztc_tls_remove_trusted_cert(&d->tls, dev->id);
			save_paired_devices(d);
		}
		d->state_dirty = true;
	}
}

static void handle_share_packet(struct daemon *d, struct device *dev, json_t *pkt, json_t *body)
{
	json_t *psz = json_object_get(pkt, "payloadSize");
	json_t *pti = json_object_get(pkt, "payloadTransferInfo");
	const char *fname = json_string_value(json_object_get(body, "filename"));
	const char *url = json_string_value(json_object_get(body, "url"));
	const char *text = json_string_value(json_object_get(body, "text"));

	if (fname && fname[0]) {
		int64_t total = json_is_integer(psz) ? (int64_t)json_integer_value(psz) : -1;
		int port = pti && json_is_object(pti) ? (int)json_integer_value(json_object_get(pti, "port")) : 0;
		char dest_path[600];
		if (!ztc_safe_download_path(d->download_dir, fname, dest_path, sizeof(dest_path)))
			return;
		const char *base = strrchr(dest_path, '/');
		base = base ? base + 1 : dest_path;

		if (total == 0 && port <= 0) {
			FILE *f = fopen(dest_path, "wb");
			struct transfer *t = alloc_transfer(d, dev->id, base, dest_path, false, 0);
			t->done = true;
			t->ok = (f != NULL);
			if (f) {
				fclose(f);
				char msg[320];
				snprintf(msg, sizeof(msg), "Saved %s from %s", base, dev->name);
				post_local_notify(d, "File received", msg);
			} else {
				ztc_strlcpy(t->error, "Cannot create file", sizeof(t->error));
			}
			d->state_dirty = true;
			return;
		}

		if (port <= 0)
			return;
		struct transfer *t = alloc_transfer(d, dev->id, base, dest_path, false, total);
		struct dl_args *da = calloc(1, sizeof(*da));
		da->d = d;
		da->transfer_id = t->id;
		ztc_strlcpy(da->host, dev->host, sizeof(da->host));
		da->port = port;
		da->total = total;
		ztc_strlcpy(da->dest_path, dest_path, sizeof(da->dest_path));
		da->pinned_cert = dev->peer_cert ? X509_dup(dev->peer_cert) : ztc_tls_load_trusted_cert(&d->tls, dev->id);

		pthread_t th;
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&th, &attr, download_thread, da) != 0) {
			if (da->pinned_cert) X509_free(da->pinned_cert);
			free(da);
			t->done = true;
			t->ok = false;
			ztc_strlcpy(t->error, "Thread failed", sizeof(t->error));
		}
		pthread_attr_destroy(&attr);
		d->state_dirty = true;
	} else if (url && url[0]) {
		char msg[320];
		snprintf(msg, sizeof(msg), "%s: %.240s", dev->name, url);
		post_local_notify(d, "Shared link", msg);
		broadcast_toast(d, "Shared link", msg);
		if ((!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8)) &&
		    (getenv("WAYLAND_DISPLAY") || getenv("DISPLAY"))) {
			if (fork() == 0) {
				execlp("xdg-open", "xdg-open", url, (char *)NULL);
				_exit(127);
			}
		}
	} else if (text && text[0]) {
		char msg[320];
		snprintf(msg, sizeof(msg), "%s: %.240s", dev->name, text);
		post_local_notify(d, "Shared text", msg);
		broadcast_toast(d, "Shared text", msg);
	}
}

static void send_mpris_state_to_device(struct device *dev, const struct ztc_mpris_info *info)
{
	json_t *body = json_object();
	json_object_set_new(body, "player", json_string(info->player_name));
	json_object_set_new(body, "title", json_string(info->title));
	json_object_set_new(body, "artist", json_string(info->artist));
	json_object_set_new(body, "album", json_string(info->album));
	char np[520];
	if (info->artist[0] && info->title[0])
		snprintf(np, sizeof(np), "%s - %s", info->artist, info->title);
	else
		snprintf(np, sizeof(np), "%s", info->title);
	json_object_set_new(body, "nowPlaying", json_string(np));
	json_object_set_new(body, "isPlaying", json_boolean(info->is_playing));
	if (info->volume >= 0)
		json_object_set_new(body, "volume", json_integer(info->volume));
	json_object_set_new(body, "pos", json_integer((json_int_t)info->pos_ms));
	if (info->length_ms > 0)
		json_object_set_new(body, "length", json_integer((json_int_t)info->length_ms));
	json_object_set_new(body, "canPlay", json_boolean(info->can_play));
	json_object_set_new(body, "canPause", json_boolean(info->can_pause));
	json_object_set_new(body, "canGoNext", json_boolean(info->can_go_next));
	json_object_set_new(body, "canGoPrevious", json_boolean(info->can_go_previous));
	json_object_set_new(body, "canSeek", json_boolean(info->can_seek));
	send_packet_device(dev, "kdeconnect.mpris", body, -1, 0);
}

static void handle_mpris_packet(struct daemon *d, struct device *dev, json_t *body)
{
	json_t *plist = json_object_get(body, "playerList");
	if (json_is_array(plist)) {
		dev->n_players = 0;
		size_t idx;
		json_t *val;
		json_array_foreach(plist, idx, val) {
			const char *p = json_string_value(val);
			if (p && p[0] && dev->n_players < ZTC_MAX_PLAYERS)
				ztc_strlcpy(dev->players[dev->n_players++], p, sizeof(dev->players[0]));
		}
		bool active_found = false;
		for (int i = 0; i < dev->n_players; i++) {
			if (!strcmp(dev->players[i], dev->active_player)) {
				active_found = true;
				break;
			}
		}
		if (!active_found) {
			if (dev->n_players > 0)
				ztc_strlcpy(dev->active_player, dev->players[0], sizeof(dev->active_player));
			else {
				dev->active_player[0] = 0;
				memset(&dev->mpris, 0, sizeof(dev->mpris));
				dev->mpris.volume = -1;
			}
		}
		if (dev->active_player[0]) {
			json_t *req = json_object();
			json_object_set_new(req, "player", json_string(dev->active_player));
			json_object_set_new(req, "requestNowPlaying", json_boolean(true));
			json_object_set_new(req, "requestVolume", json_boolean(true));
			send_packet_device(dev, "kdeconnect.mpris.request", req, -1, 0);
		}
		d->state_dirty = true;
		return;
	}

	const char *player = json_string_value(json_object_get(body, "player"));
	if (!player || !player[0])
		return;
	if (!dev->active_player[0])
		ztc_strlcpy(dev->active_player, player, sizeof(dev->active_player));
	if (strcmp(player, dev->active_player) != 0)
		return;

	json_t *v;
	if ((v = json_object_get(body, "title")) && json_is_string(v))
		ztc_strlcpy(dev->mpris.title, json_string_value(v), sizeof(dev->mpris.title));
	if ((v = json_object_get(body, "artist")) && json_is_string(v))
		ztc_strlcpy(dev->mpris.artist, json_string_value(v), sizeof(dev->mpris.artist));
	if ((v = json_object_get(body, "album")) && json_is_string(v))
		ztc_strlcpy(dev->mpris.album, json_string_value(v), sizeof(dev->mpris.album));
	if ((v = json_object_get(body, "nowPlaying")) && json_is_string(v))
		ztc_strlcpy(dev->mpris.now_playing, json_string_value(v), sizeof(dev->mpris.now_playing));
	if ((v = json_object_get(body, "isPlaying")) && json_is_boolean(v))
		dev->mpris.is_playing = json_boolean_value(v);
	if ((v = json_object_get(body, "volume")) && json_is_integer(v))
		dev->mpris.volume = (int)json_integer_value(v);
	if ((v = json_object_get(body, "pos")) && json_is_integer(v))
		dev->mpris.pos = (int64_t)json_integer_value(v);
	if ((v = json_object_get(body, "length")) && json_is_integer(v))
		dev->mpris.length = (int64_t)json_integer_value(v);
	if ((v = json_object_get(body, "canPlay")) && json_is_boolean(v))
		dev->mpris.can_play = json_boolean_value(v);
	if ((v = json_object_get(body, "canPause")) && json_is_boolean(v))
		dev->mpris.can_pause = json_boolean_value(v);
	if ((v = json_object_get(body, "canGoNext")) && json_is_boolean(v))
		dev->mpris.can_go_next = json_boolean_value(v);
	if ((v = json_object_get(body, "canGoPrevious")) && json_is_boolean(v))
		dev->mpris.can_go_previous = json_boolean_value(v);
	d->state_dirty = true;
}

static void handle_mpris_request_packet(struct daemon *d, struct device *dev, json_t *body)
{
	if (!d->dbus)
		return;
	if (json_boolean_value(json_object_get(body, "requestPlayerList"))) {
		struct ztc_mpris_info list[ZTC_MAX_PLAYERS];
		int n = ztc_dbus_mpris_list(d->dbus, list, ZTC_MAX_PLAYERS);
		json_t *resp = json_object();
		json_t *arr = json_array();
		for (int i = 0; i < n; i++)
			json_array_append_new(arr, json_string(list[i].player_name));
		json_object_set_new(resp, "playerList", arr);
		json_object_set_new(resp, "supportAlbumArtPayload", json_boolean(false));
		send_packet_device(dev, "kdeconnect.mpris", resp, -1, 0);
	}

	const char *player = json_string_value(json_object_get(body, "player"));
	if (!player || !player[0])
		return;

	bool acted = false;
	const char *action = json_string_value(json_object_get(body, "action"));
	if (action && action[0])
		acted = ztc_dbus_mpris_action(d->dbus, player, action, -1, 0) || acted;

	json_t *volj = json_object_get(body, "setVolume");
	if (json_is_integer(volj))
		acted = ztc_dbus_mpris_action(d->dbus, player, "setVolume", (int)json_integer_value(volj), 0) || acted;

	json_t *seekj = json_object_get(body, "Seek");
	if (json_is_integer(seekj))
		acted = ztc_dbus_mpris_action(d->dbus, player, "Seek", -1, (int64_t)json_integer_value(seekj)) || acted;

	if (acted || json_boolean_value(json_object_get(body, "requestNowPlaying")) ||
	    json_boolean_value(json_object_get(body, "requestVolume"))) {
		struct ztc_mpris_info list[ZTC_MAX_PLAYERS];
		int n = ztc_dbus_mpris_list(d->dbus, list, ZTC_MAX_PLAYERS);
		for (int i = 0; i < n; i++) {
			if (!strcmp(list[i].player_name, player) || !strcmp(list[i].bus_name, player)) {
				send_mpris_state_to_device(dev, &list[i]);
				break;
			}
		}
	}
}

static void handle_notif_packet(struct daemon *d, struct device *dev, json_t *body)
{
	if (json_boolean_value(json_object_get(body, "request"))) {
		for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
			if (d->active_notifs[i].used)
				send_active_notif_to_device(dev, &d->active_notifs[i]);
		}
		return;
	}

	const char *cancel_id = json_string_value(json_object_get(body, "cancel"));
	if (cancel_id && cancel_id[0]) {
		for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
			if (d->active_notifs[i].used && !strcmp(d->active_notifs[i].id_str, cancel_id)) {
				ztc_dbus_close_notification(d->dbus, d->active_notifs[i].local_id);
				d->active_notifs[i].used = false;
				break;
			}
		}
		return;
	}

	const char *rid = json_string_value(json_object_get(body, "id"));
	if (json_boolean_value(json_object_get(body, "isCancel"))) {
		if (!rid || !rid[0])
			return;
		for (int i = 0; i < dev->n_remote_notifs; i++) {
			if (!strcmp(dev->remote_notifs[i].remote_id, rid)) {
				ztc_dbus_close_notification(d->dbus, dev->remote_notifs[i].local_id);
				for (int j = i; j + 1 < dev->n_remote_notifs; j++)
					dev->remote_notifs[j] = dev->remote_notifs[j + 1];
				dev->n_remote_notifs--;
				break;
			}
		}
		return;
	}

	const char *app_name = json_string_value(json_object_get(body, "appName"));
	const char *title = json_string_value(json_object_get(body, "title"));
	const char *text = json_string_value(json_object_get(body, "text"));
	const char *ticker = json_string_value(json_object_get(body, "ticker"));
	const char *summary = (title && title[0]) ? title : ((ticker && ticker[0]) ? ticker : (app_name ? app_name : "Notification"));
	const char *nbody = (title && title[0] && text) ? text : "";

	char app_label[128];
	snprintf(app_label, sizeof(app_label), "%s (%s)",
		 (app_name && app_name[0]) ? app_name : "KDE Connect", dev->name);

	uint32_t local_id = 0;
	if (ztc_dbus_notify(d->dbus, app_label, "ztconnect", summary, nbody, &local_id)) {
		record_self_notif(d, local_id);
		if (rid && rid[0] && local_id) {
			if (dev->n_remote_notifs >= MAX_REMOTE_NOTIFS) {
				memmove(&dev->remote_notifs[0], &dev->remote_notifs[1],
					sizeof(dev->remote_notifs[0]) * (MAX_REMOTE_NOTIFS - 1));
				dev->n_remote_notifs--;
			}
			struct remote_notif *rn = &dev->remote_notifs[dev->n_remote_notifs++];
			ztc_strlcpy(rn->remote_id, rid, sizeof(rn->remote_id));
			rn->local_id = local_id;
		}
	}
}

static void handle_notif_request_packet(struct daemon *d, struct device *dev, json_t *body)
{
	if (json_boolean_value(json_object_get(body, "request"))) {
		for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
			if (d->active_notifs[i].used)
				send_active_notif_to_device(dev, &d->active_notifs[i]);
		}
	}
	const char *cancel_id = json_string_value(json_object_get(body, "cancel"));
	if (cancel_id && cancel_id[0]) {
		for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
			if (d->active_notifs[i].used && !strcmp(d->active_notifs[i].id_str, cancel_id)) {
				ztc_dbus_close_notification(d->dbus, d->active_notifs[i].local_id);
				d->active_notifs[i].used = false;
				break;
			}
		}
	}
}

static void dispatch_active_packet(struct daemon *d, struct conn *c, const char *line)
{
	json_error_t jerr;
	json_t *pkt = json_loads(line, 0, &jerr);
	if (!pkt || !json_is_object(pkt)) {
		if (pkt) json_decref(pkt);
		return;
	}
	const char *type = json_string_value(json_object_get(pkt, "type"));
	json_t *body = json_object_get(pkt, "body");
	if (!type || !json_is_object(body)) {
		json_decref(pkt);
		return;
	}

	struct device *dev = find_device(d, c->device_id);
	if (!dev) {
		json_decref(pkt);
		return;
	}
	dev->last_seen_ms = now_mono_ms();

	if (!strcmp(type, "kdeconnect.pair")) {
		handle_pair_packet(d, dev, body);
		json_decref(pkt);
		return;
	}

	/* Drop all non-pairing packets from unpaired devices */
	if (dev->pair_state != PAIR_PAIRED) {
		json_decref(pkt);
		return;
	}

	if (!strcmp(type, "kdeconnect.ping")) {
		const char *msg = json_string_value(json_object_get(body, "message"));
		char title[128];
		snprintf(title, sizeof(title), "Ping from %s", dev->name);
		post_local_notify(d, title, (msg && msg[0]) ? msg : "Ping!");
		broadcast_toast(d, title, (msg && msg[0]) ? msg : "Ping!");
	} else if (!strcmp(type, "kdeconnect.findmyphone.request")) {
		char msg[160];
		snprintf(msg, sizeof(msg), "%s is ringing this device", dev->name);
		post_local_notify(d, "Find My Phone", msg);
		broadcast_toast(d, "Find My Phone", msg);
	} else if (!strcmp(type, "kdeconnect.battery")) {
		json_t *chg = json_object_get(body, "currentCharge");
		json_t *ischg = json_object_get(body, "isCharging");
		if (json_is_integer(chg))
			dev->battery_charge = (int)json_integer_value(chg);
		if (json_is_boolean(ischg))
			dev->battery_charging = json_boolean_value(ischg);
		d->state_dirty = true;
	} else if (!strcmp(type, "kdeconnect.battery.request")) {
		if (json_boolean_value(json_object_get(body, "request")))
			send_battery_to_device(d, dev);
	} else if (!strcmp(type, "kdeconnect.share.request")) {
		handle_share_packet(d, dev, pkt, body);
	} else if (!strcmp(type, "kdeconnect.mpris")) {
		handle_mpris_packet(d, dev, body);
	} else if (!strcmp(type, "kdeconnect.mpris.request")) {
		handle_mpris_request_packet(d, dev, body);
	} else if (!strcmp(type, "kdeconnect.notification")) {
		handle_notif_packet(d, dev, body);
	} else if (!strcmp(type, "kdeconnect.notification.request")) {
		handle_notif_request_packet(d, dev, body);
	}

	json_decref(pkt);
}

/* ---- D-Bus notification & MPRIS callbacks --------------------------------- */

static void on_dbus_notif_posted(void *userdata, uint32_t id, const char *who,
				 const char *app_name, const char *summary,
				 const char *body, bool quiet)
{
	struct daemon *d = userdata;
	if (!strcmp(who, "ztconnect") || !strcmp(app_name, "KDE Connect") || is_self_notif(d, id))
		return;

	char key[128];
	ztc_normalize_app_key(who, app_name, key, sizeof(key));

	int idx = -1;
	for (int i = 0; i < d->n_notify_apps; i++) {
		if (!strcmp(d->notify_apps[i].key, key)) {
			idx = i;
			break;
		}
	}
	if (idx < 0 && d->n_notify_apps < ZTC_MAX_NOTIFY_APPS) {
		idx = d->n_notify_apps++;
		memset(&d->notify_apps[idx], 0, sizeof(d->notify_apps[idx]));
		ztc_strlcpy(d->notify_apps[idx].key, key, sizeof(d->notify_apps[idx].key));
		ztc_strlcpy(d->notify_apps[idx].name,
			    (app_name && app_name[0]) ? app_name : key,
			    sizeof(d->notify_apps[idx].name));
		d->notify_apps[idx].enabled = false;
		ztc_notify_apps_save(d->tls.notify_apps_path, d->notify_apps, d->n_notify_apps, d->tls.notify_forward);
		d->state_dirty = true;
	}
	if (idx < 0 || !d->tls.notify_forward || !d->notify_apps[idx].enabled)
		return;

	int slot = -1;
	for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
		if (d->active_notifs[i].used && d->active_notifs[i].local_id == id) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
			if (!d->active_notifs[i].used) {
				slot = i;
				break;
			}
		}
	}
	if (slot < 0)
		slot = 0;

	struct active_notif *an = &d->active_notifs[slot];
	memset(an, 0, sizeof(*an));
	an->used = true;
	an->local_id = id;
	snprintf(an->id_str, sizeof(an->id_str), "ztos-%u", id);
	ztc_strlcpy(an->app_name, (app_name && app_name[0]) ? app_name : d->notify_apps[idx].name, sizeof(an->app_name));
	ztc_strlcpy(an->title, summary, sizeof(an->title));
	ztc_strlcpy(an->text, body, sizeof(an->text));
	an->silent = quiet;
	an->time_ms = now_real_ms();

	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (dev->used && dev->pair_state == PAIR_PAIRED && dev->conn && dev->conn->state == CONN_ACTIVE)
			send_active_notif_to_device(dev, an);
	}
}

static void on_dbus_notif_dismissed(void *userdata, uint32_t id)
{
	struct daemon *d = userdata;
	if (is_self_notif(d, id))
		return;
	for (int i = 0; i < MAX_ACTIVE_NOTIFS; i++) {
		struct active_notif *an = &d->active_notifs[i];
		if (an->used && an->local_id == id) {
			for (int j = 0; j < ZTC_MAX_DEVICES; j++) {
				struct device *dev = &d->devices[j];
				if (dev->used && dev->pair_state == PAIR_PAIRED && dev->conn && dev->conn->state == CONN_ACTIVE) {
					json_t *body = json_object();
					json_object_set_new(body, "id", json_string(an->id_str));
					json_object_set_new(body, "isCancel", json_boolean(true));
					send_packet_device(dev, "kdeconnect.notification", body, -1, 0);
				}
			}
			an->used = false;
			break;
		}
	}
}

static void on_dbus_mpris_changed(void *userdata)
{
	struct daemon *d = userdata;
	if (!d->dbus)
		return;
	struct ztc_mpris_info list[ZTC_MAX_PLAYERS];
	int n = ztc_dbus_mpris_list(d->dbus, list, ZTC_MAX_PLAYERS);
	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (!dev->used || dev->pair_state != PAIR_PAIRED || !dev->conn || dev->conn->state != CONN_ACTIVE)
			continue;
		json_t *resp = json_object();
		json_t *arr = json_array();
		for (int p = 0; p < n; p++)
			json_array_append_new(arr, json_string(list[p].player_name));
		json_object_set_new(resp, "playerList", arr);
		json_object_set_new(resp, "supportAlbumArtPayload", json_boolean(false));
		send_packet_device(dev, "kdeconnect.mpris", resp, -1, 0);
		for (int p = 0; p < n; p++)
			send_mpris_state_to_device(dev, &list[p]);
	}
}

/* ---- Handshake state machine ---------------------------------------------- */

static void start_tls_handshake(struct daemon *d, struct conn *c, bool tls_server)
{
	c->is_tls_server = tls_server;
	c->ssl = SSL_new(tls_server ? d->tls.server_ctx : d->tls.client_ctx);
	if (!c->ssl) {
		conn_close(d, c);
		return;
	}
	SSL_set_fd(c->ssl, c->fd);
	if (tls_server)
		SSL_set_accept_state(c->ssl);
	else
		SSL_set_connect_state(c->ssl);
	c->state = CONN_TLS_HANDSHAKE;
	c->deadline_ms = now_mono_ms() + 5000;
	c->want_write = true;
}

static void drive_tls_handshake(struct daemon *d, struct conn *c)
{
	int r = SSL_do_handshake(c->ssl);
	if (r == 1) {
		if (!ztc_tls_verify_peer(&d->tls, c->ssl, c->device_id, &c->peer_cert)) {
			fprintf(stderr, "ztconnectd: peer cert verification failed for %s\n", c->device_id);
			conn_close(d, c);
			return;
		}
		char *full = ztc_build_full_identity(&d->tls);
		if (!full || !conn_queue_bytes(c, full, strlen(full))) {
			free(full);
			conn_close(d, c);
			return;
		}
		free(full);
		c->state = CONN_ENC_IDENTITY;
		c->deadline_ms = now_mono_ms() + 3000;
		c->want_write = false;
		return;
	}
	int err = SSL_get_error(c->ssl, r);
	if (err == SSL_ERROR_WANT_READ) {
		c->want_write = false;
	} else if (err == SSL_ERROR_WANT_WRITE) {
		c->want_write = true;
	} else {
		unsigned long e = ERR_get_error();
		fprintf(stderr, "ztconnectd: TLS handshake error for %s: %s\n",
			c->device_id, e ? ERR_reason_error_string(e) : strerror(errno));
		conn_close(d, c);
	}
}

static bool handle_enc_identity_line(struct daemon *d, struct conn *c, const char *line)
{
	json_error_t jerr;
	json_t *pkt = json_loads(line, 0, &jerr);
	if (!pkt || !json_is_object(pkt)) {
		if (pkt) json_decref(pkt);
		return false;
	}
	const char *type = json_string_value(json_object_get(pkt, "type"));
	json_t *body = json_object_get(pkt, "body");
	if (!type || strcmp(type, "kdeconnect.identity") != 0 || !json_is_object(body)) {
		json_decref(pkt);
		return false;
	}
	const char *did = json_string_value(json_object_get(body, "deviceId"));
	const char *dname = json_string_value(json_object_get(body, "deviceName"));
	const char *dtype = json_string_value(json_object_get(body, "deviceType"));
	int proto = (int)json_integer_value(json_object_get(body, "protocolVersion"));

	char clean_name[64];
	ztc_sanitize_device_name(dname, clean_name, sizeof(clean_name));

	if (!did || strcmp(did, c->device_id) != 0 || proto != c->pre_proto || !dname || !dname[0]) {
		fprintf(stderr, "ztconnectd: identity mismatch across TLS boundary for %s\n", c->device_id);
		json_decref(pkt);
		return false;
	}

	struct device *dev = find_or_create_device(d, c->device_id);
	if (!dev) {
		json_decref(pkt);
		return false;
	}
	if (dev->conn && dev->conn != c)
		conn_close(d, dev->conn);

	ztc_strlcpy(dev->name, clean_name, sizeof(dev->name));
	ztc_strlcpy(dev->type, (dtype && dtype[0]) ? dtype : "unknown", sizeof(dev->type));
	ztc_strlcpy(dev->host, c->peer_ip, sizeof(dev->host));
	if (c->peer_port > 0)
		dev->port = c->peer_port;
	else if (dev->port <= 0)
		dev->port = d->base_port;
	dev->protocol_version = proto;
	dev->last_seen_ms = now_mono_ms();
	if (dev->peer_cert)
		X509_free(dev->peer_cert);
	dev->peer_cert = c->peer_cert ? X509_dup(c->peer_cert) : NULL;
	dev->conn = c;

	c->state = CONN_ACTIVE;
	c->deadline_ms = 0;

	if (dev->pair_state == PAIR_PAIRED) {
		save_paired_devices(d);
		on_device_paired_connected(d, dev);
	}
	d->state_dirty = true;
	json_decref(pkt);
	return true;
}

static void process_ssl_io(struct daemon *d, struct conn *c, bool readable, bool writable)
{
	/* Flush outgoing buffer via SSL_write */
	while (c->out_len > 0 && c->state != CONN_UNUSED) {
		int nw = SSL_write(c->ssl, c->out_buf, (int)c->out_len);
		if (nw > 0) {
			memmove(c->out_buf, c->out_buf + nw, c->out_len - (size_t)nw);
			c->out_len -= (size_t)nw;
			c->want_write = false;
		} else {
			int err = SSL_get_error(c->ssl, nw);
			if (err == SSL_ERROR_WANT_WRITE) {
				c->want_write = true;
				break;
			} else if (err == SSL_ERROR_WANT_READ) {
				c->want_write = false;
				break;
			} else {
				conn_close(d, c);
				return;
			}
		}
	}

	if (c->state == CONN_UNUSED)
		return;
	if (!readable && !SSL_pending(c->ssl))
		return;

	/* Drain SSL_read completely so OpenSSL internal buffers never stall poll() */
	for (;;) {
		if (c->in_len + 4096 > c->in_cap) {
			if (c->in_cap >= INBUF_MAX) {
				conn_close(d, c);
				return;
			}
			size_t ncap = c->in_cap ? c->in_cap * 2 : 8192;
			if (ncap > INBUF_MAX)
				ncap = INBUF_MAX;
			char *nb = realloc(c->in_buf, ncap);
			if (!nb) {
				conn_close(d, c);
				return;
			}
			c->in_buf = nb;
			c->in_cap = ncap;
		}
		int nr = SSL_read(c->ssl, c->in_buf + c->in_len, (int)(c->in_cap - c->in_len - 1));
		if (nr > 0) {
			c->in_len += (size_t)nr;
			c->in_buf[c->in_len] = 0;
			char *nl;
			while ((nl = memchr(c->in_buf, '\n', c->in_len)) != NULL) {
				*nl = 0;
				size_t line_len = (size_t)(nl - c->in_buf);
				char *line = malloc(line_len + 1);
				if (!line) {
					conn_close(d, c);
					return;
				}
				memcpy(line, c->in_buf, line_len + 1);
				size_t rem = c->in_len - (line_len + 1);
				if (rem > 0)
					memmove(c->in_buf, nl + 1, rem);
				c->in_len = rem;

				if (c->state == CONN_ENC_IDENTITY) {
					bool ok = handle_enc_identity_line(d, c, line);
					free(line);
					if (!ok) {
						conn_close(d, c);
						return;
					}
				} else {
					dispatch_active_packet(d, c, line);
					free(line);
					if (c->state == CONN_UNUSED)
						return;
				}
			}
		} else {
			int err = SSL_get_error(c->ssl, nr);
			if (err == SSL_ERROR_WANT_READ) {
				break;
			} else if (err == SSL_ERROR_WANT_WRITE) {
				c->want_write = true;
				break;
			} else {
				conn_close(d, c);
				return;
			}
		}
	}
	(void)writable;
}

static void start_outgoing_conn(struct daemon *d, const char *ip, int port,
				const char *device_id, const char *device_name, int proto)
{
	if (!ip || !ip[0] || port <= 0 || !ztc_valid_device_id(device_id))
		return;
	if (!strcmp(device_id, d->tls.device_id))
		return;
	if (has_active_or_pending_conn(d, device_id))
		return;

	struct device *existing = find_device(d, device_id);
	int64_t now = now_mono_ms();
	if (existing && now - existing->last_connect_attempt_ms < 2000)
		return;

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1)
		return;

	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;
	enable_keepalive(fd);

	int cr = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (cr < 0 && errno != EINPROGRESS) {
		close(fd);
		return;
	}

	struct conn *c = alloc_conn(d);
	if (!c) {
		close(fd);
		return;
	}
	c->fd = fd;
	c->state = (cr == 0) ? CONN_OUT_PRETLS_FLUSH : CONN_OUT_CONNECTING;
	c->is_outgoing = true;
	ztc_strlcpy(c->peer_ip, ip, sizeof(c->peer_ip));
	c->peer_port = port;
	ztc_strlcpy(c->device_id, device_id, sizeof(c->device_id));
	ztc_sanitize_device_name(device_name, c->pre_name, sizeof(c->pre_name));
	c->pre_proto = proto;
	c->deadline_ms = now + 5000;

	if (existing)
		existing->last_connect_attempt_ms = now;

	char *pkt = ztc_build_conn_identity(&d->tls, device_id, proto);
	if (!pkt || !conn_queue_bytes(c, pkt, strlen(pkt))) {
		free(pkt);
		conn_close(d, c);
		return;
	}
	free(pkt);
}

static void handle_udp_readable(struct daemon *d)
{
	char buf[16384];
	struct sockaddr_in from;
	socklen_t fromlen = sizeof(from);
	ssize_t n = recvfrom(d->udp_fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fromlen);
	if (n <= 0)
		return;
	buf[n] = 0;

	json_error_t jerr;
	json_t *pkt = json_loads(buf, 0, &jerr);
	if (!pkt || !json_is_object(pkt)) {
		if (pkt) json_decref(pkt);
		return;
	}
	const char *type = json_string_value(json_object_get(pkt, "type"));
	json_t *body = json_object_get(pkt, "body");
	if (type && !strcmp(type, "kdeconnect.identity") && json_is_object(body)) {
		const char *did = json_string_value(json_object_get(body, "deviceId"));
		const char *dname = json_string_value(json_object_get(body, "deviceName"));
		int proto = (int)json_integer_value(json_object_get(body, "protocolVersion"));
		int tcp_port = (int)json_integer_value(json_object_get(body, "tcpPort"));
		if (ztc_valid_device_id(did) && strcmp(did, d->tls.device_id) != 0 &&
		    proto >= ZTC_PROTO_VERSION && tcp_port > 0 && tcp_port <= 65535) {
			char ip[64] = "";
			inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
			start_outgoing_conn(d, ip, tcp_port, did, dname, proto);
		}
	}
	json_decref(pkt);
}

static void handle_tcp_accept(struct daemon *d)
{
	for (;;) {
		struct sockaddr_in from;
		socklen_t fromlen = sizeof(from);
		int fd = accept4(d->tcp_fd, (struct sockaddr *)&from, &fromlen, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (fd < 0)
			break;
		enable_keepalive(fd);
		struct conn *c = alloc_conn(d);
		if (!c) {
			close(fd);
			continue;
		}
		c->fd = fd;
		c->is_outgoing = false;
		inet_ntop(AF_INET, &from.sin_addr, c->peer_ip, sizeof(c->peer_ip));
		c->peer_port = d->base_port;
		c->state = CONN_IN_PRETLS;
		c->deadline_ms = now_mono_ms() + 2000;
	}
}

static void handle_in_pretls(struct daemon *d, struct conn *c)
{
	if (!c->in_buf) {
		c->in_cap = PRETLS_MAX + 1;
		c->in_buf = malloc(c->in_cap);
		if (!c->in_buf) {
			conn_close(d, c);
			return;
		}
	}
	ssize_t n = read(c->fd, c->in_buf + c->in_len, PRETLS_MAX - c->in_len);
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			return;
		conn_close(d, c);
		return;
	}
	c->in_len += (size_t)n;
	c->in_buf[c->in_len] = 0;

	char *nl = memchr(c->in_buf, '\n', c->in_len);
	if (!nl) {
		if (c->in_len >= PRETLS_MAX)
			conn_close(d, c);
		return;
	}
	*nl = 0;
	size_t rem = c->in_len - (size_t)(nl - c->in_buf + 1);
	if (rem > 0) {
		/* Should not send TLS bytes before we respond, abort if unexpected */
		conn_close(d, c);
		return;
	}
	c->in_len = 0;

	json_error_t jerr;
	json_t *pkt = json_loads(c->in_buf, 0, &jerr);
	if (!pkt || !json_is_object(pkt)) {
		if (pkt) json_decref(pkt);
		conn_close(d, c);
		return;
	}
	const char *type = json_string_value(json_object_get(pkt, "type"));
	json_t *body = json_object_get(pkt, "body");
	if (!type || strcmp(type, "kdeconnect.identity") != 0 || !json_is_object(body)) {
		json_decref(pkt);
		conn_close(d, c);
		return;
	}
	const char *did = json_string_value(json_object_get(body, "deviceId"));
	const char *tdid = json_string_value(json_object_get(body, "targetDeviceId"));
	int tproto = (int)json_integer_value(json_object_get(body, "targetProtocolVersion"));
	int proto = (int)json_integer_value(json_object_get(body, "protocolVersion"));
	const char *dname = json_string_value(json_object_get(body, "deviceName"));

	if (!ztc_valid_device_id(did) || !strcmp(did, d->tls.device_id) || proto < ZTC_PROTO_VERSION) {
		json_decref(pkt);
		conn_close(d, c);
		return;
	}
	if (tdid && tdid[0] && strcmp(tdid, d->tls.device_id) != 0) {
		json_decref(pkt);
		conn_close(d, c);
		return;
	}
	if (tproto > 0 && tproto != ZTC_PROTO_VERSION) {
		json_decref(pkt);
		conn_close(d, c);
		return;
	}

	ztc_strlcpy(c->device_id, did, sizeof(c->device_id));
	ztc_sanitize_device_name(dname, c->pre_name, sizeof(c->pre_name));
	c->pre_proto = proto;
	json_decref(pkt);

	/* TCP server acts as TLS client in KDE Connect */
	start_tls_handshake(d, c, false);
}

/* ---- UDP Discovery broadcast ---------------------------------------------- */

static void send_udp_to(struct daemon *d, const char *pkt, size_t len, struct in_addr addr, int port)
{
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr = addr;
	sa.sin_port = htons((uint16_t)port);
	sendto(d->udp_fd, pkt, len, 0, (struct sockaddr *)&sa, sizeof(sa));
}

static void send_discovery(struct daemon *d)
{
	char *pkt = ztc_build_udp_identity(&d->tls, d->tcp_port);
	if (!pkt)
		return;
	size_t len = strlen(pkt);

	struct in_addr bcast;
	bcast.s_addr = htonl(INADDR_BROADCAST);
	send_udp_to(d, pkt, len, bcast, d->base_port);

	bool has_usb_net = false;
	struct ifaddrs *ifap = NULL;
	if (getifaddrs(&ifap) == 0) {
		for (struct ifaddrs *ifa = ifap; ifa; ifa = ifa->ifa_next) {
			if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
				continue;
			if (!(ifa->ifa_flags & IFF_UP))
				continue;
			struct sockaddr_in *ip = (struct sockaddr_in *)ifa->ifa_addr;
			if ((ntohl(ip->sin_addr.s_addr) & 0xffffff00u) == 0xac102a00u)
				has_usb_net = true;
			if ((ifa->ifa_flags & IFF_BROADCAST) && ifa->ifa_broadaddr) {
				struct sockaddr_in *b = (struct sockaddr_in *)ifa->ifa_broadaddr;
				send_udp_to(d, pkt, len, b->sin_addr, d->base_port);
			}
		}
		freeifaddrs(ifap);
	}

	if (has_usb_net) {
		struct in_addr usb_peer;
		if (inet_pton(AF_INET, "172.16.42.2", &usb_peer) == 1)
			send_udp_to(d, pkt, len, usb_peer, d->base_port);
	}

	for (int i = 0; i < d->tls.n_hosts; i++) {
		char host[128];
		ztc_strlcpy(host, d->tls.hosts[i], sizeof(host));
		int port = d->base_port;
		char *colon = strrchr(host, ':');
		if (colon && colon[1]) {
			*colon = 0;
			int p = atoi(colon + 1);
			if (p > 0 && p <= 65535)
				port = p;
		}
		struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM };
		struct addrinfo *res = NULL;
		if (getaddrinfo(host, NULL, &hints, &res) == 0 && res) {
			struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
			send_udp_to(d, pkt, len, sin->sin_addr, port);
			freeaddrinfo(res);
		}
	}

	for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
		struct device *dev = &d->devices[i];
		if (!dev->used || dev->pair_state != PAIR_PAIRED || dev->conn || !dev->host[0])
			continue;
		struct in_addr addr;
		if (inet_pton(AF_INET, dev->host, &addr) == 1)
			send_udp_to(d, pkt, len, addr, dev->port > 0 ? dev->port : d->base_port);
	}

	free(pkt);
	d->last_discovery_ms = now_mono_ms();
}

/* ---- IPC command handling ------------------------------------------------- */

static void handle_ipc_cmd(struct daemon *d, struct ipc_client *cl, const char *line)
{
	json_error_t jerr;
	json_t *obj = json_loads(line, 0, &jerr);
	if (!obj || !json_is_object(obj)) {
		if (obj) json_decref(obj);
		return;
	}
	const char *cmd = json_string_value(json_object_get(obj, "cmd"));
	const char *did = json_string_value(json_object_get(obj, "device_id"));
	if (!cmd) {
		json_decref(obj);
		return;
	}

	if (!strcmp(cmd, "get_state")) {
		broadcast_state(d, cl);
	} else if (!strcmp(cmd, "refresh")) {
		send_discovery(d);
		for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
			struct device *dev = &d->devices[i];
			if (dev->used && dev->pair_state == PAIR_PAIRED && dev->conn && dev->conn->state == CONN_ACTIVE)
				on_device_paired_connected(d, dev);
		}
		broadcast_state(d, NULL);
	} else if (!strcmp(cmd, "pair")) {
		struct device *dev = find_device(d, did);
		if (dev && dev->conn && dev->conn->state == CONN_ACTIVE && dev->pair_state == PAIR_NONE) {
			dev->pair_state = PAIR_REQUESTED;
			dev->pair_timestamp = (int64_t)time(NULL);
			dev->pair_deadline_ms = now_mono_ms() + 30000;
			ztc_verification_key(d->tls.local_cert, dev->peer_cert, dev->pair_timestamp, dev->verification_key);
			json_t *body = json_object();
			json_object_set_new(body, "pair", json_boolean(true));
			json_object_set_new(body, "timestamp", json_integer((json_int_t)dev->pair_timestamp));
			send_packet_device(dev, "kdeconnect.pair", body, -1, 0);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "accept_pair")) {
		struct device *dev = find_device(d, did);
		if (dev && dev->pair_state == PAIR_REQUESTED_BY_PEER && dev->conn && dev->conn->state == CONN_ACTIVE) {
			json_t *body = json_object();
			json_object_set_new(body, "pair", json_boolean(true));
			if (send_packet_device(dev, "kdeconnect.pair", body, -1, 0)) {
				dev->pair_state = PAIR_PAIRED;
				dev->pair_deadline_ms = 0;
				dev->verification_key[0] = 0;
				if (dev->peer_cert)
					ztc_tls_save_trusted_cert(&d->tls, dev->id, dev->peer_cert);
				save_paired_devices(d);
				on_device_paired_connected(d, dev);
				d->state_dirty = true;
			}
		}
	} else if (!strcmp(cmd, "reject_pair") || !strcmp(cmd, "cancel_pair")) {
		struct device *dev = find_device(d, did);
		if (dev && (dev->pair_state == PAIR_REQUESTED || dev->pair_state == PAIR_REQUESTED_BY_PEER)) {
			dev->pair_state = PAIR_NONE;
			dev->pair_deadline_ms = 0;
			dev->verification_key[0] = 0;
			json_t *body = json_object();
			json_object_set_new(body, "pair", json_boolean(false));
			send_packet_device(dev, "kdeconnect.pair", body, -1, 0);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "unpair")) {
		struct device *dev = find_device(d, did);
		if (dev) {
			json_t *body = json_object();
			json_object_set_new(body, "pair", json_boolean(false));
			send_packet_device(dev, "kdeconnect.pair", body, -1, 0);
			dev->pair_state = PAIR_NONE;
			dev->pair_deadline_ms = 0;
			dev->verification_key[0] = 0;
			ztc_tls_remove_trusted_cert(&d->tls, dev->id);
			save_paired_devices(d);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "ping")) {
		struct device *dev = find_device(d, did);
		if (dev && dev->pair_state == PAIR_PAIRED) {
			const char *msg = json_string_value(json_object_get(obj, "message"));
			json_t *body = json_object();
			if (msg && msg[0])
				json_object_set_new(body, "message", json_string(msg));
			send_packet_device(dev, "kdeconnect.ping", body, -1, 0);
		}
	} else if (!strcmp(cmd, "ring")) {
		struct device *dev = find_device(d, did);
		if (dev && dev->pair_state == PAIR_PAIRED)
			send_packet_device(dev, "kdeconnect.findmyphone.request", json_object(), -1, 0);
	} else if (!strcmp(cmd, "share_file")) {
		struct device *dev = find_device(d, did);
		const char *path = json_string_value(json_object_get(obj, "path"));
		if (dev && path && path[0]) {
			char err[128] = "";
			if (!start_file_upload(d, dev, path, err, sizeof(err)))
				broadcast_toast(d, "Share failed", err);
		}
	} else if (!strcmp(cmd, "share_url")) {
		struct device *dev = find_device(d, did);
		const char *url = json_string_value(json_object_get(obj, "url"));
		if (dev && dev->pair_state == PAIR_PAIRED && url && url[0]) {
			json_t *body = json_object();
			json_object_set_new(body, "url", json_string(url));
			send_packet_device(dev, "kdeconnect.share.request", body, -1, 0);
		}
	} else if (!strcmp(cmd, "mpris_refresh")) {
		struct device *dev = find_device(d, did);
		if (dev && dev->pair_state == PAIR_PAIRED) {
			json_t *body = json_object();
			json_object_set_new(body, "requestPlayerList", json_boolean(true));
			send_packet_device(dev, "kdeconnect.mpris.request", body, -1, 0);
		}
	} else if (!strcmp(cmd, "mpris_select_player")) {
		struct device *dev = find_device(d, did);
		const char *pl = json_string_value(json_object_get(obj, "player"));
		if (dev && dev->pair_state == PAIR_PAIRED && pl && pl[0]) {
			ztc_strlcpy(dev->active_player, pl, sizeof(dev->active_player));
			json_t *body = json_object();
			json_object_set_new(body, "player", json_string(pl));
			json_object_set_new(body, "requestNowPlaying", json_boolean(true));
			json_object_set_new(body, "requestVolume", json_boolean(true));
			send_packet_device(dev, "kdeconnect.mpris.request", body, -1, 0);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "mpris_cmd")) {
		struct device *dev = find_device(d, did);
		const char *pl = json_string_value(json_object_get(obj, "player"));
		const char *act = json_string_value(json_object_get(obj, "action"));
		if (dev && dev->pair_state == PAIR_PAIRED && act && act[0]) {
			const char *target_pl = (pl && pl[0]) ? pl : dev->active_player;
			if (target_pl[0]) {
				json_t *body = json_object();
				json_object_set_new(body, "player", json_string(target_pl));
				if (!strcmp(act, "setVolume")) {
					int vol = (int)json_integer_value(json_object_get(obj, "volume"));
					if (vol < 0) vol = 0;
					if (vol > 100) vol = 100;
					json_object_set_new(body, "setVolume", json_integer(vol));
					dev->mpris.volume = vol;
				} else if (!strcmp(act, "Seek")) {
					int64_t off = (int64_t)json_integer_value(json_object_get(obj, "offset"));
					json_object_set_new(body, "Seek", json_integer((json_int_t)off));
				} else {
					json_object_set_new(body, "action", json_string(act));
				}
				send_packet_device(dev, "kdeconnect.mpris.request", body, -1, 0);
				d->state_dirty = true;
			}
		}
	} else if (!strcmp(cmd, "set_notify_forward")) {
		d->tls.notify_forward = json_boolean_value(json_object_get(obj, "enabled"));
		ztc_tls_save_config(&d->tls);
		ztc_notify_apps_save(d->tls.notify_apps_path, d->notify_apps, d->n_notify_apps, d->tls.notify_forward);
		d->state_dirty = true;
	} else if (!strcmp(cmd, "set_notify_app")) {
		const char *app = json_string_value(json_object_get(obj, "app"));
		bool en = json_boolean_value(json_object_get(obj, "enabled"));
		if (app && app[0]) {
			bool found = false;
			for (int i = 0; i < d->n_notify_apps; i++) {
				if (!strcmp(d->notify_apps[i].key, app)) {
					d->notify_apps[i].enabled = en;
					found = true;
					break;
				}
			}
			if (!found && d->n_notify_apps < ZTC_MAX_NOTIFY_APPS) {
				struct ztc_notify_app *na = &d->notify_apps[d->n_notify_apps++];
				ztc_strlcpy(na->key, app, sizeof(na->key));
				ztc_strlcpy(na->name, app, sizeof(na->name));
				na->enabled = en;
			}
			ztc_notify_apps_save(d->tls.notify_apps_path, d->notify_apps, d->n_notify_apps, d->tls.notify_forward);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "add_host")) {
		const char *host = json_string_value(json_object_get(obj, "host"));
		if (ztc_tls_add_host(&d->tls, host)) {
			send_discovery(d);
			d->state_dirty = true;
		}
	} else if (!strcmp(cmd, "remove_host")) {
		const char *host = json_string_value(json_object_get(obj, "host"));
		if (ztc_tls_remove_host(&d->tls, host))
			d->state_dirty = true;
	}

	json_decref(obj);
}

/* ---- Startup & main event loop -------------------------------------------- */

static bool init_sockets(struct daemon *d)
{
	d->udp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (d->udp_fd < 0)
		return false;
	int yes = 1;
	setsockopt(d->udp_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	setsockopt(d->udp_fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
	struct sockaddr_in usa;
	memset(&usa, 0, sizeof(usa));
	usa.sin_family = AF_INET;
	usa.sin_addr.s_addr = htonl(INADDR_ANY);
	usa.sin_port = htons((uint16_t)d->base_port);
	if (bind(d->udp_fd, (struct sockaddr *)&usa, sizeof(usa)) < 0) {
		fprintf(stderr, "ztconnectd: UDP bind %d failed: %s\n", d->base_port, strerror(errno));
		return false;
	}

	int max_p = d->base_port > ZTC_PORT_MAX ? d->base_port : ZTC_PORT_MAX;
	for (int p = d->base_port; p <= max_p; p++) {
		int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		struct sockaddr_in tsa;
		memset(&tsa, 0, sizeof(tsa));
		tsa.sin_family = AF_INET;
		tsa.sin_addr.s_addr = htonl(INADDR_ANY);
		tsa.sin_port = htons((uint16_t)p);
		if (bind(fd, (struct sockaddr *)&tsa, sizeof(tsa)) == 0 && listen(fd, 16) == 0) {
			d->tcp_fd = fd;
			d->tcp_port = p;
			break;
		}
		close(fd);
	}
	if (d->tcp_fd < 0) {
		fprintf(stderr, "ztconnectd: TCP bind failed in range %d..%d\n", d->base_port, max_p);
		return false;
	}

	unlink(d->socket_path);
	d->ipc_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (d->ipc_fd < 0)
		return false;
	struct sockaddr_un un;
	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	if (strlen(d->socket_path) >= sizeof(un.sun_path))
		return false;
	snprintf(un.sun_path, sizeof(un.sun_path), "%s", d->socket_path);
	if (bind(d->ipc_fd, (struct sockaddr *)&un, sizeof(un)) < 0 || listen(d->ipc_fd, 8) < 0) {
		fprintf(stderr, "ztconnectd: IPC bind %s failed: %s\n", d->socket_path, strerror(errno));
		return false;
	}
	chmod(d->socket_path, 0600);
	return true;
}

static void check_completed_transfers(struct daemon *d)
{
	pthread_mutex_lock(&d->transfers_mu);
	for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
		struct transfer *t = &d->transfers[i];
		if (!t->used || !t->done || t->notified)
			continue;
		t->notified = true;
		if (!t->upload && t->ok) {
			char msg[320];
			snprintf(msg, sizeof(msg), "Saved %s", t->filename);
			post_local_notify(d, "File received", msg);
			broadcast_toast(d, "File received", msg);
		} else if (!t->ok) {
			char msg[320];
			snprintf(msg, sizeof(msg), "%s: %s", t->filename, t->error);
			broadcast_toast(d, t->upload ? "Send failed" : "Receive failed", msg);
		}
	}
	pthread_mutex_unlock(&d->transfers_mu);
}

int main(int argc, char **argv)
{
	struct daemon d;
	memset(&d, 0, sizeof(d));
	d.udp_fd = -1;
	d.tcp_fd = -1;
	d.ipc_fd = -1;
	d.wake_pipe[0] = d.wake_pipe[1] = -1;
	d.base_port = ZTC_PORT_DEFAULT;
	d.running = 1;
	pthread_mutex_init(&d.transfers_mu, NULL);
	for (int i = 0; i < MAX_CONNS; i++)
		d.conns[i].fd = -1;
	for (int i = 0; i < MAX_IPC_CLIENTS; i++)
		d.ipc_clients[i].fd = -1;

	ztc_default_socket_path(d.socket_path, sizeof(d.socket_path));
	const char *home = getenv("HOME");
	snprintf(d.download_dir, sizeof(d.download_dir), "%s/Downloads", home ? home : "/tmp");

	char config_dir[512] = "";
	char override_name[64] = "";

	static const struct option long_opts[] = {
		{ "config-dir", required_argument, NULL, 'c' },
		{ "download-dir", required_argument, NULL, 'd' },
		{ "socket", required_argument, NULL, 's' },
		{ "port", required_argument, NULL, 'p' },
		{ "no-dbus", no_argument, NULL, 'n' },
		{ "name", required_argument, NULL, 'N' },
		{ NULL, 0, NULL, 0 }
	};
	int opt;
	while ((opt = getopt_long(argc, argv, "c:d:s:p:nN:", long_opts, NULL)) != -1) {
		switch (opt) {
		case 'c': ztc_strlcpy(config_dir, optarg, sizeof(config_dir)); break;
		case 'd': ztc_strlcpy(d.download_dir, optarg, sizeof(d.download_dir)); break;
		case 's': ztc_strlcpy(d.socket_path, optarg, sizeof(d.socket_path)); break;
		case 'p': d.base_port = atoi(optarg); break;
		case 'n': d.no_dbus = true; break;
		case 'N': ztc_strlcpy(override_name, optarg, sizeof(override_name)); break;
		default: return 1;
		}
	}
	if (d.base_port <= 0 || d.base_port > 65535)
		d.base_port = ZTC_PORT_DEFAULT;

	setvbuf(stderr, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);
	g_daemon = &d;
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	if (pipe2(d.wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0)
		return 1;
	if (!ztc_tls_init(&d.tls, config_dir, override_name)) {
		fprintf(stderr, "ztconnectd: TLS initialization failed\n");
		return 1;
	}
	ztc_notify_apps_load(d.tls.notify_apps_path, d.notify_apps, &d.n_notify_apps,
			     ZTC_MAX_NOTIFY_APPS, &d.tls.notify_forward);
	load_paired_devices(&d);

	if (!init_sockets(&d))
		return 1;

	d.dbus = ztc_dbus_open(!d.no_dbus, on_dbus_notif_posted, on_dbus_notif_dismissed,
			       on_dbus_mpris_changed, &d);

	d.last_boot_mono_delta_ms = now_boot_ms() - now_mono_ms();
	send_discovery(&d);
	broadcast_battery(&d, true);
	fprintf(stderr, "ztconnectd: listening udp:%d tcp:%d id=%s name=%s\n",
		d.base_port, d.tcp_port, d.tls.device_id, d.tls.device_name);

	while (d.running) {
		int64_t now = now_mono_ms();
		int64_t bm_delta = now_boot_ms() - now;
		if (llabs(bm_delta - d.last_boot_mono_delta_ms) > 5000) {
			/* Woke from s2idle: re-announce immediately */
			d.last_boot_mono_delta_ms = bm_delta;
			send_discovery(&d);
			broadcast_battery(&d, true);
		}
		if (now - d.last_discovery_ms >= 30000)
			send_discovery(&d);
		if (now - d.last_battery_ms >= 30000) {
			d.last_battery_ms = now;
			broadcast_battery(&d, false);
		}

		/* Check pairing and handshake timeouts */
		for (int i = 0; i < ZTC_MAX_DEVICES; i++) {
			struct device *dev = &d.devices[i];
			if (!dev->used)
				continue;
			if ((dev->pair_state == PAIR_REQUESTED || dev->pair_state == PAIR_REQUESTED_BY_PEER) &&
			    dev->pair_deadline_ms > 0 && now >= dev->pair_deadline_ms) {
				dev->pair_state = PAIR_NONE;
				dev->pair_deadline_ms = 0;
				dev->verification_key[0] = 0;
				d.state_dirty = true;
			}
		}
		for (int i = 0; i < MAX_CONNS; i++) {
			struct conn *c = &d.conns[i];
			if (c->state != CONN_UNUSED && c->state != CONN_ACTIVE &&
			    c->deadline_ms > 0 && now >= c->deadline_ms) {
				conn_close(&d, c);
			}
		}

		/* Throttled IPC broadcast on transfer progress, immediate on state changes */
		bool xfer_dirty = false;
		bool xfer_active = false;
		pthread_mutex_lock(&d.transfers_mu);
		xfer_dirty = d.transfer_dirty;
		for (int i = 0; i < ZTC_MAX_TRANSFERS; i++) {
			if (d.transfers[i].used && !d.transfers[i].done)
				xfer_active = true;
		}
		if (xfer_dirty && (!xfer_active || now - d.last_transfer_broadcast_ms >= 200)) {
			d.transfer_dirty = false;
			d.last_transfer_broadcast_ms = now;
			d.state_dirty = true;
		}
		pthread_mutex_unlock(&d.transfers_mu);

		check_completed_transfers(&d);
		ztc_dbus_process(d.dbus);
		if (d.state_dirty)
			broadcast_state(&d, NULL);

		/* Build pollfd array */
		struct pollfd pfds[4 + 1 + MAX_CONNS + MAX_IPC_CLIENTS];
		int nfds = 0;

		int idx_udp = nfds; pfds[nfds++] = (struct pollfd){ .fd = d.udp_fd, .events = POLLIN };
		int idx_tcp = nfds; pfds[nfds++] = (struct pollfd){ .fd = d.tcp_fd, .events = POLLIN };
		int idx_ipc = nfds; pfds[nfds++] = (struct pollfd){ .fd = d.ipc_fd, .events = POLLIN };
		int idx_wake = nfds; pfds[nfds++] = (struct pollfd){ .fd = d.wake_pipe[0], .events = POLLIN };

		int idx_dbus = -1;
		int dbus_fd = ztc_dbus_get_fd(d.dbus);
		if (dbus_fd >= 0) {
			idx_dbus = nfds;
			pfds[nfds++] = (struct pollfd){ .fd = dbus_fd, .events = (short)ztc_dbus_get_events(d.dbus) };
		}

		int conn_map[MAX_CONNS];
		for (int i = 0; i < MAX_CONNS; i++) {
			conn_map[i] = -1;
			struct conn *c = &d.conns[i];
			if (c->state == CONN_UNUSED || c->fd < 0)
				continue;
			short ev = 0;
			if (c->state == CONN_OUT_CONNECTING || c->state == CONN_OUT_PRETLS_FLUSH)
				ev = POLLOUT;
			else {
				ev = POLLIN;
				if (c->want_write || c->out_len > 0)
					ev |= POLLOUT;
			}
			conn_map[i] = nfds;
			pfds[nfds++] = (struct pollfd){ .fd = c->fd, .events = ev };
		}

		int ipc_map[MAX_IPC_CLIENTS];
		for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
			ipc_map[i] = -1;
			if (d.ipc_clients[i].fd < 0)
				continue;
			short ev = POLLIN;
			if (d.ipc_clients[i].out_len > 0)
				ev |= POLLOUT;
			ipc_map[i] = nfds;
			pfds[nfds++] = (struct pollfd){ .fd = d.ipc_clients[i].fd, .events = ev };
		}

		int timeout_ms = 1000;
		int db_to = ztc_dbus_get_timeout_ms(d.dbus);
		if (db_to >= 0 && db_to < timeout_ms)
			timeout_ms = db_to;

		int pr = poll(pfds, (nfds_t)nfds, timeout_ms);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		if (pfds[idx_wake].revents & POLLIN) {
			char sink[64];
			while (read(d.wake_pipe[0], sink, sizeof(sink)) > 0) {
			}
		}
		if (pfds[idx_udp].revents & POLLIN)
			handle_udp_readable(&d);
		if (pfds[idx_tcp].revents & POLLIN)
			handle_tcp_accept(&d);
		if (pfds[idx_ipc].revents & POLLIN) {
			int cfd = accept4(d.ipc_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
			if (cfd >= 0) {
				int slot = -1;
				for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
					if (d.ipc_clients[i].fd < 0) {
						slot = i;
						break;
					}
				}
				if (slot >= 0) {
					d.ipc_clients[slot].fd = cfd;
					d.ipc_clients[slot].in_len = 0;
					d.ipc_clients[slot].out_len = 0;
					broadcast_state(&d, &d.ipc_clients[slot]);
				} else {
					close(cfd);
				}
			}
		}
		if (idx_dbus >= 0 && (pfds[idx_dbus].revents != 0 || db_to == 0))
			ztc_dbus_process(d.dbus);

		for (int i = 0; i < MAX_CONNS; i++) {
			if (conn_map[i] < 0)
				continue;
			short rev = pfds[conn_map[i]].revents;
			struct conn *c = &d.conns[i];
			if (c->state == CONN_UNUSED)
				continue;
			if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
				if (c->state != CONN_OUT_CONNECTING) {
					conn_close(&d, c);
					continue;
				}
			}
			switch (c->state) {
			case CONN_OUT_CONNECTING:
				if (rev & (POLLOUT | POLLERR | POLLHUP)) {
					int soerr = 0;
					socklen_t sl = sizeof(soerr);
					if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) < 0 || soerr != 0) {
						conn_close(&d, c);
						break;
					}
					c->state = CONN_OUT_PRETLS_FLUSH;
				}
				/* fallthrough */
			case CONN_OUT_PRETLS_FLUSH:
				if (c->out_len > 0) {
					ssize_t nw = write(c->fd, c->out_buf, c->out_len);
					if (nw > 0) {
						memmove(c->out_buf, c->out_buf + nw, c->out_len - (size_t)nw);
						c->out_len -= (size_t)nw;
					} else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
						conn_close(&d, c);
						break;
					}
				}
				if (c->out_len == 0) {
					/* Outgoing TCP client acts as TLS server in KDE Connect */
					start_tls_handshake(&d, c, true);
					if (c->state == CONN_TLS_HANDSHAKE)
						drive_tls_handshake(&d, c);
				}
				break;
			case CONN_IN_PRETLS:
				if (rev & POLLIN)
					handle_in_pretls(&d, c);
				break;
			case CONN_TLS_HANDSHAKE:
				if (rev & (POLLIN | POLLOUT))
					drive_tls_handshake(&d, c);
				break;
			case CONN_ENC_IDENTITY:
			case CONN_ACTIVE:
				process_ssl_io(&d, c, (rev & POLLIN) != 0, (rev & POLLOUT) != 0);
				break;
			default:
				break;
			}
		}

		for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
			if (ipc_map[i] < 0)
				continue;
			struct ipc_client *cl = &d.ipc_clients[i];
			short rev = pfds[ipc_map[i]].revents;
			if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
				close(cl->fd);
				cl->fd = -1;
				free(cl->out_buf);
				cl->out_buf = NULL;
				cl->out_len = cl->out_cap = 0;
				continue;
			}
			if (rev & POLLIN) {
				ssize_t nr = read(cl->fd, cl->in_buf + cl->in_len,
						  sizeof(cl->in_buf) - 1 - cl->in_len);
				if (nr <= 0) {
					if (nr == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
						close(cl->fd);
						cl->fd = -1;
						free(cl->out_buf);
						cl->out_buf = NULL;
						cl->out_len = cl->out_cap = 0;
						continue;
					}
				} else {
					cl->in_len += (size_t)nr;
					cl->in_buf[cl->in_len] = 0;
					char *nl;
					while ((nl = memchr(cl->in_buf, '\n', cl->in_len)) != NULL) {
						*nl = 0;
						handle_ipc_cmd(&d, cl, cl->in_buf);
						size_t rem = cl->in_len - (size_t)(nl - cl->in_buf + 1);
						if (rem > 0)
							memmove(cl->in_buf, nl + 1, rem);
						cl->in_len = rem;
					}
					if (cl->in_len >= sizeof(cl->in_buf) - 1)
						cl->in_len = 0;
				}
			}
			if ((rev & POLLOUT) && cl->fd >= 0 && cl->out_len > 0) {
				ssize_t nw = write(cl->fd, cl->out_buf, cl->out_len);
				if (nw > 0) {
					memmove(cl->out_buf, cl->out_buf + nw, cl->out_len - (size_t)nw);
					cl->out_len -= (size_t)nw;
				} else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					close(cl->fd);
					cl->fd = -1;
					free(cl->out_buf);
					cl->out_buf = NULL;
					cl->out_len = cl->out_cap = 0;
				}
			}
		}
	}

	for (int i = 0; i < MAX_CONNS; i++)
		conn_close(&d, &d.conns[i]);
	for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
		if (d.ipc_clients[i].fd >= 0)
			close(d.ipc_clients[i].fd);
		free(d.ipc_clients[i].out_buf);
	}
	if (d.udp_fd >= 0) close(d.udp_fd);
	if (d.tcp_fd >= 0) close(d.tcp_fd);
	if (d.ipc_fd >= 0) {
		close(d.ipc_fd);
		unlink(d.socket_path);
	}
	if (d.wake_pipe[0] >= 0) close(d.wake_pipe[0]);
	if (d.wake_pipe[1] >= 0) close(d.wake_pipe[1]);
	ztc_dbus_close(d.dbus);
	ztc_tls_cleanup(&d.tls);
	pthread_mutex_destroy(&d.transfers_mu);
	return 0;
}
