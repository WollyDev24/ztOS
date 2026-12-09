#include "ui/video_page.h"

#include <stdio.h>
#include <string.h>

#include "ui/attachments.h"
#include "ui/widgets.h"

static void video_pause_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app->viewer_playing = !app->viewer_playing;
	app_refresh_current(app);
}

static void video_download_clicked(Zid sender, void* user_data) {
	(void)sender;
	App* app = user_data;
	app_download_attachment(app, &app->viewing_attachment);
}

static Zid video_header(App* app) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);

	Zid back = widget_back_button(app);
	Zelement_set_margin(back, Zthickness(10, 20, 6, 0));
	Zelement_set_vertical_alignment(back, Z_VALIGN_TOP);
	Zgrid_place(grid, back, 0, 0);

	Zid stack = widget_column();
	Zelement_set_margin(stack, Zthickness(2, 12, 18, 10));
	Zpanel_add(stack, widget_small_caps("video"));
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

static Zid video_stage(App* app) {
	Zid canvas = Zborder_create();
	Zborder_set_background(canvas, ztc(ZTC_BLACK));
	Zelement_set_margin(canvas, Zthickness(0, 4, 0, 6));

	Attachment* attachment = &app->viewing_attachment;
	const char* path = attachment->local_path[0] ? attachment->local_path : "";
	if (!path[0] && !attachment->url[0]) {
		Zid text = widget_text("No video to show.", 13.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
		Ztext_block_set_text_alignment(text, Z_TEXT_CENTER);
		Zelement_set_horizontal_alignment(text, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(text, Z_VALIGN_CENTER);
		Zborder_set_child(canvas, text);
		return canvas;
	}

	if (app->viewer_clip && strcmp(app->viewer_path, path) != 0) {
		video_close(app->viewer_clip);
		app->viewer_clip = NULL;
	}
	ImageData frame;
	image_data_init(&frame);

	if (!app->viewer_clip && path[0]) {
		char err[256] = "";
		if (!video_open(&app->viewer_clip, path, err, sizeof err)) {
			app->viewer_clip = NULL;
		} else {
			str_copy(app->viewer_path, sizeof app->viewer_path, path);
		}
	}

	int want_w = 0;
	int want_h = 0;
	if (app->viewer_clip && video_has_frames(app->viewer_clip)) {
		video_next_frame(app->viewer_clip, &frame, 960, 540);
		want_w = video_width(app->viewer_clip);
		want_h = video_height(app->viewer_clip);
	}

	if (frame.rgba && frame.width > 0) {
		const float avail_w = (app->ui_scale > 0 ? (float)app->width / app->ui_scale : 360.0f) - 24.0f;
		const float avail_h = (app->ui_scale > 0 ? (float)app->height / app->ui_scale : 740.0f) - 250.0f;
		float width = (float)frame.width;
		float height = (float)frame.height;
		if (width > avail_w) {
			height *= avail_w / width;
			width = avail_w;
		}
		if (height > avail_h) {
			width *= avail_h / height;
			height = avail_h;
		}
		Zid image = Zimage_create();
		Zimage_set_source_rgba(image, frame.width, frame.height, frame.rgba);
		Zimage_set_stretch(image, Z_STRETCH_UNIFORM);
		Zelement_set_width(image, width);
		Zelement_set_height(image, height);
		Zelement_set_horizontal_alignment(image, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(image, Z_VALIGN_CENTER);
		Zborder_set_child(canvas, image);
		app->viewer_image = image;
		app->viewer_next_ms = now_ms() + 40u;
		image_data_free(&frame);
	} else {
		image_data_free(&frame);
		char key[96];
		char hash[20];
		hash_hex(path[0] ? path : attachment->url, hash, sizeof hash);
		snprintf(key, sizeof key, "poster-%s", hash);
		MediaSlot* slot = app_media_get_video_poster(app, key, path, attachment->url, 960, 540);
		if (slot && slot->image.rgba && slot->image.width > 0) {
			Zid image = Zimage_create();
			Zimage_set_source_rgba(image, slot->image.width, slot->image.height, slot->image.rgba);
			Zimage_set_stretch(image, Z_STRETCH_UNIFORM);
			const float avail_w = (app->ui_scale > 0 ? (float)app->width / app->ui_scale : 360.0f) - 24.0f;
			const float avail_h = (app->ui_scale > 0 ? (float)app->height / app->ui_scale : 740.0f) - 250.0f;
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
			Zelement_set_width(image, width);
			Zelement_set_height(image, height);
			Zelement_set_horizontal_alignment(image, Z_HALIGN_CENTER);
			Zelement_set_vertical_alignment(image, Z_VALIGN_CENTER);
			Zborder_set_child(canvas, image);
			app->viewer_image = Z_INVALID_ID;
		} else {
			Zid text = widget_text("decoding the first frame...", 12.0f, Z_FONT_NORMAL,
			                       ztc(ZTC_SUBTLE), Z_NO_WRAP);
			Ztext_block_set_text_alignment(text, Z_TEXT_CENTER);
			Zelement_set_horizontal_alignment(text, Z_HALIGN_CENTER);
			Zelement_set_vertical_alignment(text, Z_VALIGN_CENTER);
			Zborder_set_child(canvas, text);
		}
	}
	(void)want_w;
	(void)want_h;
	return canvas;
}

Zid video_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);
	if (header != Z_INVALID_ID) {
		Zpanel_add(header, video_header(app));
		Zpanel_add(header, widget_hairline(0.10f));
	}
	if (body == Z_INVALID_ID) {
		return root;
	}

	Zgrid_add_row(body, Z_GRID_STAR, 0);
	Zgrid_add_row(body, Z_GRID_AUTO, 1);
	app->viewer_image = Z_INVALID_ID;
	Zgrid_place(body, video_stage(app), 0, 0);

	Zid footer = Zgrid_create();
	Zgrid_add_column(footer, Z_GRID_STAR, 0);
	Zgrid_add_column(footer, Z_GRID_AUTO, 1);
	Zgrid_add_row(footer, Z_GRID_AUTO, 0);
	Zgrid_add_row(footer, Z_GRID_AUTO, 1);

	Attachment* attachment = &app->viewing_attachment;
	char meta[256];
	char duration[32];
	format_duration(video_duration(app->viewer_clip), duration, sizeof duration);
	char size[32];
	attachment_size_label(attachment, size, sizeof size);
	snprintf(meta, sizeof meta, "%s%s%s%s%s%s", attachment->filename,
	         attachment->width > 0 ? "  /  " : "", "",
	         duration[0] ? "  /  " : "", duration, size[0] ? "  /  " : "");
	Zid info = widget_column();
	Zelement_set_margin(info, Zthickness(18, 4, 8, 10));
	Zid name = widget_text(meta, 11.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(info, name);
	if (size[0]) {
		Zpanel_add(info, widget_text(size, 10.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP));
	}
	Zgrid_place(footer, info, 0, 0);

	Zid buttons = widget_row();
	Zelement_set_margin(buttons, Zthickness(0, 0, 12, 4));
	Zelement_set_vertical_alignment(buttons, Z_VALIGN_CENTER);
	Zid pause = widget_icon_button(app->viewer_playing ? Z_SYMBOL_PAUSE : Z_SYMBOL_PLAY,
	                               app, video_pause_clicked, app);
	Zpanel_add(buttons, pause);
	Zid save = widget_icon_button(Z_SYMBOL_DOWNLOAD, app, video_download_clicked, app);
	Zpanel_add(buttons, save);
	Zgrid_place(footer, buttons, 1, 0);

	if (app->viewer_clip) {
		Zid progress = Zprogress_bar_create();
		Zelement_set_name(progress, "video-progress");
		Zrange_base_set_range(progress, 0, 1);
		const double total = video_duration(app->viewer_clip);
		Zrange_base_set_value(progress, total > 0 ? video_position(app->viewer_clip) / total : 0);
		Zelement_set_margin(progress, Zthickness(18, 0, 18, 8));
		Zgrid_place(footer, progress, 0, 1);
	}

	Zgrid_place(body, footer, 0, 1);
	return root;
}

void video_page_tick(App* app, float delta_ms) {
	(void)delta_ms;
	if (!app) {
		return;
	}
	if (!app->frame || app->frame == Z_INVALID_ID) {
		return;
	}
	const bool on_video = Zframe_get_current_source_page_type(app->frame) == page_video;
	if (!on_video) {
		if (app->viewer_clip) {
			video_close(app->viewer_clip);
			app->viewer_clip = NULL;
			app->viewer_path[0] = '\0';
			app->viewer_image = Z_INVALID_ID;
		}
		return;
	}
	if (!app->viewer_clip || !app->viewer_playing || app->viewer_image == Z_INVALID_ID) {
		return;
	}
	const uint64_t now = now_ms();
	if (now < app->viewer_next_ms) {
		return;
	}
	ImageData frame;
	image_data_init(&frame);
	if (video_next_frame(app->viewer_clip, &frame, 960, 540) && frame.rgba) {
		Zimage_set_source_rgba(app->viewer_image, frame.width, frame.height, frame.rgba);
		app->viewer_video_position = video_position(app->viewer_clip);
		Zid progress = Zelement_find_name(app->frame, "video-progress");
		if (progress != Z_INVALID_ID) {
			const double total = video_duration(app->viewer_clip);
			Zrange_base_set_value(progress, total > 0 ? app->viewer_video_position / total : 0);
		}
		app->viewer_next_ms = now + 40u;
	} else {
		app->viewer_next_ms = now + 150u;
	}
	image_data_free(&frame);
}

Zid page_video(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	app->viewer_playing = true;
	app->viewer_video_position = 0;
	Zid page = Zpage_create();
	Zpage_set_content(page, video_page_content(app));
	return page;
}
