#include "image.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gif_lib.h>
#include <png.h>
#include <webp/decode.h>
#include <webp/demux.h>

#ifdef ZTCORD_HAVE_JPEG
#include <jpeglib.h>
#endif

#include "util.h"

void image_data_init(ImageData* image) {
	if (image) {
		memset(image, 0, sizeof *image);
	}
}

void image_data_free(ImageData* image) {
	if (image) {
		free(image->rgba);
		memset(image, 0, sizeof *image);
	}
}

void anim_data_init(AnimData* anim) {
	if (anim) {
		memset(anim, 0, sizeof *anim);
	}
}

void anim_data_free(AnimData* anim) {
	if (!anim) {
		return;
	}
	for (int i = 0; i < anim->count; i++) {
		free(anim->frames[i].rgba);
	}
	free(anim->frames);
	memset(anim, 0, sizeof *anim);
}

static bool set_error(char* err, size_t cap, const char* text) {
	if (err && cap) {
		snprintf(err, cap, "%s", text);
	}
	return false;
}

static bool decode_png(const uint8_t* data, size_t len, ImageData* out, char* err, size_t err_cap) {
	png_image image;
	memset(&image, 0, sizeof image);
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&image, data, len)) {
		return set_error(err, err_cap, "invalid PNG");
	}
	image.format = PNG_FORMAT_RGBA;
	const size_t size = PNG_IMAGE_SIZE(image);
	uint8_t* pixels = size ? malloc(size) : NULL;
	if (!pixels) {
		png_image_free(&image);
		return set_error(err, err_cap, "out of memory decoding PNG");
	}
	if (!png_image_finish_read(&image, NULL, pixels, 0, NULL)) {
		free(pixels);
		png_image_free(&image);
		return set_error(err, err_cap, "PNG decode failed");
	}
	out->width = (int)image.width;
	out->height = (int)image.height;
	out->rgba = pixels;
	png_image_free(&image);
	return true;
}

#ifdef ZTCORD_HAVE_JPEG
typedef struct JpegError {
	struct jpeg_error_mgr pub;
	jmp_buf jump;
} JpegError;

static void jpeg_error_exit(j_common_ptr cinfo) {
	JpegError* error = (JpegError*)cinfo->err;
	longjmp(error->jump, 1);
}

static void jpeg_output_message(j_common_ptr cinfo) {
	(void)cinfo;
}

static bool decode_jpeg(const uint8_t* data, size_t len, ImageData* out, char* err, size_t err_cap) {
	struct jpeg_decompress_struct cinfo;
	JpegError jerr;
	memset(&cinfo, 0, sizeof cinfo);
	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = jpeg_error_exit;
	jerr.pub.output_message = jpeg_output_message;
	if (setjmp(jerr.jump)) {
		jpeg_destroy_decompress(&cinfo);
		return set_error(err, err_cap, "JPEG decode failed");
	}
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, data, len);
	jpeg_read_header(&cinfo, TRUE);
	cinfo.out_color_space = JCS_RGB;
	cinfo.do_fancy_upsampling = TRUE;
	jpeg_start_decompress(&cinfo);
	const int width = (int)cinfo.output_width;
	const int height = (int)cinfo.output_height;
	const int components = (int)cinfo.output_components;
	uint8_t* rgba = malloc((size_t)width * (size_t)height * 4);
	uint8_t* row = malloc((size_t)width * (size_t)components);
	if (!rgba || !row) {
		free(rgba);
		free(row);
		jpeg_destroy_decompress(&cinfo);
		return set_error(err, err_cap, "out of memory decoding JPEG");
	}
	while (cinfo.output_scanline < cinfo.output_height) {
		JSAMPROW rows[1] = {row};
		const int y = (int)cinfo.output_scanline;
		jpeg_read_scanlines(&cinfo, rows, 1);
		uint8_t* dst = rgba + (size_t)y * (size_t)width * 4;
		for (int x = 0; x < width; x++) {
			dst[x * 4 + 0] = row[x * components + 0];
			dst[x * 4 + 1] = row[x * components + (components > 1 ? 1 : 0)];
			dst[x * 4 + 2] = row[x * components + (components > 2 ? 2 : 0)];
			dst[x * 4 + 3] = 255;
		}
	}
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	free(row);
	out->width = width;
	out->height = height;
	out->rgba = rgba;
	return true;
}
#endif

typedef struct GifReader {
	const uint8_t* data;
	size_t len;
	size_t pos;
} GifReader;

static int gif_read(GifFileType* gif, GifByteType* buffer, int count) {
	GifReader* reader = gif->UserData;
	if (!reader || count <= 0) {
		return 0;
	}
	const size_t left = reader->len - reader->pos;
	const size_t take = (size_t)count < left ? (size_t)count : left;
	memcpy(buffer, reader->data + reader->pos, take);
	reader->pos += take;
	return (int)take;
}

static void gif_clear_rect(uint8_t* canvas, int width, int height, int x0, int y0, int w, int h) {
	for (int y = 0; y < h; y++) {
		const int py = y0 + y;
		if (py < 0 || py >= height) {
			continue;
		}
		for (int x = 0; x < w; x++) {
			const int px = x0 + x;
			if (px < 0 || px >= width) {
				continue;
			}
			uint8_t* p = canvas + ((size_t)py * (size_t)width + (size_t)px) * 4;
			p[0] = p[1] = p[2] = p[3] = 0;
		}
	}
}

static bool decode_gif(const uint8_t* data, size_t len, int max_frames, AnimData* out, char* err, size_t err_cap) {
	GifReader reader = {data, len, 0};
	int gif_error = 0;
	GifFileType* gif = DGifOpen(&reader, gif_read, &gif_error);
	if (!gif) {
		return set_error(err, err_cap, "invalid GIF");
	}
	if (DGifSlurp(gif) != GIF_OK) {
		DGifCloseFile(gif, &gif_error);
		return set_error(err, err_cap, "GIF decode failed");
	}
	const int width = gif->SWidth;
	const int height = gif->SHeight;
	if (width <= 0 || height <= 0) {
		DGifCloseFile(gif, &gif_error);
		return set_error(err, err_cap, "empty GIF");
	}
	size_t total = (size_t)width * (size_t)height * 4;
	uint8_t* canvas = calloc(total, 1);
	uint8_t* previous = malloc(total);
	if (!canvas || !previous) {
		free(canvas);
		free(previous);
		DGifCloseFile(gif, &gif_error);
		return set_error(err, err_cap, "out of memory decoding GIF");
	}
	const int limit = max_frames > 0 && gif->ImageCount > max_frames ? max_frames : gif->ImageCount;
	out->width = width;
	out->height = height;
	out->frames = calloc((size_t)(limit > 0 ? limit : 1), sizeof(AnimFrame));
	if (!out->frames) {
		free(canvas);
		free(previous);
		DGifCloseFile(gif, &gif_error);
		return set_error(err, err_cap, "out of memory decoding GIF");
	}
	for (int i = 0; i < limit; i++) {
		SavedImage* image = &gif->SavedImages[i];
		GraphicsControlBlock gcb;
		memset(&gcb, 0, sizeof gcb);
		gcb.TransparentColor = NO_TRANSPARENT_COLOR;
		DGifSavedExtensionToGCB(gif, i, &gcb);
		const GifImageDesc* desc = &image->ImageDesc;
		const ColorMapObject* map = desc->ColorMap ? desc->ColorMap : gif->SColorMap;
		const bool save_previous = gcb.DisposalMode == DISPOSE_PREVIOUS;
		if (save_previous) {
			memcpy(previous, canvas, total);
		}
		if (map) {
			for (int y = 0; y < desc->Height; y++) {
				const int py = desc->Top + y;
				if (py < 0 || py >= height) {
					continue;
				}
				for (int x = 0; x < desc->Width; x++) {
					const int px = desc->Left + x;
					if (px < 0 || px >= width) {
						continue;
					}
					const uint8_t index = image->RasterBits[(size_t)y * (size_t)desc->Width + (size_t)x];
					if ((int)index == gcb.TransparentColor) {
						continue;
					}
					if (index >= map->ColorCount) {
						continue;
					}
					const GifColorType color = map->Colors[index];
					uint8_t* p = canvas + ((size_t)py * (size_t)width + (size_t)px) * 4;
					p[0] = color.Red;
					p[1] = color.Green;
					p[2] = color.Blue;
					p[3] = 255;
				}
			}
		}
		AnimFrame* frame = &out->frames[out->count++];
		frame->rgba = malloc(total);
		if (!frame->rgba) {
			anim_data_free(out);
			free(canvas);
			free(previous);
			DGifCloseFile(gif, &gif_error);
			return set_error(err, err_cap, "out of memory decoding GIF frame");
		}
		memcpy(frame->rgba, canvas, total);
		frame->delay_ms = gcb.DelayTime > 0 ? gcb.DelayTime * 10 : 100;
		if (gcb.DisposalMode == DISPOSE_BACKGROUND) {
			gif_clear_rect(canvas, width, height, desc->Left, desc->Top, desc->Width, desc->Height);
		} else if (save_previous) {
			memcpy(canvas, previous, total);
		}
	}
	free(canvas);
	free(previous);
	DGifCloseFile(gif, &gif_error);
	return true;
}

static bool is_gif_data(const uint8_t* data, size_t len) {
	return len >= 6 && (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0);
}

static bool is_webp_data(const uint8_t* data, size_t len) {
	return len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0;
}

static bool decode_webp_anim(const uint8_t* data, size_t len, int max_frames, AnimData* out, char* err, size_t err_cap) {
	WebPData webp = {data, len};
	WebPAnimDecoderOptions options;
	if (!WebPAnimDecoderOptionsInit(&options)) {
		return set_error(err, err_cap, "WebP decoder init failed");
	}
	options.color_mode = MODE_RGBA;
	options.use_threads = 0;
	WebPAnimDecoder* decoder = WebPAnimDecoderNew(&webp, &options);
	if (!decoder) {
		return set_error(err, err_cap, "invalid WebP");
	}
	WebPAnimInfo info;
	if (!WebPAnimDecoderGetInfo(decoder, &info) || info.canvas_width == 0 || info.canvas_height == 0) {
		WebPAnimDecoderDelete(decoder);
		return set_error(err, err_cap, "empty WebP");
	}
	const int limit = max_frames > 0 && (int)info.frame_count > max_frames ? max_frames : (int)info.frame_count;
	out->width = (int)info.canvas_width;
	out->height = (int)info.canvas_height;
	out->frames = calloc((size_t)(limit > 0 ? limit : 1), sizeof(AnimFrame));
	if (!out->frames) {
		WebPAnimDecoderDelete(decoder);
		return set_error(err, err_cap, "out of memory decoding WebP");
	}
	const size_t frame_bytes = (size_t)out->width * (size_t)out->height * 4;
	int previous_timestamp = 0;
	int index = 0;
	while (index < limit && WebPAnimDecoderHasMoreFrames(decoder)) {
		uint8_t* pixels = NULL;
		int timestamp = 0;
		if (!WebPAnimDecoderGetNext(decoder, &pixels, &timestamp)) {
			break;
		}
		AnimFrame* frame = &out->frames[out->count++];
		frame->rgba = malloc(frame_bytes);
		if (!frame->rgba) {
			anim_data_free(out);
			WebPAnimDecoderDelete(decoder);
			return set_error(err, err_cap, "out of memory decoding WebP frame");
		}
		memcpy(frame->rgba, pixels, frame_bytes);
		int delay = timestamp - previous_timestamp;
		if (delay <= 0) {
			delay = 100;
		}
		frame->delay_ms = delay;
		previous_timestamp = timestamp;
		index++;
	}
	WebPAnimDecoderDelete(decoder);
	if (out->count == 0) {
		anim_data_free(out);
		return set_error(err, err_cap, "no WebP frame decoded");
	}
	return true;
}

bool anim_decode_memory(const uint8_t* data, size_t len, const char* hint, int max_frames, AnimData* out, char* err, size_t err_cap) {
	if (!data || len == 0 || !out) {
		return set_error(err, err_cap, "no image data");
	}
	anim_data_init(out);
	if (is_gif_data(data, len) || (hint && str_ends_ci(hint, ".gif"))) {
		return decode_gif(data, len, max_frames > 0 ? max_frames : 48, out, err, err_cap);
	}
	if (is_webp_data(data, len) || (hint && str_ends_ci(hint, ".webp"))) {
		return decode_webp_anim(data, len, max_frames > 0 ? max_frames : 48, out, err, err_cap);
	}
	ImageData image;
	image_data_init(&image);
	if (!image_decode_memory(data, len, hint, &image, err, err_cap)) {
		return false;
	}
	out->width = image.width;
	out->height = image.height;
	out->frames = calloc(1, sizeof(AnimFrame));
	if (!out->frames) {
		image_data_free(&image);
		return set_error(err, err_cap, "out of memory");
	}
	out->frames[0].rgba = image.rgba;
	out->frames[0].delay_ms = 100;
	out->count = 1;
	image.rgba = NULL;
	return true;
}

bool image_decode_memory(const uint8_t* data, size_t len, const char* hint, ImageData* out, char* err, size_t err_cap) {
	if (!data || len == 0 || !out) {
		return set_error(err, err_cap, "no image data");
	}
	image_data_init(out);
	const bool png = len >= 8 && png_sig_cmp(data, 0, 8) == 0;
	const bool jpeg = len >= 2 && data[0] == 0xFF && data[1] == 0xD8;
	if (png || (hint && str_ends_ci(hint, ".png"))) {
		return decode_png(data, len, out, err, err_cap);
	}
#ifdef ZTCORD_HAVE_JPEG
	if (jpeg || (hint && (str_ends_ci(hint, ".jpg") || str_ends_ci(hint, ".jpeg")))) {
		return decode_jpeg(data, len, out, err, err_cap);
	}
#endif
	if (is_gif_data(data, len) || is_webp_data(data, len) ||
	    (hint && (str_ends_ci(hint, ".gif") || str_ends_ci(hint, ".webp")))) {
		AnimData anim;
		if (!anim_decode_memory(data, len, hint, 1, &anim, err, err_cap)) {
			return false;
		}
		out->width = anim.width;
		out->height = anim.height;
		out->rgba = anim.frames[0].rgba;
		free(anim.frames);
		anim.frames = NULL;
		anim.count = 0;
		return true;
	}
	return set_error(err, err_cap, "unsupported image format");
}

bool image_decode_file(const char* path, ImageData* out, char* err, size_t err_cap) {
	size_t len = 0;
	uint8_t* data = read_file(path, &len);
	if (!data) {
		return set_error(err, err_cap, "cannot read image");
	}
	const bool ok = image_decode_memory(data, len, path, out, err, err_cap);
	free(data);
	return ok;
}

bool anim_decode_file(const char* path, int max_frames, AnimData* out, char* err, size_t err_cap) {
	size_t len = 0;
	uint8_t* data = read_file(path, &len);
	if (!data) {
		return set_error(err, err_cap, "cannot read animation");
	}
	const bool ok = anim_decode_memory(data, len, path, max_frames, out, err, err_cap);
	free(data);
	return ok;
}

static void scale_image(uint8_t* src, int sw, int sh, uint8_t** dst_out, int* dw_out, int* dh_out, int max_w, int max_h) {
	if (sw <= max_w && sh <= max_h) {
		*dw_out = sw;
		*dh_out = sh;
		*dst_out = src;
		return;
	}
	double scale = (double)max_w / (double)sw;
	const double sy = (double)max_h / (double)sh;
	if (sy < scale) {
		scale = sy;
	}
	int dw = (int)((double)sw * scale);
	int dh = (int)((double)sh * scale);
	if (dw < 1) {
		dw = 1;
	}
	if (dh < 1) {
		dh = 1;
	}
	uint8_t* dst = malloc((size_t)dw * (size_t)dh * 4);
	if (!dst) {
		*dw_out = sw;
		*dh_out = sh;
		*dst_out = src;
		return;
	}
	for (int y = 0; y < dh; y++) {
		const int sy0 = (int)((double)y * (double)sh / (double)dh);
		for (int x = 0; x < dw; x++) {
			const int sx0 = (int)((double)x * (double)sw / (double)dw);
			const uint8_t* p = src + ((size_t)sy0 * (size_t)sw + (size_t)sx0) * 4;
			uint8_t* q = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4;
			memcpy(q, p, 4);
		}
	}
	free(src);
	*dw_out = dw;
	*dh_out = dh;
	*dst_out = dst;
}

void image_data_scale(ImageData* image, int max_width, int max_height) {
	if (!image || !image->rgba || max_width <= 0 || max_height <= 0) {
		return;
	}
	uint8_t* out = NULL;
	int w = 0, h = 0;
	scale_image(image->rgba, image->width, image->height, &out, &w, &h, max_width, max_height);
	image->rgba = out;
	image->width = w;
	image->height = h;
}

void anim_data_scale(AnimData* anim, int max_width, int max_height) {
	if (!anim || max_width <= 0 || max_height <= 0) {
		return;
	}
	if (anim->width <= max_width && anim->height <= max_height) {
		return;
	}
	for (int i = 0; i < anim->count; i++) {
		uint8_t* out = NULL;
		int w = 0, h = 0;
		scale_image(anim->frames[i].rgba, anim->width, anim->height, &out, &w, &h, max_width, max_height);
		anim->frames[i].rgba = out;
		anim->width = w;
		anim->height = h;
	}
}

bool image_data_save_png(const ImageData* image, const char* path) {
	if (!image || !image->rgba || !path) {
		return false;
	}
	png_image out;
	memset(&out, 0, sizeof out);
	out.version = PNG_IMAGE_VERSION;
	out.width = (png_uint_32)image->width;
	out.height = (png_uint_32)image->height;
	out.format = PNG_FORMAT_RGBA;
	return png_image_write_to_file(&out, path, 0, image->rgba, 0, NULL) != 0;
}
