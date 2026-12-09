#pragma once

#include "app.h"

/* Small helpers shared by every page. They keep the Metro language in one
 * place: black, one accent, semilight titles, small caps labels. */

Zid widget_text(const char* text, float size, ZFontFamily family, ZColor color, ZTextWrapping wrap);
Zid widget_column(void);
Zid widget_row(void);
Zid widget_spacer(float height);
Zid widget_hairline(float alpha);
Zid widget_small_caps(const char* text);
Zid widget_caption(const char* text);
Zid widget_button(const char* label, bool accent);
/* Dark Metro surface for zrnui text and password boxes. */
void widget_style_text_box(Zid box);
Zid widget_back_button(App* app);
Zid widget_icon_button(ZSymbol symbol, App* app, ZRoutedCallback callback, void* user_data);
Zid widget_scroll(Zid content, ZOrientation axis);
Zid widget_card(Zid child, float padding);
Zid widget_badge(const char* text, ZColor background);
Zid widget_accent_bar(float width, float height);

/* A stable cache key for an attachment: its id when Discord gave one, else a
 * hash of the file name and size. */
void widget_attachment_key(const Attachment* attachment, char out[96]);

/* Page chrome. `widget_page_scaffold` returns a Grid with an auto header row
 * and a star body row; a page fills `out_header` with widget_header() and
 * `out_body` with its content. */
Zid widget_page_scaffold(App* app, Zid* out_header, Zid* out_body);

/* The header of a list page: the small caps category over the big title. */
Zid widget_list_header(App* app, const char* category, const char* title);

/* The channels of a guild (or the DMs when `guild` is NULL) as one column. */
Zid widget_channel_content(App* app, Guild* guild, float width);

/* Text helpers used by the chat page. */
Zid widget_markdown(App* app, const char* source);
Zid widget_author_line(App* app, Message* message);
Zid widget_message_body(App* app, Message* message);
Zid widget_embed_card(App* app, const Embed* embed);

/* A list of the attachments of a message, then its embeds and reactions. */
Zid widget_message_media(App* app, Message* message);
