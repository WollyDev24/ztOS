#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include <zrnui/controls.h>
#include <zrnui/host.h>

#include "media/cache.h"
#include "media/image.h"
#include "media/picker.h"
#include "media/video.h"
#include "media/worker.h"
#include "model.h"
#include "net/gateway.h"
#include "net/rate_limit.h"
#include "net/rest.h"
#include "store.h"
#include "theme.h"
#include "util.h"

#define ZTCORD_DESIGN_WIDTH 360.0f
#define ZTCORD_DESIGN_HEIGHT 740.0f
#define ZTCORD_SIDE_MARGIN 18.0f
#define ZTCORD_MEDIA_SLOTS 48

typedef struct MediaSlot {
	char key[96];
	char path[PATH_MAX];
	ImageData image;
	AnimData anim;
	bool animated;
	bool failed;
	bool requested;
	uint64_t used_at;
} MediaSlot;

typedef enum AppEventKind {
	APP_EVENT_GATEWAY_JSON = 1,
	APP_EVENT_GATEWAY_STATE,
	APP_EVENT_MEDIA_READY,
	APP_EVENT_LOGIN_OK,
	APP_EVENT_LOGIN_FAILED,
	APP_EVENT_REST_FAILED,
	APP_EVENT_SENT,
	APP_EVENT_UPLOADED,
	APP_EVENT_UPLOAD_FAILED,
	APP_EVENT_DELETED,
	APP_EVENT_TOAST,
	APP_EVENT_REFRESH
} AppEventKind;

typedef struct AppEvent {
	AppEventKind kind;
	char* text;
	char* key;
	MediaResult* media;
	Message message;
	User user;
	Model model;
	bool has_model;
	Channel channel;
	bool has_channel;
	long code;
	struct AppEvent* next;
} AppEvent;

typedef enum AppStartPage {
	APP_START_LOGIN = 0,
	APP_START_MAIN,
	APP_START_CHANNEL
} AppStartPage;

typedef struct AppOptions {
	bool mock;
	bool headless;
	bool animations;
	int width;
	int height;
	float scale;
	const char* start_channel;
	AppStartPage start_page;
} AppOptions;

typedef struct App {
	Zid root;
	Zid frame;
	Zid toast_text;
	Zid toast_box;

	ZtPaths paths;
	Session session;
	Model model;
	MediaCache cache;
	RateLimiter limiter;
	MediaWorker* worker;
	Gateway* gateway;
	DiscordRest* rest;

	bool mock;
	bool headless;
	bool ready;
	bool busy;
	bool shutting_down;
	float ui_scale;
	int width;
	int height;

	char current_channel[32];
	char current_guild[32];
	char current_title[128];
	char status_line[160];
	uint64_t toast_until_ms;
	bool scroll_chat_bottom;
	int main_tab;

	Attachment viewing_attachment;
	char viewing_title[180];
	char viewer_key[96];
	char viewer_path[PATH_MAX];
	Zid viewer_image;
	bool viewer_anim;
	bool viewer_playing;
	int viewer_frame;
	uint64_t viewer_next_ms;
	VideoClip* viewer_clip;
	double viewer_video_position;

	MediaPicker picker;
	bool picker_loaded;

	Message reply_to;
	bool has_reply;
	char draft[4096];
	Zid context_menu;

	MediaSlot media[ZTCORD_MEDIA_SLOTS];

	pthread_mutex_t queue_lock;
	AppEvent* queue_head;
	AppEvent* queue_tail;

	pthread_mutex_t net_lock;
	pthread_t threads[24];
	int thread_count;
} App;

void app_options_default(AppOptions* options);

bool app_init(App* app, const AppOptions* options, char* err, size_t err_cap);
void app_destroy(App* app);

void app_show_login(App* app);
void app_show_main(App* app);
void app_show_channel(App* app, Channel* channel);
void app_show_media(App* app, const Attachment* attachment, const char* title);
void app_show_video(App* app, const Attachment* attachment, const char* title);
void app_show_picker(App* app);
void app_back(App* app);

void app_login(App* app, const char* token);
void app_logout(App* app);
void app_send(App* app, const char* content);
void app_attach(App* app, const char* path);
void app_reply(App* app, const Message* message);
void app_clear_reply(App* app);
void app_delete_message(App* app, const Message* message);
void app_react(App* app, const Message* message, const char* emoji);
void app_open_attachment(App* app, const Message* message, const Attachment* attachment);
void app_download_attachment(App* app, const Attachment* attachment);
void app_copy_text(App* app, const char* text);
void app_toast(App* app, const char* text);

/* Called by the live loop (and the headless runner) to drain worker events. */
void app_tick(App* app, float delta_ms);
void app_drain(App* app);

void app_push_event(App* app, AppEvent* event);
AppEvent* app_take_event(App* app);
void app_event_free(AppEvent* event);

Channel* app_channel(App* app);
Guild* app_guild(App* app);
Model* app_model(App* app);
Zid app_frame(App* app);
Zid app_root(App* app);
bool app_is_mock(const App* app);

/* Pages; every factory takes an App* as its parameter. */
Zid page_login(Zid frame, void* parameter);
Zid page_main(Zid frame, void* parameter);
Zid page_chat(Zid frame, void* parameter);
Zid page_media(Zid frame, void* parameter);
Zid page_video(Zid frame, void* parameter);
Zid page_picker(Zid frame, void* parameter);

/* Shared widgets. */
typedef struct PageHeader {
	Zid stack;
	Zid category;
	Zid title;
} PageHeader;

Zid widget_page_scaffold(App* app, Zid* out_header, Zid* out_body);
PageHeader widget_header(App* app, const char* category, const char* title);
Zid widget_section_label(const char* text);
Zid widget_body_text(const char* text, ZColor color);
Zid widget_avatar(App* app, const User* user, float size);
Zid widget_channel_row(App* app, Guild* guild, Channel* channel, bool show_guild);
Zid widget_message_block(App* app, Channel* channel, Message* message, bool compact);
Zid widget_attachment_card(App* app, Message* message, Attachment* attachment);
Zid widget_reaction_row(App* app, Message* message);
Zid widget_status_dot(ZColor color, float size);
Zid widget_tile_button(const char* label, const char* glyph);
void widget_style_button(Zid button, bool accent);
void widget_show_toast(App* app, const char* text);
bool widget_clear_toast(App* app);
const char* widget_relative_time(uint64_t ms, char out[32]);

/* Routes the Back key through the app, so a toast or popup closes first. */
bool app_handle_back(App* app);

/* Media slots: the UI thread keeps decoded pictures by cache key. A miss
 * queues the worker and returns NULL; the page is rebuilt when it lands. */
MediaSlot* app_media_slot(App* app, const char* key);
MediaSlot* app_media_get(App* app, const char* key, const char* path, const char* url,
                         int max_width, int max_height, bool animated);
/* A single poster frame decoded from a video, for pages that do not want to
 * pay for playback just to show a still. */
MediaSlot* app_media_get_video_poster(App* app, const char* key, const char* path, const char* url,
                                      int max_width, int max_height);
void app_refresh_current(App* app);

/* Page content builders, used to rebuild a page in place when data arrives. */
Zid login_page_content(App* app);
Zid main_page_content(App* app);
Zid chat_page_content(App* app);
void media_page_tick(App* app, float delta_ms);
void video_page_tick(App* app, float delta_ms);
