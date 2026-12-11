// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTCONNECT_DAEMON_DBUS_H
#define ZTCONNECT_DAEMON_DBUS_H

#include <stdbool.h>
#include <stdint.h>

#include "ipc.h"

struct ztc_mpris_info {
	char bus_name[192];
	char player_name[64];
	char title[256];
	char artist[256];
	char album[256];
	bool is_playing;
	int volume;		/* 0..100, -1 if unavailable */
	int64_t pos_ms;
	int64_t length_ms;
	bool can_play;
	bool can_pause;
	bool can_go_next;
	bool can_go_previous;
	bool can_seek;
};

typedef void (*ztc_notify_posted_cb)(void *userdata, uint32_t id, const char *who,
				     const char *app_name, const char *summary,
				     const char *body, bool quiet);
typedef void (*ztc_notify_dismissed_cb)(void *userdata, uint32_t id);
typedef void (*ztc_mpris_changed_cb)(void *userdata);

struct ztc_dbus;

struct ztc_dbus *ztc_dbus_open(bool enable,
			       ztc_notify_posted_cb posted_cb,
			       ztc_notify_dismissed_cb dismissed_cb,
			       ztc_mpris_changed_cb mpris_cb,
			       void *userdata);
void ztc_dbus_close(struct ztc_dbus *d);

int ztc_dbus_get_fd(struct ztc_dbus *d);
int ztc_dbus_get_events(struct ztc_dbus *d);
int ztc_dbus_get_timeout_ms(struct ztc_dbus *d);
void ztc_dbus_process(struct ztc_dbus *d);

bool ztc_dbus_notify(struct ztc_dbus *d, const char *app_name, const char *desktop_entry,
		     const char *summary, const char *body, uint32_t *out_id);
bool ztc_dbus_close_notification(struct ztc_dbus *d, uint32_t id);

/* Local MPRIS players (for laptop controlling phone media). */
int ztc_dbus_mpris_list(struct ztc_dbus *d, struct ztc_mpris_info *out, int max_players);
bool ztc_dbus_mpris_action(struct ztc_dbus *d, const char *player_name, const char *action,
			   int volume, int64_t seek_us);

#endif
