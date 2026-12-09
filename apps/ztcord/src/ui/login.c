#include "ui/login.h"

#include <stdio.h>
#include <string.h>

#include "ui/widgets.h"

static void login_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	const char* token = "";
	Zid box = Zelement_find_name(app->frame, "login-token");
	if (box != Z_INVALID_ID) {
		token = Ztext_box_get_text(box);
	}
	if (app->mock && (!token || !*token)) {
		token = "demo";
	}
	app_login(app, token);
}

Zid login_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);
	if (header != Z_INVALID_ID) {
		Zpanel_add(header, widget_list_header(app, "discord client", "sign in"));
	}

	Zid scroll_content = widget_column();
	Zelement_set_margin(scroll_content, Zthickness(ZTCORD_SIDE_MARGIN, 10, ZTCORD_SIDE_MARGIN, 24));

	Zid mark = Zborder_create();
	Zborder_set_background(mark, theme_accent(app_root(app)));
	Zborder_set_corner_radius(mark, (ZCornerRadius){ 2, 2, 2, 2 });
	Zelement_set_width(mark, 44);
	Zelement_set_height(mark, 44);
	Zelement_set_horizontal_alignment(mark, Z_HALIGN_LEFT);
	Zid mark_text = widget_text("zt", 19.0f, Z_FONT_SEMIBOLD, ztc(ZTC_BLACK), Z_NO_WRAP);
	Ztext_block_set_text_alignment(mark_text, Z_TEXT_CENTER);
	Zelement_set_horizontal_alignment(mark_text, Z_HALIGN_CENTER);
	Zelement_set_vertical_alignment(mark_text, Z_VALIGN_CENTER);
	Zborder_set_child(mark, mark_text);
	Zpanel_add(scroll_content, mark);
	Zpanel_add(scroll_content, widget_spacer(18));

	Zid lead = widget_text("A native Discord client for ztOS. Text, pictures and short video, on a true black screen.",
	                       15.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_WRAP);
	Zpanel_add(scroll_content, lead);
	Zpanel_add(scroll_content, widget_spacer(22));

	Zid box = Zpassword_box_create();
	Zelement_set_name(box, "login-token");
	Zpassword_box_set_header(box, "discord token");
	Zpassword_box_set_placeholder_text(box, "paste a user token");
	Zpassword_box_set_password_char(box, 0x2022);
	widget_style_text_box(box);
	Zpanel_add(scroll_content, box);
	Zpanel_add(scroll_content, widget_spacer(18));

	Zid connect = widget_button(app->mock ? "enter demo" : "connect", true);
	Zelement_set_horizontal_alignment(connect, Z_HALIGN_LEFT);
	Zbutton_on_click(connect, login_clicked, app);
	Zpanel_add(scroll_content, connect);

	if (app->busy) {
		Zpanel_add(scroll_content, widget_spacer(14));
		Zid busy = widget_text("connecting to Discord...", 11.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP);
		Zpanel_add(scroll_content, busy);
	}
	Zpanel_add(scroll_content, widget_spacer(20));
	Zpanel_add(scroll_content, widget_hairline(0.10f));
	Zpanel_add(scroll_content, widget_spacer(12));
	Zpanel_add(scroll_content, widget_small_caps("privacy"));
	Zpanel_add(scroll_content, widget_spacer(5));
	Zpanel_add(scroll_content, widget_text(
		"The token is kept in ~/.config/ztcord/session.json, readable by your user only. "
		"No password ever touches this app.",
		11.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP));

	if (app->mock) {
		Zpanel_add(scroll_content, widget_spacer(14));
		Zpanel_add(scroll_content, widget_text(
			"The demo tree is local: every channel, message and picture is a fixture.",
			11.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_WRAP));
	}
	if (app->status_line[0]) {
		Zpanel_add(scroll_content, widget_spacer(12));
		Zpanel_add(scroll_content, widget_text(app->status_line, 11.0f, Z_FONT_NORMAL, ztc(ZTC_RED), Z_WRAP));
	}

	Zid scroll = widget_scroll(scroll_content, Z_VERTICAL);
	if (body != Z_INVALID_ID) {
		Zgrid_add_row(body, Z_GRID_STAR, 0);
		Zgrid_place(body, scroll, 0, 0);
	}
	return root;
}

Zid page_login(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	Zid page = Zpage_create();
	Zpage_set_content(page, login_page_content(app));
	return page;
}
