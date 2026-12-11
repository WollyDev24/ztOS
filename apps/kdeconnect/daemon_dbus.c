// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "daemon_dbus.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

struct ztc_dbus {
	sd_bus *bus;
	ztc_notify_posted_cb posted_cb;
	ztc_notify_dismissed_cb dismissed_cb;
	ztc_mpris_changed_cb mpris_cb;
	void *userdata;
};

static int on_posted(sd_bus_message *m, void *userdata, sd_bus_error *error)
{
	struct ztc_dbus *d = userdata;
	uint32_t id = 0;
	const char *who = "", *app = "", *summary = "", *body = "";
	int quiet = 0;
	if (sd_bus_message_read(m, "ussssb", &id, &who, &app, &summary, &body, &quiet) < 0)
		return 0;
	if (d->posted_cb)
		d->posted_cb(d->userdata, id, who ? who : "", app ? app : "",
			     summary ? summary : "", body ? body : "", quiet != 0);
	return 0;
}

static int on_dismissed(sd_bus_message *m, void *userdata, sd_bus_error *error)
{
	struct ztc_dbus *d = userdata;
	uint32_t id = 0;
	if (sd_bus_message_read(m, "u", &id) < 0)
		return 0;
	if (d->dismissed_cb)
		d->dismissed_cb(d->userdata, id);
	return 0;
}

static int on_mpris_changed(sd_bus_message *m, void *userdata, sd_bus_error *error)
{
	struct ztc_dbus *d = userdata;
	if (d->mpris_cb)
		d->mpris_cb(d->userdata);
	return 0;
}

struct ztc_dbus *ztc_dbus_open(bool enable,
			       ztc_notify_posted_cb posted_cb,
			       ztc_notify_dismissed_cb dismissed_cb,
			       ztc_mpris_changed_cb mpris_cb,
			       void *userdata)
{
	if (!enable)
		return NULL;
	sd_bus *bus = NULL;
	int r = sd_bus_open_user(&bus);
	if (r < 0 || !bus) {
		fprintf(stderr, "ztconnectd: no session bus (%s), D-Bus plugins disabled\n",
			strerror(r < 0 ? -r : ENOENT));
		return NULL;
	}
	struct ztc_dbus *d = calloc(1, sizeof(*d));
	if (!d) {
		sd_bus_unref(bus);
		return NULL;
	}
	d->bus = bus;
	d->posted_cb = posted_cb;
	d->dismissed_cb = dismissed_cb;
	d->mpris_cb = mpris_cb;
	d->userdata = userdata;

	sd_bus_add_match(bus, NULL,
		"type='signal',path='/org/freedesktop/Notifications',"
		"interface='org.ztos.Notifications1',member='Posted'",
		on_posted, d);
	sd_bus_add_match(bus, NULL,
		"type='signal',path='/org/freedesktop/Notifications',"
		"interface='org.ztos.Notifications1',member='Dismissed'",
		on_dismissed, d);
	sd_bus_add_match(bus, NULL,
		"type='signal',sender='org.freedesktop.DBus',"
		"interface='org.freedesktop.DBus',member='NameOwnerChanged',"
		"arg0namespace='org.mpris.MediaPlayer2'",
		on_mpris_changed, d);
	sd_bus_add_match(bus, NULL,
		"type='signal',path='/org/mpris/MediaPlayer2',"
		"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
		on_mpris_changed, d);
	sd_bus_flush(bus);
	return d;
}

void ztc_dbus_close(struct ztc_dbus *d)
{
	if (!d)
		return;
	if (d->bus)
		sd_bus_unref(d->bus);
	free(d);
}

int ztc_dbus_get_fd(struct ztc_dbus *d)
{
	if (!d || !d->bus)
		return -1;
	return sd_bus_get_fd(d->bus);
}

int ztc_dbus_get_events(struct ztc_dbus *d)
{
	if (!d || !d->bus)
		return 0;
	int ev = sd_bus_get_events(d->bus);
	return ev < 0 ? 0 : ev;
}

int ztc_dbus_get_timeout_ms(struct ztc_dbus *d)
{
	if (!d || !d->bus)
		return -1;
	uint64_t usec = UINT64_MAX;
	if (sd_bus_get_timeout(d->bus, &usec) < 0 || usec == UINT64_MAX)
		return -1;
	if (usec == 0)
		return 0;
	uint64_t ms = usec / 1000;
	return ms > 60000 ? 60000 : (int)ms;
}

void ztc_dbus_process(struct ztc_dbus *d)
{
	if (!d || !d->bus)
		return;
	int r;
	while ((r = sd_bus_process(d->bus, NULL)) > 0) {
	}
	if (r < 0 && r != -EINTR) {
		fprintf(stderr, "ztconnectd: session bus error (%s), disabling D-Bus\n", strerror(-r));
		sd_bus_unref(d->bus);
		d->bus = NULL;
	}
}

bool ztc_dbus_notify(struct ztc_dbus *d, const char *app_name, const char *desktop_entry,
		     const char *summary, const char *body, uint32_t *out_id)
{
	if (!d || !d->bus)
		return false;
	sd_bus_message *m = NULL;
	sd_bus_message *reply = NULL;
	int r = sd_bus_message_new_method_call(d->bus, &m,
		"org.freedesktop.Notifications",
		"/org/freedesktop/Notifications",
		"org.freedesktop.Notifications",
		"Notify");
	if (r < 0)
		return false;

	r = sd_bus_message_append(m, "susss",
		app_name ? app_name : "KDE Connect",
		(uint32_t)0,
		desktop_entry ? desktop_entry : "",
		summary ? summary : "",
		body ? body : "");
	if (r >= 0) {
		r = sd_bus_message_open_container(m, 'a', "s");
		if (r >= 0)
			r = sd_bus_message_close_container(m);
	}
	if (r >= 0) {
		r = sd_bus_message_open_container(m, 'a', "{sv}");
		if (r >= 0 && desktop_entry && desktop_entry[0]) {
			r = sd_bus_message_open_container(m, 'e', "sv");
			if (r >= 0)
				r = sd_bus_message_append(m, "s", "desktop-entry");
			if (r >= 0)
				r = sd_bus_message_append(m, "v", "s", desktop_entry);
			if (r >= 0)
				r = sd_bus_message_close_container(m);
		}
		if (r >= 0)
			r = sd_bus_message_close_container(m);
	}
	if (r >= 0)
		r = sd_bus_message_append(m, "i", (int32_t)-1);

	if (r >= 0)
		r = sd_bus_call(d->bus, m, 2000000, NULL, &reply);

	uint32_t id = 0;
	if (r >= 0 && reply)
		sd_bus_message_read(reply, "u", &id);
	if (out_id)
		*out_id = id;
	sd_bus_message_unref(m);
	sd_bus_message_unref(reply);
	return r >= 0;
}

bool ztc_dbus_close_notification(struct ztc_dbus *d, uint32_t id)
{
	if (!d || !d->bus || !id)
		return false;
	int r = sd_bus_call_method(d->bus,
		"org.freedesktop.Notifications",
		"/org/freedesktop/Notifications",
		"org.freedesktop.Notifications",
		"CloseNotification",
		NULL, NULL, "u", id);
	return r >= 0;
}

static void read_mpris_player(sd_bus *bus, const char *bus_name, struct ztc_mpris_info *info)
{
	memset(info, 0, sizeof(*info));
	ztc_strlcpy(info->bus_name, bus_name, sizeof(info->bus_name));
	info->volume = -1;

	/* Fallback name from bus suffix: org.mpris.MediaPlayer2.<name> */
	const char *suffix = bus_name + strlen("org.mpris.MediaPlayer2.");
	ztc_strlcpy(info->player_name, suffix, sizeof(info->player_name));
	char *dot = strstr(info->player_name, ".instance");
	if (dot)
		*dot = 0;

	char *identity = NULL;
	if (sd_bus_get_property_string(bus, bus_name, "/org/mpris/MediaPlayer2",
				       "org.mpris.MediaPlayer2", "Identity", NULL, &identity) >= 0 &&
	    identity && identity[0]) {
		ztc_strlcpy(info->player_name, identity, sizeof(info->player_name));
	}
	free(identity);

	sd_bus_message *reply = NULL;
	if (sd_bus_call_method(bus, bus_name, "/org/mpris/MediaPlayer2",
			       "org.freedesktop.DBus.Properties", "GetAll",
			       NULL, &reply, "s", "org.mpris.MediaPlayer2.Player") < 0 || !reply)
		return;

	if (sd_bus_message_enter_container(reply, 'a', "{sv}") > 0) {
		while (sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
			const char *key = NULL;
			const char *type = NULL;
			sd_bus_message_read(reply, "s", &key);
			sd_bus_message_peek_type(reply, NULL, &type);
			if (key && type && !strcmp(key, "PlaybackStatus") && !strcmp(type, "s")) {
				const char *st = NULL;
				sd_bus_message_read(reply, "v", "s", &st);
				info->is_playing = st && !strcmp(st, "Playing");
			} else if (key && type && !strcmp(key, "Volume") && !strcmp(type, "d")) {
				double vol = 0;
				sd_bus_message_read(reply, "v", "d", &vol);
				if (vol < 0) vol = 0;
				if (vol > 1) vol = 1;
				info->volume = (int)llround(vol * 100.0);
			} else if (key && type && !strcmp(key, "Position") && !strcmp(type, "x")) {
				int64_t pos_us = 0;
				sd_bus_message_read(reply, "v", "x", &pos_us);
				info->pos_ms = pos_us / 1000;
			} else if (key && type && !strcmp(key, "CanPlay") && !strcmp(type, "b")) {
				int b = 0;
				sd_bus_message_read(reply, "v", "b", &b);
				info->can_play = b != 0;
			} else if (key && type && !strcmp(key, "CanPause") && !strcmp(type, "b")) {
				int b = 0;
				sd_bus_message_read(reply, "v", "b", &b);
				info->can_pause = b != 0;
			} else if (key && type && !strcmp(key, "CanGoNext") && !strcmp(type, "b")) {
				int b = 0;
				sd_bus_message_read(reply, "v", "b", &b);
				info->can_go_next = b != 0;
			} else if (key && type && !strcmp(key, "CanGoPrevious") && !strcmp(type, "b")) {
				int b = 0;
				sd_bus_message_read(reply, "v", "b", &b);
				info->can_go_previous = b != 0;
			} else if (key && type && !strcmp(key, "CanSeek") && !strcmp(type, "b")) {
				int b = 0;
				sd_bus_message_read(reply, "v", "b", &b);
				info->can_seek = b != 0;
			} else if (key && type && !strcmp(key, "Metadata") && !strcmp(type, "a{sv}")) {
				if (sd_bus_message_enter_container(reply, 'v', "a{sv}") > 0 &&
				    sd_bus_message_enter_container(reply, 'a', "{sv}") > 0) {
					while (sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
						const char *mk = NULL, *mt = NULL;
						sd_bus_message_read(reply, "s", &mk);
						sd_bus_message_peek_type(reply, NULL, &mt);
						if (mk && mt && !strcmp(mk, "xesam:title") && !strcmp(mt, "s")) {
							const char *s = NULL;
							sd_bus_message_read(reply, "v", "s", &s);
							ztc_strlcpy(info->title, s, sizeof(info->title));
						} else if (mk && mt && !strcmp(mk, "xesam:album") && !strcmp(mt, "s")) {
							const char *s = NULL;
							sd_bus_message_read(reply, "v", "s", &s);
							ztc_strlcpy(info->album, s, sizeof(info->album));
						} else if (mk && mt && !strcmp(mk, "xesam:artist") && !strcmp(mt, "as")) {
							char **arr = NULL;
							if (sd_bus_message_enter_container(reply, 'v', "as") > 0 &&
							    sd_bus_message_read_strv(reply, &arr) >= 0) {
								if (arr && arr[0])
									ztc_strlcpy(info->artist, arr[0], sizeof(info->artist));
								for (char **p = arr; p && *p; p++)
									free(*p);
								free(arr);
								sd_bus_message_exit_container(reply);
							} else {
								sd_bus_message_skip(reply, "v");
							}
						} else if (mk && mt && !strcmp(mk, "mpris:length") &&
							   (!strcmp(mt, "x") || !strcmp(mt, "t"))) {
							if (!strcmp(mt, "x")) {
								int64_t l = 0;
								sd_bus_message_read(reply, "v", "x", &l);
								info->length_ms = l / 1000;
							} else {
								uint64_t l = 0;
								sd_bus_message_read(reply, "v", "t", &l);
								info->length_ms = (int64_t)(l / 1000);
							}
						} else {
							sd_bus_message_skip(reply, "v");
						}
						sd_bus_message_exit_container(reply);
					}
					sd_bus_message_exit_container(reply);
					sd_bus_message_exit_container(reply);
				} else {
					sd_bus_message_skip(reply, "v");
				}
			} else {
				sd_bus_message_skip(reply, "v");
			}
			sd_bus_message_exit_container(reply);
		}
		sd_bus_message_exit_container(reply);
	}
	sd_bus_message_unref(reply);
}

int ztc_dbus_mpris_list(struct ztc_dbus *d, struct ztc_mpris_info *out, int max_players)
{
	if (!d || !d->bus || !out || max_players <= 0)
		return 0;
	sd_bus_message *reply = NULL;
	if (sd_bus_call_method(d->bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
			       "org.freedesktop.DBus", "ListNames",
			       NULL, &reply, "") < 0 || !reply)
		return 0;

	char **names = NULL;
	int count = 0;
	if (sd_bus_message_read_strv(reply, &names) >= 0 && names) {
		for (char **p = names; *p && count < max_players; p++) {
			if (!strncmp(*p, "org.mpris.MediaPlayer2.", 23)) {
				read_mpris_player(d->bus, *p, &out[count]);
				count++;
			}
		}
		for (char **p = names; *p; p++)
			free(*p);
		free(names);
	}
	sd_bus_message_unref(reply);
	return count;
}

bool ztc_dbus_mpris_action(struct ztc_dbus *d, const char *player_name, const char *action,
			   int volume, int64_t seek_us)
{
	if (!d || !d->bus || !player_name || !action)
		return false;
	struct ztc_mpris_info list[ZTC_MAX_PLAYERS];
	int n = ztc_dbus_mpris_list(d, list, ZTC_MAX_PLAYERS);
	const char *bus_name = NULL;
	for (int i = 0; i < n; i++) {
		if (!strcmp(list[i].player_name, player_name) || !strcmp(list[i].bus_name, player_name)) {
			bus_name = list[i].bus_name;
			break;
		}
	}
	if (!bus_name)
		return false;

	if (!strcmp(action, "Play") || !strcmp(action, "Pause") || !strcmp(action, "PlayPause") ||
	    !strcmp(action, "Next") || !strcmp(action, "Previous") || !strcmp(action, "Stop")) {
		return sd_bus_call_method(d->bus, bus_name, "/org/mpris/MediaPlayer2",
					  "org.mpris.MediaPlayer2.Player", action,
					  NULL, NULL, "") >= 0;
	}
	if (!strcmp(action, "Seek")) {
		return sd_bus_call_method(d->bus, bus_name, "/org/mpris/MediaPlayer2",
					  "org.mpris.MediaPlayer2.Player", "Seek",
					  NULL, NULL, "x", seek_us) >= 0;
	}
	if (!strcmp(action, "setVolume") && volume >= 0) {
		double v = (volume > 100 ? 100 : volume) / 100.0;
		return sd_bus_set_property(d->bus, bus_name, "/org/mpris/MediaPlayer2",
					   "org.mpris.MediaPlayer2.Player", "Volume",
					   NULL, "d", v) >= 0;
	}
	return false;
}
