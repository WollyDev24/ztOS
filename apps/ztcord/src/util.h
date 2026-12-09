#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct StrBuf {
	char* data;
	size_t len;
	size_t cap;
} StrBuf;

void sbuf_init(StrBuf* sb);
void sbuf_free(StrBuf* sb);
bool sbuf_append(StrBuf* sb, const char* text);
bool sbuf_append_n(StrBuf* sb, const char* text, size_t len);
bool sbuf_appendf(StrBuf* sb, const char* fmt, ...);
const char* sbuf_cstr(const StrBuf* sb);
void sbuf_clear(StrBuf* sb);

uint64_t now_ms(void);
uint64_t monotonic_ms(void);
double monotonic_seconds(void);

void str_copy(char* dst, size_t cap, const char* src);
char* xstrdup(const char* src);
char* xstrndup(const char* src, size_t len);
bool str_ieq(const char* a, const char* b);
bool str_starts_ci(const char* text, const char* prefix);
bool str_ends_ci(const char* text, const char* suffix);
void str_trim(char* text);
void str_lower(char* text);

void path_join(char* dst, size_t cap, const char* a, const char* b);
void path_dirname(char* dst, size_t cap, const char* path);
const char* path_extension(const char* path);
bool mkdir_p(const char* path, mode_t mode);
bool file_exists(const char* path);
long file_size(const char* path);

uint8_t* read_file(const char* path, size_t* out_len);
bool write_file_atomic(const char* path, const void* data, size_t len, mode_t mode);
bool copy_file(const char* src, const char* dst, mode_t mode);
bool touch_file(const char* path);
bool remove_file(const char* path);

uint64_t parse_iso8601_ms(const char* iso);
void format_message_time(uint64_t timestamp_ms, char* out, size_t cap);
void format_relative_short(uint64_t timestamp_ms, char* out, size_t cap);
void format_duration(double seconds, char* out, size_t cap);

uint64_t fnv1a64(const void* data, size_t len);
void hash_hex(const char* text, char* out, size_t cap);

void url_encode(const char* src, char* dst, size_t cap);
bool is_image_path(const char* path);
bool is_animated_webp_path(const char* path);
bool is_gif_path(const char* path);
bool is_video_path(const char* path);
void sanitize_filename(const char* src, char* dst, size_t cap);
const char* basename_ptr(const char* path);
