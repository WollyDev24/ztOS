#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

typedef struct MediaPick {
	char path[PATH_MAX];
	char name[256];
	bool video;
	bool gif;
} MediaPick;

typedef struct MediaPicker {
	MediaPick* items;
	int count;
	int cap;
} MediaPicker;

void picker_init(MediaPicker* picker);
void picker_free(MediaPicker* picker);
/* Scans ~/Pictures, ~/Downloads and the app's fixture directory. */
bool picker_scan(MediaPicker* picker, const char* extra_dir);
const char* picker_thumbnail_cache_key(const MediaPick* pick);
