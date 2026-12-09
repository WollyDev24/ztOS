#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void) {
	StrBuf buffer;
	sbuf_init(&buffer);
	CHECK(sbuf_append(&buffer, "hello"));
	CHECK(sbuf_appendf(&buffer, " %s", "world"));
	CHECK(strcmp(sbuf_cstr(&buffer), "hello world") == 0);
	CHECK(buffer.len == 11);
	sbuf_clear(&buffer);
	CHECK(buffer.len == 0 && strcmp(sbuf_cstr(&buffer), "") == 0);
	sbuf_free(&buffer);

	char text[64];
	str_copy(text, sizeof text, "  Mixed Case  ");
	str_trim(text);
	CHECK(strcmp(text, "Mixed Case") == 0);
	str_lower(text);
	CHECK(strcmp(text, "mixed case") == 0);
	CHECK(str_ieq("HeLLo", "hello"));
	CHECK(str_starts_ci("Discord", "disc"));
	CHECK(str_ends_ci("loop.gif", ".GIF"));

	char path[PATH_MAX];
	path_join(path, sizeof path, "/tmp", "ztcord/util.txt");
	CHECK(strcmp(path, "/tmp/ztcord/util.txt") == 0);
	path_dirname(text, sizeof text, path);
	CHECK(strcmp(text, "/tmp/ztcord") == 0);
	CHECK(strcmp(path_extension("loop.gif"), "gif") == 0);
	CHECK(is_image_path("a.PNG"));
	CHECK(is_gif_path("a.gif"));
	CHECK(is_video_path("a.mp4"));
	CHECK(!is_image_path("a.txt"));

	char encoded[128];
	url_encode("a b/c?d=e", encoded, sizeof encoded);
	CHECK(strcmp(encoded, "a%20b%2Fc%3Fd%3De") == 0);

	char hash_a[24];
	char hash_b[24];
	hash_hex("same", hash_a, sizeof hash_a);
	hash_hex("same", hash_b, sizeof hash_b);
	CHECK(strcmp(hash_a, hash_b) == 0);
	CHECK(strlen(hash_a) > 8);

	CHECK(parse_iso8601_ms("1970-01-01T00:00:00.000Z") == 0);
	CHECK(parse_iso8601_ms("1970-01-01T00:00:01.000Z") == 1000);
	CHECK(parse_iso8601_ms("bogus") == 0);

	char duration[32];
	format_duration(65.0, duration, sizeof duration);
	CHECK(strcmp(duration, "1:05") == 0);
	format_duration(3725.0, duration, sizeof duration);
	CHECK(strcmp(duration, "1:02:05") == 0);

	char directory[128];
	snprintf(directory, sizeof directory, "/tmp/ztcord-test-%ld", (long)getpid());
	CHECK(mkdir_p(directory, 0700));
	char file[160];
	path_join(file, sizeof file, directory, "data.txt");
	CHECK(write_file_atomic(file, "abc", 3, 0600));
	CHECK(file_exists(file));
	CHECK(file_size(file) == 3);
	size_t length = 0;
	uint8_t* data = read_file(file, &length);
	CHECK(data != NULL);
	CHECK(length == 3 && memcmp(data, "abc", 3) == 0);
	free(data);
	CHECK(remove_file(file));
	CHECK(!file_exists(file));
	rmdir(directory);

	CHECK(now_ms() > 0);
	CHECK(monotonic_ms() > 0);
	return 0;
}
