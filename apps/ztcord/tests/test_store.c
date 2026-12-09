#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "store.h"
#include "util.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void) {
	char base[PATH_MAX];
	snprintf(base, sizeof base, "/tmp/ztcord-store-%ld", (long)getpid());
	CHECK(mkdir_p(base, 0700));
	char config[PATH_MAX];
	char cache[PATH_MAX];
	path_join(config, sizeof config, base, "config");
	path_join(cache, sizeof cache, base, "cache");
	setenv("XDG_CONFIG_HOME", config, 1);
	setenv("XDG_CACHE_HOME", cache, 1);

	ZtPaths paths;
	char err[256] = "";
	CHECK(store_init(&paths, err, sizeof err));
	CHECK(strstr(paths.config_dir, "ztcord") != NULL);
	CHECK(strstr(paths.media_dir, "media") != NULL);
	CHECK(file_exists(paths.config_dir));

	Session session;
	session_clear(&session);
	str_copy(session.token, sizeof session.token, "secret-token");
	str_copy(session.user_id, sizeof session.user_id, "42");
	str_copy(session.username, sizeof session.username, "wolly");
	str_copy(session.global_name, sizeof session.global_name, "Wolly");
	session.valid = true;
	CHECK(store_save_session(&paths, &session));
	CHECK(file_exists(paths.session_file));

	struct stat status;
	CHECK(stat(paths.session_file, &status) == 0);
	CHECK((status.st_mode & 0777) == 0600);

	Session loaded;
	CHECK(store_load_session(&paths, &loaded));
	CHECK(loaded.valid);
	CHECK(strcmp(loaded.token, "secret-token") == 0);
	CHECK(strcmp(loaded.user_id, "42") == 0);
	CHECK(strcmp(loaded.global_name, "Wolly") == 0);

	store_clear_session(&paths);
	CHECK(!file_exists(paths.session_file));
	CHECK(!store_load_session(&paths, &loaded));
	CHECK(!loaded.valid);

	CHECK(!store_save_session(&paths, &loaded));

	char cleanup[PATH_MAX];
	snprintf(cleanup, sizeof cleanup, "rm -rf %s", base);
	int ignored = system(cleanup);
	(void)ignored;
	return 0;
}
