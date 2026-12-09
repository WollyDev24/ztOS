#include "store.h"

#include <errno.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char* home_dir(void) {
	const char* home = getenv("HOME");
	return home && *home ? home : "/home/alarm";
}

static const char* xdg_config(void) {
	const char* value = getenv("XDG_CONFIG_HOME");
	return value && *value ? value : NULL;
}

static const char* xdg_cache(void) {
	const char* value = getenv("XDG_CACHE_HOME");
	return value && *value ? value : NULL;
}

bool store_init(ZtPaths* paths, char* err, size_t err_cap) {
	if (!paths) {
		return false;
	}
	memset(paths, 0, sizeof *paths);
	char base[PATH_MAX];
	const char* cfg = xdg_config();
	if (cfg) {
		path_join(paths->config_dir, sizeof paths->config_dir, cfg, "ztcord");
	} else {
		path_join(base, sizeof base, home_dir(), ".config");
		path_join(paths->config_dir, sizeof paths->config_dir, base, "ztcord");
	}
	const char* cache = xdg_cache();
	if (cache) {
		path_join(paths->cache_dir, sizeof paths->cache_dir, cache, "ztcord");
	} else {
		path_join(base, sizeof base, home_dir(), ".cache");
		path_join(paths->cache_dir, sizeof paths->cache_dir, base, "ztcord");
	}
	path_join(paths->media_dir, sizeof paths->media_dir, paths->cache_dir, "media");
	path_join(paths->session_file, sizeof paths->session_file, paths->config_dir, "session.json");
	path_join(paths->log_file, sizeof paths->log_file, paths->cache_dir, "ztcord.log");

	if (!mkdir_p(paths->config_dir, 0700) || !mkdir_p(paths->media_dir, 0700)) {
		if (err) {
			snprintf(err, err_cap, "cannot create %s: %s", paths->cache_dir, strerror(errno));
		}
		return false;
	}
	if (chmod(paths->config_dir, 0700) != 0) {
		/* not fatal on filesystems that do not keep modes */
	}
	return true;
}

void session_clear(Session* session) {
	if (session) {
		memset(session, 0, sizeof *session);
	}
}

bool store_load_session(const ZtPaths* paths, Session* session) {
	session_clear(session);
	if (!paths) {
		return false;
	}
	size_t len = 0;
	uint8_t* data = read_file(paths->session_file, &len);
	if (!data) {
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb((const char*)data, len, 0, &error);
	free(data);
	if (!root) {
		return false;
	}
	const char* token = json_string_value(json_object_get(root, "token"));
	const char* user_id = json_string_value(json_object_get(root, "user_id"));
	if (token && *token && user_id) {
		str_copy(session->token, sizeof session->token, token);
		str_copy(session->user_id, sizeof session->user_id, user_id);
		str_copy(session->username, sizeof session->username, json_string_value(json_object_get(root, "username")));
		str_copy(session->global_name, sizeof session->global_name, json_string_value(json_object_get(root, "global_name")));
		str_copy(session->discriminator, sizeof session->discriminator, json_string_value(json_object_get(root, "discriminator")));
		str_copy(session->avatar, sizeof session->avatar, json_string_value(json_object_get(root, "avatar")));
		const json_t* saved = json_object_get(root, "saved_at_ms");
		session->saved_at_ms = json_is_integer(saved) ? (uint64_t)json_integer_value(saved) : 0;
		session->valid = true;
	}
	json_decref(root);
	return session->valid;
}

bool store_save_session(const ZtPaths* paths, const Session* session) {
	if (!paths || !session || !session->token[0] || !session->user_id[0]) {
		return false;
	}
	json_t* root = json_object();
	json_object_set_new(root, "token", json_string(session->token));
	json_object_set_new(root, "user_id", json_string(session->user_id));
	json_object_set_new(root, "username", json_string(session->username));
	json_object_set_new(root, "global_name", json_string(session->global_name));
	json_object_set_new(root, "discriminator", json_string(session->discriminator));
	json_object_set_new(root, "avatar", json_string(session->avatar));
	json_object_set_new(root, "saved_at_ms", json_integer((json_int_t)now_ms()));
	char* text = json_dumps(root, JSON_INDENT(2) | JSON_SORT_KEYS);
	json_decref(root);
	if (!text) {
		return false;
	}
	const bool ok = write_file_atomic(paths->session_file, text, strlen(text), 0600);
	free(text);
	if (ok) {
		chmod(paths->session_file, 0600);
	}
	return ok;
}

void store_clear_session(const ZtPaths* paths) {
	if (paths) {
		unlink(paths->session_file);
	}
}
