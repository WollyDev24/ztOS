#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "util.h"

typedef enum Presence {
	PRESENCE_OFFLINE = 0,
	PRESENCE_ONLINE,
	PRESENCE_IDLE,
	PRESENCE_DND
} Presence;

typedef enum ChannelKind {
	CHANNEL_TEXT = 0,
	CHANNEL_ANNOUNCEMENT,
	CHANNEL_DM,
	CHANNEL_GROUP_DM,
	CHANNEL_VOICE
} ChannelKind;

typedef struct User {
	char id[32];
	char name[128];
	char global_name[128];
	char avatar[256];
	Presence presence;
	bool bot;
} User;

typedef struct Attachment {
	char id[32];
	char filename[256];
	char url[1024];
	char proxy_url[1024];
	char content_type[128];
	char local_path[PATH_MAX];
	long size;
	int width;
	int height;
	double duration_seconds;
	bool is_image;
	bool is_gif;
	bool is_animated_webp;
	bool is_video;
} Attachment;

typedef struct Embed {
	char type[32];
	char title[512];
	char description[2048];
	char url[1024];
	char provider[128];
	char image_url[1024];
	char video_url[1024];
	char thumbnail_url[1024];
	int width;
	int height;
	double duration_seconds;
	bool is_gifv;
} Embed;

typedef struct Reaction {
	char emoji[64];
	int count;
	bool me;
} Reaction;

typedef struct Message {
	char id[32];
	char channel_id[32];
	User author;
	char content[8192];
	uint64_t timestamp_ms;
	char timestamp_iso[40];
	uint64_t edited_ms;
	char edited_iso[40];
	bool edited;
	bool pinned;
	bool own;
	bool mentioned;
	bool mention_everyone;
	bool pending;
	bool failed;
	char referenced_id[32];
	char referenced_author[128];
	char referenced_preview[256];
	Attachment* attachments;
	int attachment_count;
	int attachment_cap;
	Embed* embeds;
	int embed_count;
	int embed_cap;
	Reaction* reactions;
	int reaction_count;
	int reaction_cap;
} Message;

typedef struct Channel {
	char id[32];
	char name[128];
	char topic[512];
	char guild_id[32];
	char guild_name[128];
	char parent_id[32];
	char parent_name[128];
	char last_message_id[32];
	char oldest_id[32];
	ChannelKind kind;
	int position;
	bool nsfw;
	int unread_count;
	int mention_count;
	bool unread;
	uint64_t last_activity_ms;
	User dm_user;
	bool is_group_dm;
	int dm_user_count;
	Message* messages;
	int message_count;
	int message_cap;
	bool messages_loaded;
	bool loading;
	bool at_end;
} Channel;

typedef struct Guild {
	char id[32];
	char name[128];
	char folder[64];
	int unread_count;
	int mention_count;
	bool channels_loaded;
	Channel* channels;
	int channel_count;
	int channel_cap;
} Guild;

typedef struct Model {
	User me;
	Presence status;
	Guild* guilds;
	int guild_count;
	int guild_cap;
	Channel* dms;
	int dm_count;
	int dm_cap;
	int unread_total;
	int mention_total;
	bool ready;
	bool from_mock;
} Model;

void model_init(Model* model);
void model_free(Model* model);

Guild* model_add_guild(Model* model, const char* id, const char* name);
Guild* model_find_guild(Model* model, const char* id);
Channel* guild_add_channel(Guild* guild, const char* id, const char* name, ChannelKind kind);
Channel* model_add_dm(Model* model, const char* id, const char* name, ChannelKind kind);
Channel* model_find_dm(Model* model, const char* id);
Channel* model_find_channel(Model* model, const char* id, Guild** out_guild);

Message* channel_append_message(Channel* channel, const Message* message);
Message* channel_prepend_message(Channel* channel, const Message* message);
Message* channel_find_message(Channel* channel, const char* id);
bool channel_remove_message(Channel* channel, const char* id);
void channel_clear_messages(Channel* channel);
Message* channel_replace_pending(Channel* channel, const char* nonce, const Message* message);

Attachment* message_add_attachment(Message* message);
Embed* message_add_embed(Message* message);
Reaction* message_add_reaction(Message* message);

void message_init(Message* message);
void message_free(Message* message);
void message_copy(Message* dst, const Message* src);

void model_recount(Model* model);
void model_mark_read(Model* model, Channel* channel);

bool message_is_compact(const Message* previous, const Message* current);
const char* user_display_name(const User* user);
const char* user_initial(const User* user, char out[8]);
const char* channel_display_name(const Channel* channel);
const char* channel_prefix(const Channel* channel);
const char* attachment_kind_label(const Attachment* attachment);
