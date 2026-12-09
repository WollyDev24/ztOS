#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct RateLimitInfo {
	bool present;
	int remaining;
	double reset_after;
	double retry_after;
	char bucket[128];
	bool global;
	long status;
} RateLimitInfo;

typedef struct RateLimitBucket {
	char route[192];
	char bucket[128];
	double reset_at;
	int remaining;
	double retry_after;
	double retry_until;
	bool valid;
} RateLimitBucket;

typedef struct RateLimiter {
	RateLimitBucket buckets[96];
	int count;
	double global_until;
} RateLimiter;

void rl_init(RateLimiter* limiter);
void rl_parse_headers(const char* headers, RateLimitInfo* info);
void rl_update(RateLimiter* limiter, const char* route_key, const RateLimitInfo* info, double now);
double rl_delay_seconds(const RateLimiter* limiter, const char* route_key, double now);
