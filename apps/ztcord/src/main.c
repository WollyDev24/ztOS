#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zrnapp.h>

#include "app.h"
#include "headless.h"
#include "ui/picker.h"

static void usage(const char* program) {
	printf(
		"ztCord %s - a native Discord client for ztOS\n"
		"\n"
		"Usage: %s [options]\n"
		"\n"
		"  --mock                 use the local demo tree (servers, messages, media)\n"
		"  --page NAME            start on login, main, channel, picker, media or video\n"
		"  --channel ID           open this channel at start (implies --page channel)\n"
		"  --scale N              UI scale (logical pixels per window pixel), default 4\n"
		"  --size WxH             window size, default 1440x2960 (Galaxy S8)\n"
		"  --fixtures DIR         media fixtures used by the mock tree\n"
		"  --animations           keep zrnui animations on (off by default headless)\n"
		"  --headless             do not open a Wayland window\n"
		"  --render PATH          render the current page to a PNG and exit\n"
		"  --script PATH          run a headless input script and exit\n"
		"  --version              print the version\n"
		"  --help                 this text\n"
		"\n"
		"Script commands: wait MS, tick MS, tap X Y, hold X Y MS, down/move/release X Y,\n"
		"text TEXT, key NAME, wheel DELTA, back, logout, tab N, page login|main|picker,\n"
		"show channel ID, show media ID, render PATH.\n",
		ZTCORD_VERSION, program);
}

static bool parse_size(const char* text, int* width, int* height) {
	int w = 0;
	int h = 0;
	if (!text || sscanf(text, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
		return false;
	}
	*width = w;
	*height = h;
	return true;
}

static void tick_hook(float delta_ms, void* user_data) {
	App* app = user_data;
	app_tick(app, delta_ms);
}

int main(int argc, char** argv) {
	AppOptions options;
	app_options_default(&options);
	options.animations = false;

	bool headless = false;
	bool animations_set = false;
	const char* render_path = NULL;
	const char* script_path = NULL;
	const char* page_name = NULL;
	const char* channel_id = NULL;
	const char* fixtures = NULL;

	for (int i = 1; i < argc; i++) {
		const char* arg = argv[i];
		if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
			usage(argv[0]);
			return 0;
		} else if (strcmp(arg, "--version") == 0) {
			printf("ztcord %s\n", ZTCORD_VERSION);
			return 0;
		} else if (strcmp(arg, "--mock") == 0) {
			options.mock = true;
			options.start_page = APP_START_MAIN;
		} else if (strcmp(arg, "--headless") == 0) {
			headless = true;
		} else if (strcmp(arg, "--animations") == 0) {
			options.animations = true;
			animations_set = true;
		} else if (strcmp(arg, "--render") == 0 && i + 1 < argc) {
			render_path = argv[++i];
			headless = true;
		} else if (strcmp(arg, "--script") == 0 && i + 1 < argc) {
			script_path = argv[++i];
			headless = true;
		} else if (strcmp(arg, "--scale") == 0 && i + 1 < argc) {
			options.scale = (float)atof(argv[++i]);
		} else if (strcmp(arg, "--size") == 0 && i + 1 < argc) {
			if (!parse_size(argv[++i], &options.width, &options.height)) {
				fprintf(stderr, "ztcord: bad size, expected WxH\n");
				return 2;
			}
		} else if (strcmp(arg, "--fixtures") == 0 && i + 1 < argc) {
			fixtures = argv[++i];
		} else if (strcmp(arg, "--page") == 0 && i + 1 < argc) {
			page_name = argv[++i];
		} else if (strcmp(arg, "--channel") == 0 && i + 1 < argc) {
			channel_id = argv[++i];
			page_name = "channel";
		} else {
			fprintf(stderr, "ztcord: unknown option %s\n", arg);
			usage(argv[0]);
			return 2;
		}
	}
	if (!animations_set) {
		options.animations = false;
	}
	if (fixtures && *fixtures) {
		setenv("ZTCORD_FIXTURES", fixtures, 0);
	}
	options.headless = headless;
	if (channel_id) {
		options.start_channel = channel_id;
		options.start_page = APP_START_CHANNEL;
	} else if (page_name) {
		if (strcmp(page_name, "login") == 0) {
			options.start_page = APP_START_LOGIN;
		} else if (strcmp(page_name, "main") == 0 || strcmp(page_name, "home") == 0) {
			options.start_page = APP_START_MAIN;
		}
	}

	App app;
	char err[512] = "";
	if (!app_init(&app, &options, err, sizeof err)) {
		fprintf(stderr, "ztcord: %s\n", err[0] ? err : "cannot start");
		return 1;
	}

	if (headless) {
		bool ok = true;
		if (page_name) {
			if (strcmp(page_name, "picker") == 0) {
				app_show_picker(&app);
			} else if (strcmp(page_name, "login") == 0) {
				app_show_login(&app);
			} else if (strcmp(page_name, "main") == 0) {
				app_show_main(&app);
			}
		}
		if (script_path) {
			if (!headless_run_script(&app, script_path, err, sizeof err)) {
				fprintf(stderr, "ztcord: %s\n", err);
				ok = false;
			}
		}
		if (ok && render_path) {
			headless_wait_media(&app, 1500);
			if (!headless_render(&app, render_path, err, sizeof err)) {
				fprintf(stderr, "ztcord: %s\n", err);
				ok = false;
			} else {
				printf("%s\n", render_path);
			}
		}
		if (!render_path && !script_path) {
			fprintf(stderr, "ztcord: --headless needs --render PATH or --script PATH\n");
			ok = false;
		}
		app_destroy(&app);
		return ok ? 0 : 1;
	}

	Zwindow_on_tick(tick_hook, &app);
	ZWindowOptions window;
	memset(&window, 0, sizeof window);
	window.title = "ztCord";
	window.app_id = "org.ztos.ztcord";
	window.b_keep_theme = true;
	if (!Zwindow_run_ex(app.root, &window)) {
		fprintf(stderr, "ztcord: %s\n", Zget_error_message());
		app_destroy(&app);
		return 1;
	}
	app_destroy(&app);
	return 0;
}
