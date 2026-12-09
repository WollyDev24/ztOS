#include "ui/context.h"

#include <stdlib.h>
#include <string.h>

#include "ui/attachments.h"
#include "ui/widgets.h"

/* A context menu is shown by the app, not owned by the page: the page can
 * rebuild itself (a picture landed, a message arrived) without taking the
 * menu away underneath the finger. */

typedef enum ContextAction {
	CONTEXT_REPLY = 1,
	CONTEXT_REACT,
	CONTEXT_COPY,
	CONTEXT_DELETE,
	CONTEXT_VIEW,
	CONTEXT_DOWNLOAD,
	CONTEXT_COPY_LINK
} ContextAction;

typedef struct ContextJob {
	App* app;
	ContextAction action;
	char channel_id[32];
	char message_id[32];
	char emoji[64];
	Attachment attachment;
} ContextJob;

static void context_close_menu(App* app) {
	if (!app) {
		return;
	}
	if (app->context_menu != Z_INVALID_ID) {
		Zflyout_base_hide(app->context_menu);
		Zelement_destroy(app->context_menu);
		app->context_menu = Z_INVALID_ID;
	}
}

void context_close(App* app) {
	context_close_menu(app);
}

static Message* find_message(App* app, ContextJob* job) {
	if (!app || !job) {
		return NULL;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(app_model(app), job->channel_id, &guild);
	if (!channel) {
		return NULL;
	}
	return channel_find_message(channel, job->message_id);
}

static void context_item_clicked(Zid sender, void* user_data) {
	(void)sender;
	ContextJob* job = user_data;
	if (!job) {
		return;
	}
	App* app = job->app;
	switch (job->action) {
		case CONTEXT_REPLY: {
			Message* message = find_message(app, job);
			if (message) {
				app_reply(app, message);
			}
			break;
		}
		case CONTEXT_REACT:
			{
				Message* message = find_message(app, job);
				if (message) {
					app_react(app, message, job->emoji);
				}
			}
			break;
		case CONTEXT_COPY: {
			Message* message = find_message(app, job);
			if (message) {
				app_copy_text(app, message->content);
			}
			break;
		}
		case CONTEXT_DELETE: {
			Message* message = find_message(app, job);
			if (message) {
				app_delete_message(app, message);
			}
			break;
		}
		case CONTEXT_VIEW:
			app_open_attachment(app, NULL, &job->attachment);
			break;
		case CONTEXT_DOWNLOAD:
			app_download_attachment(app, &job->attachment);
			break;
		case CONTEXT_COPY_LINK:
			app_copy_text(app, job->attachment.url);
			break;
		default:
			break;
	}
	context_close_menu(app);
	free(job);
}

static void menu_add(Zid menu, App* app, const char* label, ContextAction action,
                     const Message* message, const Attachment* attachment) {
	Zid item = Zmenu_flyout_item_create(label);
	if (item == Z_INVALID_ID) {
		return;
	}
	ContextJob* job = calloc(1, sizeof *job);
	if (!job) {
		Zelement_destroy(item);
		return;
	}
	job->app = app;
	job->action = action;
	if (message) {
		str_copy(job->channel_id, sizeof job->channel_id, message->channel_id);
		str_copy(job->message_id, sizeof job->message_id, message->id);
	} else if (app_channel(app)) {
		str_copy(job->channel_id, sizeof job->channel_id, app_channel(app)->id);
	}
	str_copy(job->emoji, sizeof job->emoji, "\xE2\x9D\xA4");
	if (attachment) {
		job->attachment = *attachment;
	}
	Zmenu_flyout_item_on_click(item, context_item_clicked, job);
	if (Zmenu_flyout_add_item(menu, item) < 0) {
		free(job);
	}
}

static void menu_begin(App* app) {
	context_close_menu(app);
	app->context_menu = Zmenu_flyout_create();
}

static void menu_show(App* app, Zid anchor) {
	if (!app || app->context_menu == Z_INVALID_ID) {
		return;
	}
	if (anchor == Z_INVALID_ID) {
		return;
	}
	Zflyout_base_set_placement(app->context_menu, Z_FLYOUT_PLACEMENT_BOTTOM);
	Zflyout_base_show_at(app->context_menu, anchor);
}

void context_show_message(App* app, Zid anchor, Message* message) {
	if (!app || !message) {
		return;
	}
	menu_begin(app);
	if (app->context_menu == Z_INVALID_ID) {
		return;
	}
	menu_add(app->context_menu, app, "reply", CONTEXT_REPLY, message, NULL);
	menu_add(app->context_menu, app, "\xE2\x9D\xA4  react", CONTEXT_REACT, message, NULL);
	menu_add(app->context_menu, app, "copy text", CONTEXT_COPY, message, NULL);
	if (message->own) {
		Zid separator = Zmenu_flyout_separator_create();
		if (separator != Z_INVALID_ID) {
			Zmenu_flyout_add_item(app->context_menu, separator);
		}
		menu_add(app->context_menu, app, "delete", CONTEXT_DELETE, message, NULL);
	}
	menu_show(app, anchor);
}

void context_show_attachment(App* app, Zid anchor, Message* message, Attachment* attachment) {
	if (!app || !attachment) {
		return;
	}
	menu_begin(app);
	if (app->context_menu == Z_INVALID_ID) {
		return;
	}
	const AttachmentMedia kind = attachment_media_kind(attachment);
	if (kind != ATTACHMENT_MEDIA_NONE) {
		menu_add(app->context_menu, app, "open", CONTEXT_VIEW, message, attachment);
	}
	menu_add(app->context_menu, app, "save copy", CONTEXT_DOWNLOAD, message, attachment);
	if (attachment->url[0]) {
		menu_add(app->context_menu, app, "copy link", CONTEXT_COPY_LINK, message, attachment);
	}
	menu_show(app, anchor);
}
