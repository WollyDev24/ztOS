#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ImageData {
	int width;
	int height;
	uint8_t* rgba;
} ImageData;

typedef struct AnimFrame {
	uint8_t* rgba;
	int delay_ms;
} AnimFrame;

typedef struct AnimData {
	int width;
	int height;
	AnimFrame* frames;
	int count;
} AnimData;

void image_data_init(ImageData* image);
void image_data_free(ImageData* image);
void anim_data_init(AnimData* anim);
void anim_data_free(AnimData* anim);

bool image_decode_memory(const uint8_t* data, size_t len, const char* hint, ImageData* out, char* err, size_t err_cap);
bool image_decode_file(const char* path, ImageData* out, char* err, size_t err_cap);
bool anim_decode_memory(const uint8_t* data, size_t len, const char* hint, int max_frames, AnimData* out, char* err, size_t err_cap);
bool anim_decode_file(const char* path, int max_frames, AnimData* out, char* err, size_t err_cap);

void image_data_scale(ImageData* image, int max_width, int max_height);
void anim_data_scale(AnimData* anim, int max_width, int max_height);
bool image_data_save_png(const ImageData* image, const char* path);
