#include "ui/channel_list.h"

#include <stdio.h>
#include <stdlib.h>

#include "ui/widgets.h"

Zid channel_list_servers(App* app) {
	Model* model = app_model(app);
	Zid column = widget_column();
	Zelement_set_margin(column, Zthickness(4, 4, 12, 20));

	if (!model || model->guild_count == 0) {
		Zid empty = widget_text("No servers yet. The gateway fills this list when it is ready.",
		                        13.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP);
		Zelement_set_margin(empty, Zthickness(14, 20, 14, 0));
		Zpanel_add(column, empty);
		return widget_scroll(column, Z_VERTICAL);
	}

	for (int i = 0; i < model->guild_count; i++) {
		Guild* guild = &model->guilds[i];
		Zid section = widget_row();
		Zelement_set_margin(section, Zthickness(10, i == 0 ? 4 : 18, 4, 4));
		Zid label = widget_small_caps(guild->name);
		Zpanel_add(section, label);
		if (guild->unread_count > 0 || guild->mention_count > 0) {
			Zid dot = widget_status_dot(theme_accent(app_root(app)), 6);
			Zelement_set_margin(dot, Zthickness(8, 0, 0, 0));
			Zpanel_add(section, dot);
		}
		Zpanel_add(column, section);

		bool any = false;
		for (int c = 0; c < guild->channel_count; c++) {
			Channel* channel = &guild->channels[c];
			if (channel->kind == CHANNEL_VOICE) {
				continue;
			}
			Zpanel_add(column, widget_channel_row(app, guild, channel, false));
			any = true;
		}
		if (!any) {
			Zid empty = widget_text("no text channels loaded", 11.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
			Zelement_set_margin(empty, Zthickness(12, 4, 0, 0));
			Zpanel_add(column, empty);
		}
	}
	return widget_scroll(column, Z_VERTICAL);
}

static int dm_order(const void* a, const void* b) {
	const Channel* ca = *(Channel* const*)a;
	const Channel* cb = *(Channel* const*)b;
	if (ca->last_activity_ms == cb->last_activity_ms) {
		return 0;
	}
	return ca->last_activity_ms < cb->last_activity_ms ? 1 : -1;
}

Zid channel_list_chats(App* app) {
	Model* model = app_model(app);
	Zid column = widget_column();
	Zelement_set_margin(column, Zthickness(4, 4, 12, 20));

	if (!model || model->dm_count == 0) {
		Zid empty = widget_text("No direct messages yet.", 13.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP);
		Zelement_set_margin(empty, Zthickness(14, 20, 14, 0));
		Zpanel_add(column, empty);
		return widget_scroll(column, Z_VERTICAL);
	}

	Channel** order = calloc((size_t)model->dm_count, sizeof *order);
	int count = 0;
	if (order) {
		for (int i = 0; i < model->dm_count; i++) {
			order[count++] = &model->dms[i];
		}
		qsort(order, (size_t)count, sizeof *order, dm_order);
	}
	for (int i = 0; i < count; i++) {
		Channel* channel = order[i];
		Zpanel_add(column, widget_channel_row(app, NULL, channel, false));
	}
	free(order);

	Zid footer = widget_text("Direct messages open straight into a chat. Long-press a message for the menu.",
	                         10.5f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_WRAP);
	Zelement_set_margin(footer, Zthickness(12, 18, 12, 0));
	Zpanel_add(column, footer);
	return widget_scroll(column, Z_VERTICAL);
}
