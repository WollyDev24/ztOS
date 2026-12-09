#include "ui/chat.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ui/widgets.h"

static void chat_text_changed(Zid sender, void* user_data) {
	App* app = user_data;
	if (!app || sender == Z_INVALID_ID) {
		return;
	}
	str_copy(app->draft, sizeof app->draft, Ztext_box_get_text(sender));
}

static void chat_send_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	Zid box = Zelement_find_name(app->frame, "chat-input");
	const char* text = box != Z_INVALID_ID ? Ztext_box_get_text(box) : app->draft;
	app_send(app, text);
	app->draft[0] = '\0';
	if (box != Z_INVALID_ID) {
		Ztext_box_set_text(box, "");
	}
}

static void chat_attach_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app_show_picker(app);
}

static void reply_cancel_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app_clear_reply(app);
	app_refresh_current(app);
}

static const char* day_label(uint64_t timestamp_ms, char* out, size_t cap) {
	const time_t t = (time_t)(timestamp_ms / 1000u);
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(out, cap, "%A, %d %B", &tm);
	return out;
}

static bool same_day(uint64_t a, uint64_t b) {
	if (a == 0 || b == 0) {
		return false;
	}
	const time_t ta = (time_t)(a / 1000u);
	const time_t tb = (time_t)(b / 1000u);
	struct tm ma;
	struct tm mb;
	localtime_r(&ta, &ma);
	localtime_r(&tb, &mb);
	return ma.tm_year == mb.tm_year && ma.tm_yday == mb.tm_yday;
}

static Zid chat_header(App* app, Channel* channel) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);

	Zid back = widget_back_button(app);
	Zelement_set_margin(back, Zthickness(10, 20, 6, 0));
	Zelement_set_vertical_alignment(back, Z_VALIGN_TOP);
	Zgrid_place(grid, back, 0, 0);

	Zid title = widget_column();
	Zelement_set_margin(title, Zthickness(2, 12, 18, 10));

	const char* category = "direct message";
	if (channel) {
		if (channel->guild_name[0]) {
			category = channel->guild_name;
		} else if (channel->is_group_dm) {
			category = "group message";
		}
	}
	Zpanel_add(title, widget_small_caps(category));

	Zid name = widget_text(channel ? channel_display_name(channel) : "no channel",
	                       38.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(title, name);

	if (channel && channel->topic[0]) {
		Zid topic = widget_text(channel->topic, 10.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
		Ztext_block_set_text_trimming(topic, Z_TRIM_WORD_ELLIPSIS);
		Ztext_block_set_max_lines(topic, 1);
		Zelement_set_margin(topic, Zthickness(0, 2, 0, 0));
		Zpanel_add(title, topic);
	}

	Zid bar = widget_accent_bar(26, 2);
	Zborder_set_background(bar, theme_accent(app_root(app)));
	Zelement_set_margin(bar, Zthickness(0, 7, 0, 0));
	Zpanel_add(title, bar);
	Zgrid_place(grid, title, 1, 0);
	return grid;
}

static Zid reply_banner(App* app) {
	if (!app->has_reply) {
		return Z_INVALID_ID;
	}
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);

	Zid bar = Zborder_create();
	Zborder_set_background(bar, theme_accent(app_root(app)));
	Zelement_set_width(bar, 3);
	Zelement_set_height(bar, 28);
	Zelement_set_margin(bar, Zthickness(16, 0, 10, 0));
	Zgrid_place(grid, bar, 0, 0);

	Zid stack = widget_column();
	Zid label = widget_small_caps("replying");
	Zpanel_add(stack, label);
	char preview[320];
	snprintf(preview, sizeof preview, "%s: %s", user_display_name(&app->reply_to.author),
	         app->reply_to.content);
	Zid text = widget_text(preview, 10.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
	Ztext_block_set_text_trimming(text, Z_TRIM_WORD_ELLIPSIS);
	Ztext_block_set_max_lines(text, 1);
	Zpanel_add(stack, text);
	Zelement_set_vertical_alignment(stack, Z_VALIGN_CENTER);
	Zgrid_place(grid, stack, 1, 0);

	Zid cancel = widget_icon_button(Z_SYMBOL_CANCEL, app, reply_cancel_clicked, app);
	Zelement_set_width(cancel, 30);
	Zelement_set_height(cancel, 30);
	Zelement_set_margin(cancel, Zthickness(0, 0, 12, 0));
	Zgrid_place(grid, cancel, 2, 0);

	Zid border = Zborder_create();
	Zborder_set_background(border, ztc(0xFF101010));
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness(0, 1, 0, 1));
	Zborder_set_child(border, grid);
	return border;
}

static Zid chat_messages(App* app, Channel* channel) {
	Zid column = widget_column();
	if (!channel) {
		Zid empty = widget_text("Pick a channel from the main page.", 14.0f, Z_FONT_NORMAL,
		                        ztc(ZTC_SUBTLE), Z_WRAP);
		Zelement_set_margin(empty, Zthickness(20, 24, 20, 0));
		Zpanel_add(column, empty);
		return column;
	}

	if (channel->loading) {
		Zid loading = widget_text("loading messages...", 11.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
		Zelement_set_margin(loading, Zthickness(20, 10, 20, 6));
		Zpanel_add(column, loading);
	}
	if (!channel->messages_loaded && !channel->loading && !app_is_mock(app)) {
		Zid hint = widget_text("Pull older messages from Discord when the channel opens.",
		                       11.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_WRAP);
		Zelement_set_margin(hint, Zthickness(20, 10, 20, 6));
		Zpanel_add(column, hint);
	}

	uint64_t previous_day = 0;
	for (int i = 0; i < channel->message_count; i++) {
		Message* message = &channel->messages[i];
		if (!same_day(previous_day, message->timestamp_ms)) {
			char day[64];
			day_label(message->timestamp_ms, day, sizeof day);
			Zid separator = widget_row();
			Zelement_set_margin(separator, Zthickness(18, i == 0 ? 6 : 16, 18, 6));
			Zid label = widget_small_caps(day);
			Zpanel_add(separator, label);
			Zid line = widget_hairline(0.10f);
			Zpanel_add(separator, line);
			Zpanel_add(column, separator);
			previous_day = message->timestamp_ms;
		}
		const bool compact = i > 0 && same_day(channel->messages[i - 1].timestamp_ms, message->timestamp_ms) &&
		                     message_is_compact(&channel->messages[i - 1], message);
		Zid block = widget_message_block(app, channel, message, compact);
		if (block != Z_INVALID_ID) {
			Zpanel_add(column, block);
		}
	}
	if (channel->message_count == 0) {
		Zid empty = widget_text("No messages yet. Say something.", 13.0f, Z_FONT_NORMAL,
		                        ztc(ZTC_SUBTLE), Z_WRAP);
		Zelement_set_margin(empty, Zthickness(20, 24, 20, 0));
		Zpanel_add(column, empty);
	}
	return column;
}

static Zid chat_composer(App* app, Channel* channel) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);

	Zid attach = widget_icon_button(Z_SYMBOL_UPLOAD, app, chat_attach_clicked, app);
	Zelement_set_margin(attach, Zthickness(8, 0, 4, 0));
	Zgrid_place(grid, attach, 0, 0);

	Zid box = Ztext_box_create(app->draft);
	Zelement_set_name(box, "chat-input");
	Ztext_box_set_placeholder_text(box, channel ? "message the channel" : "open a channel first");
	Ztext_box_set_accepts_return(box, false);
	Ztext_box_set_max_length(box, 2000);
	widget_style_text_box(box);
	Zelement_set_margin(box, Zthickness(4, 0, 4, 0));
	Zelement_set_vertical_alignment(box, Z_VALIGN_CENTER);
	Zelement_on(box, Z_EVENT_TEXT_CHANGED, chat_text_changed, app);
	Zgrid_place(grid, box, 1, 0);

	Zid send = widget_icon_button(Z_SYMBOL_SEND, app, chat_send_clicked, app);
	Zelement_set_margin(send, Zthickness(4, 0, 8, 0));
	Zgrid_place(grid, send, 2, 0);

	Zid border = Zborder_create();
	Zborder_set_background(border, ztc(ZTC_BLACK));
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness(0, 1, 0, 0));
	Zborder_set_padding(border, Zthickness(0, 6, 0, 8));
	Zborder_set_child(border, grid);
	return border;
}

Zid chat_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);
	Channel* channel = app_channel(app);

	if (header != Z_INVALID_ID) {
		Zpanel_add(header, chat_header(app, channel));
		Zpanel_add(header, widget_hairline(0.10f));
	}
	if (body == Z_INVALID_ID) {
		return root;
	}

	Zgrid_add_row(body, Z_GRID_AUTO, 0);
	Zgrid_add_row(body, Z_GRID_STAR, 1);
	Zgrid_add_row(body, Z_GRID_AUTO, 2);

	Zid reply = reply_banner(app);
	if (reply != Z_INVALID_ID) {
		Zgrid_place(body, reply, 0, 0);
	}

	Zid messages = chat_messages(app, channel);
	Zelement_set_margin(messages, Zthickness(0, 0, 0, 10));
	Zid scroll = widget_scroll(messages, Z_VERTICAL);
	Zelement_set_name(scroll, "chat-scroll");
	Zgrid_place(body, scroll, 0, 1);

	Zgrid_place(body, chat_composer(app, channel), 0, 2);
	return root;
}

Zid page_chat(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	Zid page = Zpage_create();
	Zpage_set_content(page, chat_page_content(app));
	return page;
}
