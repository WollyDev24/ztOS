#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cache.h"
#include "util.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void) {
	char dir[PATH_MAX];
	snprintf(dir, sizeof dir, "/tmp/ztcord-cache-%ld", (long)getpid());
	CHECK(mkdir_p(dir, 0700));

	MediaCache cache;
	CHECK(cache_init(&cache, dir, 1024));
	CHECK(cache_size(&cache) == 0);

	CHECK(cache_store(&cache, "key-one", "png", "12345678", 8));
	CHECK(cache_size(&cache) == 8);
	char* path = cache_lookup(&cache, "key-one", "png");
	CHECK(path != NULL);
	CHECK(file_exists(path));
	CHECK(file_size(path) == 8);
	free(path);
	CHECK(cache_lookup(&cache, "missing", "png") == NULL);

	char* target = cache_target(&cache, "key-two", "bin");
	CHECK(target != NULL);
	CHECK(write_file_atomic(target, "abcdef", 6, 0600));
	free(target);
	cache_scan(&cache);
	CHECK(cache_size(&cache) >= 14);

	/* Shrink the limit and evict; the cache keeps its accounting sane. */
	cache.max_bytes = 8;
	cache_evict(&cache);
	CHECK(cache_size(&cache) <= 8);

	cache_destroy(&cache);
	char cleanup[PATH_MAX];
	snprintf(cleanup, sizeof cleanup, "rm -rf %s", dir);
	int ignored = system(cleanup);
	(void)ignored;
	return 0;
}
