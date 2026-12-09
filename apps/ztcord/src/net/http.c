#include "http.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

typedef struct BodyBuf {
	char* data;
	size_t len;
	size_t cap;
	size_t limit;
	bool overflow;
} BodyBuf;

static pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
static bool g_curl_ok = false;
static CURLSH* g_share = NULL;
static pthread_mutex_t g_share_lock = PTHREAD_MUTEX_INITIALIZER;

static void share_lock_cb(CURL* handle, curl_lock_data data, curl_lock_access access, void* user) {
	(void)handle;
	(void)data;
	(void)access;
	(void)user;
	pthread_mutex_lock(&g_share_lock);
}

static void share_unlock_cb(CURL* handle, curl_lock_data data, void* user) {
	(void)handle;
	(void)data;
	(void)user;
	pthread_mutex_unlock(&g_share_lock);
}

static void curl_init_once(void) {
	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
		g_curl_ok = false;
		return;
	}
	g_share = curl_share_init();
	if (g_share) {
		curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
		curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
		curl_share_setopt(g_share, CURLSHOPT_LOCKFUNC, share_lock_cb);
		curl_share_setopt(g_share, CURLSHOPT_UNLOCKFUNC, share_unlock_cb);
	}
	g_curl_ok = true;
}

bool http_global_init(void) {
	pthread_once(&g_curl_once, curl_init_once);
	return g_curl_ok;
}

void http_global_cleanup(void) {
	if (g_share) {
		curl_share_cleanup(g_share);
		g_share = NULL;
	}
	curl_global_cleanup();
}

bool http_available(void) {
	return http_global_init();
}

void http_response_init(HttpResponse* response) {
	if (response) {
		memset(response, 0, sizeof *response);
	}
}

void http_response_free(HttpResponse* response) {
	if (!response) {
		return;
	}
	free(response->body);
	free(response->headers);
	memset(response, 0, sizeof *response);
}

static bool body_reserve(BodyBuf* buf, size_t extra) {
	if (buf->len + extra + 1 <= buf->cap) {
		return true;
	}
	size_t cap = buf->cap ? buf->cap : 4096;
	while (cap < buf->len + extra + 1) {
		cap *= 2;
	}
	if (buf->limit && cap > buf->limit) {
		cap = buf->limit + 1;
	}
	char* next = realloc(buf->data, cap);
	if (!next) {
		return false;
	}
	buf->data = next;
	buf->cap = cap;
	return true;
}

static size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
	BodyBuf* buf = userdata;
	const size_t bytes = size * nmemb;
	if (buf->limit && buf->len + bytes > buf->limit) {
		buf->overflow = true;
		return 0;
	}
	if (!body_reserve(buf, bytes)) {
		return 0;
	}
	memcpy(buf->data + buf->len, ptr, bytes);
	buf->len += bytes;
	buf->data[buf->len] = '\0';
	return bytes;
}

static size_t header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
	BodyBuf* buf = userdata;
	const size_t bytes = size * nitems;
	if (!body_reserve(buf, bytes)) {
		return 0;
	}
	memcpy(buf->data + buf->len, buffer, bytes);
	buf->len += bytes;
	buf->data[buf->len] = '\0';
	return bytes;
}

static void set_common(CURL* curl, const char* token) {
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "ztCord/" ZTCORD_VERSION " (ztOS; +https://ztos.online)");
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);
	curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	if (g_share) {
		curl_easy_setopt(curl, CURLOPT_SHARE, g_share);
	}
	if (token && *token) {
		char auth[1200];
		if (str_starts_ci(token, "Bot ") || str_starts_ci(token, "Bearer ")) {
			snprintf(auth, sizeof auth, "%s", token);
		} else {
			snprintf(auth, sizeof auth, "%s", token);
		}
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
		/* the header list is owned by the caller: set it with curl_slist below */
		(void)auth;
	}
}

static struct curl_slist* make_headers(const char* token, const char* content_type, const char* const* extra) {
	struct curl_slist* list = NULL;
	list = curl_slist_append(list, "Accept: application/json");
	if (content_type) {
		char line[256];
		snprintf(line, sizeof line, "Content-Type: %s", content_type);
		list = curl_slist_append(list, line);
	}
	if (token && *token) {
		char line[1200];
		snprintf(line, sizeof line, "Authorization: %s", token);
		list = curl_slist_append(list, line);
	}
	for (int i = 0; extra && extra[i]; i++) {
		list = curl_slist_append(list, extra[i]);
	}
	return list;
}

bool http_request(const char* method, const char* url, const char* token, const char* body,
                  const char* content_type, const char* const* extra_headers, HttpResponse* out) {
	if (!out) {
		return false;
	}
	http_response_init(out);
	if (!http_global_init()) {
		snprintf(out->error, sizeof out->error, "libcurl is unavailable");
		return false;
	}
	CURL* curl = curl_easy_init();
	if (!curl) {
		snprintf(out->error, sizeof out->error, "cannot create a network handle");
		return false;
	}
	BodyBuf response = {0};
	BodyBuf headers = {0};
	response.limit = 32u * 1024u * 1024u;
	headers.limit = 128u * 1024u;
	struct curl_slist* list = make_headers(token, content_type, extra_headers);
	char errbuf[CURL_ERROR_SIZE] = "";
	set_common(curl, NULL);
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headers);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	if (strcmp(method, "POST") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "PUT") == 0) {
		curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)(body ? strlen(body) : 0));
	} else if (strcmp(method, "DELETE") == 0) {
		curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
		if (body) {
			curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
			curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
		}
	} else {
		curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
	}
	const CURLcode code = curl_easy_perform(curl);
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out->status);
	if (code != CURLE_OK) {
		snprintf(out->error, sizeof out->error, "%s", errbuf[0] ? errbuf : curl_easy_strerror(code));
	} else if (response.overflow) {
		snprintf(out->error, sizeof out->error, "response too large");
	}
	out->body = response.data;
	out->body_len = response.len;
	out->headers = headers.data;
	rl_parse_headers(out->headers, &out->rate);
	curl_slist_free_all(list);
	curl_easy_cleanup(curl);
	if (code != CURLE_OK || response.overflow) {
		free(out->body);
		out->body = NULL;
		out->body_len = 0;
		free(out->headers);
		out->headers = NULL;
		return false;
	}
	return true;
}

bool http_multipart(const char* method, const char* url, const char* token, const HttpFormPart* parts,
                    int part_count, HttpResponse* out) {
	if (!out || !parts) {
		return false;
	}
	http_response_init(out);
	if (!http_global_init()) {
		snprintf(out->error, sizeof out->error, "libcurl is unavailable");
		return false;
	}
	CURL* curl = curl_easy_init();
	if (!curl) {
		snprintf(out->error, sizeof out->error, "cannot create a network handle");
		return false;
	}
	BodyBuf response = {0};
	BodyBuf headers = {0};
	response.limit = 32u * 1024u * 1024u;
	headers.limit = 128u * 1024u;
	curl_mime* mime = curl_mime_init(curl);
	if (!mime) {
		curl_easy_cleanup(curl);
		snprintf(out->error, sizeof out->error, "cannot create multipart body");
		return false;
	}
	for (int i = 0; i < part_count; i++) {
		const HttpFormPart* part = &parts[i];
		curl_mimepart* field = curl_mime_addpart(mime);
		if (!field) {
			continue;
		}
		curl_mime_name(field, part->name);
		if (part->filename) {
			curl_mime_filename(field, part->filename);
		}
		if (part->content_type) {
			curl_mime_type(field, part->content_type);
		}
		if (part->data) {
			curl_mime_data(field, (const char*)part->data, part->len);
		} else {
			curl_mime_data(field, part->value ? part->value : "", CURL_ZERO_TERMINATED);
		}
	}
	struct curl_slist* list = make_headers(token, NULL, NULL);
	char errbuf[CURL_ERROR_SIZE] = "";
	set_common(curl, NULL);
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
	curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method ? method : "POST");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headers);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
	const CURLcode code = curl_easy_perform(curl);
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out->status);
	if (code != CURLE_OK) {
		snprintf(out->error, sizeof out->error, "%s", errbuf[0] ? errbuf : curl_easy_strerror(code));
	}
	out->body = response.data;
	out->body_len = response.len;
	out->headers = headers.data;
	rl_parse_headers(out->headers, &out->rate);
	curl_slist_free_all(list);
	curl_mime_free(mime);
	curl_easy_cleanup(curl);
	if (code != CURLE_OK) {
		free(out->body);
		free(out->headers);
		out->body = NULL;
		out->headers = NULL;
		return false;
	}
	return true;
}

static size_t download_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
	return write_cb(ptr, size, nmemb, userdata);
}

bool http_download(const char* url, const char* token, size_t max_bytes, uint8_t** data, size_t* len,
                   char* err, size_t err_cap) {
	if (data) {
		*data = NULL;
	}
	if (len) {
		*len = 0;
	}
	if (!url) {
		return false;
	}
	if (!http_global_init()) {
		snprintf(err, err_cap, "libcurl is unavailable");
		return false;
	}
	CURL* curl = curl_easy_init();
	if (!curl) {
		snprintf(err, err_cap, "cannot create a network handle");
		return false;
	}
	BodyBuf buffer = {0};
	buffer.limit = max_bytes ? max_bytes : (32u * 1024u * 1024u);
	char errbuf[CURL_ERROR_SIZE] = "";
	struct curl_slist* list = NULL;
	if (token && *token) {
		char line[1100];
		snprintf(line, sizeof line, "Authorization: %s", token);
		list = curl_slist_append(list, line);
	}
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "ztCord/" ZTCORD_VERSION);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, download_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	if (list) {
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
	}
	if (g_share) {
		curl_easy_setopt(curl, CURLOPT_SHARE, g_share);
	}
	const CURLcode code = curl_easy_perform(curl);
	long status = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_slist_free_all(list);
	curl_easy_cleanup(curl);
	if (code != CURLE_OK || (status >= 400 && status != 0) || buffer.overflow) {
		if (buffer.overflow) {
			snprintf(err, err_cap, "download too large");
		} else if (status >= 400) {
			snprintf(err, err_cap, "HTTP %ld", status);
		} else {
			snprintf(err, err_cap, "%s", errbuf[0] ? errbuf : curl_easy_strerror(code));
		}
		free(buffer.data);
		return false;
	}
	if (data) {
		*data = (uint8_t*)buffer.data;
	} else {
		free(buffer.data);
	}
	if (len) {
		*len = buffer.len;
	}
	return true;
}

bool http_download_to_file(const char* url, const char* token, const char* path, size_t max_bytes,
                           char* err, size_t err_cap) {
	uint8_t* data = NULL;
	size_t len = 0;
	if (!http_download(url, token, max_bytes, &data, &len, err, err_cap)) {
		return false;
	}
	const bool ok = write_file_atomic(path, data, len, 0600);
	free(data);
	if (!ok) {
		snprintf(err, err_cap, "cannot write %s", path);
	}
	return ok;
}
