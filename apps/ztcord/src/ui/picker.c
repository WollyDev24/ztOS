#include "ui/picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/widgets.h"

typedef struct PickTap {
	App* app;
	char path[PATH_MAX];
} PickTap;

static void pick_tap(Zid sender, void* user_data) {
	(void)sender;
	PickTap* tap = user_data;
	if (!tap) {
		return;
	}
	app_attach(tap->app, tap->path);
	app_back(tap->app);
	free(tap);
}

static Zid picker_header(App* app) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);

	Zid back = widget_back_button(app);
	Zelement_set_margin(back, Zthickness(10, 20, 6, 0));
	Zelement_set_vertical_alignment(back, Z_VALIGN_TOP);
	Zgrid_place(grid, back, 0, 0);

	Zid stack = widget_column();
	Zelement_set_margin(stack, Zthickness(2, 12, 18, 10));
	Zpanel_add(stack, widget_small_caps("attach"));
	Zid title = widget_text("media", 38.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Zpanel_add(stack, title);
	Zid bar = widget_accent_bar(26, 2);
	Zborder_set_background(bar, theme_accent(app_root(app)));
	Zelement_set_margin(bar, Zthickness(0, 7, 0, 0));
	Zpanel_add(stack, bar);
	Zgrid_place(grid, stack, 1, 0);
	return grid;
}

static Zid pick_row(App* app, const MediaPick* pick) {
	Zid grid = Zgrid_create();
	Zgrid_add_column(grid, Z_GRID_AUTO, 0);
	Zgrid_add_column(grid, Z_GRID_STAR, 1);

	char key[96];
	const char* thumb_key = picker_thumbnail_cache_key(pick);
	hash_hex(thumb_key, key, sizeof key);
	char cache_key[128];
	snprintf(cache_key, sizeof cache_key, "pick-%s", key);
	MediaSlot* slot = NULL;
	if (pick->video) {
		slot = app_media_get_video_poster(app, cache_key, pick->path, NULL, 240, 180);
	} else {
		slot = app_media_get(app, cache_key, pick->path, NULL, 240, 180, false);
	}

	Zid thumb = Zborder_create();
	Zborder_set_background(thumb, ztc(0xFF141414));
	Zborder_set_corner_radius(thumb, (ZCornerRadius){ 3, 3, 3, 3 });
	Zelement_set_width(thumb, 76);
	Zelement_set_height(thumb, 52);
	Zelement_set_margin(thumb, Zthickness(10, 5, 10, 5));
	Zelement_set_vertical_alignment(thumb, Z_VALIGN_CENTER);
	if (slot && slot->image.rgba && slot->image.width > 0) {
		Zid image = Zimage_create();
		Zimage_set_source_rgba(image, slot->image.width, slot->image.height, slot->image.rgba);
		Zimage_set_stretch(image, Z_STRETCH_UNIFORM);
		Zelement_set_width(image, 76);
		Zelement_set_height(image, 52);
		Zborder_set_child(thumb, image);
	} else {
		Zid glyph = widget_text(pick->video ? "video" : pick->gif ? "gif" : "image",
		                        9.0f, Z_FONT_SEMIBOLD, ztc(ZTC_FAINT), Z_NO_WRAP);
		Ztext_block_set_text_alignment(glyph, Z_TEXT_CENTER);
		Zelement_set_horizontal_alignment(glyph, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(glyph, Z_VALIGN_CENTER);
		Zborder_set_child(thumb, glyph);
	}
	Zgrid_place(grid, thumb, 0, 0);

	Zid stack = widget_column();
	Zelement_set_vertical_alignment(stack, Z_VALIGN_CENTER);
	Zid name = widget_text(pick->name, 13.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(stack, name);
	const char* kind = pick->video ? "video" : pick->gif ? "animation" : "image";
	char meta[128];
	snprintf(meta, sizeof meta, "%s  /  %s", kind, pick->path);
	Zid path = widget_text(meta, 9.5f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(path, Z_TRIM_WORD_ELLIPSIS);
	Ztext_block_set_max_lines(path, 1);
	Zpanel_add(stack, path);
	Zgrid_place(grid, stack, 1, 0);

	Zid border = Zborder_create();
	Zborder_set_padding(border, Zthickness(0, 3, 0, 3));
	Zborder_set_child(border, grid);

	Zid button = Zbutton_create("");
	Zelement_set_min_size(button, 0, 0);
	Zcontrol_set_padding(button, Zthickness_uniform(0));
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_background(button, ztc(0x00101010));
	Zcontrol_set_horizontal_content_alignment(button, Z_HALIGN_STRETCH);
	Zcontent_control_set_content(button, border);
	PickTap* tap = calloc(1, sizeof *tap);
	if (tap) {
		tap->app = app;
		str_copy(tap->path, sizeof tap->path, pick->path);
		Zbutton_on_click(button, pick_tap, tap);
	}
	Zid line = Zborder_create();
	Zborder_set_child(line, button);
	Zborder_set_border_brush(line, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(line, Zthickness(0, 0, 0, 1));
	return line;
}

Zid picker_page_content(App* app) {
	Zid header = Z_INVALID_ID;
	Zid body = Z_INVALID_ID;
	Zid root = widget_page_scaffold(app, &header, &body);
	if (header != Z_INVALID_ID) {
		Zpanel_add(header, picker_header(app));
		Zpanel_add(header, widget_hairline(0.10f));
	}
	if (body == Z_INVALID_ID) {
		return root;
	}

	if (!app->picker_loaded) {
		picker_init(&app->picker);
		const char* fixtures = getenv("ZTCORD_FIXTURES");
		/* With --fixtures, show only the demo set; otherwise scan the user's
		 * pictures and downloads (picker_scan adds the bundled fixtures too). */
		picker_scan(&app->picker, fixtures && *fixtures ? fixtures : NULL);
		app->picker_loaded = true;
	}

	Zid column = widget_column();
	Zelement_set_margin(column, Zthickness(8, 4, 10, 20));

	if (app->picker.count == 0) {
		Zid empty = widget_text("No pictures or videos found. Put files in ~/Pictures, ~/Downloads, "
		                        "or the ztCord fixtures directory.",
		                        12.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP);
		Zelement_set_margin(empty, Zthickness(12, 18, 12, 0));
		Zpanel_add(column, empty);
	} else {
		for (int i = 0; i < app->picker.count; i++) {
			Zpanel_add(column, pick_row(app, &app->picker.items[i]));
		}
	}

	Zid note = widget_small_caps("tap a file to attach it");
	Zelement_set_margin(note, Zthickness(12, 16, 12, 0));
	Zpanel_add(column, note);

	Zgrid_add_row(body, Z_GRID_STAR, 0);
	Zgrid_place(body, widget_scroll(column, Z_VERTICAL), 0, 0);
	return root;
}

Zid page_picker(Zid frame, void* parameter) {
	(void)frame;
	App* app = parameter;
	Zid page = Zpage_create();
	Zpage_set_content(page, picker_page_content(app));
	return page;
}
