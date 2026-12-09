#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "util.h"

typedef struct ZtPaths {
	char config_dir[PATH_MAX];
	char cache_dir[PATH_MAX];
	char media_dir[PATH_MAX];
	char session_file[PATH_MAX];
	char log_file[PATH_MAX];
} ZtPaths;

typedef struct Session {
	bool valid;
	char token[1024];
	char user_id[32];
	char username[128];
	char global_name[128];
	char discriminator[16];
	char avatar[256];
	uint64_t saved_at_ms;
} Session;

/* XDG paths for ~/.config/ztcord and ~/.cache/ztcord; creates them with 0700. */
bool store_init(ZtPaths* paths, char* err, size_t err_cap);
bool store_load_session(const ZtPaths* paths, Session* session);
bool store_save_session(const ZtPaths* paths, const Session* session);
void store_clear_session(const ZtPaths* paths);
void session_clear(Session* session);
