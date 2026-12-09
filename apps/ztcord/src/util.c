#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void sbuf_init(StrBuf* sb) {
	sb->data = NULL;
	sb->len = 0;
	sb->cap = 0;
}

void sbuf_free(StrBuf* sb) {
	free(sb->data);
	sbuf_init(sb);
}

static bool sbuf_reserve(StrBuf* sb, size_t need) {
	if (need + 1 <= sb->cap) {
		return true;
	}
	size_t cap = sb->cap ? sb->cap : 128;
	while (cap < need + 1) {
		cap *= 2;
	}
	char* next = realloc(sb->data, cap);
	if (!next) {
		return false;
	}
	sb->data = next;
	sb->cap = cap;
	return true;
}

bool sbuf_append_n(StrBuf* sb, const char* text, size_t len) {
	if (!text || len == 0) {
		return true;
	}
	if (!sbuf_reserve(sb, sb->len + len)) {
		return false;
	}
	memcpy(sb->data + sb->len, text, len);
	sb->len += len;
	sb->data[sb->len] = '\0';
	return true;
}

bool sbuf_append(StrBuf* sb, const char* text) {
	return text ? sbuf_append_n(sb, text, strlen(text)) : true;
}

bool sbuf_appendf(StrBuf* sb, const char* fmt, ...) {
	va_list args;
	va_start(args, fmt);
	va_list copy;
	va_copy(copy, args);
	const int needed = vsnprintf(NULL, 0, fmt, copy);
	va_end(copy);
	if (needed < 0) {
		va_end(args);
		return false;
	}
	if (!sbuf_reserve(sb, sb->len + (size_t)needed)) {
		va_end(args);
		return false;
	}
	vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, args);
	va_end(args);
	sb->len += (size_t)needed;
	return true;
}

const char* sbuf_cstr(const StrBuf* sb) {
	return sb->data ? sb->data : "";
}

void sbuf_clear(StrBuf* sb) {
	sb->len = 0;
	if (sb->data) {
		sb->data[0] = '\0';
	}
}

uint64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t monotonic_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

double monotonic_seconds(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void str_copy(char* dst, size_t cap, const char* src) {
	if (!dst || cap == 0) {
		return;
	}
	if (!src) {
		dst[0] = '\0';
		return;
	}
	snprintf(dst, cap, "%s", src);
}

char* xstrdup(const char* src) {
	if (!src) {
		return NULL;
	}
	const size_t len = strlen(src);
	char* out = malloc(len + 1);
	if (out) {
		memcpy(out, src, len + 1);
	}
	return out;
}

char* xstrndup(const char* src, size_t len) {
	if (!src) {
		return NULL;
	}
	char* out = malloc(len + 1);
	if (!out) {
		return NULL;
	}
	memcpy(out, src, len);
	out[len] = '\0';
	return out;
}

bool str_ieq(const char* a, const char* b) {
	if (!a || !b) {
		return a == b;
	}
	while (*a && *b) {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
			return false;
		}
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

bool str_starts_ci(const char* text, const char* prefix) {
	if (!text || !prefix) {
		return false;
	}
	while (*prefix) {
		if (!*text || tolower((unsigned char)*text) != tolower((unsigned char)*prefix)) {
			return false;
		}
		text++;
		prefix++;
	}
	return true;
}

bool str_ends_ci(const char* text, const char* suffix) {
	if (!text || !suffix) {
		return false;
	}
	const size_t tl = strlen(text);
	const size_t sl = strlen(suffix);
	if (sl > tl) {
		return false;
	}
	return str_ieq(text + tl - sl, suffix);
}

void str_trim(char* text) {
	if (!text) {
		return;
	}
	char* start = text;
	while (*start && isspace((unsigned char)*start)) {
		start++;
	}
	if (start != text) {
		memmove(text, start, strlen(start) + 1);
	}
	size_t len = strlen(text);
	while (len > 0 && isspace((unsigned char)text[len - 1])) {
		text[--len] = '\0';
	}
}

void str_lower(char* text) {
	for (; text && *text; text++) {
		*text = (char)tolower((unsigned char)*text);
	}
}

void path_join(char* dst, size_t cap, const char* a, const char* b) {
	if (!dst || cap == 0) {
		return;
	}
	if (!b || b[0] == '\0') {
		snprintf(dst, cap, "%s", a ? a : "");
		return;
	}
	if (b[0] == '/') {
		snprintf(dst, cap, "%s", b);
		return;
	}
	const size_t alen = a ? strlen(a) : 0;
	const bool slash = alen > 0 && a[alen - 1] == '/';
	snprintf(dst, cap, "%s%s%s", a ? a : "", slash ? "" : "/", b);
}

void path_dirname(char* dst, size_t cap, const char* path) {
	if (!dst || cap == 0) {
		return;
	}
	if (!path) {
		dst[0] = '\0';
		return;
	}
	const char* slash = strrchr(path, '/');
	if (!slash) {
		snprintf(dst, cap, ".");
		return;
	}
	if (slash == path) {
		snprintf(dst, cap, "/");
		return;
	}
	const size_t len = (size_t)(slash - path);
	snprintf(dst, cap, "%.*s", (int)len, path);
}

const char* path_extension(const char* path) {
	const char* dot = strrchr(path ? path : "", '.');
	const char* slash = strrchr(path ? path : "", '/');
	if (!dot || (slash && dot < slash)) {
		return "";
	}
	return dot + 1;
}

bool mkdir_p(const char* path, mode_t mode) {
	if (!path || !*path) {
		return false;
	}
	char tmp[PATH_MAX];
	str_copy(tmp, sizeof tmp, path);
	for (char* p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
				return false;
			}
			*p = '/';
		}
	}
	if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
		return false;
	}
	return true;
}

bool file_exists(const char* path) {
	return path && access(path, F_OK) == 0;
}

long file_size(const char* path) {
	struct stat st;
	if (stat(path, &st) != 0) {
		return -1;
	}
	return (long)st.st_size;
}

uint8_t* read_file(const char* path, size_t* out_len) {
	if (out_len) {
		*out_len = 0;
	}
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return NULL;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size < 0) {
		close(fd);
		return NULL;
	}
	const size_t len = (size_t)st.st_size;
	uint8_t* data = malloc(len + 1);
	if (!data) {
		close(fd);
		return NULL;
	}
	size_t done = 0;
	while (done < len) {
		const ssize_t n = read(fd, data + done, len - done);
		if (n <= 0) {
			break;
		}
		done += (size_t)n;
	}
	close(fd);
	data[done] = '\0';
	if (out_len) {
		*out_len = done;
	}
	return data;
}

bool write_file_atomic(const char* path, const void* data, size_t len, mode_t mode) {
	char tmp[PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof tmp) {
		return false;
	}
	const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (fd < 0) {
		return false;
	}
	size_t done = 0;
	while (done < len) {
		const ssize_t n = write(fd, (const uint8_t*)data + done, len - done);
		if (n <= 0) {
			close(fd);
			unlink(tmp);
			return false;
		}
		done += (size_t)n;
	}
	if (fsync(fd) != 0) {
		close(fd);
		unlink(tmp);
		return false;
	}
	close(fd);
	if (chmod(tmp, mode) != 0) {
		unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

bool copy_file(const char* src, const char* dst, mode_t mode) {
	size_t len = 0;
	uint8_t* data = read_file(src, &len);
	if (!data) {
		return false;
	}
	const bool ok = write_file_atomic(dst, data, len, mode);
	free(data);
	return ok;
}

bool touch_file(const char* path) {
	struct timespec times[2];
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_NOW;
	times[1].tv_sec = 0;
	times[1].tv_nsec = UTIME_OMIT;
	return utimensat(AT_FDCWD, path, times, 0) == 0;
}

bool remove_file(const char* path) {
	return unlink(path) == 0;
}

uint64_t parse_iso8601_ms(const char* iso) {
	if (!iso) {
		return 0;
	}
	int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
	if (sscanf(iso, "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6) {
		return 0;
	}
	struct tm tm = {0};
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = hour;
	tm.tm_min = minute;
	tm.tm_sec = second;
	const time_t t = timegm(&tm);
	if (t < 0) {
		return 0;
	}
	return (uint64_t)t * 1000u;
}

void format_message_time(uint64_t timestamp_ms, char* out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	if (timestamp_ms == 0) {
		snprintf(out, cap, "");
		return;
	}
	const time_t t = (time_t)(timestamp_ms / 1000u);
	struct tm local;
	localtime_r(&t, &local);
	const time_t now = time(NULL);
	struct tm today;
	localtime_r(&now, &today);
	char clock[16];
	strftime(clock, sizeof clock, "%H:%M", &local);
	if (local.tm_year == today.tm_year && local.tm_yday == today.tm_yday) {
		snprintf(out, cap, "today at %s", clock);
		return;
	}
	struct tm yesterday_tm = today;
	yesterday_tm.tm_mday -= 1;
	mktime(&yesterday_tm);
	if (local.tm_year == yesterday_tm.tm_year && local.tm_yday == yesterday_tm.tm_yday) {
		snprintf(out, cap, "yesterday at %s", clock);
		return;
	}
	if (local.tm_year == today.tm_year) {
		char date[24];
		strftime(date, sizeof date, "%b %e", &local);
		snprintf(out, cap, "%s at %s", date, clock);
		return;
	}
	char date[32];
	strftime(date, sizeof date, "%Y-%m-%d", &local);
	snprintf(out, cap, "%s", date);
}

void format_relative_short(uint64_t timestamp_ms, char* out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	if (timestamp_ms == 0) {
		snprintf(out, cap, "");
		return;
	}
	const uint64_t now = now_ms();
	if (timestamp_ms > now) {
		snprintf(out, cap, "now");
		return;
	}
	const uint64_t delta = now - timestamp_ms;
	const uint64_t minutes = delta / 60000u;
	const uint64_t hours = delta / 3600000u;
	const uint64_t days = delta / 86400000u;
	if (minutes < 1) {
		snprintf(out, cap, "now");
	} else if (hours < 1) {
		snprintf(out, cap, "%llum", (unsigned long long)minutes);
	} else if (days < 1) {
		snprintf(out, cap, "%lluh", (unsigned long long)hours);
	} else if (days < 7) {
		snprintf(out, cap, "%llud", (unsigned long long)days);
	} else {
		const time_t t = (time_t)(timestamp_ms / 1000u);
		struct tm local;
		localtime_r(&t, &local);
		strftime(out, cap, "%b %e", &local);
	}
}

void format_duration(double seconds, char* out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	if (seconds < 0) {
		seconds = 0;
	}
	const int total = (int)(seconds + 0.5);
	const int h = total / 3600;
	const int m = (total % 3600) / 60;
	const int s = total % 60;
	if (h > 0) {
		snprintf(out, cap, "%d:%02d:%02d", h, m, s);
	} else {
		snprintf(out, cap, "%d:%02d", m, s);
	}
}

uint64_t fnv1a64(const void* data, size_t len) {
	const uint8_t* bytes = data;
	uint64_t hash = 1469598103934665603ull;
	for (size_t i = 0; i < len; i++) {
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

void hash_hex(const char* text, char* out, size_t cap) {
	const uint64_t hash = fnv1a64(text ? text : "", text ? strlen(text) : 0);
	snprintf(out, cap, "%016llx", (unsigned long long)hash);
}

void url_encode(const char* src, char* dst, size_t cap) {
	if (!dst || cap == 0) {
		return;
	}
	size_t used = 0;
	for (const unsigned char* p = (const unsigned char*)(src ? src : ""); *p; p++) {
		const bool safe = isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~';
		if (safe) {
			if (used + 1 < cap) {
				dst[used++] = (char)*p;
			}
		} else if (used + 3 < cap) {
			snprintf(dst + used, cap - used, "%%%02X", *p);
			used += 3;
		}
	}
	if (cap > 0) {
		dst[used < cap ? used : cap - 1] = '\0';
	}
}

bool is_image_path(const char* path) {
	return str_ends_ci(path, ".png") || str_ends_ci(path, ".jpg") || str_ends_ci(path, ".jpeg") ||
	       str_ends_ci(path, ".webp") || str_ends_ci(path, ".gif") || str_ends_ci(path, ".bmp");
}

bool is_animated_webp_path(const char* path) {
	return str_ends_ci(path, ".webp");
}

bool is_gif_path(const char* path) {
	return str_ends_ci(path, ".gif");
}

bool is_video_path(const char* path) {
	return str_ends_ci(path, ".mp4") || str_ends_ci(path, ".webm") || str_ends_ci(path, ".mov") ||
	       str_ends_ci(path, ".mkv") || str_ends_ci(path, ".m4v");
}

void sanitize_filename(const char* src, char* dst, size_t cap) {
	if (!dst || cap == 0) {
		return;
	}
	size_t used = 0;
	for (const char* p = src ? src : "file"; *p && used + 1 < cap; p++) {
		const unsigned char c = (unsigned char)*p;
		dst[used++] = (isalnum(c) || c == '.' || c == '-' || c == '_') ? (char)c : '_';
	}
	dst[used] = '\0';
	if (used == 0) {
		snprintf(dst, cap, "file");
	}
}

const char* basename_ptr(const char* path) {
	const char* slash = strrchr(path ? path : "", '/');
	return slash ? slash + 1 : (path ? path : "");
}
