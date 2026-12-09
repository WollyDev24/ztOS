#include "ui/widgets.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "markdown.h"
#include "ui/context.h"

/* ------------------------------------------------------------------ */
/* Small building blocks                                              */
/* ------------------------------------------------------------------ */

Zid widget_text(const char* text, float size, ZFontFamily family, ZColor color, ZTextWrapping wrap) {
	Zid block = Ztext_block_create(text ? text : "");
	Ztext_block_set_font_size(block, size);
	Ztext_block_set_font_family(block, family);
	Ztext_block_set_foreground(block, color);
	Ztext_block_set_text_wrapping(block, wrap);
	return block;
}

Zid widget_column(void) {
	return Zstack_panel_create(Z_VERTICAL);
}

Zid widget_row(void) {
	return Zstack_panel_create(Z_HORIZONTAL);
}

Zid widget_spacer(float height) {
	Zid spacer = Zstack_panel_create(Z_VERTICAL);
	Zelement_set_height(spacer, height);
	return spacer;
}

Zid widget_hairline(float alpha) {
	Zid line = Zborder_create();
	Zborder_set_background(line, theme_with_alpha(ztc(ZTC_TEXT), alpha));
	Zelement_set_height(line, 1.0f);
	return line;
}

Zid widget_accent_bar(float width, float height) {
	Zid bar = Zborder_create();
	Zborder_set_background(bar, theme_accent(app_root(NULL)));
	Zborder_set_corner_radius(bar, (ZCornerRadius){ 1, 1, 1, 1 });
	Zelement_set_width(bar, width);
	Zelement_set_height(bar, height);
	Zelement_set_horizontal_alignment(bar, Z_HALIGN_LEFT);
	return bar;
}

static void copy_upper(char* out, size_t cap, const char* in) {
	if (!out || cap == 0) {
		return;
	}
	size_t i = 0;
	for (; in && *in && i + 1 < cap; in++) {
		out[i++] = (char)toupper((unsigned char)*in);
	}
	out[i] = '\0';
}

Zid widget_small_caps(const char* text) {
	char upper[160];
	copy_upper(upper, sizeof upper, text ? text : "");
	Zid block = widget_text(upper, 10.0f, Z_FONT_SEMIBOLD, ztc(ZTC_SUBTLE), Z_NO_WRAP);
	Ztext_block_set_character_spacing(block, 145);
	return block;
}

Zid widget_caption(const char* text) {
	return widget_text(text ? text : "", 11.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
}

Zid widget_badge(const char* text, ZColor background) {
	Zid border = Zborder_create();
	Zborder_set_background(border, background);
	Zborder_set_corner_radius(border, (ZCornerRadius){ 10, 10, 10, 10 });
	Zborder_set_padding(border, Zthickness(7, 2, 7, 2));
	Zid label = widget_text(text, 10.0f, Z_FONT_SEMIBOLD, ztc(ZTC_BLACK), Z_NO_WRAP);
	Ztext_block_set_text_alignment(label, Z_TEXT_CENTER);
	Zborder_set_child(border, label);
	Zelement_set_horizontal_alignment(border, Z_HALIGN_CENTER);
	Zelement_set_vertical_alignment(border, Z_VALIGN_CENTER);
	return border;
}

Zid widget_card(Zid child, float padding) {
	Zid border = Zborder_create();
	Zborder_set_background(border, ztc(ZTC_CARD));
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness(0, 0, 0, 1));
	Zborder_set_corner_radius(border, (ZCornerRadius){ 4, 4, 4, 4 });
	Zborder_set_padding(border, Zthickness_uniform(padding));
	if (child != Z_INVALID_ID) {
		Zborder_set_child(border, child);
	}
	return border;
}

Zid widget_status_dot(ZColor color, float size) {
	Zid dot = Zborder_create();
	Zborder_set_background(dot, color);
	Zborder_set_corner_radius(dot, (ZCornerRadius){ size * 0.5f, size * 0.5f, size * 0.5f, size * 0.5f });
	Zelement_set_width(dot, size);
	Zelement_set_height(dot, size);
	Zelement_set_horizontal_alignment(dot, Z_HALIGN_LEFT);
	Zelement_set_vertical_alignment(dot, Z_VALIGN_CENTER);
	return dot;
}

Zid widget_avatar(App* app, const User* user, float size) {
	ZColor accent = theme_accent(app_root(app));
	Zid ring = Zborder_create();
	Zborder_set_background(ring, theme_mix(accent, ztc(ZTC_BLACK), 0.68f));
	Zborder_set_border_brush(ring, theme_with_alpha(accent, 0.75f));
	Zborder_set_border_thickness(ring, Zthickness(0, 0, 0, 2));
	Zelement_set_width(ring, size);
	Zelement_set_height(ring, size);
	Zelement_set_horizontal_alignment(ring, Z_HALIGN_LEFT);
	Zelement_set_vertical_alignment(ring, Z_VALIGN_TOP);

	char initial[8];
	user_initial(user, initial);
	Zid label = widget_text(initial, size * 0.42f, Z_FONT_SEMIBOLD, accent, Z_NO_WRAP);
	Ztext_block_set_text_alignment(label, Z_TEXT_CENTER);
	Zelement_set_horizontal_alignment(label, Z_HALIGN_CENTER);
	Zelement_set_vertical_alignment(label, Z_VALIGN_CENTER);
	Zborder_set_child(ring, label);
	return ring;
}

Zid widget_scroll(Zid content, ZOrientation axis) {
	Zid viewer = Zscroll_viewer_create();
	if (axis == Z_VERTICAL) {
		Zscroll_viewer_set_vertical_scrollbar_visibility(viewer, Z_SCROLLBAR_HIDDEN);
		Zscroll_viewer_set_horizontal_scrollbar_visibility(viewer, Z_SCROLLBAR_DISABLED);
	} else {
		Zscroll_viewer_set_vertical_scrollbar_visibility(viewer, Z_SCROLLBAR_DISABLED);
		Zscroll_viewer_set_horizontal_scrollbar_visibility(viewer, Z_SCROLLBAR_HIDDEN);
	}
	if (content != Z_INVALID_ID) {
		Zscroll_viewer_set_content(viewer, content);
	}
	return viewer;
}

void widget_style_button(Zid button, bool accent) {
	Zelement_set_min_size(button, 0, 0);
	Zcontrol_set_padding(button, Zthickness(14, 7, 14, 7));
	Zcontrol_set_font_size(button, 12.0f);
	Zcontrol_set_font_family(button, Z_FONT_SEMIBOLD);
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_horizontal_content_alignment(button, Z_HALIGN_CENTER);
	if (accent) {
		Zcontrol_set_background(button, theme_accent(app_root(NULL)));
		Zcontrol_set_foreground(button, ztc(ZTC_BLACK));
	} else {
		Zcontrol_set_background(button, ztc(0x00101010));
		Zcontrol_set_foreground(button, ztc(ZTC_TEXT));
	}
}

void widget_style_text_box(Zid box) {
	if (box == Z_INVALID_ID) {
		return;
	}
	Zcontrol_set_background(box, ztc(0xFF0B0B0B));
	Zcontrol_set_foreground(box, ztc(ZTC_TEXT));
	Zcontrol_set_border_brush(box, ztc(ZTC_SEPARATOR));
	Zcontrol_set_border_thickness(box, Zthickness_uniform(1));
	Zcontrol_set_padding(box, Zthickness(12, 8, 12, 8));
}

Zid widget_button(const char* label, bool accent) {
	char upper[160];
	copy_upper(upper, sizeof upper, label ? label : "");
	Zid button = Zbutton_create(upper);
	widget_style_button(button, accent);
	return button;
}

Zid widget_icon_button(ZSymbol symbol, App* app, ZRoutedCallback callback, void* user_data) {
	Zid button = Zbutton_create("");
	Zelement_set_min_size(button, 0, 0);
	Zelement_set_width(button, 40);
	Zelement_set_height(button, 40);
	Zcontrol_set_padding(button, Zthickness_uniform(0));
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_background(button, ztc(0x00101010));
	Zcontrol_set_foreground(button, theme_accent(app_root(app)));
	Zid icon = Zsymbol_icon_create(symbol);
	Zcontent_control_set_content(button, icon);
	if (callback) {
		Zbutton_on_click(button, callback, user_data);
	}
	return button;
}

static void back_clicked(Zid sender, void* user_data) {
	App* app = user_data;
	(void)sender;
	app_back(app);
}

Zid widget_back_button(App* app) {
	Zid button = Zbutton_create("");
	Zelement_set_min_size(button, 0, 0);
	Zelement_set_width(button, 38);
	Zelement_set_height(button, 38);
	Zcontrol_set_padding(button, Zthickness_uniform(0));
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_background(button, ztc(0x00101010));
	Zid glyph = widget_text("\xE2\x80\xB9", 30.0f, Z_FONT_LIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_alignment(glyph, Z_TEXT_CENTER);
	Zcontent_control_set_content(button, glyph);
	Zbutton_on_click(button, back_clicked, app);
	return button;
}

/* ------------------------------------------------------------------ */
/* Page chrome                                                        */
/* ------------------------------------------------------------------ */

Zid widget_list_header(App* app, const char* category, const char* title) {
	Zid stack = widget_column();
	Zelement_set_margin(stack, Zthickness(18, 6, 18, 8));
	Zpanel_add(stack, widget_small_caps(category));
	Zid big = widget_text(title ? title : "", 38.0f, Z_FONT_SEMILIGHT, ztc(ZTC_TEXT), Z_NO_WRAP);
	Ztext_block_set_text_trimming(big, Z_TRIM_WORD_ELLIPSIS);
	Zelement_set_margin(big, Zthickness(0, 2, 0, 0));
	Zpanel_add(stack, big);
	Zid bar = widget_accent_bar(26, 2);
	Zelement_set_margin(bar, Zthickness(0, 8, 0, 0));
	Zborder_set_background(bar, theme_accent(app_root(app)));
	Zpanel_add(stack, bar);
	return stack;
}

Zid widget_page_scaffold(App* app, Zid* out_header, Zid* out_body) {
	Zid root = Zgrid_create();
	Zgrid_add_row(root, Z_GRID_AUTO, 0);
	Zgrid_add_row(root, Z_GRID_STAR, 1);

	Zid header = widget_column();
	Zgrid_place(root, header, 0, 0);

	Zid body = Zgrid_create();
	Zgrid_place(root, body, 0, 1);
	if (out_header) {
		*out_header = header;
	}
	if (out_body) {
		*out_body = body;
	}
	(void)app;
	return root;
}

/* ------------------------------------------------------------------ */
/* Toast                                                              */
/* ------------------------------------------------------------------ */

bool widget_clear_toast(App* app) {
	if (!app) {
		return false;
	}
	bool had = app->toast_box != Z_INVALID_ID;
	if (app->toast_box != Z_INVALID_ID) {
		Zelement_destroy(app->toast_box);
	}
	app->toast_box = Z_INVALID_ID;
	app->toast_text = Z_INVALID_ID;
	app->toast_until_ms = 0;
	return had;
}

void widget_show_toast(App* app, const char* text) {
	if (!app || app->frame == Z_INVALID_ID) {
		return;
	}
	widget_clear_toast(app);
	Zid page = Zframe_get_page(app->frame);
	if (page == Z_INVALID_ID) {
		return;
	}
	Zid content = Zpage_get_content(page);
	if (content == Z_INVALID_ID || !Zelement_is_a(content, Z_CLASS_PANEL)) {
		return;
	}
	const float logical_w = app->ui_scale > 0 ? (float)app->width / app->ui_scale : (float)app->width;
	const float logical_h = app->ui_scale > 0 ? (float)app->height / app->ui_scale : (float)app->height;

	Zid popup = Zpopup_create();
	Zpanel_add(content, popup);

	Zid border = Zborder_create();
	Zborder_set_background(border, ztc(0xF20B0B0B));
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness(0, 0, 0, 1));
	Zborder_set_corner_radius(border, (ZCornerRadius){ 4, 4, 4, 4 });
	Zborder_set_padding(border, Zthickness(12, 9, 12, 9));
	Zelement_set_width(border, logical_w - 36.0f);
	Zid label = widget_text(text, 12.0f, Z_FONT_NORMAL, ztc(ZTC_TEXT), Z_WRAP);
	Ztext_block_set_max_lines(label, 3);
	Zborder_set_child(border, label);

	Zpopup_set_child(popup, border);
	Zpopup_set_offset(popup, 18, logical_h - 92.0f);
	Zpopup_set_stays_open(popup, true);
	Zpopup_set_open(popup, true);

	app->toast_box = popup;
	app->toast_text = label;
	app->toast_until_ms = now_ms() + 2800u;
}

const char* widget_relative_time(uint64_t ms, char out[32]) {
	format_relative_short(ms, out, 32);
	return out;
}

/* ------------------------------------------------------------------ */
/* Channel rows                                                       */
/* ------------------------------------------------------------------ */

typedef struct ChannelTap {
	App* app;
	char id[32];
} ChannelTap;

static void channel_tap(Zid sender, void* user_data) {
	(void)sender;
	ChannelTap* tap = user_data;
	if (!tap) {
		return;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(app_model(tap->app), tap->id, &guild);
	if (channel) {
		app_show_channel(tap->app, channel);
	}
	free(tap);
}

Zid widget_channel_row(App* app, Guild* guild, Channel* channel, bool show_guild) {
	if (!channel) {
		return Z_INVALID_ID;
	}
	const bool dm = channel->kind == CHANNEL_DM || channel->kind == CHANNEL_GROUP_DM;
	const bool unread = channel->unread_count > 0 || channel->mention_count > 0;

	Zid content = Zgrid_create();
	Zgrid_add_column(content, Z_GRID_AUTO, 0);
	Zgrid_add_column(content, Z_GRID_STAR, 1);
	Zgrid_add_column(content, Z_GRID_AUTO, 0);

	int column = 0;
	if (dm) {
		Zid avatar = widget_avatar(app, &channel->dm_user, 30);
		Zelement_set_margin(avatar, Zthickness(0, 0, 10, 0));
		Zelement_set_vertical_alignment(avatar, Z_VALIGN_CENTER);
		Zgrid_place(content, avatar, column++, 0);
	} else {
		Zid hash = widget_text(unread ? "#" : "#", 17.0f, Z_FONT_LIGHT,
		                       unread ? theme_accent(app_root(app)) : ztc(ZTC_FAINT), Z_NO_WRAP);
		Zelement_set_margin(hash, Zthickness(2, 0, 8, 0));
		Zelement_set_vertical_alignment(hash, Z_VALIGN_CENTER);
		Zgrid_place(content, hash, column++, 0);
	}

	Zid stack = widget_column();
	Zid name = widget_text(channel_display_name(channel), 15.0f, Z_FONT_SEMILIGHT,
	                       unread ? ztc(ZTC_TEXT) : ztc(0xCCF2F2F2), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zpanel_add(stack, name);

	char preview[192] = "";
	if (show_guild && guild) {
		snprintf(preview, sizeof preview, "%s / %s", guild->name, channel->topic[0] ? channel->topic : "text channel");
	} else if (dm) {
		snprintf(preview, sizeof preview, "%s", channel->is_group_dm ? "group message" : "direct message");
	} else {
		snprintf(preview, sizeof preview, "%s", channel->topic[0] ? channel->topic : "");
	}
	if (preview[0]) {
		Zid caption = widget_text(preview, 10.5f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
		Ztext_block_set_text_trimming(caption, Z_TRIM_WORD_ELLIPSIS);
		Ztext_block_set_max_lines(caption, 1);
		Zpanel_add(stack, caption);
	}
	Zgrid_place(content, stack, column++, 0);

	if (channel->mention_count > 0) {
		char count[16];
		snprintf(count, sizeof count, "%d", channel->mention_count);
		Zid badge = widget_badge(count, theme_accent(app_root(app)));
		Zelement_set_margin(badge, Zthickness(8, 0, 2, 0));
		Zgrid_place(content, badge, column, 0);
	} else if (channel->unread_count > 0) {
		Zid dot = widget_status_dot(theme_accent(app_root(app)), 7);
		Zelement_set_margin(dot, Zthickness(8, 0, 3, 0));
		Zgrid_place(content, dot, column, 0);
	}

	Zid border = Zborder_create();
	Zborder_set_padding(border, Zthickness(10, 7, 10, 7));
	Zborder_set_corner_radius(border, (ZCornerRadius){ 3, 3, 3, 3 });
	Zborder_set_child(border, content);

	Zid button = Zbutton_create("");
	Zelement_set_min_size(button, 0, 0);
	Zcontrol_set_padding(button, Zthickness_uniform(0));
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_background(button, ztc(0x00101010));
	Zcontrol_set_horizontal_content_alignment(button, Z_HALIGN_STRETCH);
	Zcontent_control_set_content(button, border);

	ChannelTap* tap = calloc(1, sizeof *tap);
	if (tap) {
		tap->app = app;
		str_copy(tap->id, sizeof tap->id, channel->id);
		Zbutton_on_click(button, channel_tap, tap);
	}
	Zelement_set_margin(button, Zthickness(0, 1, 0, 0));
	return button;
}

Zid widget_channel_content(App* app, Guild* guild, float width) {
	(void)width;
	Zid stack = widget_column();
	Zid label = widget_small_caps(guild ? guild->name : "direct messages");
	Zelement_set_margin(label, Zthickness(10, 8, 0, 6));
	Zpanel_add(stack, label);
	if (guild) {
		for (int i = 0; i < guild->channel_count; i++) {
			Zpanel_add(stack, widget_channel_row(app, guild, &guild->channels[i], false));
		}
	} else {
		Model* model = app_model(app);
		for (int i = 0; i < model->dm_count; i++) {
			Zpanel_add(stack, widget_channel_row(app, NULL, &model->dms[i], false));
		}
	}
	return stack;
}

/* ------------------------------------------------------------------ */
/* Markdown                                                           */
/* ------------------------------------------------------------------ */

static ZColor span_color(App* app, MdSpanKind kind, ZColor base) {
	switch (kind) {
		case MD_SPAN_LINK:
		case MD_SPAN_MENTION_USER:
		case MD_SPAN_MENTION_CHANNEL:
		case MD_SPAN_MENTION_ROLE:
		case MD_SPAN_MENTION_EVERYONE:
			return theme_accent(app_root(app));
		case MD_SPAN_STRIKE:
			return theme_with_alpha(base, 0.55f);
		default:
			return base;
	}
}

static ZFontFamily span_font(MdSpanKind kind) {
	switch (kind) {
		case MD_SPAN_BOLD:
			return Z_FONT_SEMIBOLD;
		case MD_SPAN_ITALIC:
		case MD_SPAN_UNDERLINE:
			return Z_FONT_SEMILIGHT;
		case MD_SPAN_CODE:
			return Z_FONT_NORMAL;
		default:
			return Z_FONT_NORMAL;
	}
}

static Zid styled_word(App* app, const char* text, MdSpanKind kind, ZColor base, float size) {
	if (kind == MD_SPAN_CODE) {
		Zid border = Zborder_create();
		Zborder_set_background(border, ztc(0xFF161616));
		Zborder_set_corner_radius(border, (ZCornerRadius){ 3, 3, 3, 3 });
		Zborder_set_padding(border, Zthickness(4, 1, 4, 1));
		Zid code = widget_text(text, size - 0.5f, Z_FONT_NORMAL, ztc(0xDDF2F2F2), Z_NO_WRAP);
		Zborder_set_child(border, code);
		Zelement_set_vertical_alignment(border, Z_VALIGN_CENTER);
		return border;
	}
	Zid word = widget_text(text, size, span_font(kind), span_color(app, kind, base), Z_NO_WRAP);
	Zelement_set_vertical_alignment(word, Z_VALIGN_CENTER);
	return word;
}

static void append_space(App* app, Zid wrap, float size, ZColor base) {
	Zid space = widget_text(" ", size, Z_FONT_NORMAL, base, Z_NO_WRAP);
	Zpanel_add(wrap, space);
}

static void append_span_words(App* app, Zid wrap, const MdSpan* span, ZColor base, float size) {
	if (!span || span->kind == MD_SPAN_CODE) {
		if (span && span->text[0]) {
			Zpanel_add(wrap, styled_word(app, span->text, span->kind, base, size));
			append_space(app, wrap, size, base);
		}
		return;
	}
	const char* p = span->text;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\n') {
			p++;
		}
		const char* start = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\n') {
			p++;
		}
		if (p == start) {
			break;
		}
		size_t len = (size_t)(p - start);
		char word[768];
		if (len >= sizeof word) {
			len = sizeof word - 1;
		}
		memcpy(word, start, len);
		word[len] = '\0';
		Zpanel_add(wrap, styled_word(app, word, span->kind, base, size));
		append_space(app, wrap, size, base);
	}
}

static Zid markdown_block(App* app, const MdBlock* block) {
	const ZColor base = ztc(ZTC_TEXT);
	if (block->kind == MD_BLOCK_CODE) {
		StrBuf text;
		sbuf_init(&text);
		for (int i = 0; i < block->span_count; i++) {
			sbuf_append(&text, block->spans[i].text);
		}
		Zid code = widget_text(sbuf_cstr(&text), 11.5f, Z_FONT_NORMAL, ztc(0xDDF2F2F2), Z_WRAP);
		sbuf_free(&text);
		Zid border = Zborder_create();
		Zborder_set_background(border, ztc(0xFF111111));
		Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
		Zborder_set_border_thickness(border, Zthickness(2, 0, 0, 0));
		Zborder_set_corner_radius(border, (ZCornerRadius){ 3, 3, 3, 3 });
		Zborder_set_padding(border, Zthickness(10, 8, 10, 8));
		Zborder_set_child(border, code);
		Zelement_set_margin(border, Zthickness(0, 5, 0, 5));
		return border;
	}
	Zid wrap = Zwrap_panel_create(Z_HORIZONTAL);
	for (int i = 0; i < block->span_count; i++) {
		append_span_words(app, wrap, &block->spans[i], block->kind == MD_BLOCK_QUOTE ? ztc(ZTC_SUBTLE) : base, 14.0f);
	}
	if (block->kind == MD_BLOCK_QUOTE) {
		Zid row = widget_row();
		Zid bar = Zborder_create();
		Zborder_set_background(bar, theme_with_alpha(theme_accent(app_root(app)), 0.75f));
		Zelement_set_width(bar, 3);
		Zelement_set_min_size(bar, 3, 22);
		Zelement_set_margin(bar, Zthickness(0, 1, 10, 1));
		Zelement_set_vertical_alignment(bar, Z_VALIGN_STRETCH);
		Zpanel_add(row, bar);
		Zpanel_add(row, wrap);
		return row;
	}
	return wrap;
}

Zid widget_markdown(App* app, const char* source) {
	Zid stack = widget_column();
	if (!source || !*source) {
		return stack;
	}
	MdDoc doc;
	md_doc_init(&doc);
	if (!md_parse(source, app_model(app), &doc)) {
		Zpanel_add(stack, widget_text(source, 14.0f, Z_FONT_NORMAL, ztc(ZTC_TEXT), Z_WRAP));
		return stack;
	}
	const int block_count = doc.count;
	for (int i = 0; i < block_count; i++) {
		Zid block = markdown_block(app, &doc.blocks[i]);
		if (block != Z_INVALID_ID) {
			Zelement_set_margin(block, Zthickness(0, 2, 0, 2));
			Zpanel_add(stack, block);
		}
	}
	md_doc_free(&doc);
	if (block_count == 0) {
		Zpanel_add(stack, widget_text(source, 14.0f, Z_FONT_NORMAL, ztc(ZTC_TEXT), Z_WRAP));
	}
	return stack;
}

Zid widget_author_line(App* app, Message* message) {
	if (!message) {
		return Z_INVALID_ID;
	}
	Zid row = widget_row();
	ZColor name_color = message->own ? theme_accent(app_root(app)) : ztc(ZTC_TEXT);
	Zid name = widget_text(user_display_name(&message->author), 12.5f, Z_FONT_SEMIBOLD, name_color, Z_NO_WRAP);
	Zpanel_add(row, name);
	if (message->author.bot) {
		Zid bot = widget_badge("BOT", theme_with_alpha(theme_accent(app_root(app)), 0.9f));
		Zelement_set_margin(bot, Zthickness(6, -2, 0, 0));
		Zpanel_add(row, bot);
	}
	char time[32];
	format_message_time(message->timestamp_ms, time, sizeof time);
	Zid when = widget_text(time, 10.0f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
	Zelement_set_margin(when, Zthickness(8, 2, 0, 0));
	Zpanel_add(row, when);
	if (message->edited) {
		Zid edited = widget_text("edited", 9.5f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
		Zelement_set_margin(edited, Zthickness(6, 2, 0, 0));
		Zpanel_add(row, edited);
	}
	return row;
}

/* ------------------------------------------------------------------ */
/* Attachments and embeds                                             */
/* ------------------------------------------------------------------ */

void widget_attachment_key(const Attachment* attachment, char out[96]) {
	if (!attachment || !out) {
		return;
	}
	if (attachment->id[0]) {
		snprintf(out, 96, "att-%s", attachment->id);
		return;
	}
	char hash[20];
	hash_hex(attachment->filename[0] ? attachment->filename : attachment->url, hash, sizeof hash);
	snprintf(out, 96, "att-%s-%ld", hash, attachment->size);
}

typedef struct AttachmentTap {
	App* app;
	Attachment attachment;
} AttachmentTap;

static void attachment_tap(Zid sender, void* user_data) {
	(void)sender;
	AttachmentTap* tap = user_data;
	if (!tap) {
		return;
	}
	app_open_attachment(tap->app, NULL, &tap->attachment);
	free(tap);
}

Zid widget_attachment_card(App* app, Message* message, Attachment* attachment) {
	if (!attachment) {
		return Z_INVALID_ID;
	}
	char key[96];
	widget_attachment_key(attachment, key);
	const bool animated = attachment->is_gif || attachment->is_animated_webp;
	MediaSlot* slot = NULL;
	if (attachment->is_video) {
		/* libav gives us a poster frame; do not hand an mp4 to the image decoder. */
		slot = app_media_get_video_poster(app, key, attachment->local_path, attachment->url, 640, 360);
	} else {
		slot = app_media_get(app, key, attachment->local_path, attachment->url, 640, 480, false);
	}

	Zid inner = widget_column();
	if (slot && slot->image.rgba && slot->image.width > 0) {
		Zid image = Zimage_create();
		Zimage_set_source_rgba(image, slot->image.width, slot->image.height, slot->image.rgba);
		Zimage_set_stretch(image, Z_STRETCH_UNIFORM);
		const float max_w = 286.0f;
		float width = (float)slot->image.width;
		float height = (float)slot->image.height;
		if (width > max_w) {
			height *= max_w / width;
			width = max_w;
		}
		if (height > 260.0f) {
			width *= 260.0f / height;
			height = 260.0f;
		}
		Zelement_set_width(image, width);
		Zelement_set_height(image, height);
		Zelement_set_horizontal_alignment(image, Z_HALIGN_LEFT);
		Zpanel_add(inner, image);
	} else if (slot && slot->failed) {
		Zpanel_add(inner, widget_text(attachment->filename, 12.0f, Z_FONT_NORMAL, ztc(ZTC_RED), Z_WRAP));
	} else {
		Zid placeholder = Zborder_create();
		Zborder_set_background(placeholder, ztc(0xFF141414));
		Zborder_set_corner_radius(placeholder, (ZCornerRadius){ 3, 3, 3, 3 });
		Zelement_set_width(placeholder, 240);
		Zelement_set_height(placeholder, 76);
		Zid loading = widget_text("loading media...", 11.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
		Ztext_block_set_text_alignment(loading, Z_TEXT_CENTER);
		Zelement_set_horizontal_alignment(loading, Z_HALIGN_CENTER);
		Zelement_set_vertical_alignment(loading, Z_VALIGN_CENTER);
		Zborder_set_child(placeholder, loading);
		Zpanel_add(inner, placeholder);
	}

	Zid footer = widget_row();
	Zid name = widget_text(attachment->filename, 10.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
	Ztext_block_set_text_trimming(name, Z_TRIM_WORD_ELLIPSIS);
	Zelement_set_max_size(name, 220, Z_INFINITE);
	Zpanel_add(footer, name);
	Zid kind = widget_text(attachment_kind_label(attachment), 9.5f, Z_FONT_SEMIBOLD, ztc(ZTC_FAINT), Z_NO_WRAP);
	Zelement_set_margin(kind, Zthickness(8, 1, 0, 0));
	Zpanel_add(footer, kind);
	if (animated) {
		Zid gif = widget_badge("GIF", theme_with_alpha(theme_accent(app_root(app)), 0.9f));
		Zelement_set_margin(gif, Zthickness(6, -2, 0, 0));
		Zpanel_add(footer, gif);
	}
	Zelement_set_margin(footer, Zthickness(0, 5, 0, 0));
	Zpanel_add(inner, footer);

	Zid border = Zborder_create();
	Zborder_set_background(border, ztc(0xFF121212));
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness_uniform(1));
	Zborder_set_corner_radius(border, (ZCornerRadius){ 4, 4, 4, 4 });
	Zborder_set_padding(border, Zthickness(8, 8, 8, 8));
	Zborder_set_child(border, inner);

	Zid button = Zbutton_create("");
	Zelement_set_min_size(button, 0, 0);
	Zcontrol_set_padding(button, Zthickness_uniform(0));
	Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
	Zcontrol_set_background(button, ztc(0x00101010));
	Zcontrol_set_horizontal_content_alignment(button, Z_HALIGN_LEFT);
	Zcontent_control_set_content(button, border);
	Zelement_set_horizontal_alignment(button, Z_HALIGN_LEFT);
	Zelement_set_max_size(button, 300, Z_INFINITE);

	AttachmentTap* tap = calloc(1, sizeof *tap);
	if (tap) {
		tap->app = app;
		tap->attachment = *attachment;
		Zbutton_on_click(button, attachment_tap, tap);
	}
	Zelement_set_margin(button, Zthickness(0, 6, 0, 2));
	(void)message;
	return button;
}

Zid widget_embed_card(App* app, const Embed* embed) {
	if (!embed) {
		return Z_INVALID_ID;
	}
	Zid stack = widget_column();
	if (embed->provider[0]) {
		Zpanel_add(stack, widget_small_caps(embed->provider));
	}
	if (embed->title[0]) {
		Zpanel_add(stack, widget_text(embed->title, 15.0f, Z_FONT_SEMIBOLD, theme_accent(app_root(app)), Z_WRAP));
	}
	if (embed->description[0]) {
		Zelement_set_margin(stack, Zthickness(0, 4, 0, 0));
		Zpanel_add(stack, widget_text(embed->description, 12.0f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_WRAP));
	}
	Zid border = Zborder_create();
	Zborder_set_border_brush(border, ztc(ZTC_SEPARATOR));
	Zborder_set_border_thickness(border, Zthickness(2, 0, 1, 1));
	Zborder_set_corner_radius(border, (ZCornerRadius){ 2, 3, 3, 2 });
	Zborder_set_background(border, ztc(0xFF0E0E0E));
	Zborder_set_padding(border, Zthickness(12, 9, 12, 9));
	Zborder_set_child(border, stack);
	Zelement_set_margin(border, Zthickness(0, 5, 0, 3));
	return border;
}

typedef struct ReactTap {
	App* app;
	char channel_id[32];
	char message_id[32];
	char emoji[64];
} ReactTap;

static void reaction_tap(Zid sender, void* user_data) {
	(void)sender;
	ReactTap* tap = user_data;
	if (!tap) {
		return;
	}
	Message message;
	message_init(&message);
	str_copy(message.id, sizeof message.id, tap->message_id);
	str_copy(message.channel_id, sizeof message.channel_id, tap->channel_id);
	app_react(tap->app, &message, tap->emoji);
	free(tap);
}

Zid widget_reaction_row(App* app, Message* message) {
	if (!message || message->reaction_count == 0) {
		return Z_INVALID_ID;
	}
	Zid wrap = Zwrap_panel_create(Z_HORIZONTAL);
	for (int i = 0; i < message->reaction_count; i++) {
		Reaction* reaction = &message->reactions[i];
		Zid pill = Zborder_create();
		Zborder_set_background(pill, reaction->me ? theme_with_alpha(theme_accent(app_root(app)), 0.22f) : ztc(0xFF141414));
		Zborder_set_border_brush(pill, reaction->me ? theme_accent(app_root(app)) : ztc(ZTC_SEPARATOR));
		Zborder_set_border_thickness(pill, Zthickness_uniform(1));
		Zborder_set_corner_radius(pill, (ZCornerRadius){ 11, 11, 11, 11 });
		Zborder_set_padding(pill, Zthickness(7, 2, 7, 2));
		char label[96];
		snprintf(label, sizeof label, "%s %d", reaction->emoji, reaction->count);
		Zborder_set_child(pill, widget_text(label, 11.0f, Z_FONT_NORMAL,
		                                    reaction->me ? theme_accent(app_root(app)) : ztc(ZTC_TEXT), Z_NO_WRAP));

		Zid button = Zbutton_create("");
		Zelement_set_min_size(button, 0, 0);
		Zcontrol_set_padding(button, Zthickness_uniform(0));
		Zcontrol_set_border_thickness(button, Zthickness_uniform(0));
		Zcontrol_set_background(button, ztc(0x00101010));
		Zcontent_control_set_content(button, pill);
		ReactTap* tap = calloc(1, sizeof *tap);
		if (tap) {
			tap->app = app;
			str_copy(tap->channel_id, sizeof tap->channel_id, message->channel_id);
			str_copy(tap->message_id, sizeof tap->message_id, message->id);
			str_copy(tap->emoji, sizeof tap->emoji, reaction->emoji);
			Zbutton_on_click(button, reaction_tap, tap);
		}
		Zelement_set_margin(button, Zthickness(0, 0, 6, 4));
		Zpanel_add(wrap, button);
	}
	return wrap;
}

Zid widget_message_media(App* app, Message* message) {
	if (!message) {
		return Z_INVALID_ID;
	}
	Zid stack = widget_column();
	bool any = false;
	for (int i = 0; i < message->attachment_count; i++) {
		Zid card = widget_attachment_card(app, message, &message->attachments[i]);
		if (card != Z_INVALID_ID) {
			Zpanel_add(stack, card);
			any = true;
		}
	}
	for (int i = 0; i < message->embed_count; i++) {
		Zid card = widget_embed_card(app, &message->embeds[i]);
		if (card != Z_INVALID_ID) {
			Zpanel_add(stack, card);
			any = true;
		}
	}
	Zid reactions = widget_reaction_row(app, message);
	if (reactions != Z_INVALID_ID) {
		Zelement_set_margin(reactions, Zthickness(0, 5, 0, 0));
		Zpanel_add(stack, reactions);
		any = true;
	}
	return any ? stack : Z_INVALID_ID;
}

/* ------------------------------------------------------------------ */
/* Whole messages                                                     */
/* ------------------------------------------------------------------ */

typedef struct MessageHold {
	App* app;
	char channel_id[32];
	char message_id[32];
} MessageHold;

static void message_holding(Zid sender, void* user_data) {
	MessageHold* hold = user_data;
	if (!hold) {
		return;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(app_model(hold->app), hold->channel_id, &guild);
	if (channel) {
		Message* message = channel_find_message(channel, hold->message_id);
		if (message) {
			context_show_message(hold->app, sender, message);
		}
	}
	free(hold);
}

Zid widget_message_block(App* app, Channel* channel, Message* message, bool compact) {
	if (!message) {
		return Z_INVALID_ID;
	}
	Zid outer = Zborder_create();
	if (message->mentioned) {
		Zborder_set_background(outer, theme_with_alpha(theme_accent(app_root(app)), 0.10f));
	}
	Zborder_set_padding(outer, Zthickness(10, compact ? 3 : 7, 10, compact ? 3 : 7));
	Zborder_set_corner_radius(outer, (ZCornerRadius){ 3, 3, 3, 3 });
	Zelement_set_margin(outer, Zthickness(0, 0, 0, 1));

	Zid column = widget_column();

	if (message->referenced_id[0]) {
		Zid reply = widget_row();
		Zid bar = Zborder_create();
		Zborder_set_background(bar, theme_with_alpha(theme_accent(app_root(app)), 0.55f));
		Zelement_set_width(bar, 2);
		Zelement_set_min_size(bar, 2, 16);
		Zelement_set_margin(bar, Zthickness(0, 1, 8, 1));
		Zelement_set_vertical_alignment(bar, Z_VALIGN_STRETCH);
		Zpanel_add(reply, bar);
		char preview[300];
		snprintf(preview, sizeof preview, "replying to %s: %s",
		         message->referenced_author[0] ? message->referenced_author : "someone",
		         message->referenced_preview);
		Zid text = widget_text(preview, 10.5f, Z_FONT_NORMAL, ztc(ZTC_SUBTLE), Z_NO_WRAP);
		Ztext_block_set_text_trimming(text, Z_TRIM_WORD_ELLIPSIS);
		Ztext_block_set_max_lines(text, 1);
		Zpanel_add(reply, text);
		Zelement_set_margin(reply, Zthickness(0, 0, 0, 3));
		Zpanel_add(column, reply);
	}

	Zid content = Zgrid_create();
	Zgrid_add_column(content, Z_GRID_AUTO, 0);
	Zgrid_add_column(content, Z_GRID_STAR, 1);

	Zid core = widget_column();
	if (!compact) {
		Zid author = widget_author_line(app, message);
		Zelement_set_margin(author, Zthickness(0, 0, 0, 2));
		Zpanel_add(core, author);
	}
	if (message->content[0]) {
		Zid body = widget_markdown(app, message->content);
		Zpanel_add(core, body);
	}
	Zid media = widget_message_media(app, message);
	if (media != Z_INVALID_ID) {
		Zpanel_add(core, media);
	}
	if (message->pending) {
		Zid pending = widget_text("sending...", 9.5f, Z_FONT_NORMAL, ztc(ZTC_FAINT), Z_NO_WRAP);
		Zelement_set_margin(pending, Zthickness(0, 2, 0, 0));
		Zpanel_add(core, pending);
	}
	if (message->failed) {
		Zid failed = widget_text("not sent", 9.5f, Z_FONT_SEMIBOLD, ztc(ZTC_RED), Z_NO_WRAP);
		Zpanel_add(core, failed);
	}

	if (compact) {
		Zid spacer = Zstack_panel_create(Z_VERTICAL);
		Zelement_set_width(spacer, 42);
		Zgrid_place(content, spacer, 0, 0);
	} else {
		Zid avatar = widget_avatar(app, &message->author, 34);
		Zelement_set_margin(avatar, Zthickness(0, 0, 9, 0));
		Zelement_set_vertical_alignment(avatar, Z_VALIGN_TOP);
		Zgrid_place(content, avatar, 0, 0);
	}
	Zgrid_place(content, core, 1, 0);
	Zpanel_add(column, content);

	Zborder_set_child(outer, column);
	if (message->pending) {
		Zelement_set_opacity(outer, 0.72f);
	}

	MessageHold* hold = calloc(1, sizeof *hold);
	if (hold) {
		hold->app = app;
		str_copy(hold->channel_id, sizeof hold->channel_id, channel ? channel->id : message->channel_id);
		str_copy(hold->message_id, sizeof hold->message_id, message->id);
		Zelement_on_holding(outer, message_holding, hold);
	}
	return outer;
}
