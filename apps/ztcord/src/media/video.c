#include "video.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct VideoClip {
	AVFormatContext* format;
	AVCodecContext* codec;
	AVFrame* frame;
	AVPacket* packet;
	struct SwsContext* sws;
	int stream_index;
	int width;
	int height;
	int delay_ms;
	double duration;
	double position;
	bool looping;
	bool draining;
	bool source_eof;
};

static bool set_err(char* err, size_t cap, const char* text) {
	if (err && cap) {
		snprintf(err, cap, "%s", text);
	}
	return false;
}

static bool open_decoder(VideoClip* clip, const char* path, char* err, size_t cap) {
	if (avformat_open_input(&clip->format, path, NULL, NULL) < 0) {
		return set_err(err, cap, "cannot open video");
	}
	if (avformat_find_stream_info(clip->format, NULL) < 0) {
		return set_err(err, cap, "no video stream information");
	}
	const AVCodec* decoder = NULL;
	clip->stream_index = av_find_best_stream(clip->format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
	if (clip->stream_index < 0 || !decoder) {
		return set_err(err, cap, "no video stream");
	}
	AVStream* stream = clip->format->streams[clip->stream_index];
	clip->codec = avcodec_alloc_context3(decoder);
	if (!clip->codec) {
		return set_err(err, cap, "out of memory");
	}
	if (avcodec_parameters_to_context(clip->codec, stream->codecpar) < 0) {
		return set_err(err, cap, "cannot copy video parameters");
	}
	clip->codec->thread_count = 2;
	if (avcodec_open2(clip->codec, decoder, NULL) < 0) {
		return set_err(err, cap, "cannot open video decoder");
	}
	clip->frame = av_frame_alloc();
	clip->packet = av_packet_alloc();
	if (!clip->frame || !clip->packet) {
		return set_err(err, cap, "out of memory");
	}
	clip->width = clip->codec->width;
	clip->height = clip->codec->height;
	if (clip->width <= 0 || clip->height <= 0) {
		return set_err(err, cap, "empty video");
	}
	if (stream->duration != AV_NOPTS_VALUE) {
		clip->duration = (double)stream->duration * av_q2d(stream->time_base);
	} else if (clip->format->duration != AV_NOPTS_VALUE) {
		clip->duration = (double)clip->format->duration / (double)AV_TIME_BASE;
	}
	clip->delay_ms = 40;
	return true;
}

bool video_open(VideoClip** out, const char* path, char* err, size_t err_cap) {
	if (!out || !path) {
		return set_err(err, err_cap, "no video");
	}
	*out = NULL;
	VideoClip* clip = calloc(1, sizeof *clip);
	if (!clip) {
		return set_err(err, err_cap, "out of memory");
	}
	if (!open_decoder(clip, path, err, err_cap)) {
		video_close(clip);
		return false;
	}
	clip->looping = true;
	*out = clip;
	return true;
}

void video_close(VideoClip* clip) {
	if (!clip) {
		return;
	}
	if (clip->sws) {
		sws_freeContext(clip->sws);
	}
	if (clip->codec) {
		avcodec_free_context(&clip->codec);
	}
	if (clip->frame) {
		av_frame_free(&clip->frame);
	}
	if (clip->packet) {
		av_packet_free(&clip->packet);
	}
	if (clip->format) {
		avformat_close_input(&clip->format);
	}
	free(clip);
}

bool video_has_frames(const VideoClip* clip) {
	return clip && clip->width > 0 && clip->height > 0;
}

int video_width(const VideoClip* clip) {
	return clip ? clip->width : 0;
}

int video_height(const VideoClip* clip) {
	return clip ? clip->height : 0;
}

double video_duration(const VideoClip* clip) {
	return clip ? clip->duration : 0;
}

double video_position(const VideoClip* clip) {
	return clip ? clip->position : 0;
}

static void frame_time(VideoClip* clip, const AVFrame* frame) {
	const AVRational base = clip->format->streams[clip->stream_index]->time_base;
	if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
		clip->position = (double)frame->best_effort_timestamp * av_q2d(base);
	}
	if (frame->duration > 0) {
		clip->delay_ms = (int)((double)frame->duration * av_q2d(base) * 1000.0);
	} else if (clip->codec->framerate.den > 0 && clip->codec->framerate.num > 0) {
		clip->delay_ms = (int)(1000.0 * (double)clip->codec->framerate.den / (double)clip->codec->framerate.num);
	}
	if (clip->delay_ms < 10) {
		clip->delay_ms = 40;
	}
	if (clip->delay_ms > 200) {
		clip->delay_ms = 200;
	}
}

static bool convert_frame(VideoClip* clip, ImageData* out, int max_width, int max_height) {
	if (!clip->frame->width || !clip->frame->height) {
		return false;
	}
	int target_w = clip->frame->width;
	int target_h = clip->frame->height;
	if (max_width > 0 && max_height > 0) {
		const double scale = (double)target_w / (double)target_h;
		if (target_w > max_width || target_h > max_height) {
			if ((double)max_width / (double)max_height > scale) {
				target_h = max_height;
				target_w = (int)((double)max_height * scale);
			} else {
				target_w = max_width;
				target_h = (int)((double)max_width / scale);
			}
		}
	}
	if (target_w < 1) {
		target_w = 1;
	}
	if (target_h < 1) {
		target_h = 1;
	}
	clip->sws = sws_getCachedContext(clip->sws, clip->frame->width, clip->frame->height,
	                                 (enum AVPixelFormat)clip->frame->format, target_w, target_h,
	                                 AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
	if (!clip->sws) {
		return false;
	}
	uint8_t* pixels = malloc((size_t)target_w * (size_t)target_h * 4);
	if (!pixels) {
		return false;
	}
	uint8_t* dst_data[4] = {pixels, NULL, NULL, NULL};
	int dst_lines[4] = {target_w * 4, 0, 0, 0};
	sws_scale(clip->sws, (const uint8_t* const*)clip->frame->data, clip->frame->linesize, 0,
	          clip->frame->height, dst_data, dst_lines);
	out->width = target_w;
	out->height = target_h;
	out->rgba = pixels;
	return true;
}

static bool next_decoded_frame(VideoClip* clip) {
	for (;;) {
		const int received = avcodec_receive_frame(clip->codec, clip->frame);
		if (received == 0) {
			frame_time(clip, clip->frame);
			return true;
		}
		if (received == AVERROR_EOF) {
			return false;
		}
		if (received != AVERROR(EAGAIN)) {
			return false;
		}
		if (clip->source_eof) {
			avcodec_send_packet(clip->codec, NULL);
			clip->draining = true;
			const int again = avcodec_receive_frame(clip->codec, clip->frame);
			if (again == 0) {
				frame_time(clip, clip->frame);
				return true;
			}
			return false;
		}
		const int read = av_read_frame(clip->format, clip->packet);
		if (read < 0) {
			clip->source_eof = true;
			continue;
		}
		if (clip->packet->stream_index == clip->stream_index) {
			avcodec_send_packet(clip->codec, clip->packet);
		}
		av_packet_unref(clip->packet);
	}
}

bool video_next_frame(VideoClip* clip, ImageData* out, int max_width, int max_height) {
	if (!clip || !out) {
		return false;
	}
	image_data_init(out);
	if (!next_decoded_frame(clip)) {
		if (clip->looping && video_rewind(clip)) {
			return next_decoded_frame(clip) && convert_frame(clip, out, max_width, max_height);
		}
		return false;
	}
	return convert_frame(clip, out, max_width, max_height);
}

bool video_rewind(VideoClip* clip) {
	if (!clip || !clip->format) {
		return false;
	}
	if (av_seek_frame(clip->format, clip->stream_index, 0, AVSEEK_FLAG_BACKWARD) < 0) {
		if (avformat_seek_file(clip->format, -1, 0, 0, 0, 0) < 0) {
			return false;
		}
	}
	avcodec_flush_buffers(clip->codec);
	clip->source_eof = false;
	clip->draining = false;
	clip->position = 0;
	av_frame_unref(clip->frame);
	return true;
}

void video_seek(VideoClip* clip, double seconds) {
	if (!clip || !clip->format) {
		return;
	}
	AVStream* stream = clip->format->streams[clip->stream_index];
	const int64_t timestamp = (int64_t)(seconds / av_q2d(stream->time_base));
	if (av_seek_frame(clip->format, clip->stream_index, timestamp, AVSEEK_FLAG_BACKWARD) < 0) {
		return;
	}
	avcodec_flush_buffers(clip->codec);
	clip->source_eof = false;
	clip->draining = false;
	clip->position = seconds;
}

bool video_extract_poster(const char* path, ImageData* out, int max_width, int max_height,
                          char* err, size_t err_cap) {
	if (!path || !out) {
		return set_err(err, err_cap, "no video");
	}
	VideoClip* clip = NULL;
	if (!video_open(&clip, path, err, err_cap)) {
		return false;
	}
	clip->looping = false;
	const bool ok = video_next_frame(clip, out, max_width, max_height);
	if (!ok) {
		set_err(err, err_cap, "cannot decode a video frame");
	}
	video_close(clip);
	return ok;
}
