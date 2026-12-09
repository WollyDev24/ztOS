#include "app.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <zrnui/platform.h>

#include "discord_parse.h"
#include "mock.h"
#include "net/http.h"
#include "ui/attachments.h"
#include "ui/chat.h"
#include "ui/context.h"
#include "ui/login.h"
#include "ui/main_pivot.h"
#include "ui/media_viewer.h"
#include "ui/picker.h"
#include "ui/video_page.h"
#include "ui/widgets.h"

typedef void* (*AppThreadFn)(void*);

/* Defined below; declared here so start_gateway can pass them without a
 * second, throwaway gateway connection. */
void app_gateway_event(const char* json, size_t len, void* user_data);
void app_gateway_state(GwState state, int close_code, void* user_data);
void* app_load_channel_thread(void* argument);

void app_options_default(AppOptions* options) {
	if (!options) {
		return;
	}
	memset(options, 0, sizeof *options);
	options->width = 1440;
	options->height = 2960;
	options->scale = 4.0f;
	options->start_page = APP_START_LOGIN;
	options->animations = true;
}

static void lock_queue(App* app) {
	pthread_mutex_lock(&app->queue_lock);
}

static void unlock_queue(App* app) {
	pthread_mutex_unlock(&app->queue_lock);
}

void app_push_event(App* app, AppEvent* event) {
	if (!app || !event) {
		return;
	}
	lock_queue(app);
	if (app->queue_tail) {
		app->queue_tail->next = event;
	} else {
		app->queue_head = event;
	}
	app->queue_tail = event;
	unlock_queue(app);
}

AppEvent* app_take_event(App* app) {
	if (!app) {
		return NULL;
	}
	lock_queue(app);
	AppEvent* event = app->queue_head;
	if (event) {
		app->queue_head = event->next;
		if (!app->queue_head) {
			app->queue_tail = NULL;
		}
		event->next = NULL;
	}
	unlock_queue(app);
	return event;
}

void app_event_free(AppEvent* event) {
	if (!event) {
		return;
	}
	free(event->text);
	free(event->key);
	if (event->media) {
		media_result_free(event->media);
	}
	message_free(&event->message);
	if (event->has_model) {
		model_free(&event->model);
	}
	if (event->has_channel) {
		channel_clear_messages(&event->channel);
	}
	free(event);
}

static AppEvent* new_event(AppEventKind kind) {
	AppEvent* event = calloc(1, sizeof *event);
	if (!event) {
		return NULL;
	}
	event->kind = kind;
	message_init(&event->message);
	model_init(&event->model);
	memset(&event->channel, 0, sizeof event->channel);
	return event;
}

static void push_toast(App* app, const char* text) {
	AppEvent* event = new_event(APP_EVENT_TOAST);
	if (!event) {
		return;
	}
	event->text = xstrdup(text ? text : "");
	app_push_event(app, event);
}

void app_toast(App* app, const char* text) {
	if (!app || !text) {
		return;
	}
	str_copy(app->status_line, sizeof app->status_line, text);
	widget_show_toast(app, text);
}

static void spawn(App* app, AppThreadFn function, void* argument) {
	if (!app) {
		free(argument);
		return;
	}
	pthread_mutex_lock(&app->net_lock);
	if (app->thread_count < (int)(sizeof app->threads / sizeof app->threads[0])) {
		if (pthread_create(&app->threads[app->thread_count], NULL, function, argument) == 0) {
			app->thread_count++;
			pthread_mutex_unlock(&app->net_lock);
			return;
		}
	}
	pthread_mutex_unlock(&app->net_lock);
	/* Too many sockets at once: run it inline rather than lose the work. */
	function(argument);
}

/* ------------------------------------------------------------------ */
/* Media                                                              */
/* ------------------------------------------------------------------ */

static void media_callback(MediaResult* result, void* user_data) {
	App* app = user_data;
	if (!app) {
		media_result_free(result);
		return;
	}
	AppEvent* event = new_event(APP_EVENT_MEDIA_READY);
	if (!event) {
		media_result_free(result);
		return;
	}
	event->media = result;
	app_push_event(app, event);
}

MediaSlot* app_media_slot(App* app, const char* key) {
	if (!app || !key) {
		return NULL;
	}
	for (int i = 0; i < ZTCORD_MEDIA_SLOTS; i++) {
		if (app->media[i].key[0] && strcmp(app->media[i].key, key) == 0) {
			app->media[i].used_at = now_ms();
			return &app->media[i];
		}
	}
	return NULL;
}

static void slot_clear(MediaSlot* slot) {
	if (!slot) {
		return;
	}
	image_data_free(&slot->image);
	anim_data_free(&slot->anim);
	memset(slot, 0, sizeof *slot);
}

static MediaSlot* media_slot_reserve(App* app, const char* key, const char* path) {
	MediaSlot* slot = &app->media[0];
	for (int i = 0; i < ZTCORD_MEDIA_SLOTS; i++) {
		if (!app->media[i].key[0]) {
			slot = &app->media[i];
			break;
		}
		if (app->media[i].used_at < slot->used_at) {
			slot = &app->media[i];
		}
	}
	if (slot->key[0]) {
		slot_clear(slot);
	}
	str_copy(slot->key, sizeof slot->key, key);
	str_copy(slot->path, sizeof slot->path, path ? path : "");
	slot->requested = true;
	slot->used_at = now_ms();
	return slot;
}

MediaSlot* app_media_get(App* app, const char* key, const char* path, const char* url,
                         int max_width, int max_height, bool animated) {
	if (!app || !key) {
		return NULL;
	}
	MediaSlot* slot = app_media_slot(app, key);
	if (slot) {
		return slot;
	}
	slot = media_slot_reserve(app, key, path);
	if (path && *path && file_exists(path)) {
		media_worker_request_file(app->worker, path, key, max_width, max_height, animated);
	} else if (url && *url) {
		media_worker_request_image(app->worker, url, key, max_width, max_height, animated);
	} else if (path && *path) {
		media_worker_request_file(app->worker, path, key, max_width, max_height, animated);
	}
	return slot;
}

MediaSlot* app_media_get_video_poster(App* app, const char* key, const char* path, const char* url,
                                      int max_width, int max_height) {
	if (!app || !key) {
		return NULL;
	}
	MediaSlot* slot = app_media_slot(app, key);
	if (slot) {
		return slot;
	}
	slot = media_slot_reserve(app, key, path);
	media_worker_request_video_poster(app->worker, url, path, key, max_width, max_height);
	return slot;
}

static void accept_media(App* app, MediaResult* result) {
	if (!app || !result) {
		return;
	}
	if (!result->ok) {
		MediaSlot* slot = app_media_slot(app, result->key);
		if (slot) {
			slot->failed = true;
		}
		if (result->error[0]) {
			app_toast(app, result->error);
		}
		return;
	}
	MediaSlot* slot = app_media_slot(app, result->key);
	if (!slot) {
		slot = &app->media[0];
		for (int i = 0; i < ZTCORD_MEDIA_SLOTS; i++) {
			if (!app->media[i].key[0]) {
				slot = &app->media[i];
				break;
			}
		}
		slot_clear(slot);
		str_copy(slot->key, sizeof slot->key, result->key);
	}
	image_data_free(&slot->image);
	anim_data_free(&slot->anim);
	slot->image = result->image;
	result->image.rgba = NULL;
	slot->anim = result->anim;
	result->anim.frames = NULL;
	slot->animated = result->kind == MEDIA_RESULT_ANIM;
	slot->failed = false;
	slot->requested = false;
	slot->used_at = now_ms();
	str_copy(slot->path, sizeof slot->path, result->path);
	app_refresh_current(app);
}

/* ------------------------------------------------------------------ */
/* Navigation                                                         */
/* ------------------------------------------------------------------ */

static void reset_frame(App* app, ZPageFactory factory) {
	if (!app || app->root == Z_INVALID_ID) {
		return;
	}
	context_close(app);
	Zid frame = Zframe_create();
	if (frame == Z_INVALID_ID) {
		return;
	}
	app->frame = frame;
	Zframe_set_transition(frame, Z_TRANSITION_TURNSTILE);
	Zroot_set_visual(app->root, frame);
	Zframe_navigate(frame, factory, app);
}

void app_show_login(App* app) {
	if (!app) {
		return;
	}
	reset_frame(app, page_login);
}

void app_show_main(App* app) {
	if (!app) {
		return;
	}
	context_close(app);
	if (app->frame == Z_INVALID_ID) {
		reset_frame(app, page_main);
		return;
	}
	ZPageFactory current = Zframe_get_current_source_page_type(app->frame);
	if (current == page_login) {
		reset_frame(app, page_main);
	} else if (current != page_main) {
		Zframe_navigate(app->frame, page_main, app);
	}
}

void app_show_channel(App* app, Channel* channel) {
	if (!app || !channel) {
		return;
	}
	context_close(app);
	str_copy(app->current_channel, sizeof app->current_channel, channel->id);
	str_copy(app->current_guild, sizeof app->current_guild, channel->guild_id);
	if (channel->kind == CHANNEL_DM || channel->kind == CHANNEL_GROUP_DM) {
		snprintf(app->current_title, sizeof app->current_title, "%s", channel_display_name(channel));
	} else {
		snprintf(app->current_title, sizeof app->current_title, "%s%s", channel_prefix(channel), channel_display_name(channel));
	}
	model_mark_read(&app->model, channel);
	app->scroll_chat_bottom = true;
	if (app->mock) {
		mock_seed_channel(app, channel);
	}
	if (!channel->messages_loaded && !app->mock && app->rest) {
		channel->loading = true;
	}
	Zframe_navigate(app->frame, page_chat, app);
	if (!app->mock && !channel->messages_loaded && app->rest) {
		typedef struct LoadJob {
			App* app;
			char channel_id[32];
		} LoadJob;
		LoadJob* job = calloc(1, sizeof *job);
		if (job) {
			job->app = app;
			str_copy(job->channel_id, sizeof job->channel_id, channel->id);
			spawn(app, app_load_channel_thread, job);
		}
	}
}

void app_show_media(App* app, const Attachment* attachment, const char* title) {
	if (!app || !attachment) {
		return;
	}
	context_close(app);
	app->viewing_attachment = *attachment;
	str_copy(app->viewing_title, sizeof app->viewing_title, title ? title : attachment->filename);
	Zframe_navigate(app->frame, page_media, app);
}

void app_show_video(App* app, const Attachment* attachment, const char* title) {
	if (!app || !attachment) {
		return;
	}
	context_close(app);
	app->viewing_attachment = *attachment;
	str_copy(app->viewing_title, sizeof app->viewing_title, title ? title : attachment->filename);
	Zframe_navigate(app->frame, page_video, app);
}

void app_show_picker(App* app) {
	if (!app) {
		return;
	}
	context_close(app);
	Zframe_navigate(app->frame, page_picker, app);
}

void app_back(App* app) {
	if (!app || app->frame == Z_INVALID_ID) {
		return;
	}
	context_close(app);
	if (!Zframe_go_back(app->frame)) {
		app_toast(app, "nothing to go back to");
	}
}

void app_refresh_current(App* app) {
	if (!app || app->frame == Z_INVALID_ID) {
		return;
	}
	Zid page = Zframe_get_page(app->frame);
	if (page == Z_INVALID_ID) {
		return;
	}
	ZPageFactory factory = Zframe_get_current_source_page_type(app->frame);
	if (factory == page_chat) {
		Zpage_set_content(page, chat_page_content(app));
	} else if (factory == page_main) {
		Zpage_set_content(page, main_page_content(app));
	} else if (factory == page_login) {
		Zpage_set_content(page, login_page_content(app));
	} else if (factory == page_media) {
		Zpage_set_content(page, media_page_content(app));
	} else if (factory == page_video) {
		Zpage_set_content(page, video_page_content(app));
	} else if (factory == page_picker) {
		Zpage_set_content(page, picker_page_content(app));
	}
}

/* The Back key: a toast goes first, then the message history, then the
 * system handler for popups and flyouts. */
bool app_handle_back(App* app) {
	if (!app) {
		return false;
	}
	if (widget_clear_toast(app)) {
		return true;
	}
	if (app->context_menu != Z_INVALID_ID) {
		context_close(app);
		return true;
	}
	if (app->frame != Z_INVALID_ID && Zframe_can_go_back(app->frame)) {
		return Zframe_go_back(app->frame);
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* Login and live data                                                */
/* ------------------------------------------------------------------ */

typedef struct LoginJob {
	App* app;
	char token[1024];
} LoginJob;

static void* login_thread(void* argument) {
	LoginJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->token);
	User user;
	char err[256] = "";
	AppEvent* event;
	if (rest_get_me(&rest, &user, err, sizeof err)) {
		event = new_event(APP_EVENT_LOGIN_OK);
		if (event) {
			event->user = user;
			event->text = xstrdup(job->token);
		}
	} else {
		event = new_event(APP_EVENT_LOGIN_FAILED);
		if (event) {
			event->text = xstrdup(err);
		}
	}
	rest_destroy(&rest);
	if (event) {
		app_push_event(job->app, event);
	}
	free(job);
	return NULL;
}

void app_login(App* app, const char* token) {
	if (!app) {
		return;
	}
	if (!token || !*token) {
		app_toast(app, "paste a Discord token first");
		return;
	}
	if (app->mock) {
		mock_populate(app);
		app_show_main(app);
		return;
	}
	if (!http_available()) {
		app_toast(app, "networking is unavailable on this build");
		return;
	}
	app->busy = true;
	LoginJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->token, sizeof job->token, token);
	str_copy(app->session.token, sizeof app->session.token, token);
	spawn(app, login_thread, job);
}

void app_logout(App* app) {
	if (!app) {
		return;
	}
	if (app->gateway) {
		gateway_stop(app->gateway);
		app->gateway = NULL;
	}
	if (app->rest) {
		rest_destroy(app->rest);
		free(app->rest);
		app->rest = NULL;
	}
	store_clear_session(&app->paths);
	session_clear(&app->session);
	model_free(&app->model);
	model_init(&app->model);
	app->ready = false;
	app->mock = false;
	app_show_login(app);
}

typedef struct RefreshJob {
	App* app;
	char token[1024];
} RefreshJob;

static void merge_model(Model* dst, Model* src) {
	if (!dst || !src) {
		return;
	}
	if (src->me.id[0]) {
		dst->me = src->me;
	}
	for (int i = 0; i < src->guild_count; i++) {
		Guild* from = &src->guilds[i];
		Guild* to = model_find_guild(dst, from->id);
		if (!to) {
			to = model_add_guild(dst, from->id, from->name);
		}
		if (to) {
			str_copy(to->name, sizeof to->name, from->name);
		}
	}
	for (int i = 0; i < src->dm_count; i++) {
		Channel* from = &src->dms[i];
		Channel* to = model_find_dm(dst, from->id);
		if (!to) {
			to = model_add_dm(dst, from->id, from->name, from->kind);
		}
		if (to) {
			if (from->name[0]) {
				str_copy(to->name, sizeof to->name, from->name);
			}
			if (from->dm_user.id[0]) {
				to->dm_user = from->dm_user;
			}
			to->kind = from->kind;
			to->is_group_dm = from->is_group_dm;
		}
	}
	dst->ready = dst->ready || src->ready;
	model_recount(dst);
}

static void* refresh_thread(void* argument) {
	RefreshJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->token);
	Model next;
	model_init(&next);
	char err[256] = "";
	User me;
	bool ok = rest_get_me(&rest, &me, err, sizeof err);
	if (ok) {
		next.me = me;
		next.ready = true;
		ok = rest_get_guilds(&rest, &next, err, sizeof err) &&
		     rest_get_dms(&rest, &next, err, sizeof err);
	}
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_REFRESH : APP_EVENT_REST_FAILED);
	if (event) {
		if (ok) {
			event->model = next;
			event->has_model = true;
			memset(&next, 0, sizeof next);
		} else {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	model_free(&next);
	free(job);
	return NULL;
}

static void start_refresh(App* app) {
	if (!app || !app->session.token[0]) {
		return;
	}
	RefreshJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->token, sizeof job->token, app->session.token);
	spawn(app, refresh_thread, job);
}

static void start_gateway(App* app) {
	if (!app || !app->session.token[0] || app->mock) {
		return;
	}
	if (app->gateway) {
		return;
	}
	app->gateway = gateway_start(app->session.token, app_gateway_event, app_gateway_state, app);
}

/* ------------------------------------------------------------------ */
/* Sending                                                            */
/* ------------------------------------------------------------------ */

typedef struct SendJob {
	App* app;
	char channel_id[32];
	char content[4096];
	char reply_to[32];
	char nonce[64];
} SendJob;

static void* send_thread(void* argument) {
	SendJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->app->session.token);
	Channel channel;
	memset(&channel, 0, sizeof channel);
	str_copy(channel.id, sizeof channel.id, job->channel_id);
	Message message;
	message_init(&message);
	char err[256] = "";
	const bool ok = rest_send_message(&rest, &channel, job->content, job->reply_to[0] ? job->reply_to : NULL,
	                                  job->nonce, &message, err, sizeof err);
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_SENT : APP_EVENT_REST_FAILED);
	if (event) {
		if (ok) {
			event->message = message;
			message_init(&message);
			event->key = xstrdup(job->nonce);
		} else {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	message_free(&message);
	free(job);
	return NULL;
}

void app_send(App* app, const char* content) {
	if (!app || !content) {
		return;
	}
	Channel* channel = app_channel(app);
	if (!channel) {
		app_toast(app, "open a channel first");
		return;
	}
	char text[4096];
	str_copy(text, sizeof text, content);
	str_trim(text);
	if (!text[0] && !app->has_reply) {
		return;
	}
	char nonce[64];
	snprintf(nonce, sizeof nonce, "%llu%ld", (unsigned long long)now_ms(), (long)getpid());
	Message optimistic;
	message_init(&optimistic);
	str_copy(optimistic.id, sizeof optimistic.id, nonce);
	str_copy(optimistic.channel_id, sizeof optimistic.channel_id, channel->id);
	optimistic.author = app->model.me;
	str_copy(optimistic.content, sizeof optimistic.content, text);
	optimistic.timestamp_ms = now_ms();
	optimistic.own = true;
	optimistic.pending = true;
	if (app->has_reply && app->reply_to.id[0]) {
		str_copy(optimistic.referenced_id, sizeof optimistic.referenced_id, app->reply_to.id);
		str_copy(optimistic.referenced_author, sizeof optimistic.referenced_author, user_display_name(&app->reply_to.author));
		snprintf(optimistic.referenced_preview, sizeof optimistic.referenced_preview, "%.*s", 160, app->reply_to.content);
	}
	channel_append_message(channel, &optimistic);
	message_free(&optimistic);
	app_clear_reply(app);
	app->scroll_chat_bottom = true;
	if (app->mock) {
		Message* last = &channel->messages[channel->message_count - 1];
		last->pending = false;
		last->own = true;
		app_toast(app, "sent (demo)");
		AppEvent* refresh = new_event(APP_EVENT_REFRESH);
		if (refresh) {
			app_push_event(app, refresh);
		}
		return;
	}
	if (!app->rest) {
		app_toast(app, "not connected");
		return;
	}
	SendJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->channel_id, sizeof job->channel_id, channel->id);
	str_copy(job->content, sizeof job->content, text);
	if (app->has_reply) {
		str_copy(job->reply_to, sizeof job->reply_to, app->reply_to.id);
	}
	str_copy(job->nonce, sizeof job->nonce, nonce);
	spawn(app, send_thread, job);
	AppEvent* refresh = new_event(APP_EVENT_REFRESH);
	if (refresh) {
		app_push_event(app, refresh);
	}
}

typedef struct UploadJob {
	App* app;
	char channel_id[32];
	char content[2048];
	char path[PATH_MAX];
	char filename[256];
} UploadJob;

static void* upload_thread(void* argument) {
	UploadJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->app->session.token);
	Channel channel;
	memset(&channel, 0, sizeof channel);
	str_copy(channel.id, sizeof channel.id, job->channel_id);
	Message message;
	message_init(&message);
	char err[256] = "";
	const bool ok = rest_upload(&rest, &channel, job->content, job->path, job->filename, &message, err, sizeof err);
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_UPLOADED : APP_EVENT_UPLOAD_FAILED);
	if (event) {
		if (ok) {
			event->message = message;
			message_init(&message);
		} else {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	message_free(&message);
	free(job);
	return NULL;
}

void app_attach(App* app, const char* path) {
	if (!app || !path) {
		return;
	}
	Channel* channel = app_channel(app);
	if (!channel) {
		app_toast(app, "open a channel first");
		return;
	}
	if (app->mock) {
		Message message;
		message_init(&message);
		char id[64];
		snprintf(id, sizeof id, "%llu", (unsigned long long)now_ms());
		str_copy(message.id, sizeof message.id, id);
		str_copy(message.channel_id, sizeof message.channel_id, channel->id);
		message.author = app->model.me;
		message.timestamp_ms = now_ms();
		message.own = true;
		Attachment* attachment = message_add_attachment(&message);
		if (attachment) {
			str_copy(attachment->filename, sizeof attachment->filename, basename_ptr(path));
			str_copy(attachment->local_path, sizeof attachment->local_path, path);
			attachment->is_image = is_image_path(path);
			attachment->is_gif = is_gif_path(path);
			attachment->is_video = is_video_path(path);
		}
		channel_append_message(channel, &message);
		message_free(&message);
		app->scroll_chat_bottom = true;
		app_toast(app, "attached (demo)");
		AppEvent* refresh = new_event(APP_EVENT_REFRESH);
		if (refresh) {
			app_push_event(app, refresh);
		}
		return;
	}
	if (!app->rest) {
		app_toast(app, "not connected");
		return;
	}
	UploadJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->channel_id, sizeof job->channel_id, channel->id);
	str_copy(job->content, sizeof job->content, "");
	str_copy(job->path, sizeof job->path, path);
	str_copy(job->filename, sizeof job->filename, basename_ptr(path));
	app_toast(app, "uploading...");
	spawn(app, upload_thread, job);
}

void app_reply(App* app, const Message* message) {
	if (!app || !message) {
		return;
	}
	app->reply_to = *message;
	app->has_reply = true;
	app_toast(app, "reply set");
	AppEvent* refresh = new_event(APP_EVENT_REFRESH);
	if (refresh) {
		app_push_event(app, refresh);
	}
}

void app_clear_reply(App* app) {
	if (app) {
		app->has_reply = false;
		memset(&app->reply_to, 0, sizeof app->reply_to);
	}
}

typedef struct MessageJob {
	App* app;
	char channel_id[32];
	char message_id[32];
	char text[1024];
} MessageJob;

static void* delete_thread(void* argument) {
	MessageJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->app->session.token);
	char err[256] = "";
	const bool ok = rest_delete_message(&rest, job->channel_id, job->message_id, err, sizeof err);
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_DELETED : APP_EVENT_REST_FAILED);
	if (event) {
		if (ok) {
			event->key = xstrdup(job->message_id);
			str_copy(event->channel.id, sizeof event->channel.id, job->channel_id);
		} else {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	free(job);
	return NULL;
}

void app_delete_message(App* app, const Message* message) {
	if (!app || !message) {
		return;
	}
	if (app->mock) {
		discord_apply_message_delete(&app->model, message->channel_id, message->id);
		app_toast(app, "deleted (demo)");
		AppEvent* refresh = new_event(APP_EVENT_REFRESH);
		if (refresh) {
			app_push_event(app, refresh);
		}
		return;
	}
	if (!app->rest) {
		return;
	}
	MessageJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->channel_id, sizeof job->channel_id, message->channel_id);
	str_copy(job->message_id, sizeof job->message_id, message->id);
	spawn(app, delete_thread, job);
}

static void* react_thread(void* argument) {
	MessageJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->app->session.token);
	char err[256] = "";
	const bool ok = rest_add_reaction(&rest, job->channel_id, job->message_id, job->text, err, sizeof err);
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_REFRESH : APP_EVENT_REST_FAILED);
	if (event) {
		if (!ok) {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	free(job);
	return NULL;
}

void app_react(App* app, const Message* message, const char* emoji) {
	if (!app || !message || !emoji) {
		return;
	}
	if (app->mock) {
		Message* found = channel_find_message(app_channel(app), message->id);
		if (found) {
			Reaction* reaction = message_add_reaction(found);
			if (reaction) {
				str_copy(reaction->emoji, sizeof reaction->emoji, emoji);
				reaction->count = 1;
				reaction->me = true;
			}
		}
		app_toast(app, "reacted (demo)");
		AppEvent* refresh = new_event(APP_EVENT_REFRESH);
		if (refresh) {
			app_push_event(app, refresh);
		}
		return;
	}
	if (!app->rest) {
		return;
	}
	MessageJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->channel_id, sizeof job->channel_id, message->channel_id);
	str_copy(job->message_id, sizeof job->message_id, message->id);
	str_copy(job->text, sizeof job->text, emoji);
	spawn(app, react_thread, job);
}

typedef struct DownloadJob {
	App* app;
	char url[1024];
	char filename[256];
} DownloadJob;

static void* download_thread(void* argument) {
	DownloadJob* job = argument;
	const char* home = getenv("HOME");
	char dir[PATH_MAX];
	path_join(dir, sizeof dir, home ? home : ".", "Downloads");
	mkdir_p(dir, 0700);
	char target[PATH_MAX];
	char safe[256];
	sanitize_filename(job->filename, safe, sizeof safe);
	path_join(target, sizeof target, dir, safe);
	char err[256] = "";
	const bool ok = http_download_to_file(job->url, NULL, target, 200u * 1024u * 1024u, err, sizeof err);
	AppEvent* event = new_event(APP_EVENT_TOAST);
	if (event) {
		char text[512];
		if (ok) {
			snprintf(text, sizeof text, "saved to %s", target);
		} else {
			snprintf(text, sizeof text, "download failed: %s", err);
		}
		event->text = xstrdup(text);
		app_push_event(job->app, event);
	}
	free(job);
	return NULL;
}

void app_download_attachment(App* app, const Attachment* attachment) {
	if (!app || !attachment) {
		return;
	}
	if (attachment->local_path[0]) {
		app_toast(app, "already in the media cache");
		return;
	}
	if (!attachment->url[0]) {
		app_toast(app, "nothing to download");
		return;
	}
	DownloadJob* job = calloc(1, sizeof *job);
	if (!job) {
		return;
	}
	job->app = app;
	str_copy(job->url, sizeof job->url, attachment->url);
	str_copy(job->filename, sizeof job->filename, attachment->filename);
	app_toast(app, "downloading...");
	spawn(app, download_thread, job);
}

void app_copy_text(App* app, const char* text) {
	if (!app) {
		return;
	}
	app_toast(app, text && *text ? "copied to the clipboard" : "nothing to copy");
}

void app_open_attachment(App* app, const Message* message, const Attachment* attachment) {
	if (!app || !attachment) {
		return;
	}
	char title[180];
	if (message) {
		snprintf(title, sizeof title, "%s - %s", user_display_name(&message->author), attachment->filename);
	} else {
		snprintf(title, sizeof title, "%s", attachment->filename);
	}
	if (attachment->is_video) {
		app_show_video(app, attachment, title);
	} else if (attachment->is_image || attachment->is_gif || attachment->is_animated_webp) {
		app_show_media(app, attachment, title);
	} else {
		app_download_attachment(app, attachment);
	}
}

Channel* app_channel(App* app) {
	if (!app || !app->current_channel[0]) {
		return NULL;
	}
	Guild* guild = NULL;
	return model_find_channel(&app->model, app->current_channel, &guild);
}

Guild* app_guild(App* app) {
	if (!app) {
		return NULL;
	}
	return model_find_guild(&app->model, app->current_guild);
}

Model* app_model(App* app) {
	return app ? &app->model : NULL;
}

Zid app_frame(App* app) {
	return app ? app->frame : Z_INVALID_ID;
}

Zid app_root(App* app) {
	return app ? app->root : Z_INVALID_ID;
}

bool app_is_mock(const App* app) {
	return app && app->mock;
}

/* ------------------------------------------------------------------ */
/* Gateway callbacks                                                  */
/* ------------------------------------------------------------------ */

void app_gateway_event(const char* json, size_t len, void* user_data) {
	App* app = user_data;
	if (!app || !json) {
		return;
	}
	AppEvent* event = new_event(APP_EVENT_GATEWAY_JSON);
	if (!event) {
		return;
	}
	event->text = xstrndup(json, len);
	app_push_event(app, event);
}

void app_gateway_state(GwState state, int close_code, void* user_data) {
	App* app = user_data;
	if (!app) {
		return;
	}
	AppEvent* event = new_event(APP_EVENT_GATEWAY_STATE);
	if (!event) {
		return;
	}
	event->code = (long)state;
	event->message.timestamp_ms = (uint64_t)close_code;
	app_push_event(app, event);
}

static void handle_gateway_json(App* app, const char* json) {
	DiscordDispatch dispatch;
	if (!discord_parse_dispatch(json, &dispatch)) {
		return;
	}
	if (!strcmp(dispatch.type, "READY")) {
		discord_apply_ready(&app->model, dispatch.root);
		if (dispatch.has_user) {
			app->model.me = dispatch.user;
			app->session.valid = true;
			str_copy(app->session.user_id, sizeof app->session.user_id, dispatch.user.id);
			str_copy(app->session.username, sizeof app->session.username, dispatch.user.name);
			str_copy(app->session.global_name, sizeof app->session.global_name, dispatch.user.global_name);
			store_save_session(&app->paths, &app->session);
		}
		app->ready = true;
		app_refresh_current(app);
		start_refresh(app);
	} else if (!strcmp(dispatch.type, "MESSAGE_CREATE") || !strcmp(dispatch.type, "MESSAGE_UPDATE")) {
		if (dispatch.has_message) {
			if (strcmp(dispatch.message.author.id, app->model.me.id) == 0) {
				dispatch.message.own = true;
			}
			discord_apply_message(&app->model, &dispatch.message);
			if (strcmp(dispatch.message.channel_id, app->current_channel) == 0) {
				AppEvent* refresh = new_event(APP_EVENT_REFRESH);
				if (refresh) {
					app_push_event(app, refresh);
				}
			} else if (!dispatch.message.own) {
				Guild* guild = NULL;
				Channel* channel = model_find_channel(&app->model, dispatch.message.channel_id, &guild);
				char text[192];
				snprintf(text, sizeof text, "%s in %s", user_display_name(&dispatch.message.author),
				         channel ? channel_display_name(channel) : "another channel");
				push_toast(app, text);
			}
		}
	} else if (!strcmp(dispatch.type, "MESSAGE_DELETE")) {
		discord_apply_message_delete(&app->model, dispatch.channel_id, dispatch.message_id);
		if (strcmp(dispatch.channel_id, app->current_channel) == 0) {
			AppEvent* refresh = new_event(APP_EVENT_REFRESH);
			if (refresh) {
				app_push_event(app, refresh);
			}
		}
	} else if (!strcmp(dispatch.type, "GUILD_CREATE")) {
		const json_t* data = json_object_get(dispatch.root, "d");
		if (json_is_object(data)) {
			const char* id = json_string_value(json_object_get(data, "id"));
			const char* name = json_string_value(json_object_get(data, "name"));
			if (id) {
				Guild* guild = model_find_guild(&app->model, id);
				if (!guild) {
					guild = model_add_guild(&app->model, id, name ? name : "server");
				}
				if (guild && name) {
					str_copy(guild->name, sizeof guild->name, name);
				}
			}
		}
	} else if (!strcmp(dispatch.type, "CHANNEL_CREATE")) {
		const json_t* data = json_object_get(dispatch.root, "d");
		if (json_is_object(data)) {
			const char* id = json_string_value(json_object_get(data, "id"));
			const char* guild_id = json_string_value(json_object_get(data, "guild_id"));
			const char* name = json_string_value(json_object_get(data, "name"));
			if (id && guild_id) {
				Guild* guild = model_find_guild(&app->model, guild_id);
				if (guild) {
					bool exists = false;
					for (int i = 0; i < guild->channel_count; i++) {
						if (strcmp(guild->channels[i].id, id) == 0) {
							exists = true;
							break;
						}
					}
					if (!exists) {
						guild_add_channel(guild, id, name ? name : "channel",
						                  json_integer_value(json_object_get(data, "type")) == 5 ? CHANNEL_ANNOUNCEMENT : CHANNEL_TEXT);
					}
				}
			}
		}
	} else if (!strcmp(dispatch.type, "TYPING_START")) {
		const json_t* data = json_object_get(dispatch.root, "d");
		const char* guild_id = json_is_object(data) ? json_string_value(json_object_get(data, "guild_id")) : NULL;
		(void)guild_id;
	}
	discord_dispatch_free(&dispatch);
}

/* ------------------------------------------------------------------ */
/* Channel loading                                                    */
/* ------------------------------------------------------------------ */

void* app_load_channel_thread(void* argument) {
	typedef struct LoadJob {
		App* app;
		char channel_id[32];
	} LoadJob;
	LoadJob* job = argument;
	DiscordRest rest;
	rest_init(&rest, job->app->session.token);
	Channel channel;
	memset(&channel, 0, sizeof channel);
	str_copy(channel.id, sizeof channel.id, job->channel_id);
	char err[256] = "";
	const bool ok = rest_get_messages(&rest, &channel, NULL, 50, err, sizeof err);
	rest_destroy(&rest);
	AppEvent* event = new_event(ok ? APP_EVENT_REFRESH : APP_EVENT_REST_FAILED);
	if (event) {
		if (ok) {
			event->channel = channel;
			event->has_channel = true;
			memset(&channel, 0, sizeof channel);
		} else {
			event->text = xstrdup(err);
		}
		app_push_event(job->app, event);
	}
	channel_clear_messages(&channel);
	free(job);
	return NULL;
}

static void merge_channel(App* app, Channel* from) {
	if (!app || !from) {
		return;
	}
	Guild* guild = NULL;
	Channel* to = model_find_channel(&app->model, from->id, &guild);
	if (!to) {
		return;
	}
	for (int i = 0; i < from->message_count; i++) {
		if (!channel_find_message(to, from->messages[i].id)) {
			channel_append_message(to, &from->messages[i]);
		}
	}
	to->messages_loaded = true;
	to->at_end = from->at_end;
	to->loading = false;
}

/* ------------------------------------------------------------------ */
/* Events                                                             */
/* ------------------------------------------------------------------ */

static void handle_event(App* app, AppEvent* event) {
	switch (event->kind) {
		case APP_EVENT_GATEWAY_JSON:
			if (event->text) {
				handle_gateway_json(app, event->text);
			}
			break;
		case APP_EVENT_GATEWAY_STATE: {
			GwState state = (GwState)event->code;
			if (state == GW_STATE_READY) {
				str_copy(app->status_line, sizeof app->status_line, "connected");
			} else if (state == GW_STATE_RECONNECTING) {
				str_copy(app->status_line, sizeof app->status_line, "reconnecting");
			} else if (state == GW_STATE_CLOSED) {
				app_toast(app, "gateway closed");
			}
			break;
		}
		case APP_EVENT_MEDIA_READY:
			accept_media(app, event->media);
			event->media = NULL;
			break;
		case APP_EVENT_LOGIN_OK:
			if (event->text) {
				str_copy(app->session.token, sizeof app->session.token, event->text);
				app->session.valid = true;
				str_copy(app->session.user_id, sizeof app->session.user_id, event->user.id);
				str_copy(app->session.username, sizeof app->session.username, event->user.name);
				str_copy(app->session.global_name, sizeof app->session.global_name, event->user.global_name);
				str_copy(app->session.avatar, sizeof app->session.avatar, event->user.avatar);
				store_save_session(&app->paths, &app->session);
				app->model.me = event->user;
				app->model.ready = true;
				if (!app->rest) {
					app->rest = calloc(1, sizeof(DiscordRest));
					if (app->rest) {
						rest_init(app->rest, app->session.token);
					}
				}
				start_gateway(app);
				start_refresh(app);
				app->busy = false;
				app_show_main(app);
				app_toast(app, "signed in");
			}
			break;
		case APP_EVENT_LOGIN_FAILED:
			app->busy = false;
			app_toast(app, event->text ? event->text : "sign in failed");
			app_refresh_current(app);
			break;
		case APP_EVENT_REFRESH:
			if (event->has_model) {
				merge_model(&app->model, &event->model);
			}
			if (event->has_channel) {
				merge_channel(app, &event->channel);
			}
			app_refresh_current(app);
			break;
		case APP_EVENT_REST_FAILED:
		case APP_EVENT_UPLOAD_FAILED:
			app_toast(app, event->text ? event->text : "Discord request failed");
			break;
		case APP_EVENT_SENT:
			{
				Channel* channel = app_channel(app);
				if (channel && event->key) {
					if (event->message.id[0]) {
						channel_replace_pending(channel, event->key, &event->message);
					}
				}
			}
			app->scroll_chat_bottom = true;
			app_refresh_current(app);
			break;
		case APP_EVENT_UPLOADED:
			if (event->message.id[0]) {
				discord_apply_message(&app->model, &event->message);
			}
			app_refresh_current(app);
			break;
		case APP_EVENT_DELETED:
			if (event->key && event->channel.id[0]) {
				discord_apply_message_delete(&app->model, event->channel.id, event->key);
			}
			app_refresh_current(app);
			break;
		case APP_EVENT_TOAST:
			if (event->text) {
				app_toast(app, event->text);
			}
			break;
		default:
			break;
	}
}

void app_drain(App* app) {
	if (!app) {
		return;
	}
	AppEvent* event;
	while ((event = app_take_event(app)) != NULL) {
		handle_event(app, event);
		app_event_free(event);
	}
}

void app_tick(App* app, float delta_ms) {
	if (!app) {
		return;
	}
	app_drain(app);
	if (app->toast_until_ms && now_ms() >= app->toast_until_ms) {
		widget_clear_toast(app);
	}
	if (app->scroll_chat_bottom && app->frame != Z_INVALID_ID &&
	    Zframe_get_current_source_page_type(app->frame) == page_chat) {
		Zid scroll = Zelement_find_name(app->frame, "chat-scroll");
		if (scroll != Z_INVALID_ID) {
			Zroot_update_layout(app->root);
			const double extent = Zscroll_viewer_get_extent_height(scroll);
			Zscroll_viewer_scroll_to_vertical_offset(scroll, extent);
		}
		app->scroll_chat_bottom = false;
	}
	media_page_tick(app, delta_ms);
	video_page_tick(app, delta_ms);
}

/* ------------------------------------------------------------------ */
/* Life cycle                                                         */
/* ------------------------------------------------------------------ */

static bool file_readable(const char* path) {
	return path && *path && access(path, R_OK) == 0;
}

/* zrnui can only learn the theme colors from a theme.ini. Look for ours next
 * to the binary first (the build tree and a staged package), then in the
 * installed data directory, and let ZTCORD_THEME override both. */
static const char* app_theme_file(char* buffer, size_t capacity) {
	const char* explicit_path = getenv("ZTCORD_THEME");
	if (file_readable(explicit_path)) {
		return explicit_path;
	}
	char directory[PATH_MAX];
	const ssize_t length = readlink("/proc/self/exe", directory, sizeof directory - 1);
	if (length <= 0) {
		return NULL;
	}
	directory[length] = '\0';
	char* slash = strrchr(directory, '/');
	if (!slash) {
		return NULL;
	}
	*slash = '\0';
	static const char* const candidates[] = {
		"theme.ini",
		"../share/ztcord/theme.ini",
	};
	for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
		const int written = snprintf(buffer, capacity, "%s/%s", directory, candidates[i]);
		if (written > 0 && (size_t)written < capacity && file_readable(buffer)) {
			return buffer;
		}
	}
	return NULL;
}

bool app_init(App* app, const AppOptions* options, char* err, size_t err_cap) {
	if (!app) {
		return false;
	}
	AppOptions defaults;
	app_options_default(&defaults);
	const AppOptions* opts = options ? options : &defaults;
	memset(app, 0, sizeof *app);
	app->root = Z_INVALID_ID;
	app->frame = Z_INVALID_ID;
	app->toast_box = Z_INVALID_ID;
	app->toast_text = Z_INVALID_ID;
	app->viewer_image = Z_INVALID_ID;
	app->context_menu = Z_INVALID_ID;
	app->mock = opts->mock;
	app->headless = opts->headless;
	app->ui_scale = opts->scale > 0 ? opts->scale : 1.0f;
	app->width = opts->width > 0 ? opts->width : 1440;
	app->height = opts->height > 0 ? opts->height : 2960;
	pthread_mutex_init(&app->queue_lock, NULL);
	pthread_mutex_init(&app->net_lock, NULL);
	model_init(&app->model);
	rl_init(&app->limiter);

	if (!store_init(&app->paths, err, err_cap)) {
		return false;
	}
	if (!cache_init(&app->cache, app->paths.media_dir, 250u * 1024u * 1024u)) {
		snprintf(err, err_cap, "cannot open the media cache");
		return false;
	}
	if (!media_worker_start(&app->worker, &app->cache, media_callback, app)) {
		snprintf(err, err_cap, "cannot start the media worker");
		return false;
	}
	http_global_init();

	if (app->mock) {
		mock_populate(app);
	} else {
		store_load_session(&app->paths, &app->session);
		if (app->session.valid && opts->start_page != APP_START_LOGIN) {
			app->rest = calloc(1, sizeof(DiscordRest));
			if (app->rest) {
				rest_init(app->rest, app->session.token);
			}
			app->model.me.id[0] = '\0';
			str_copy(app->model.me.id, sizeof app->model.me.id, app->session.user_id);
			str_copy(app->model.me.name, sizeof app->model.me.name, app->session.username);
			str_copy(app->model.me.global_name, sizeof app->model.me.global_name, app->session.global_name);
			app->model.me.presence = PRESENCE_ONLINE;
			app->ready = true;
		}
	}

	/* Start zrnui ourselves so the OLED theme overrides in theme.ini are in
	 * place before the root reads its dark dictionary. Zroot_create takes its
	 * own Zinit; the Zshutdown after it gives this one back. */
	ZConfig config;
	Zconfig_from_environment(&config);
	if (!config.theme_file || !*config.theme_file) {
		char theme_path[PATH_MAX];
		const char* theme = app_theme_file(theme_path, sizeof theme_path);
		if (theme) {
			config.theme_file = theme;
		}
	}
	if (!Zinit_ex(&config)) {
		snprintf(err, err_cap, "cannot start zrnui: %s", Zget_error_message());
		return false;
	}
	app->root = Zroot_create();
	if (app->root == Z_INVALID_ID) {
		Zshutdown();
		snprintf(err, err_cap, "cannot create the zrnui root: %s", Zget_error_message());
		return false;
	}
	Zshutdown();
	Zroot_set_size(app->root, app->width, app->height);
	Zroot_set_scale(app->root, app->ui_scale);
	Zroot_set_density(app->root, 1.0f);
	theme_apply(app->root);
	Zroot_set_animations(app->root, opts->animations ? Z_ANIMATIONS_ON : Z_ANIMATIONS_OFF);

	app->frame = Zframe_create();
	Zframe_set_transition(app->frame, Z_TRANSITION_TURNSTILE);
	Zroot_set_visual(app->root, app->frame);

	bool show_main = app->mock || (app->session.valid && opts->start_page != APP_START_LOGIN);
	if (opts->start_page == APP_START_MAIN) {
		show_main = true;
	}
	if (show_main) {
		Zframe_navigate(app->frame, page_main, app);
		if (!app->mock && app->session.valid) {
			start_gateway(app);
			start_refresh(app);
		}
	} else {
		Zframe_navigate(app->frame, page_login, app);
	}

	if (opts->start_channel && opts->start_channel[0]) {
		Guild* guild = NULL;
		Channel* channel = model_find_channel(&app->model, opts->start_channel, &guild);
		if (channel) {
			app_show_channel(app, channel);
		}
	}
	return true;
}

void app_destroy(App* app) {
	if (!app) {
		return;
	}
	app->shutting_down = true;
	if (app->gateway) {
		gateway_stop(app->gateway);
		app->gateway = NULL;
	}
	if (app->worker) {
		media_worker_stop(app->worker);
		app->worker = NULL;
	}
	pthread_mutex_lock(&app->net_lock);
	for (int i = 0; i < app->thread_count; i++) {
		pthread_join(app->threads[i], NULL);
	}
	app->thread_count = 0;
	pthread_mutex_unlock(&app->net_lock);
	for (int i = 0; i < ZTCORD_MEDIA_SLOTS; i++) {
		slot_clear(&app->media[i]);
	}
	if (app->viewer_clip) {
		video_close(app->viewer_clip);
		app->viewer_clip = NULL;
	}
	if (app->context_menu != Z_INVALID_ID) {
		Zelement_destroy(app->context_menu);
		app->context_menu = Z_INVALID_ID;
	}
	picker_free(&app->picker);
	if (app->rest) {
		rest_destroy(app->rest);
		free(app->rest);
		app->rest = NULL;
	}
	AppEvent* event;
	while ((event = app_take_event(app)) != NULL) {
		app_event_free(event);
	}
	pthread_mutex_destroy(&app->queue_lock);
	pthread_mutex_destroy(&app->net_lock);
	model_free(&app->model);
	cache_destroy(&app->cache);
	if (app->root != Z_INVALID_ID) {
		Zroot_destroy(app->root);
		app->root = Z_INVALID_ID;
		app->frame = Z_INVALID_ID;
	}
}
