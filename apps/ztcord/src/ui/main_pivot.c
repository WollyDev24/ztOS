#include "ui/main_pivot.h"

#include <stdio.h>

#include "ui/channel_list.h"
#include "ui/widgets.h"

static void pivot_changed(Zid sender, void* user_data) {
	App* app = user_data;
	if (app) {
		app->main_tab = Zpivot_get_selected_index(sender);
	}
}

static void logout_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app_logout(app);
}

static Zid status_strip(App* app) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);

	Zid dot = widget_status_dot(app->mock ? ztc(ZTC_IDLE) : ztc(ZTC_ONLINE), 7);
	Zelement_set_margin(dot, Zthickness(18, 0, 8, 0));
	Zgrid_place(grid, dot, 0, 0);

	char line[192];
	const char* name = app->model.me.global_name[0] ? app->model.me.global_name : app->model.me.name;
	if (app->mock) {
		snprintf(line, sizeof line, "demo session  /  %s", name[0] ? name : "local fixtures");
	} else if (app->status_line[0]) {
		snprintf(line, sizeof line, "%s  /  %s", name[0] ? name : "signed in", app->status_line);
	} else {
		snprintf(line, sizeof line, "connected as %s", name[0] ? name : "discord user");
	}
	Zid label = widget_text(line, 10.0f, Z_FONT_SEMIBOLD, ztc(ZTC_SUBTLE), Z_NO_WRAP);
	Ztext_block_set_text_trimming(label, Z_TRIM_WORD_ELLIPSIS);
	Zelement_set_vertical_alignment(label, Z_VALIGN_CENTER);
	Zgrid_place(grid, label, 1, 0);

	Zid logout = widget_icon_button(Z_SYMBOL_LEAVE_CHAT, app, logout_clicked, app);
	Zelement_set_width(logout, 34);
	Zelement_set_height(logout, 34);
	Zelement_set_margin(logout, Zthickness(0, 0, 8, 0));
	Zgrid_place(grid, logout, 2, 0);

	Zelement_set_margin(grid, Zthickness(0, 2, 0, 6));
	return grid;
}

Zid main_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);

	const char* title = app->model.me.global_name[0] ? app->model.me.global_name : "messages";
	if (header != Z_INVALID_ID) {
		Zpanel_add(header, widget_list_header(app, "discord", title));
		Zpanel_add(header, widget_hairline(0.08f));
	}

	if (body == Z_INVALID_ID) {
		return root;
	}
	Zgrid_add_row(body, Z_GRID_AUTO, 0);
	Zgrid_add_row(body, Z_GRID_STAR, 1);
	Zgrid_place(body, status_strip(app), 0, 0);

	Zid pivot = Zpivot_create();
	Zpivot_set_title(pivot, "");
	Zid servers = Zpivot_item_create("servers");
	Zcontent_control_set_content(servers, channel_list_servers(app));
	Zpivot_add_item(pivot, servers);
	Zid chats = Zpivot_item_create("chats");
	Zcontent_control_set_content(chats, channel_list_chats(app));
	Zpivot_add_item(pivot, chats);
	if (app->main_tab < 0 || app->main_tab > 1) {
		app->main_tab = 0;
	}
	if (app->main_tab > 0) {
		Zpivot_set_selected_index(pivot, app->main_tab);
	}
	Zpivot_on_selection_changed(pivot, pivot_changed, app);
	Zgrid_place(body, pivot, 0, 1);
	return root;
}

Zid page_main(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	Zid page = Zpage_create();
	Zpage_set_content(page, main_page_content(app));
	return page;
}
