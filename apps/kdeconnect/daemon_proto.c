// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "daemon_proto.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *const ZTC_CAPABILITIES[] = {
	"kdeconnect.ping",
	"kdeconnect.battery",
	"kdeconnect.battery.request",
	"kdeconnect.share.request",
	"kdeconnect.mpris",
	"kdeconnect.mpris.request",
	"kdeconnect.notification",
	"kdeconnect.notification.request",
	"kdeconnect.findmyphone.request",
};

static int64_t now_epoch_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

bool ztc_valid_device_id(const char *id)
{
	if (!id)
		return false;
	size_t len = strlen(id);
	if (len < 32 || len > 38)
		return false;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)id[i];
		if (!(isalnum(c) || c == '_' || c == '-'))
			return false;
	}
	return true;
}

char *ztc_packet_serialize(const char *type, json_t *body_take_ref, int64_t payload_size, int payload_port)
{
	json_t *pkt = json_object();
	json_object_set_new(pkt, "id", json_integer((json_int_t)now_epoch_ms()));
	json_object_set_new(pkt, "type", json_string(type));
	json_object_set_new(pkt, "body", body_take_ref ? body_take_ref : json_object());
	if (payload_size >= 0 && payload_port > 0) {
		json_object_set_new(pkt, "payloadSize", json_integer((json_int_t)payload_size));
		json_t *pti = json_object();
		json_object_set_new(pti, "port", json_integer(payload_port));
		json_object_set_new(pkt, "payloadTransferInfo", pti);
	}
	char *raw = json_dumps(pkt, JSON_COMPACT);
	json_decref(pkt);
	if (!raw)
		return NULL;
	size_t len = strlen(raw);
	char *out = realloc(raw, len + 2);
	if (!out) {
		free(raw);
		return NULL;
	}
	out[len] = '\n';
	out[len + 1] = 0;
	return out;
}

char *ztc_build_udp_identity(const struct ztc_tls *tls, int tcp_port)
{
	json_t *body = json_object();
	json_object_set_new(body, "deviceId", json_string(tls->device_id));
	json_object_set_new(body, "deviceName", json_string(tls->device_name));
	json_object_set_new(body, "protocolVersion", json_integer(ZTC_PROTO_VERSION));
	json_object_set_new(body, "tcpPort", json_integer(tcp_port));
	return ztc_packet_serialize("kdeconnect.identity", body, -1, 0);
}

char *ztc_build_conn_identity(const struct ztc_tls *tls, const char *target_id, int target_proto)
{
	json_t *body = json_object();
	json_object_set_new(body, "deviceId", json_string(tls->device_id));
	json_object_set_new(body, "deviceName", json_string(tls->device_name));
	json_object_set_new(body, "protocolVersion", json_integer(ZTC_PROTO_VERSION));
	if (target_id && target_id[0])
		json_object_set_new(body, "targetDeviceId", json_string(target_id));
	if (target_proto > 0)
		json_object_set_new(body, "targetProtocolVersion", json_integer(target_proto));
	return ztc_packet_serialize("kdeconnect.identity", body, -1, 0);
}

char *ztc_build_full_identity(const struct ztc_tls *tls)
{
	json_t *body = json_object();
	json_object_set_new(body, "deviceId", json_string(tls->device_id));
	json_object_set_new(body, "deviceName", json_string(tls->device_name));
	json_object_set_new(body, "deviceType", json_string("phone"));
	json_object_set_new(body, "protocolVersion", json_integer(ZTC_PROTO_VERSION));

	json_t *inc = json_array();
	json_t *out = json_array();
	size_t n = sizeof(ZTC_CAPABILITIES) / sizeof(ZTC_CAPABILITIES[0]);
	for (size_t i = 0; i < n; i++) {
		json_array_append_new(inc, json_string(ZTC_CAPABILITIES[i]));
		json_array_append_new(out, json_string(ZTC_CAPABILITIES[i]));
	}
	json_object_set_new(body, "incomingCapabilities", inc);
	json_object_set_new(body, "outgoingCapabilities", out);
	return ztc_packet_serialize("kdeconnect.identity", body, -1, 0);
}

static bool read_small_file(const char *path, char *out, size_t size)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	if (!fgets(out, (int)size, f)) {
		fclose(f);
		return false;
	}
	fclose(f);
	out[strcspn(out, "\r\n")] = 0;
	return true;
}

bool ztc_read_local_battery(int *out_charge, bool *out_charging)
{
	DIR *dir = opendir("/sys/class/power_supply");
	if (!dir)
		return false;
	struct dirent *ent;
	bool found = false;
	while ((ent = readdir(dir)) != NULL) {
		if (ent->d_name[0] == '.')
			continue;
		char ptype[300], pcap[300], pstat[300];
		char buf[64];
		snprintf(ptype, sizeof(ptype), "/sys/class/power_supply/%s/type", ent->d_name);
		if (!read_small_file(ptype, buf, sizeof(buf)) || strcmp(buf, "Battery") != 0)
			continue;
		snprintf(pcap, sizeof(pcap), "/sys/class/power_supply/%s/capacity", ent->d_name);
		if (!read_small_file(pcap, buf, sizeof(buf)))
			continue;
		int cap = atoi(buf);
		if (cap < 0) cap = 0;
		if (cap > 100) cap = 100;
		bool chg = false;
		snprintf(pstat, sizeof(pstat), "/sys/class/power_supply/%s/status", ent->d_name);
		if (read_small_file(pstat, buf, sizeof(buf)))
			chg = strcasecmp(buf, "Charging") == 0;
		*out_charge = cap;
		*out_charging = chg;
		found = true;
		break;
	}
	closedir(dir);
	return found;
}

bool ztc_safe_download_path(const char *download_dir, const char *raw_name, char *out_path, size_t size)
{
	if (!download_dir || !download_dir[0])
		return false;
	mkdir(download_dir, 0755);

	const char *base = raw_name ? raw_name : "";
	const char *s1 = strrchr(base, '/');
	const char *s2 = strrchr(base, '\\');
	if (s1 && (!s2 || s1 > s2))
		base = s1 + 1;
	else if (s2)
		base = s2 + 1;

	while (*base == '.' || *base == ' ')
		base++;

	char safe[200];
	size_t o = 0;
	for (const char *p = base; *p && o + 1 < sizeof(safe); p++) {
		unsigned char c = (unsigned char)*p;
		if (c < 0x20 || c == 0x7f || c == '/' || c == '\\')
			safe[o++] = '_';
		else
			safe[o++] = (char)c;
	}
	safe[o] = 0;
	if (!safe[0] || !strcmp(safe, ".") || !strcmp(safe, ".."))
		snprintf(safe, sizeof(safe), "received_file");

	/* Split stem and extension for collision deduplication */
	char stem[200], ext[64] = "";
	ztc_strlcpy(stem, safe, sizeof(stem));
	char *dot = strrchr(stem, '.');
	if (dot && dot != stem && strlen(dot) < sizeof(ext)) {
		ztc_strlcpy(ext, dot, sizeof(ext));
		*dot = 0;
	}

	for (int n = 0; n < 1000; n++) {
		char candidate[600], part[610];
		if (n == 0)
			snprintf(candidate, sizeof(candidate), "%s/%s", download_dir, safe);
		else
			snprintf(candidate, sizeof(candidate), "%s/%s (%d)%s", download_dir, stem, n, ext);
		snprintf(part, sizeof(part), "%s.part", candidate);
		if (access(candidate, F_OK) != 0 && access(part, F_OK) != 0) {
			if (strlen(candidate) >= size)
				return false;
			snprintf(out_path, size, "%s", candidate);
			return true;
		}
	}
	return false;
}

void ztc_normalize_app_key(const char *who, const char *app_name, char *out, size_t size)
{
	const char *src = (who && who[0]) ? who : (app_name ? app_name : "unknown");
	size_t o = 0;
	for (const char *p = src; *p && o + 1 < size; p++) {
		unsigned char c = (unsigned char)*p;
		if (isalnum(c) || c == '.' || c == '_' || c == '-')
			out[o++] = (char)tolower(c);
		else if (isspace(c))
			out[o++] = '-';
	}
	out[o] = 0;
	if (!out[0])
		snprintf(out, size, "unknown");
}

static void add_or_update_app(struct ztc_notify_app *apps, int *n_apps, int max_apps,
			      const char *key, const char *name, bool set_enabled, bool enabled)
{
	if (!key || !key[0])
		return;
	for (int i = 0; i < *n_apps; i++) {
		if (!strcmp(apps[i].key, key)) {
			if (name && name[0])
				ztc_strlcpy(apps[i].name, name, sizeof(apps[i].name));
			if (set_enabled)
				apps[i].enabled = enabled;
			return;
		}
	}
	if (*n_apps >= max_apps)
		return;
	struct ztc_notify_app *a = &apps[(*n_apps)++];
	memset(a, 0, sizeof(*a));
	ztc_strlcpy(a->key, key, sizeof(a->key));
	ztc_strlcpy(a->name, (name && name[0]) ? name : key, sizeof(a->name));
	a->enabled = set_enabled ? enabled : false;
}

static void scan_desktop_dir(const char *dir_path, struct ztc_notify_app *apps, int *n_apps, int max_apps)
{
	DIR *dir = opendir(dir_path);
	if (!dir)
		return;
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL) {
		size_t dlen = strlen(ent->d_name);
		if (dlen <= 8 || strcmp(ent->d_name + dlen - 8, ".desktop") != 0)
			continue;
		char key[128];
		size_t klen = dlen - 8;
		if (klen >= sizeof(key))
			klen = sizeof(key) - 1;
		memcpy(key, ent->d_name, klen);
		key[klen] = 0;
		for (size_t i = 0; i < klen; i++)
			key[i] = (char)tolower((unsigned char)key[i]);
		if (!strcmp(key, "ztconnect"))
			continue;

		char path[600];
		snprintf(path, sizeof(path), "%s/%s", dir_path, ent->d_name);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;

		bool in_entry = false, nodisplay = false, hidden = false, is_app = false;
		char name[128] = "";
		char line[512];
		while (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\r\n")] = 0;
			if (line[0] == '[') {
				in_entry = !strcmp(line, "[Desktop Entry]");
				continue;
			}
			if (!in_entry)
				continue;
			if (!strncmp(line, "Name=", 5) && !name[0])
				ztc_strlcpy(name, line + 5, sizeof(name));
			else if (!strcmp(line, "NoDisplay=true"))
				nodisplay = true;
			else if (!strcmp(line, "Hidden=true"))
				hidden = true;
			else if (!strcmp(line, "Type=Application"))
				is_app = true;
		}
		fclose(f);
		if (is_app && !nodisplay && !hidden && name[0])
			add_or_update_app(apps, n_apps, max_apps, key, name, false, false);
	}
	closedir(dir);
}

static int app_cmp(const void *a, const void *b)
{
	const struct ztc_notify_app *x = a, *y = b;
	return strcasecmp(x->name, y->name);
}

void ztc_notify_apps_load(const char *json_path, struct ztc_notify_app *apps, int *n_apps,
			  int max_apps, bool *master_enabled)
{
	*n_apps = 0;
	*master_enabled = true;

	const char *home = getenv("HOME");
	char user_apps[512] = "";
	if (home && home[0])
		snprintf(user_apps, sizeof(user_apps), "%s/.local/share/applications", home);

	scan_desktop_dir("/usr/share/applications", apps, n_apps, max_apps);
	scan_desktop_dir("/usr/local/share/applications", apps, n_apps, max_apps);
	if (user_apps[0])
		scan_desktop_dir(user_apps, apps, n_apps, max_apps);

	json_error_t err;
	json_t *root = json_load_file(json_path, 0, &err);
	if (root && json_is_object(root)) {
		json_t *en = json_object_get(root, "enabled");
		if (json_is_boolean(en))
			*master_enabled = json_boolean_value(en);
		json_t *map = json_object_get(root, "apps");
		if (json_is_object(map)) {
			const char *k;
			json_t *v;
			json_object_foreach(map, k, v) {
				if (!json_is_object(v))
					continue;
				const char *nm = json_string_value(json_object_get(v, "name"));
				bool on = json_boolean_value(json_object_get(v, "enabled"));
				add_or_update_app(apps, n_apps, max_apps, k, nm, true, on);
			}
		}
	}
	if (root)
		json_decref(root);

	qsort(apps, (size_t)*n_apps, sizeof(apps[0]), app_cmp);
}

bool ztc_notify_apps_save(const char *json_path, const struct ztc_notify_app *apps, int n_apps,
			  bool master_enabled)
{
	json_t *root = json_object();
	json_object_set_new(root, "enabled", json_boolean(master_enabled));
	json_t *map = json_object();
	for (int i = 0; i < n_apps; i++) {
		json_t *item = json_object();
		json_object_set_new(item, "name", json_string(apps[i].name));
		json_object_set_new(item, "enabled", json_boolean(apps[i].enabled));
		json_object_set_new(map, apps[i].key, item);
	}
	json_object_set_new(root, "apps", map);

	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", json_path);
	if (json_dump_file(root, tmp, JSON_INDENT(2)) != 0) {
		json_decref(root);
		return false;
	}
	json_decref(root);
	if (rename(tmp, json_path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}
