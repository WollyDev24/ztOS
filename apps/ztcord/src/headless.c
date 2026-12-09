#include "headless.h"

#include <ctype.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui/chat.h"
#include "ui/login.h"
#include "ui/main_pivot.h"
#include "ui/media_viewer.h"
#include "ui/picker.h"
#include "ui/video_page.h"

static bool png_failed;
static char png_message[256];

static void png_error_cb(png_structp png, png_const_charp message) {
	(void)png;
	snprintf(png_message, sizeof png_message, "%s", message ? message : "png error");
	png_failed = true;
	longjmp(png_jmpbuf(png), 1);
}

static void png_warning_cb(png_structp png, png_const_charp message) {
	(void)png;
	(void)message;
}

bool headless_write_png(const char* path, const ZFrame* frame, char* err, size_t err_cap) {
	if (!path || !frame || !frame->pixels || frame->width <= 0 || frame->height <= 0) {
		snprintf(err, err_cap, "nothing to render");
		return false;
	}
	FILE* file = fopen(path, "wb");
	if (!file) {
		snprintf(err, err_cap, "cannot open %s", path);
		return false;
	}
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_error_cb, png_warning_cb);
	png_infop info = png ? png_create_info_struct(png) : NULL;
	if (!png || !info) {
		if (png) {
			png_destroy_write_struct(&png, NULL);
		}
		fclose(file);
		snprintf(err, err_cap, "cannot create the PNG writer");
		return false;
	}
	png_failed = false;
	png_message[0] = '\0';
	if (setjmp(png_jmpbuf(png))) {
		png_destroy_write_struct(&png, &info);
		fclose(file);
		snprintf(err, err_cap, "%s", png_message[0] ? png_message : "cannot write the PNG");
		return false;
	}
	png_init_io(png, file);
	png_set_IHDR(png, info, (png_uint_32)frame->width, (png_uint_32)frame->height, 8,
	             PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
	             PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
	for (int y = 0; y < frame->height; y++) {
		png_bytep row = (png_bytep)(frame->pixels + (size_t)y * (size_t)frame->stride);
		png_write_row(png, row);
	}
	png_write_end(png, NULL);
	png_destroy_write_struct(&png, &info);
	fclose(file);
	if (png_failed) {
		snprintf(err, err_cap, "%s", png_message[0] ? png_message : "cannot write the PNG");
		return false;
	}
	return true;
}

void headless_tick(App* app, float delta_ms) {
	if (!app) {
		return;
	}
	if (app->root != Z_INVALID_ID) {
		Zroot_tick(app->root, delta_ms);
	}
	app_tick(app, delta_ms);
}

static void pump(App* app, int ms) {
	if (ms < 0) {
		ms = 0;
	}
	int left = ms;
	while (left > 0) {
		const int step = left < 16 ? left : 16;
		usleep((useconds_t)step * 1000u);
		headless_tick(app, (float)step);
		left -= step;
	}
}

void headless_wait_media(App* app, int timeout_ms) {
	if (!app) {
		return;
	}
	const uint64_t deadline = monotonic_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
	for (;;) {
		headless_tick(app, 16.0f);
		bool waiting = false;
		for (int i = 0; i < ZTCORD_MEDIA_SLOTS; i++) {
			if (app->media[i].key[0] && app->media[i].requested) {
				waiting = true;
				break;
			}
		}
		if (!waiting || monotonic_ms() >= deadline) {
			break;
		}
		usleep(10 * 1000);
	}
}

bool headless_render(App* app, const char* path, char* err, size_t err_cap) {
	if (!app || !path) {
		snprintf(err, err_cap, "no render path");
		return false;
	}
	char dir[PATH_MAX];
	path_dirname(dir, sizeof dir, path);
	if (dir[0]) {
		mkdir_p(dir, 0755);
	}
	Zroot_update_layout(app->root);
	ZFrame frame;
	if (!Zroot_render(app->root, &frame)) {
		snprintf(err, err_cap, "zrnui could not render: %s", Zget_error_message());
		return false;
	}
	return headless_write_png(path, &frame, err, err_cap);
}

static bool find_attachment(App* app, const char* id, Message** out_message, Attachment** out_attachment) {
	Model* model = app_model(app);
	if (!model || !id) {
		return false;
	}
	for (int g = 0; g < model->guild_count; g++) {
		Guild* guild = &model->guilds[g];
		for (int c = 0; c < guild->channel_count; c++) {
			Channel* channel = &guild->channels[c];
			for (int m = 0; m < channel->message_count; m++) {
				Message* message = &channel->messages[m];
				for (int a = 0; a < message->attachment_count; a++) {
					if (strcmp(message->attachments[a].id, id) == 0) {
						if (out_message) {
							*out_message = message;
						}
						if (out_attachment) {
							*out_attachment = &message->attachments[a];
						}
						return true;
					}
				}
			}
		}
	}
	for (int c = 0; c < model->dm_count; c++) {
		Channel* channel = &model->dms[c];
		for (int m = 0; m < channel->message_count; m++) {
			Message* message = &channel->messages[m];
			for (int a = 0; a < message->attachment_count; a++) {
				if (strcmp(message->attachments[a].id, id) == 0) {
					if (out_message) {
						*out_message = message;
					}
					if (out_attachment) {
						*out_attachment = &message->attachments[a];
					}
					return true;
				}
			}
		}
	}
	return false;
}

static char* trim(char* text) {
	while (text && *text && isspace((unsigned char)*text)) {
		text++;
	}
	if (!text) {
		return text;
	}
	char* end = text + strlen(text);
	while (end > text && isspace((unsigned char)end[-1])) {
		*--end = '\0';
	}
	return text;
}

static ZKey key_from_name(const char* name) {
	if (str_ieq(name, "enter") || str_ieq(name, "return")) {
		return Z_KEY_ENTER;
	}
	if (str_ieq(name, "backspace")) {
		return Z_KEY_BACKSPACE;
	}
	if (str_ieq(name, "tab")) {
		return Z_KEY_TAB;
	}
	if (str_ieq(name, "escape") || str_ieq(name, "back")) {
		return Z_KEY_ESCAPE;
	}
	if (str_ieq(name, "space")) {
		return Z_KEY_SPACE;
	}
	if (str_ieq(name, "up")) {
		return Z_KEY_UP;
	}
	if (str_ieq(name, "down")) {
		return Z_KEY_DOWN;
	}
	if (str_ieq(name, "left")) {
		return Z_KEY_LEFT;
	}
	if (str_ieq(name, "right")) {
		return Z_KEY_RIGHT;
	}
	return Z_KEY_NONE;
}

static int run_command(App* app, char* line, char* err, size_t err_cap) {
	char* command = line;
	char* rest = line;
	while (*rest && !isspace((unsigned char)*rest)) {
		rest++;
	}
	if (*rest) {
		*rest++ = '\0';
	}
	rest = trim(rest);

	if (!*command || *command == '#') {
		return 0;
	}
	if (strcmp(command, "wait") == 0 || strcmp(command, "sleep") == 0) {
		pump(app, atoi(rest));
		return 0;
	}
	if (strcmp(command, "tick") == 0) {
		headless_tick(app, rest[0] ? (float)atof(rest) : 16.0f);
		return 0;
	}
	if (strcmp(command, "render") == 0) {
		if (!*rest) {
			snprintf(err, err_cap, "render needs a path");
			return -1;
		}
		headless_wait_media(app, 1500);
		char message[256] = "";
		if (!headless_render(app, rest, message, sizeof message)) {
			snprintf(err, err_cap, "%s", message);
			return -1;
		}
		return 0;
	}
	if (strcmp(command, "tap") == 0 || strcmp(command, "press") == 0) {
		float x = 0;
		float y = 0;
		if (sscanf(rest, "%f %f", &x, &y) != 2) {
			snprintf(err, err_cap, "%s needs x y", command);
			return -1;
		}
		Zroot_inject_pointer(app->root, Z_POINTER_DOWN, x, y);
		pump(app, 30);
		Zroot_inject_pointer(app->root, Z_POINTER_UP, x, y);
		pump(app, 120);
		return 0;
	}
	if (strcmp(command, "down") == 0 || strcmp(command, "release") == 0 || strcmp(command, "move") == 0) {
		float x = 0;
		float y = 0;
		if (sscanf(rest, "%f %f", &x, &y) != 2) {
			snprintf(err, err_cap, "%s needs x y", command);
			return -1;
		}
		const ZPointerEvent event = strcmp(command, "down") == 0 ? Z_POINTER_DOWN
		                             : strcmp(command, "release") == 0 ? Z_POINTER_UP
		                             : Z_POINTER_MOVE;
		Zroot_inject_pointer(app->root, event, x, y);
		return 0;
	}
	if (strcmp(command, "hold") == 0) {
		float x = 0;
		float y = 0;
		int ms = 600;
		if (sscanf(rest, "%f %f %d", &x, &y, &ms) < 2) {
			snprintf(err, err_cap, "hold needs x y [ms]");
			return -1;
		}
		Zroot_inject_pointer(app->root, Z_POINTER_DOWN, x, y);
		pump(app, ms);
		Zroot_inject_pointer(app->root, Z_POINTER_UP, x, y);
		pump(app, 120);
		return 0;
	}
	if (strcmp(command, "text") == 0) {
		if (*rest) {
			Zroot_inject_text(app->root, rest);
		}
		return 0;
	}
	if (strcmp(command, "key") == 0) {
		const ZKey key = key_from_name(rest);
		if (key == Z_KEY_NONE) {
			snprintf(err, err_cap, "unknown key %s", rest);
			return -1;
		}
		Zroot_inject_key(app->root, key, 0, true);
		Zroot_inject_key(app->root, key, 0, false);
		pump(app, 40);
		return 0;
	}
	if (strcmp(command, "wheel") == 0 || strcmp(command, "scroll") == 0) {
		Zroot_inject_wheel(app->root, rest[0] ? (float)atof(rest) : -120.0f);
		pump(app, 60);
		return 0;
	}
	if (strcmp(command, "back") == 0) {
		app_back(app);
		pump(app, 240);
		return 0;
	}
	if (strcmp(command, "logout") == 0) {
		app_logout(app);
		pump(app, 200);
		return 0;
	}
	if (strcmp(command, "tab") == 0) {
		app->main_tab = rest[0] ? atoi(rest) : 0;
		app_refresh_current(app);
		pump(app, 80);
		return 0;
	}
	if (strcmp(command, "page") == 0 || strcmp(command, "show") == 0) {
		char* what = rest;
		char* argument = rest;
		while (*argument && !isspace((unsigned char)*argument)) {
			argument++;
		}
		if (*argument) {
			*argument++ = '\0';
		}
		argument = trim(argument);
		if (strcmp(what, "login") == 0) {
			app_show_login(app);
		} else if (strcmp(what, "main") == 0 || strcmp(what, "home") == 0) {
			app_show_main(app);
		} else if (strcmp(what, "picker") == 0 || strcmp(what, "attach") == 0) {
			app_show_picker(app);
		} else if (strcmp(what, "channel") == 0) {
			Guild* guild = NULL;
			Channel* channel = model_find_channel(app_model(app), argument, &guild);
			if (!channel) {
				snprintf(err, err_cap, "no channel %s", argument);
				return -1;
			}
			app_show_channel(app, channel);
		} else if (strcmp(what, "media") == 0 || strcmp(what, "video") == 0) {
			Message* message = NULL;
			Attachment* attachment = NULL;
			if (!find_attachment(app, argument, &message, &attachment)) {
				snprintf(err, err_cap, "no attachment %s", argument);
				return -1;
			}
			app_open_attachment(app, message, attachment);
		} else {
			snprintf(err, err_cap, "unknown page %s", what);
			return -1;
		}
		pump(app, 260);
		return 0;
	}
	snprintf(err, err_cap, "unknown command %s", command);
	return -1;
}

bool headless_run_script(App* app, const char* script_path, char* err, size_t err_cap) {
	if (!app || !script_path) {
		snprintf(err, err_cap, "no script");
		return false;
	}
	FILE* file = fopen(script_path, "r");
	if (!file) {
		snprintf(err, err_cap, "cannot open %s", script_path);
		return false;
	}
	char line[4096];
	int number = 0;
	bool ok = true;
	while (fgets(line, sizeof line, file)) {
		number++;
		char* text = trim(line);
		char message[256] = "";
		if (run_command(app, text, message, sizeof message) != 0) {
			snprintf(err, err_cap, "%s:%d: %s", script_path, number, message);
			ok = false;
			break;
		}
	}
	fclose(file);
	return ok;
}
