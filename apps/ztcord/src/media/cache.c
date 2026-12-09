#include "cache.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_EVICT_TARGET 0.90

typedef struct CacheEntry {
	char path[PATH_MAX];
	size_t bytes;
	struct timespec atime;
} CacheEntry;

static void cache_name(const char* key, const char* ext, char* out, size_t cap) {
	char joined[1024];
	snprintf(joined, sizeof joined, "%s|%s", key ? key : "", ext ? ext : "bin");
	char hash[32];
	hash_hex(joined, hash, sizeof hash);
	snprintf(out, cap, "%s.%s", hash, (ext && *ext) ? ext : "bin");
}

char* cache_target(MediaCache* cache, const char* key, const char* ext) {
	if (!cache) {
		return NULL;
	}
	char name[256];
	cache_name(key, ext, name, sizeof name);
	char* path = malloc(PATH_MAX);
	if (path) {
		path_join(path, PATH_MAX, cache->dir, name);
	}
	return path;
}

char* cache_lookup(MediaCache* cache, const char* key, const char* ext) {
	char* path = cache_target(cache, key, ext);
	if (!path) {
		return NULL;
	}
	if (!file_exists(path)) {
		free(path);
		return NULL;
	}
	touch_file(path);
	return path;
}

size_t cache_size(const MediaCache* cache) {
	return cache ? cache->bytes : 0;
}

static int entry_cmp(const void* a, const void* b) {
	const CacheEntry* ea = a;
	const CacheEntry* eb = b;
	if (ea->atime.tv_sec != eb->atime.tv_sec) {
		return ea->atime.tv_sec < eb->atime.tv_sec ? -1 : 1;
	}
	if (ea->atime.tv_nsec != eb->atime.tv_nsec) {
		return ea->atime.tv_nsec < eb->atime.tv_nsec ? -1 : 1;
	}
	return 0;
}

void cache_scan(MediaCache* cache) {
	if (!cache) {
		return;
	}
	pthread_mutex_lock(&cache->lock);
	cache->bytes = 0;
	DIR* dir = opendir(cache->dir);
	if (dir) {
		struct dirent* entry;
		while ((entry = readdir(dir)) != NULL) {
			if (entry->d_name[0] == '.') {
				continue;
			}
			char path[PATH_MAX];
			path_join(path, sizeof path, cache->dir, entry->d_name);
			struct stat st;
			if (lstat(path, &st) == 0 && S_ISREG(st.st_mode)) {
				cache->bytes += (size_t)st.st_size;
			}
		}
		closedir(dir);
	}
	cache->ready = true;
	pthread_mutex_unlock(&cache->lock);
}

void cache_evict(MediaCache* cache) {
	if (!cache) {
		return;
	}
	pthread_mutex_lock(&cache->lock);
	if (cache->bytes <= cache->max_bytes) {
		pthread_mutex_unlock(&cache->lock);
		return;
	}
	DIR* dir = opendir(cache->dir);
	if (!dir) {
		pthread_mutex_unlock(&cache->lock);
		return;
	}
	size_t capacity = 64;
	size_t count = 0;
	CacheEntry* entries = malloc(capacity * sizeof(CacheEntry));
	if (!entries) {
		closedir(dir);
		pthread_mutex_unlock(&cache->lock);
		return;
	}
	struct dirent* ent;
	while ((ent = readdir(dir)) != NULL) {
		if (ent->d_name[0] == '.') {
			continue;
		}
		char path[PATH_MAX];
		path_join(path, sizeof path, cache->dir, ent->d_name);
		struct stat st;
		if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
			continue;
		}
		if (count == capacity) {
			capacity *= 2;
			CacheEntry* next = realloc(entries, capacity * sizeof(CacheEntry));
			if (!next) {
				break;
			}
			entries = next;
		}
		str_copy(entries[count].path, sizeof entries[count].path, path);
		entries[count].bytes = (size_t)st.st_size;
		entries[count].atime = st.st_atim;
		count++;
	}
	closedir(dir);
	qsort(entries, count, sizeof(CacheEntry), entry_cmp);
	const size_t target = (size_t)((double)cache->max_bytes * CACHE_EVICT_TARGET);
	for (size_t i = 0; i < count && cache->bytes > target; i++) {
		if (unlink(entries[i].path) == 0) {
			cache->bytes = entries[i].bytes <= cache->bytes ? cache->bytes - entries[i].bytes : 0;
		}
	}
	free(entries);
	pthread_mutex_unlock(&cache->lock);
}

bool cache_init(MediaCache* cache, const char* dir, size_t max_bytes) {
	if (!cache || !dir) {
		return false;
	}
	memset(cache, 0, sizeof *cache);
	str_copy(cache->dir, sizeof cache->dir, dir);
	cache->max_bytes = max_bytes ? max_bytes : (250u * 1024u * 1024u);
	pthread_mutex_init(&cache->lock, NULL);
	if (!mkdir_p(cache->dir, 0700)) {
		pthread_mutex_destroy(&cache->lock);
		return false;
	}
	cache_scan(cache);
	return true;
}

void cache_destroy(MediaCache* cache) {
	if (cache) {
		pthread_mutex_destroy(&cache->lock);
		memset(cache, 0, sizeof *cache);
	}
}

bool cache_store(MediaCache* cache, const char* key, const char* ext, const void* data, size_t len) {
	if (!cache || !data || len == 0) {
		return false;
	}
	char* path = cache_target(cache, key, ext);
	if (!path) {
		return false;
	}
	const bool ok = write_file_atomic(path, data, len, 0600);
	free(path);
	if (ok) {
		cache_scan(cache);
		cache_evict(cache);
	}
	return ok;
}

bool cache_store_file(MediaCache* cache, const char* key, const char* ext, const char* src_path) {
	if (!cache || !src_path) {
		return false;
	}
	char* path = cache_target(cache, key, ext);
	if (!path) {
		return false;
	}
	if (strcmp(path, src_path) != 0) {
		if (!copy_file(src_path, path, 0600)) {
			free(path);
			return false;
		}
	}
	touch_file(path);
	free(path);
	cache_scan(cache);
	cache_evict(cache);
	return true;
}
