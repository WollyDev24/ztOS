#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rate_limit.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void) {
	RateLimitInfo info;
	rl_parse_headers("HTTP/1.1 200 OK\r\n"
	                 "X-RateLimit-Remaining: 7\r\n"
	                 "X-RateLimit-Reset-After: 1.5\r\n"
	                 "X-RateLimit-Bucket: abc\r\n",
	                 &info);
	CHECK(info.present);
	CHECK(info.remaining == 7);
	CHECK(fabs(info.reset_after - 1.5) < 0.001);
	CHECK(strcmp(info.bucket, "abc") == 0);
	CHECK(!info.global);

	RateLimiter limiter;
	rl_init(&limiter);
	CHECK(limiter.count == 0);
	rl_update(&limiter, "GET /channels/1/messages", &info, 100.0);
	CHECK(limiter.count == 1);
	CHECK(limiter.buckets[0].valid);
	CHECK(limiter.buckets[0].remaining == 7);
	CHECK(fabs(rl_delay_seconds(&limiter, "GET /channels/1/messages", 100.0)) < 0.001);
	CHECK(fabs(rl_delay_seconds(&limiter, "GET /channels/1/messages", 102.0)) < 0.001);

	RateLimitInfo empty;
	rl_parse_headers("HTTP/1.1 429 Too Many Requests\r\nRetry-After: 2.5\r\nX-RateLimit-Global: true\r\n", &empty);
	CHECK(empty.retry_after > 2.4);
	CHECK(empty.global);
	empty.status = 429;
	rl_update(&limiter, "POST /channels/2/messages", &empty, 200.0);
	CHECK(fabs(rl_delay_seconds(&limiter, NULL, 200.0) - 2.5) < 0.01);
	CHECK(fabs(rl_delay_seconds(&limiter, NULL, 203.0)) < 0.01);

	RateLimitInfo none;
	rl_parse_headers("HTTP/1.1 200 OK\r\n", &none);
	CHECK(!none.present);
	return 0;
}
