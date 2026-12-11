// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTCONNECT_IPC_H
#define ZTCONNECT_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* KDE Connect LAN protocol constants (protocol v8) */
#define ZTC_PORT_DEFAULT	1716
#define ZTC_PORT_MIN		1716
#define ZTC_PORT_MAX		1764
#define ZTC_PAYLOAD_PORT_MIN	1739
#define ZTC_PAYLOAD_PORT_MAX	1764
#define ZTC_PROTO_VERSION	8

#define ZTC_MAX_DEVICES		32
#define ZTC_MAX_HOSTS		16
#define ZTC_MAX_PLAYERS		16
#define ZTC_MAX_TRANSFERS	32
#define ZTC_MAX_NOTIFY_APPS	2048

/*
 * IPC Protocol between ztconnectd and ztconnect (Unix stream socket, newline-delimited JSON).
 *
 * Commands (client -> daemon):
 *   {"cmd":"get_state"}
 *   {"cmd":"refresh"}
 *   {"cmd":"pair","device_id":"..."}
 *   {"cmd":"accept_pair","device_id":"..."}
 *   {"cmd":"reject_pair","device_id":"..."}
 *   {"cmd":"cancel_pair","device_id":"..."}
 *   {"cmd":"unpair","device_id":"..."}
 *   {"cmd":"ping","device_id":"...","message":"..."}
 *   {"cmd":"ring","device_id":"..."}
 *   {"cmd":"share_file","device_id":"...","path":"..."}
 *   {"cmd":"share_url","device_id":"...","url":"..."}
 *   {"cmd":"mpris_refresh","device_id":"..."}
 *   {"cmd":"mpris_select_player","device_id":"...","player":"..."}
 *   {"cmd":"mpris_cmd","device_id":"...","player":"...","action":"PlayPause|Play|Pause|Next|Previous|Stop"}
 *   {"cmd":"mpris_cmd","device_id":"...","player":"...","action":"setVolume","volume":0..100}
 *   {"cmd":"mpris_cmd","device_id":"...","player":"...","action":"Seek","offset":us}
 *   {"cmd":"set_notify_forward","enabled":true|false}
 *   {"cmd":"set_notify_app","app":"...","enabled":true|false}
 *   {"cmd":"add_host","host":"172.16.42.2"}
 *   {"cmd":"remove_host","host":"172.16.42.2"}
 *
 * Events (daemon -> client):
 *   {"event":"state","state":{
 *     "device_id":"...",
 *     "device_name":"...",
 *     "port":1716,
 *     "notify_forward":true,
 *     "hosts":["172.16.42.2",...],
 *     "devices":[{
 *       "id":"...","name":"...","type":"laptop","host":"...","port":1716,
 *       "protocol_version":8,"reachable":true,"paired":true,
 *       "pair_state":"none|requested|requested_by_peer|paired",
 *       "verification_key":"ABCDEF12",
 *       "battery_charge":85,"battery_charging":false,
 *       "players":["Spotify",...],"active_player":"Spotify",
 *       "mpris":{"title":"...","artist":"...","album":"...","now_playing":"...",
 *                "is_playing":true,"volume":75,"pos":1234,"length":200000,
 *                "can_play":true,"can_pause":true,"can_go_next":true,"can_go_previous":true}
 *     },...],
 *     "notify_apps":[{"id":"firefox","name":"Firefox","enabled":false},...],
 *     "transfers":[{"id":1,"device_id":"...","filename":"photo.jpg","upload":false,
 *                   "bytes":1024,"total":2048,"done":false,"ok":false,"error":""},...]
 *   }}
 *   {"event":"toast","title":"...","body":"..."}
 */

static inline void ztc_default_socket_path(char *out, size_t size)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt && rt[0])
		snprintf(out, size, "%s/ztconnectd.sock", rt);
	else
		snprintf(out, size, "/tmp/ztconnectd-%lu.sock", (unsigned long)getuid());
}

static inline void ztc_strlcpy(char *dst, const char *src, size_t size)
{
	if (!size)
		return;
	if (!src) {
		dst[0] = 0;
		return;
	}
	size_t n = strlen(src);
	if (n >= size)
		n = size - 1;
	memcpy(dst, src, n);
	dst[n] = 0;
}

/* Upstream KDE Connect DeviceInfo::filterName: strip [\"',;:.!?()[]<>] and cap at 32 chars */
static inline void ztc_sanitize_device_name(const char *in, char *out, size_t size)
{
	size_t o = 0;
	if (!size)
		return;
	for (const char *p = in; p && *p && o + 1 < size && o < 32; p++) {
		unsigned char c = (unsigned char)*p;
		if (c < 0x20 || c == 0x7f)
			continue;
		if (strchr("\"',;:.!?()[]<>", *p))
			continue;
		out[o++] = *p;
	}
	out[o] = 0;
	while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '\t'))
		out[--o] = 0;
	if (!out[0])
		snprintf(out, size, "ztOS");
}

#endif
