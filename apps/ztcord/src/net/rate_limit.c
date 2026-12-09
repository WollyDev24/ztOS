#include "rate_limit.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

static const char* find_header(const char* headers, const char* name) {
	if (!headers || !name) {
		return NULL;
	}
	const size_t name_len = strlen(name);
	const char* line = headers;
	while (*line) {
		const char* eol = strchr(line, '\n');
		const size_t len = eol ? (size_t)(eol - line) : strlen(line);
		if (len > name_len && strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
			const char* value = line + name_len + 1;
			while (*value == ' ' || *value == '\t') {
				value++;
			}
			return value;
		}
		line = eol ? eol + 1 : line + len;
	}
	return NULL;
}

static bool header_value(const char* headers, const char* name, char* out, size_t cap) {
	const char* value = find_header(headers, name);
	if (!value) {
		return false;
	}
	size_t len = 0;
	while (value[len] && value[len] != '\r' && value[len] != '\n' && len + 1 < cap) {
		out[len] = value[len];
		len++;
	}
	out[len] = '\0';
	return true;
}

void rl_init(RateLimiter* limiter) {
	if (limiter) {
		memset(limiter, 0, sizeof *limiter);
	}
}

void rl_parse_headers(const char* headers, RateLimitInfo* info) {
	if (!info) {
		return;
	}
	memset(info, 0, sizeof *info);
	if (!headers) {
		return;
	}
	char value[256];
	if (header_value(headers, "X-RateLimit-Remaining", value, sizeof value)) {
		info->remaining = atoi(value);
		info->present = true;
	}
	if (header_value(headers, "X-RateLimit-Reset-After", value, sizeof value)) {
		info->reset_after = atof(value);
		info->present = true;
	}
	if (header_value(headers, "X-RateLimit-Bucket", value, sizeof value)) {
		snprintf(info->bucket, sizeof info->bucket, "%s", value);
		info->present = true;
	}
	if (header_value(headers, "Retry-After", value, sizeof value)) {
		info->retry_after = atof(value);
		info->present = true;
	}
	if (header_value(headers, "X-RateLimit-Global", value, sizeof value)) {
		info->global = strcasecmp(value, "true") == 0;
	}
}

static RateLimitBucket* find_bucket(RateLimiter* limiter, const char* route_key) {
	for (int i = 0; i < limiter->count; i++) {
		if (strcmp(limiter->buckets[i].route, route_key) == 0) {
			return &limiter->buckets[i];
		}
	}
	return NULL;
}

void rl_update(RateLimiter* limiter, const char* route_key, const RateLimitInfo* info, double now) {
	if (!limiter || !route_key || !info) {
		return;
	}
	if (info->retry_after > 0) {
		if (info->global) {
			limiter->global_until = now + info->retry_after;
		}
	}
	RateLimitBucket* bucket = find_bucket(limiter, route_key);
	if (!bucket) {
		if (limiter->count >= (int)(sizeof limiter->buckets / sizeof limiter->buckets[0])) {
			return;
		}
		bucket = &limiter->buckets[limiter->count++];
		memset(bucket, 0, sizeof *bucket);
		str_copy(bucket->route, sizeof bucket->route, route_key);
	}
	if (info->bucket[0]) {
		str_copy(bucket->bucket, sizeof bucket->bucket, info->bucket);
	}
	if (info->present) {
		bucket->remaining = info->remaining;
		bucket->reset_at = now + (info->reset_after > 0 ? info->reset_after : 0);
		bucket->retry_after = info->retry_after;
		if (info->retry_after > 0) {
			bucket->retry_until = now + info->retry_after;
		}
		bucket->valid = true;
	}
	if (info->status == 429) {
		if (info->retry_after > 0) {
			bucket->retry_after = info->retry_after;
			bucket->retry_until = now + info->retry_after;
		}
		if (info->global) {
			limiter->global_until = now + (info->retry_after > 0 ? info->retry_after : (info->reset_after > 0 ? info->reset_after : 1.0));
		}
	}
}

double rl_delay_seconds(const RateLimiter* limiter, const char* route_key, double now) {
	if (!limiter) {
		return 0;
	}
	double wait = 0;
	if (limiter->global_until > now) {
		wait = limiter->global_until - now;
	}
	for (int i = 0; i < limiter->count; i++) {
		const RateLimitBucket* bucket = &limiter->buckets[i];
		if (!bucket->valid) {
			continue;
		}
		if (route_key && strcmp(bucket->route, route_key) != 0) {
			continue;
		}
		double bucket_wait = 0;
		if (bucket->retry_until > now) {
			bucket_wait = bucket->retry_until - now;
		} else if (bucket->remaining <= 0 && bucket->reset_at > now) {
			bucket_wait = bucket->reset_at - now;
		}
		if (bucket_wait > wait) {
			wait = bucket_wait;
		}
	}
	return wait;
}
