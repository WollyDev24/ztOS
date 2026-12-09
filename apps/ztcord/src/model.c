#include "model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool grow_array(void** data, int* cap, int needed, size_t item_size) {
	if (needed <= *cap) {
		return true;
	}
	int next = *cap ? *cap * 2 : 8;
	while (next < needed) {
		next *= 2;
	}
	void* memory = realloc(*data, (size_t)next * item_size);
	if (!memory) {
		return false;
	}
	memset((uint8_t*)memory + (size_t)(*cap) * item_size, 0, (size_t)(next - *cap) * item_size);
	*data = memory;
	*cap = next;
	return true;
}

void message_init(Message* message) {
	if (message) {
		memset(message, 0, sizeof *message);
	}
}

void message_free(Message* message) {
	if (!message) {
		return;
	}
	free(message->attachments);
	free(message->embeds);
	free(message->reactions);
	memset(message, 0, sizeof *message);
}

void message_copy(Message* dst, const Message* src) {
	if (!dst || !src) {
		return;
	}
	*dst = *src;
	dst->attachments = NULL;
	dst->attachment_count = 0;
	dst->attachment_cap = 0;
	dst->embeds = NULL;
	dst->embed_count = 0;
	dst->embed_cap = 0;
	dst->reactions = NULL;
	dst->reaction_count = 0;
	dst->reaction_cap = 0;
	if (src->attachment_count > 0) {
		dst->attachments = malloc((size_t)src->attachment_count * sizeof(Attachment));
		if (dst->attachments) {
			memcpy(dst->attachments, src->attachments, (size_t)src->attachment_count * sizeof(Attachment));
			dst->attachment_count = src->attachment_count;
			dst->attachment_cap = src->attachment_count;
		}
	}
	if (src->embed_count > 0) {
		dst->embeds = malloc((size_t)src->embed_count * sizeof(Embed));
		if (dst->embeds) {
			memcpy(dst->embeds, src->embeds, (size_t)src->embed_count * sizeof(Embed));
			dst->embed_count = src->embed_count;
			dst->embed_cap = src->embed_count;
		}
	}
	if (src->reaction_count > 0) {
		dst->reactions = malloc((size_t)src->reaction_count * sizeof(Reaction));
		if (dst->reactions) {
			memcpy(dst->reactions, src->reactions, (size_t)src->reaction_count * sizeof(Reaction));
			dst->reaction_count = src->reaction_count;
			dst->reaction_cap = src->reaction_count;
		}
	}
}

void model_init(Model* model) {
	if (model) {
		memset(model, 0, sizeof *model);
		model->me.presence = PRESENCE_ONLINE;
	}
}

static void free_channels(Channel* channels, int count) {
	if (!channels) {
		return;
	}
	for (int i = 0; i < count; i++) {
		channel_clear_messages(&channels[i]);
	}
	free(channels);
}

void model_free(Model* model) {
	if (!model) {
		return;
	}
	for (int i = 0; i < model->guild_count; i++) {
		free_channels(model->guilds[i].channels, model->guilds[i].channel_count);
	}
	free(model->guilds);
	free_channels(model->dms, model->dm_count);
	memset(model, 0, sizeof *model);
}

Guild* model_add_guild(Model* model, const char* id, const char* name) {
	if (!model || !id) {
		return NULL;
	}
	if (!grow_array((void**)&model->guilds, &model->guild_cap, model->guild_count + 1, sizeof(Guild))) {
		return NULL;
	}
	Guild* guild = &model->guilds[model->guild_count++];
	memset(guild, 0, sizeof *guild);
	str_copy(guild->id, sizeof guild->id, id);
	str_copy(guild->name, sizeof guild->name, name);
	return guild;
}

Guild* model_find_guild(Model* model, const char* id) {
	if (!model || !id) {
		return NULL;
	}
	for (int i = 0; i < model->guild_count; i++) {
		if (strcmp(model->guilds[i].id, id) == 0) {
			return &model->guilds[i];
		}
	}
	return NULL;
}

Channel* guild_add_channel(Guild* guild, const char* id, const char* name, ChannelKind kind) {
	if (!guild || !id) {
		return NULL;
	}
	if (!grow_array((void**)&guild->channels, &guild->channel_cap, guild->channel_count + 1, sizeof(Channel))) {
		return NULL;
	}
	Channel* channel = &guild->channels[guild->channel_count++];
	memset(channel, 0, sizeof *channel);
	str_copy(channel->id, sizeof channel->id, id);
	str_copy(channel->name, sizeof channel->name, name);
	str_copy(channel->guild_id, sizeof channel->guild_id, guild->id);
	str_copy(channel->guild_name, sizeof channel->guild_name, guild->name);
	channel->kind = kind;
	return channel;
}

Channel* model_add_dm(Model* model, const char* id, const char* name, ChannelKind kind) {
	if (!model || !id) {
		return NULL;
	}
	if (!grow_array((void**)&model->dms, &model->dm_cap, model->dm_count + 1, sizeof(Channel))) {
		return NULL;
	}
	Channel* channel = &model->dms[model->dm_count++];
	memset(channel, 0, sizeof *channel);
	str_copy(channel->id, sizeof channel->id, id);
	str_copy(channel->name, sizeof channel->name, name);
	str_copy(channel->dm_user.name, sizeof channel->dm_user.name, name);
	str_copy(channel->dm_user.global_name, sizeof channel->dm_user.global_name, name);
	channel->kind = kind;
	channel->is_group_dm = kind == CHANNEL_GROUP_DM;
	return channel;
}

Channel* model_find_dm(Model* model, const char* id) {
	if (!model || !id) {
		return NULL;
	}
	for (int i = 0; i < model->dm_count; i++) {
		if (strcmp(model->dms[i].id, id) == 0) {
			return &model->dms[i];
		}
	}
	return NULL;
}

Channel* model_find_channel(Model* model, const char* id, Guild** out_guild) {
	if (out_guild) {
		*out_guild = NULL;
	}
	if (!model || !id) {
		return NULL;
	}
	for (int i = 0; i < model->dm_count; i++) {
		if (strcmp(model->dms[i].id, id) == 0) {
			return &model->dms[i];
		}
	}
	for (int i = 0; i < model->guild_count; i++) {
		Guild* guild = &model->guilds[i];
		for (int j = 0; j < guild->channel_count; j++) {
			if (strcmp(guild->channels[j].id, id) == 0) {
				if (out_guild) {
					*out_guild = guild;
				}
				return &guild->channels[j];
			}
		}
	}
	return NULL;
}

Attachment* message_add_attachment(Message* message) {
	if (!message) {
		return NULL;
	}
	if (!grow_array((void**)&message->attachments, &message->attachment_cap, message->attachment_count + 1, sizeof(Attachment))) {
		return NULL;
	}
	Attachment* attachment = &message->attachments[message->attachment_count++];
	memset(attachment, 0, sizeof *attachment);
	return attachment;
}

Embed* message_add_embed(Message* message) {
	if (!message) {
		return NULL;
	}
	if (!grow_array((void**)&message->embeds, &message->embed_cap, message->embed_count + 1, sizeof(Embed))) {
		return NULL;
	}
	Embed* embed = &message->embeds[message->embed_count++];
	memset(embed, 0, sizeof *embed);
	return embed;
}

Reaction* message_add_reaction(Message* message) {
	if (!message) {
		return NULL;
	}
	if (!grow_array((void**)&message->reactions, &message->reaction_cap, message->reaction_count + 1, sizeof(Reaction))) {
		return NULL;
	}
	Reaction* reaction = &message->reactions[message->reaction_count++];
	memset(reaction, 0, sizeof *reaction);
	return reaction;
}

Message* channel_append_message(Channel* channel, const Message* message) {
	if (!channel || !message) {
		return NULL;
	}
	if (!grow_array((void**)&channel->messages, &channel->message_cap, channel->message_count + 1, sizeof(Message))) {
		return NULL;
	}
	Message* slot = &channel->messages[channel->message_count++];
	message_copy(slot, message);
	if (channel->oldest_id[0] == '\0') {
		str_copy(channel->oldest_id, sizeof channel->oldest_id, message->id);
	}
	if (message->id[0]) {
		str_copy(channel->last_message_id, sizeof channel->last_message_id, message->id);
	}
	if (message->timestamp_ms > channel->last_activity_ms) {
		channel->last_activity_ms = message->timestamp_ms;
	}
	return slot;
}

Message* channel_prepend_message(Channel* channel, const Message* message) {
	if (!channel || !message) {
		return NULL;
	}
	if (!grow_array((void**)&channel->messages, &channel->message_cap, channel->message_count + 1, sizeof(Message))) {
		return NULL;
	}
	if (channel->message_count > 0) {
		memmove(&channel->messages[1], &channel->messages[0], (size_t)channel->message_count * sizeof(Message));
	}
	channel->message_count++;
	Message* slot = &channel->messages[0];
	message_copy(slot, message);
	str_copy(channel->oldest_id, sizeof channel->oldest_id, message->id);
	return slot;
}

Message* channel_find_message(Channel* channel, const char* id) {
	if (!channel || !id) {
		return NULL;
	}
	for (int i = 0; i < channel->message_count; i++) {
		if (strcmp(channel->messages[i].id, id) == 0) {
			return &channel->messages[i];
		}
	}
	return NULL;
}

bool channel_remove_message(Channel* channel, const char* id) {
	if (!channel || !id) {
		return false;
	}
	for (int i = 0; i < channel->message_count; i++) {
		if (strcmp(channel->messages[i].id, id) == 0) {
			message_free(&channel->messages[i]);
			if (i + 1 < channel->message_count) {
				memmove(&channel->messages[i], &channel->messages[i + 1], (size_t)(channel->message_count - i - 1) * sizeof(Message));
			}
			channel->message_count--;
			memset(&channel->messages[channel->message_count], 0, sizeof(Message));
			return true;
		}
	}
	return false;
}

void channel_clear_messages(Channel* channel) {
	if (!channel) {
		return;
	}
	for (int i = 0; i < channel->message_count; i++) {
		message_free(&channel->messages[i]);
	}
	free(channel->messages);
	channel->messages = NULL;
	channel->message_count = 0;
	channel->message_cap = 0;
	channel->oldest_id[0] = '\0';
	channel->messages_loaded = false;
	channel->at_end = false;
}

Message* channel_replace_pending(Channel* channel, const char* nonce, const Message* message) {
	if (!channel || !nonce) {
		return NULL;
	}
	for (int i = 0; i < channel->message_count; i++) {
		if (strcmp(channel->messages[i].id, nonce) == 0) {
			Message replacement;
			message_init(&replacement);
			message_copy(&replacement, message);
			message_free(&channel->messages[i]);
			channel->messages[i] = replacement;
			return &channel->messages[i];
		}
	}
	return NULL;
}

void model_recount(Model* model) {
	if (!model) {
		return;
	}
	int total_unread = 0;
	int total_mentions = 0;
	for (int i = 0; i < model->guild_count; i++) {
		Guild* guild = &model->guilds[i];
		int unread = 0;
		int mentions = 0;
		for (int j = 0; j < guild->channel_count; j++) {
			Channel* channel = &guild->channels[j];
			channel->unread = channel->unread_count > 0 || channel->mention_count > 0;
			unread += channel->unread_count > 0 ? 1 : 0;
			mentions += channel->mention_count;
		}
		guild->unread_count = unread;
		guild->mention_count = mentions;
		total_unread += unread;
		total_mentions += mentions;
	}
	for (int i = 0; i < model->dm_count; i++) {
		Channel* channel = &model->dms[i];
		channel->unread = channel->unread_count > 0 || channel->mention_count > 0;
		total_unread += channel->unread_count > 0 ? 1 : 0;
		total_mentions += channel->mention_count;
	}
	model->unread_total = total_unread;
	model->mention_total = total_mentions;
}

void model_mark_read(Model* model, Channel* channel) {
	if (!channel) {
		return;
	}
	channel->unread_count = 0;
	channel->mention_count = 0;
	channel->unread = false;
	model_recount(model);
}

bool message_is_compact(const Message* previous, const Message* current) {
	if (!previous || !current) {
		return false;
	}
	if (previous->author.id[0] == '\0' || current->author.id[0] == '\0') {
		return false;
	}
	if (strcmp(previous->author.id, current->author.id) != 0) {
		return false;
	}
	if (current->referenced_id[0] != '\0') {
		return false;
	}
	if (current->pending || previous->pending) {
		return false;
	}
	if (current->timestamp_ms < previous->timestamp_ms) {
		return false;
	}
	return current->timestamp_ms - previous->timestamp_ms < 5u * 60u * 1000u;
}

const char* user_display_name(const User* user) {
	if (!user) {
		return "unknown";
	}
	if (user->global_name[0]) {
		return user->global_name;
	}
	if (user->name[0]) {
		return user->name;
	}
	return "unknown";
}

const char* user_initial(const User* user, char out[8]) {
	if (!out) {
		return "";
	}
	out[0] = '\0';
	const char* name = user ? user_display_name(user) : "?";
	if (!name || !*name) {
		str_copy(out, 8, "?");
		return out;
	}
	const unsigned char first = (unsigned char)name[0];
	if (first < 0x80) {
		out[0] = (char)toupper(first);
		out[1] = '\0';
		return out;
	}
	/* Keep the first UTF-8 sequence whole: no broken glyphs in the tile. */
	int len = 1;
	if ((first & 0xE0) == 0xC0) {
		len = 2;
	} else if ((first & 0xF0) == 0xE0) {
		len = 3;
	} else if ((first & 0xF8) == 0xF0) {
		len = 4;
	}
	if (len > 7) {
		len = 1;
	}
	memcpy(out, name, (size_t)len);
	out[len] = '\0';
	return out;
}

const char* channel_display_name(const Channel* channel) {
	if (!channel) {
		return "unknown";
	}
	if (channel->kind == CHANNEL_DM || channel->kind == CHANNEL_GROUP_DM) {
		if (channel->is_group_dm && channel->name[0]) {
			return channel->name;
		}
		const char* name = user_display_name(&channel->dm_user);
		if (name && strcmp(name, "unknown") != 0) {
			return name;
		}
		return channel->name[0] ? channel->name : "direct message";
	}
	return channel->name[0] ? channel->name : channel->id;
}

const char* channel_prefix(const Channel* channel) {
	if (!channel) {
		return "";
	}
	return channel->kind == CHANNEL_DM || channel->kind == CHANNEL_GROUP_DM ? "" : "#";
}

const char* attachment_kind_label(const Attachment* attachment) {
	if (!attachment) {
		return "";
	}
	if (attachment->is_video) {
		return "VIDEO";
	}
	if (attachment->is_gif || attachment->is_animated_webp) {
		return "GIF";
	}
	if (attachment->is_image) {
		return "IMAGE";
	}
	return "FILE";
}
