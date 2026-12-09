#include "picker.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "model.h"

void picker_init(MediaPicker* picker) {
	if (picker) {
		memset(picker, 0, sizeof *picker);
	}
}

void picker_free(MediaPicker* picker) {
	if (picker) {
		free(picker->items);
		memset(picker, 0, sizeof *picker);
	}
}

static bool add_pick(MediaPicker* picker, const char* path, const char* name, bool video, bool gif) {
	if (picker->count >= picker->cap) {
		const int next = picker->cap ? picker->cap * 2 : 32;
		MediaPick* items = realloc(picker->items, (size_t)next * sizeof(MediaPick));
		if (!items) {
			return false;
		}
		picker->items = items;
		picker->cap = next;
	}
	MediaPick* pick = &picker->items[picker->count++];
	memset(pick, 0, sizeof *pick);
	str_copy(pick->path, sizeof pick->path, path);
	str_copy(pick->name, sizeof pick->name, name);
	pick->video = video;
	pick->gif = gif;
	return true;
}

static int pick_order(const void* a, const void* b) {
	const MediaPick* pa = a;
	const MediaPick* pb = b;
	return strcmp(pa->name, pb->name);
}

/* Keep the list below the app's media-slot budget: every row wants a
 * thumbnail, and more rows than slots would evict and re-request forever. */
#define PICKER_MAX_ITEMS 40

static void scan_dir(MediaPicker* picker, const char* dir) {
	if (!dir || !*dir || picker->count >= PICKER_MAX_ITEMS) {
		return;
	}
	DIR* handle = opendir(dir);
	if (!handle) {
		return;
	}
	struct dirent* entry;
	while ((entry = readdir(handle)) != NULL && picker->count < PICKER_MAX_ITEMS) {
		if (entry->d_name[0] == '.') {
			continue;
		}
		if (!is_image_path(entry->d_name) && !is_video_path(entry->d_name)) {
			continue;
		}
		char path[PATH_MAX];
		path_join(path, sizeof path, dir, entry->d_name);
		struct stat st;
		if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
			continue;
		}
		add_pick(picker, path, entry->d_name, is_video_path(entry->d_name), is_gif_path(entry->d_name));
	}
	closedir(handle);
}

bool picker_scan(MediaPicker* picker, const char* extra_dir) {
	if (!picker) {
		return false;
	}
	picker_free(picker);
	char path[PATH_MAX];
	if (extra_dir && *extra_dir) {
		/* An explicit directory (the demo fixtures) is the whole list. */
		scan_dir(picker, extra_dir);
	} else {
		const char* home = getenv("HOME");
		if (home) {
			path_join(path, sizeof path, home, "Pictures");
			scan_dir(picker, path);
			if (picker->count < PICKER_MAX_ITEMS) {
				path_join(path, sizeof path, home, "Downloads");
				scan_dir(picker, path);
			}
		}
		const char* fixtures = getenv("ZTCORD_FIXTURES");
		scan_dir(picker, fixtures && *fixtures ? fixtures : "fixtures");
	}
	if (picker->count > 1) {
		qsort(picker->items, (size_t)picker->count, sizeof(MediaPick), pick_order);
	}
	return true;
}

const char* picker_thumbnail_cache_key(const MediaPick* pick) {
	return pick ? pick->path : "";
}
