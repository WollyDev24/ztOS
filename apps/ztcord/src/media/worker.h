#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cache.h"
#include "image.h"
#include "util.h"

typedef enum MediaResultKind {
	MEDIA_RESULT_IMAGE = 1,
	MEDIA_RESULT_ANIM,
	MEDIA_RESULT_VIDEO_POSTER,
	MEDIA_RESULT_FAILED
} MediaResultKind;

typedef struct MediaResult {
	MediaResultKind kind;
	bool ok;
	char key[96];
	char path[PATH_MAX];
	int width;
	int height;
	ImageData image;
	AnimData anim;
	char error[256];
} MediaResult;

typedef struct MediaWorker MediaWorker;
typedef void (*MediaResultCallback)(MediaResult* result, void* user_data);

bool media_worker_start(MediaWorker** out, MediaCache* cache, MediaResultCallback callback, void* user_data);
void media_worker_stop(MediaWorker* worker);

/* An image from the network: the cache is consulted first. */
bool media_worker_request_image(MediaWorker* worker, const char* url, const char* key,
                                int max_width, int max_height, bool allow_animation);
/* A local file (an upload preview, a picked picture, a fixture). */
bool media_worker_request_file(MediaWorker* worker, const char* path, const char* key,
                               int max_width, int max_height, bool allow_animation);
/* A video poster or any frame that libav can decode; key and path identify the clip. */
bool media_worker_request_video_poster(MediaWorker* worker, const char* url, const char* path,
                                       const char* key, int max_width, int max_height);

void media_result_init(MediaResult* result);
void media_result_free(MediaResult* result);
