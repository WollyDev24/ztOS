// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTCONNECT_DAEMON_PROTO_H
#define ZTCONNECT_DAEMON_PROTO_H

#include <jansson.h>
#include <stdbool.h>
#include <stdint.h>

#include "daemon_tls.h"
#include "ipc.h"

struct ztc_notify_app {
	char key[128];
	char name[128];
	bool enabled;
};

/* Validate KDE Connect device ID (^[a-zA-Z0-9_-]{32,38}$). */
bool ztc_valid_device_id(const char *id);

/* Serialize a KDE Connect NetworkPacket (returns malloc'd string ending in '\n'). */
char *ztc_packet_serialize(const char *type, json_t *body_take_ref, int64_t payload_size, int payload_port);

/* Packet constructors for identity packets. */
char *ztc_build_udp_identity(const struct ztc_tls *tls, int tcp_port);
char *ztc_build_conn_identity(const struct ztc_tls *tls, const char *target_id, int target_proto);
char *ztc_build_full_identity(const struct ztc_tls *tls);

/* Read phone battery from /sys/class/power_supply. Returns false if no battery found. */
bool ztc_read_local_battery(int *out_charge, bool *out_charging);

/* Sanitize incoming filename and deduplicate inside download_dir. */
bool ztc_safe_download_path(const char *download_dir, const char *raw_name, char *out_path, size_t size);

/* Scan .desktop files for notification-selectable apps, merging with saved notify_apps.json. */
void ztc_notify_apps_load(const char *json_path, struct ztc_notify_app *apps, int *n_apps,
			  int max_apps, bool *master_enabled);
bool ztc_notify_apps_save(const char *json_path, const struct ztc_notify_app *apps, int n_apps,
			  bool master_enabled);

/* Normalize app key from desktop-entry/who and app_name. */
void ztc_normalize_app_key(const char *who, const char *app_name, char *out, size_t size);

#endif
