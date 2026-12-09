#include "ui/media_viewer.h"

#include <stdio.h>
#include <string.h>

#include "ui/attachments.h"
#include "ui/widgets.h"

static void media_pause_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app->viewer_playing = !app->viewer_playing;
	app_refresh_current(app);
}

static void media_download_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app_download_attachment(app, &app->viewing_attachment);
}

static Zid media_header(App* app) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);

	Zid back = widget_back_button(app);
	Zelement_set_margin(back, Zthickness(10, 20, 6, 0));
	Zelement_set_vertical_alignment(back, Z_VALIGN_TOP);
	Zgrid_place(grid, back, 0, 0);

	Zid stack = widget_column();
	Zelement_set_margin(stack, Zthickness(2, 12, 18, 10));
	Zpanel_add(stack, widget_small_caps("attachment"));
	Zid title = widget_text(app->viewing_title, 30.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(title, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(stack, title);
	Zid bar = widget_accent_bar(26, 2);
	Zborder_set_background(bar, theme_accent(app_root(app)));
	Zelement_set_margin(bar, Zthickness(0, 7, 0, 0));
	Zpanel_add(stack, bar);
	Zgrid_place(grid, stack, 1, 0);
	return grid;
}

Zid media_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);
	if (header != Z_INVALID_ID) {
		Zpanel_add(header, media_header(app));
		Zpanel_add(header, widget_hairline(0.10f));
	}
	if (body == Z_INVALID_ID) {
		return root;
	}

	Zgrid_add_row(body, Z_GRID_STAR, 0);
	Zgrid_add_row(body, Z_GRID_AUTO, 1);

	Attachment* attachment = &app->viewing_attachment;
	char key[96];
	widget_attachment_key(attachment, key);
	str_copy(app->viewer_key, sizeof app->viewer_key, key);
	app->viewer_image = Z_INVALID_ID;
	app->viewer_anim = false;

	MediaSlot* slot = app_media_get(app, key, attachment->local_path, attachment->url,
	                                1280, 1600, true);
	Zid stage = Zgrid_create();
	Zgrid_add_row(stage, Z_GRID_STAR, 0);
	Zid canvas = Zborder_create();
	Zborder_set_background(canvas, ztc(ZTC_BLACK));
	Zgrid_place(stage, canvas, 0, 0);

	if (slot && slot->image.rgba && slot->image.width > 0) {
		const float avail_w = (app->ui_scale > 0 ? (float)app->width / app->ui_scale : 360.0f) - 28.0f;
		const float avail_h = (app->ui_scale > 0 ? (float)app->height / app->ui_scale : 740.0f) - 200.0f;
		float width = (float)slot->image.width;
		float height = (float)slot->image.height;
		if (width > avail_w) {
			height *= avail_w / width;
			width = avail_w;
		}
		if (height > avail_h) {
			width *= avail_h / height;
			height = avail_h;
		}
		Zid image = Zimage_create();
		Zimage_set_source_rgba(image, slot->image.width, slot->image.height, slot->image.rgba);
		Zimage_set_stretch(image, Z_STRETCH_UNIFORM);
		Zelement_set_width(image, width);
		Zelement_set_height(image, height);
		Zelement_set_horizontal_alignment(image, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(image, Z_VALIGN_CENTER);
		Zborder_set_child(canvas, image);
		app->viewer_image = image;
		app->viewer_anim = slot->animated && slot->anim.count > 0;
		app->viewer_frame = 0;
		app->viewer_next_ms = now_ms() + 8u;
	} else {
		Zid message = widget_text(slot && slot->failed ? "cannot decode this attachment" : "loading media...",
		                          12.0f, Z_FONT_NORMAL, slot && slot->failed ? ztc(ZTC_RED) : ztc(ZTC_SUBTLE),
		                          Z_NO_WRAP);
		Ztext_block_set_text_alignment(message, Z_TEXT_CENTER);
		Zelement_set_horizontal_alignment(message, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(message, Z_VALIGN_CENTER);
		Zborder_set_child(canvas, message);
	}
	Zelement_set_margin(stage, Zthickness(0, 4, 0, 8));
	Zgrid_place(body, stage, 0, 0);

	Zid footer = Zgrid_create();
	Zgrid_add_column(footer, Z_GRID_STAR, 0);
	Zgrid_add_column(footer, Z_GRID_AUTO, 1);
	Zgrid_add_row(footer, Z_GRID_AUTO, 0);
	Zgrid_add_row(footer, Z_GRID_AUTO, 1);

	Zid info = widget_column();
	Zelement_set_margin(info, Zthickness(18, 4, 8, 10));
	Zid name = widget_text(attachment->filename, 12.0f, Z_FONT_SEMIBOLD, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(info, name);
	char meta[192];
	char size[32];
	attachment_size_label(attachment, size, sizeof size);
	if (slot && slot->image.width > 0) {
		snprintf(meta, sizeof meta, "%s  /  %dx%d%s%s", attachment_media_label(attachment),
		         slot->image.width, slot->image.height, size[0] ? "  /  " : "", size);
	} else {
		snprintf(meta, sizeof meta, "%s%s%s", attachment_media_label(attachment),
		         size[0] ? "  /  " : "", size);
	}
	Zpanel_add(info, widget_text(meta, 10.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP));
	if (app->viewer_anim) {
		Zid note = widget_text(app->viewer_playing ? "animation playing" : "animation paused",
		                       10.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
		Zelement_set_margin(note, Zthickness(0, 3, 0, 0));
		Zpanel_add(info, note);
	}
	Zgrid_place(footer, info, 0, 0);

	Zid buttons = widget_row();
	Zelement_set_margin(buttons, Zthickness(0, 0, 12, 8));
	Zelement_set_vertical_alignment(buttons, Z_VALIGN_CENTER);
	if (app->viewer_anim) {
		Zid pause = widget_icon_button(app->viewer_playing ? Z_SYMBOL_PAUSE : Z_SYMBOL_PLAY,
		                               app, media_pause_clicked, app);
		Zpanel_add(buttons, pause);
	}
	Zid save = widget_icon_button(Z_SYMBOL_DOWNLOAD, app, media_download_clicked, app);
	Zpanel_add(buttons, save);
	Zgrid_place(footer, buttons, 1, 0);

	Zgrid_place(body, footer, 0, 1);
	return root;
}

void media_page_tick(App* app, float delta_ms) {
	(void)delta_ms;
	if (!app || app->frame == Z_INVALID_ID) {
		return;
	}
	if (Zframe_get_current_source_page_type(app->frame) != page_media) {
		return;
	}
	if (!app->viewer_anim || !app->viewer_playing || app->viewer_image == Z_INVALID_ID) {
		return;
	}
	MediaSlot* slot = app_media_slot(app, app->viewer_key);
	if (!slot || !slot->animated || slot->anim.count <= 0) {
		return;
	}
	const uint64_t now = now_ms();
	if (now < app->viewer_next_ms) {
		return;
	}
	if (app->viewer_frame >= slot->anim.count) {
		app->viewer_frame = 0;
	}
	AnimFrame* frame = &slot->anim.frames[app->viewer_frame];
	if (frame->rgba && slot->anim.width > 0 && slot->anim.height > 0) {
		Zimage_set_source_rgba(app->viewer_image, slot->anim.width, slot->anim.height, frame->rgba);
	}
	int delay = frame->delay_ms > 0 ? frame->delay_ms : 100;
	app->viewer_next_ms = now + (uint64_t)delay;
	app->viewer_frame = (app->viewer_frame + 1) % slot->anim.count;
}

Zid page_media(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	app->viewer_playing = true;
	Zid page = Zpage_create();
	Zpage_set_content(page, media_page_content(app));
	return page;
}
