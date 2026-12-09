#pragma once

#include <jansson.h>
#include <stdbool.h>

#include "model.h"

typedef struct DiscordDispatch {
	char type[64];
	char channel_id[32];
	char guild_id[32];
	char message_id[32];
	char session_id[160];
	char resume_url[512];
	bool has_message;
	bool has_user;
	Message message;
	User user;
	json_t* root;
} DiscordDispatch;

bool discord_parse_dispatch(const char* json, DiscordDispatch* out);
void discord_dispatch_free(DiscordDispatch* dispatch);

bool discord_parse_user(const json_t* object, User* out);
bool discord_parse_message(const json_t* object, const Model* model, Message* out);
bool discord_parse_channel(const json_t* object, Channel* out);
bool discord_parse_guild(const json_t* object, Guild* out);

/* READY: fills the model with guilds, DMs and the current user. */
bool discord_apply_ready(Model* model, const json_t* root);
/* MESSAGE_CREATE and MESSAGE_UPDATE. */
void discord_apply_message(Model* model, const Message* message);
void discord_apply_message_delete(Model* model, const char* channel_id, const char* message_id);
Channel* discord_ensure_channel(Model* model, const char* channel_id, const char* guild_id,
                                const char* name, ChannelKind kind);

const char* discord_message_content(const json_t* object);
