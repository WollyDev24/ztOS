#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rate_limit.h"

typedef struct HttpResponse {
	long status;
	char* body;
	size_t body_len;
	char* headers;
	RateLimitInfo rate;
	char error[256];
} HttpResponse;

typedef struct HttpFormPart {
	const char* name;
	const char* value;
	const char* filename;
	const char* content_type;
	const uint8_t* data;
	size_t len;
} HttpFormPart;

bool http_global_init(void);
void http_global_cleanup(void);
void http_response_init(HttpResponse* response);
void http_response_free(HttpResponse* response);

bool http_request(const char* method, const char* url, const char* token, const char* json_body,
                  const char* content_type, const char* const* extra_headers, HttpResponse* out);
bool http_multipart(const char* method, const char* url, const char* token, const HttpFormPart* parts,
                    int part_count, HttpResponse* out);
bool http_download(const char* url, const char* token, size_t max_bytes, uint8_t** data, size_t* len,
                   char* err, size_t err_cap);
bool http_download_to_file(const char* url, const char* token, const char* path, size_t max_bytes,
                           char* err, size_t err_cap);
bool http_available(void);
