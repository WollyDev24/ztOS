#pragma once

#include <pthread.h>
#include <stdbool.h>

#include "model.h"
#include "rate_limit.h"

#define DISCORD_API "https://discord.com/api/v10"

typedef struct DiscordRest {
	char token[1024];
	RateLimiter limiter;
	pthread_mutex_t lock;
	bool initialized;
} DiscordRest;

void rest_init(DiscordRest* rest, const char* token);
void rest_destroy(DiscordRest* rest);

bool rest_get_me(DiscordRest* rest, User* out, char* err, size_t err_cap);
bool rest_get_guilds(DiscordRest* rest, Model* model, char* err, size_t err_cap);
bool rest_get_guild_channels(DiscordRest* rest, Guild* guild, char* err, size_t err_cap);
bool rest_get_dms(DiscordRest* rest, Model* model, char* err, size_t err_cap);
bool rest_get_messages(DiscordRest* rest, Channel* channel, const char* before, int limit,
                       char* err, size_t err_cap);
bool rest_send_message(DiscordRest* rest, Channel* channel, const char* content,
                       const char* reply_to, const char* nonce, Message* out,
                       char* err, size_t err_cap);
bool rest_edit_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                       const char* content, Message* out, char* err, size_t err_cap);
bool rest_delete_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                         char* err, size_t err_cap);
bool rest_add_reaction(DiscordRest* rest, const char* channel_id, const char* message_id,
                       const char* emoji, char* err, size_t err_cap);
bool rest_upload(DiscordRest* rest, Channel* channel, const char* content, const char* path,
                 const char* filename, Message* out, char* err, size_t err_cap);
bool rest_ack_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                      char* err, size_t err_cap);
