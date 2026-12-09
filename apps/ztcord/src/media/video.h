#pragma once

#include <stdbool.h>

#include "image.h"

typedef struct VideoClip VideoClip;

/* A GIF, a WebP animation or a video on disk, opened for frame-by-frame
 * playback on the UI thread. */
bool video_open(VideoClip** out, const char* path, char* err, size_t err_cap);
void video_close(VideoClip* clip);
bool video_has_frames(const VideoClip* clip);
int video_width(const VideoClip* clip);
int video_height(const VideoClip* clip);
double video_duration(const VideoClip* clip);
double video_position(const VideoClip* clip);
void video_seek(VideoClip* clip, double seconds);
/* Decodes the next frame at about the clip's own pace; false at the end,
 * where the player loops back to the start. */
bool video_next_frame(VideoClip* clip, ImageData* out, int max_width, int max_height);
bool video_rewind(VideoClip* clip);

/* A single poster frame, for the media worker and for a thumbnail. */
bool video_extract_poster(const char* path, ImageData* out, int max_width, int max_height,
                          char* err, size_t err_cap);
