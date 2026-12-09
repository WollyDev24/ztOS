#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include "util.h"

typedef struct MediaCache {
	char dir[PATH_MAX];
	size_t max_bytes;
	size_t bytes;
	pthread_mutex_t lock;
	bool ready;
} MediaCache;

bool cache_init(MediaCache* cache, const char* dir, size_t max_bytes);
void cache_destroy(MediaCache* cache);
char* cache_lookup(MediaCache* cache, const char* key, const char* ext);
char* cache_target(MediaCache* cache, const char* key, const char* ext);
bool cache_store(MediaCache* cache, const char* key, const char* ext, const void* data, size_t len);
bool cache_store_file(MediaCache* cache, const char* key, const char* ext, const char* src_path);
void cache_scan(MediaCache* cache);
void cache_evict(MediaCache* cache);
size_t cache_size(const MediaCache* cache);
