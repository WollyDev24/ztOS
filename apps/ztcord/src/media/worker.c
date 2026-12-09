#include "worker.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "video.h"

typedef enum JobKind {
	JOB_IMAGE = 1,
	JOB_VIDEO_POSTER
} JobKind;

typedef struct MediaJob {
	JobKind kind;
	char url[1024];
	char path[PATH_MAX];
	char key[96];
	char hint[256];
	int max_width;
	int max_height;
	bool animation;
	struct MediaJob* next;
} MediaJob;

struct MediaWorker {
	MediaCache* cache;
	MediaResultCallback callback;
	void* user_data;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	MediaJob* head;
	MediaJob* tail;
	bool stop;
	bool started;
};

void media_result_init(MediaResult* result) {
	if (result) {
		memset(result, 0, sizeof *result);
		image_data_init(&result->image);
		anim_data_init(&result->anim);
	}
}

void media_result_free(MediaResult* result) {
	if (!result) {
		return;
	}
	image_data_free(&result->image);
	anim_data_free(&result->anim);
	free(result);
}

static void fail_result(MediaResult* result, const char* message) {
	result->kind = MEDIA_RESULT_FAILED;
	result->ok = false;
	snprintf(result->error, sizeof result->error, "%s", message ? message : "media failed");
}

static bool decode_animation_file(MediaResult* result, const char* path, int max_w, int max_h) {
	char err[256] = "";
	if (!anim_decode_file(path, 96, &result->anim, err, sizeof err)) {
		fail_result(result, err);
		return false;
	}
	anim_data_scale(&result->anim, max_w, max_h);
	result->width = result->anim.width;
	result->height = result->anim.height;
	result->kind = MEDIA_RESULT_ANIM;
	result->ok = true;
	return true;
}

static bool process_image(MediaJob* job, MediaWorker* worker, MediaResult* result) {
	char cached[PATH_MAX] = "";
	char err[256] = "";
	char ext[16] = "img";
	const char* path = job->path;
	if (job->url[0]) {
		const char* dot = strrchr(job->url, '.');
		if (dot && strlen(dot + 1) <= 8 && strchr(dot + 1, '?') == NULL) {
			str_copy(ext, sizeof ext, dot + 1);
		}
		char* existing = cache_lookup(worker->cache, job->key, ext);
		if (existing) {
			str_copy(cached, sizeof cached, existing);
			free(existing);
		} else if (cache_target(worker->cache, job->key, ext)) {
			char* target = cache_target(worker->cache, job->key, ext);
			if (!http_download_to_file(job->url, NULL, target, 32u * 1024u * 1024u, err, sizeof err)) {
				free(target);
				fail_result(result, err);
				return false;
			}
			str_copy(cached, sizeof cached, target);
			free(target);
			cache_scan(worker->cache);
			cache_evict(worker->cache);
		}
		path = cached;
	}
	if (!path || !*path) {
		fail_result(result, "no image path");
		return false;
	}
	str_copy(result->path, sizeof result->path, path);
	if (job->animation && (is_gif_path(path) || is_animated_webp_path(path))) {
		if (decode_animation_file(result, path, job->max_width, job->max_height)) {
			return true;
		}
		return false;
	}
	if (!image_decode_file(path, &result->image, err, sizeof err)) {
		fail_result(result, err);
		return false;
	}
	image_data_scale(&result->image, job->max_width, job->max_height);
	result->width = result->image.width;
	result->height = result->image.height;
	result->kind = MEDIA_RESULT_IMAGE;
	result->ok = true;
	return true;
}

static bool process_video(MediaJob* job, MediaWorker* worker, MediaResult* result) {
	char path[PATH_MAX];
	str_copy(path, sizeof path, job->path);
	if (job->url[0]) {
		char* target = cache_target(worker->cache, job->key, "mp4");
		if (!target) {
			fail_result(result, "cache unavailable");
			return false;
		}
		if (!file_exists(target)) {
			char err[256] = "";
			if (!http_download_to_file(job->url, NULL, target, 200u * 1024u * 1024u, err, sizeof err)) {
				free(target);
				fail_result(result, err);
				return false;
			}
			cache_scan(worker->cache);
			cache_evict(worker->cache);
		}
		str_copy(path, sizeof path, target);
		free(target);
	}
	char err[256] = "";
	if (!video_extract_poster(path, &result->image, job->max_width, job->max_height, err, sizeof err)) {
		fail_result(result, err);
		return false;
	}
	str_copy(result->path, sizeof result->path, path);
	result->width = result->image.width;
	result->height = result->image.height;
	result->kind = MEDIA_RESULT_VIDEO_POSTER;
	result->ok = true;
	return true;
}

static void process_job(MediaWorker* worker, MediaJob* job) {
	MediaResult* result = calloc(1, sizeof(MediaResult));
	if (!result) {
		return;
	}
	media_result_init(result);
	str_copy(result->key, sizeof result->key, job->key);
	if (job->kind == JOB_VIDEO_POSTER) {
		process_video(job, worker, result);
	} else {
		process_image(job, worker, result);
	}
	if (!result->ok && result->error[0] == '\0') {
		fail_result(result, "media failed");
	}
	if (worker->callback) {
		worker->callback(result, worker->user_data);
	} else {
		media_result_free(result);
	}
}

static void* worker_main(void* argument) {
	MediaWorker* worker = argument;
	for (;;) {
		pthread_mutex_lock(&worker->lock);
		while (!worker->head && !worker->stop) {
			pthread_cond_wait(&worker->cond, &worker->lock);
		}
		if (worker->stop && !worker->head) {
			pthread_mutex_unlock(&worker->lock);
			break;
		}
		MediaJob* job = worker->head;
		worker->head = job->next;
		if (!worker->head) {
			worker->tail = NULL;
		}
		pthread_mutex_unlock(&worker->lock);
		process_job(worker, job);
		free(job);
	}
	return NULL;
}

bool media_worker_start(MediaWorker** out, MediaCache* cache, MediaResultCallback callback, void* user_data) {
	if (!out) {
		return false;
	}
	MediaWorker* worker = calloc(1, sizeof *worker);
	if (!worker) {
		return false;
	}
	worker->cache = cache;
	worker->callback = callback;
	worker->user_data = user_data;
	pthread_mutex_init(&worker->lock, NULL);
	pthread_cond_init(&worker->cond, NULL);
	if (pthread_create(&worker->thread, NULL, worker_main, worker) != 0) {
		pthread_mutex_destroy(&worker->lock);
		pthread_cond_destroy(&worker->cond);
		free(worker);
		return false;
	}
	worker->started = true;
	*out = worker;
	return true;
}

void media_worker_stop(MediaWorker* worker) {
	if (!worker) {
		return;
	}
	pthread_mutex_lock(&worker->lock);
	worker->stop = true;
	pthread_cond_broadcast(&worker->cond);
	pthread_mutex_unlock(&worker->lock);
	if (worker->started) {
		pthread_join(worker->thread, NULL);
	}
	MediaJob* job = worker->head;
	while (job) {
		MediaJob* next = job->next;
		free(job);
		job = next;
	}
	pthread_mutex_destroy(&worker->lock);
	pthread_cond_destroy(&worker->cond);
	free(worker);
}

static bool enqueue(MediaWorker* worker, MediaJob* job) {
	if (!worker || !job) {
		return false;
	}
	pthread_mutex_lock(&worker->lock);
	if (worker->stop) {
		pthread_mutex_unlock(&worker->lock);
		free(job);
		return false;
	}
	if (worker->tail) {
		worker->tail->next = job;
	} else {
		worker->head = job;
	}
	worker->tail = job;
	pthread_cond_signal(&worker->cond);
	pthread_mutex_unlock(&worker->lock);
	return true;
}

static MediaJob* make_job(JobKind kind, const char* url, const char* path, const char* key,
                          int max_width, int max_height, bool animation) {
	MediaJob* job = calloc(1, sizeof *job);
	if (!job) {
		return NULL;
	}
	job->kind = kind;
	str_copy(job->url, sizeof job->url, url);
	str_copy(job->path, sizeof job->path, path);
	str_copy(job->key, sizeof job->key, key);
	str_copy(job->hint, sizeof job->hint, path ? path : url);
	job->max_width = max_width > 0 ? max_width : 720;
	job->max_height = max_height > 0 ? max_height : 720;
	job->animation = animation;
	return job;
}

bool media_worker_request_image(MediaWorker* worker, const char* url, const char* key,
                                int max_width, int max_height, bool allow_animation) {
	if (!url || !*url) {
		return false;
	}
	return enqueue(worker, make_job(JOB_IMAGE, url, NULL, key ? key : url, max_width, max_height,
	                                allow_animation));
}

bool media_worker_request_file(MediaWorker* worker, const char* path, const char* key,
                               int max_width, int max_height, bool allow_animation) {
	if (!path || !*path) {
		return false;
	}
	return enqueue(worker, make_job(JOB_IMAGE, NULL, path, key ? key : path, max_width, max_height,
	                                allow_animation));
}

bool media_worker_request_video_poster(MediaWorker* worker, const char* url, const char* path,
                                       const char* key, int max_width, int max_height) {
	if ((!url || !*url) && (!path || !*path)) {
		return false;
	}
	return enqueue(worker, make_job(JOB_VIDEO_POSTER, url, path, key ? key : (path ? path : url),
	                                max_width, max_height, false));
}
