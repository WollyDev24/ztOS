#include "discord_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

static const char* str_field(const json_t* object, const char* name) {
	const json_t* value = json_object_get(object, name);
	return json_is_string(value) ? json_string_value(value) : NULL;
}

static int int_field(const json_t* object, const char* name) {
	const json_t* value = json_object_get(object, name);
	return json_is_integer(value) ? (int)json_integer_value(value) : 0;
}

static bool bool_field(const json_t* object, const char* name) {
	return json_is_true(json_object_get(object, name));
}

bool discord_parse_user(const json_t* object, User* out) {
	if (!object || !out) {
		return false;
	}
	memset(out, 0, sizeof *out);
	str_copy(out->id, sizeof out->id, str_field(object, "id"));
	str_copy(out->name, sizeof out->name, str_field(object, "username"));
	str_copy(out->global_name, sizeof out->global_name, str_field(object, "global_name"));
	str_copy(out->avatar, sizeof out->avatar, str_field(object, "avatar"));
	out->bot = bool_field(object, "bot");
	out->presence = PRESENCE_OFFLINE;
	return out->id[0] != '\0';
}

static void parse_attachment(const json_t* object, Message* message) {
	Attachment* attachment = message_add_attachment(message);
	if (!attachment) {
		return;
	}
	str_copy(attachment->id, sizeof attachment->id, str_field(object, "id"));
	str_copy(attachment->filename, sizeof attachment->filename, str_field(object, "filename"));
	str_copy(attachment->url, sizeof attachment->url, str_field(object, "url"));
	str_copy(attachment->proxy_url, sizeof attachment->proxy_url, str_field(object, "proxy_url"));
	str_copy(attachment->content_type, sizeof attachment->content_type, str_field(object, "content_type"));
	const json_t* size = json_object_get(object, "size");
	attachment->size = json_is_integer(size) ? (long)json_integer_value(size) : 0;
	attachment->width = int_field(object, "width");
	attachment->height = int_field(object, "height");
	if (json_is_number(json_object_get(object, "duration_secs"))) {
		attachment->duration_seconds = json_number_value(json_object_get(object, "duration_secs"));
	}
	const char* type = attachment->content_type;
	const char* name = attachment->filename;
	attachment->is_image = (type && str_starts_ci(type, "image/")) || is_image_path(name);
	attachment->is_gif = (type && str_ieq(type, "image/gif")) || is_gif_path(name);
	attachment->is_animated_webp = (type && str_ieq(type, "image/webp") && str_ends_ci(name, ".webp"));
	attachment->is_video = (type && str_starts_ci(type, "video/")) || is_video_path(name);
}

static void parse_embed(const json_t* object, Message* message) {
	Embed* embed = message_add_embed(message);
	if (!embed) {
		return;
	}
	str_copy(embed->type, sizeof embed->type, str_field(object, "type"));
	str_copy(embed->title, sizeof embed->title, str_field(object, "title"));
	str_copy(embed->description, sizeof embed->description, str_field(object, "description"));
	str_copy(embed->url, sizeof embed->url, str_field(object, "url"));
	const json_t* provider = json_object_get(object, "provider");
	if (provider) {
		str_copy(embed->provider, sizeof embed->provider, str_field(provider, "name"));
	}
	const json_t* image = json_object_get(object, "image");
	if (image) {
		str_copy(embed->image_url, sizeof embed->image_url, str_field(image, "url"));
		embed->width = int_field(image, "width");
		embed->height = int_field(image, "height");
	}
	const json_t* video = json_object_get(object, "video");
	if (video) {
		str_copy(embed->video_url, sizeof embed->video_url, str_field(video, "url"));
		const json_t* width = json_object_get(video, "width");
		const json_t* height = json_object_get(video, "height");
		if (json_is_integer(width)) {
			embed->width = (int)json_integer_value(width);
		}
		if (json_is_integer(height)) {
			embed->height = (int)json_integer_value(height);
		}
	}
	const json_t* thumbnail = json_object_get(object, "thumbnail");
	if (thumbnail) {
		str_copy(embed->thumbnail_url, sizeof embed->thumbnail_url, str_field(thumbnail, "url"));
	}
	embed->is_gifv = str_ieq(embed->type, "gifv") || (embed->video_url[0] != '\0' && str_ends_ci(embed->video_url, ".mp4"));
	if (embed->is_gifv) {
		str_copy(embed->video_url, sizeof embed->video_url, embed->video_url);
	}
}

static void parse_reaction(const json_t* object, Message* message) {
	Reaction* reaction = message_add_reaction(message);
	if (!reaction) {
		return;
	}
	const json_t* emoji = json_object_get(object, "emoji");
	if (emoji) {
		const char* name = str_field(emoji, "name");
		const char* id = str_field(emoji, "id");
		if (name) {
			if (id) {
				snprintf(reaction->emoji, sizeof reaction->emoji, ":%s:", name);
			} else {
				snprintf(reaction->emoji, sizeof reaction->emoji, "%s", name);
			}
		}
	}
	reaction->count = int_field(object, "count");
	reaction->me = bool_field(object, "me");
}

bool discord_parse_message(const json_t* object, const Model* model, Message* out) {
	if (!object || !out) {
		return false;
	}
	message_init(out);
	str_copy(out->id, sizeof out->id, str_field(object, "id"));
	str_copy(out->channel_id, sizeof out->channel_id, str_field(object, "channel_id"));
	str_copy(out->content, sizeof out->content, str_field(object, "content"));
	const char* timestamp = str_field(object, "timestamp");
	str_copy(out->timestamp_iso, sizeof out->timestamp_iso, timestamp);
	out->timestamp_ms = parse_iso8601_ms(timestamp);
	const char* edited = str_field(object, "edited_timestamp");
	if (edited) {
		str_copy(out->edited_iso, sizeof out->edited_iso, edited);
		out->edited_ms = parse_iso8601_ms(edited);
		out->edited = true;
	}
	out->pinned = bool_field(object, "pinned");
	out->mention_everyone = bool_field(object, "mention_everyone");
	out->mentioned = out->mention_everyone;
	const json_t* author = json_object_get(object, "author");
	if (author) {
		discord_parse_user(author, &out->author);
	}
	if (model && model->me.id[0] && strcmp(out->author.id, model->me.id) == 0) {
		out->own = true;
	}
	const json_t* attachments = json_object_get(object, "attachments");
	if (json_is_array(attachments)) {
		size_t index;
		json_t* item;
		json_array_foreach(attachments, index, item) {
			parse_attachment(item, out);
		}
	}
	const json_t* embeds = json_object_get(object, "embeds");
	if (json_is_array(embeds)) {
		size_t index;
		json_t* item;
		json_array_foreach(embeds, index, item) {
			parse_embed(item, out);
		}
	}
	const json_t* reactions = json_object_get(object, "reactions");
	if (json_is_array(reactions)) {
		size_t index;
		json_t* item;
		json_array_foreach(reactions, index, item) {
			parse_reaction(item, out);
		}
	}
	const json_t* reference = json_object_get(object, "referenced_message");
	if (json_is_object(reference)) {
		str_copy(out->referenced_id, sizeof out->referenced_id, str_field(reference, "id"));
		const json_t* ref_author = json_object_get(reference, "author");
		if (ref_author) {
			const char* name = str_field(ref_author, "global_name");
			if (!name) {
				name = str_field(ref_author, "username");
			}
			str_copy(out->referenced_author, sizeof out->referenced_author, name);
		}
		const char* content = str_field(reference, "content");
		if (content) {
			snprintf(out->referenced_preview, sizeof out->referenced_preview, "%.*s", 180, content);
		}
	} else {
		const json_t* ref = json_object_get(object, "message_reference");
		if (ref) {
			str_copy(out->referenced_id, sizeof out->referenced_id, str_field(ref, "message_id"));
		}
	}
	return out->id[0] != '\0';
}

bool discord_parse_channel(const json_t* object, Channel* out) {
	if (!object || !out) {
		return false;
	}
	memset(out, 0, sizeof *out);
	str_copy(out->id, sizeof out->id, str_field(object, "id"));
	str_copy(out->name, sizeof out->name, str_field(object, "name"));
	str_copy(out->topic, sizeof out->topic, str_field(object, "topic"));
	str_copy(out->guild_id, sizeof out->guild_id, str_field(object, "guild_id"));
	str_copy(out->parent_id, sizeof out->parent_id, str_field(object, "parent_id"));
	out->position = int_field(object, "position");
	out->nsfw = bool_field(object, "nsfw");
	const int type = int_field(object, "type");
	out->kind = type == 5 ? CHANNEL_ANNOUNCEMENT : (type == 3 ? CHANNEL_GROUP_DM : (type == 1 ? CHANNEL_DM : (type == 2 || type == 4 ? CHANNEL_VOICE : CHANNEL_TEXT)));
	return out->id[0] != '\0';
}

bool discord_parse_guild(const json_t* object, Guild* out) {
	if (!object || !out) {
		return false;
	}
	str_copy(out->id, sizeof out->id, str_field(object, "id"));
	str_copy(out->name, sizeof out->name, str_field(object, "name"));
	return out->id[0] != '\0';
}

Channel* discord_ensure_channel(Model* model, const char* channel_id, const char* guild_id,
                                const char* name, ChannelKind kind) {
	if (!model || !channel_id) {
		return NULL;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(model, channel_id, &guild);
	if (channel) {
		return channel;
	}
	if (guild_id && *guild_id) {
		guild = model_find_guild(model, guild_id);
		if (!guild) {
			guild = model_add_guild(model, guild_id, "server");
		}
		if (guild) {
			return guild_add_channel(guild, channel_id, name ? name : "channel", kind);
		}
	}
	return model_add_dm(model, channel_id, name ? name : "direct message", CHANNEL_DM);
}

static void apply_private_channel(Model* model, const json_t* item) {
	const char* id = str_field(item, "id");
	if (!id) {
		return;
	}
	Channel* channel = model_find_dm(model, id);
	if (!channel) {
		channel = model_add_dm(model, id, "", CHANNEL_DM);
	}
	if (!channel) {
		return;
	}
	str_copy(channel->name, sizeof channel->name, str_field(item, "name"));
	const json_t* recipients = json_object_get(item, "recipients");
	if (json_is_array(recipients) && json_array_size(recipients) > 0) {
		discord_parse_user(json_array_get(recipients, 0), &channel->dm_user);
		channel->dm_user_count = (int)json_array_size(recipients);
		if (channel->dm_user_count > 1) {
			channel->kind = CHANNEL_GROUP_DM;
			channel->is_group_dm = true;
		}
	}
}

bool discord_apply_ready(Model* model, const json_t* root) {
	if (!model || !root) {
		return false;
	}
	model_free(model);
	model_init(model);
	const json_t* user = json_object_get(root, "user");
	if (user) {
		discord_parse_user(user, &model->me);
	}
	model->me.presence = PRESENCE_ONLINE;
	model->status = PRESENCE_ONLINE;
	const json_t* guilds = json_object_get(root, "guilds");
	if (json_is_array(guilds)) {
		size_t index;
		json_t* item;
		json_array_foreach(guilds, index, item) {
			const char* id = str_field(item, "id");
			const char* name = str_field(item, "name");
			if (id) {
				model_add_guild(model, id, name ? name : "server");
			}
		}
	}
	const json_t* private_channels = json_object_get(root, "private_channels");
	if (json_is_array(private_channels)) {
		size_t index;
		json_t* item;
		json_array_foreach(private_channels, index, item) {
			apply_private_channel(model, item);
		}
	}
	model->ready = true;
	model_recount(model);
	return true;
}

void discord_apply_message(Model* model, const Message* message) {
	if (!model || !message || !message->channel_id[0]) {
		return;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(model, message->channel_id, &guild);
	if (!channel) {
		channel = discord_ensure_channel(model, message->channel_id, NULL, NULL, CHANNEL_DM);
	}
	if (!channel) {
		return;
	}
	channel->loading = false;
	Message* existing = channel_find_message(channel, message->id);
	if (existing) {
		Message replacement;
		message_copy(&replacement, message);
		message_free(existing);
		*existing = replacement;
	} else {
		Message copy;
		message_copy(&copy, message);
		const bool matches = channel->message_count == 0 ||
		                     strtoull(copy.id, NULL, 10) > strtoull(channel->messages[channel->message_count - 1].id, NULL, 10);
		if (matches) {
			channel_append_message(channel, &copy);
		} else {
			channel_prepend_message(channel, &copy);
		}
		message_free(&copy);
		if (message->author.id[0] && strcmp(message->author.id, model->me.id) != 0) {
			channel->unread_count++;
			if (message->mentioned) {
				channel->mention_count++;
			}
			model_recount(model);
		}
	}
	if (message->timestamp_ms > channel->last_activity_ms) {
		channel->last_activity_ms = message->timestamp_ms;
	}
}

void discord_apply_message_delete(Model* model, const char* channel_id, const char* message_id) {
	if (!model || !channel_id || !message_id) {
		return;
	}
	Guild* guild = NULL;
	Channel* channel = model_find_channel(model, channel_id, &guild);
	if (channel) {
		channel_remove_message(channel, message_id);
	}
}

bool discord_parse_dispatch(const char* json, DiscordDispatch* out) {
	if (!json || !out) {
		return false;
	}
	memset(out, 0, sizeof *out);
	message_init(&out->message);
	json_error_t error;
	json_t* root = json_loads(json, 0, &error);
	if (!root || !json_is_object(root)) {
		json_decref(root);
		return false;
	}
	out->root = root;
	str_copy(out->type, sizeof out->type, str_field(root, "t"));
	const char* channel = str_field(root, "channel_id");
	str_copy(out->channel_id, sizeof out->channel_id, channel);
	const json_t* data = json_object_get(root, "d");
	if (json_is_object(data)) {
		if (!channel) {
			str_copy(out->channel_id, sizeof out->channel_id, str_field(data, "channel_id"));
		}
		if (!strcmp(out->type, "READY")) {
			discord_parse_user(json_object_get(data, "user"), &out->user);
			out->has_user = true;
			str_copy(out->session_id, sizeof out->session_id, str_field(data, "session_id"));
			const json_t* resume = json_object_get(data, "resume_gateway_url");
			if (json_is_string(resume)) {
				str_copy(out->resume_url, sizeof out->resume_url, resume ? json_string_value(resume) : "");
			}
			const json_t* user = json_object_get(data, "user");
			if (json_is_object(user)) {
				discord_parse_user(user, &out->user);
				out->has_user = true;
			}
		}
		if (!strcmp(out->type, "MESSAGE_CREATE") || !strcmp(out->type, "MESSAGE_UPDATE") ||
		    !strcmp(out->type, "MESSAGE_DELETE")) {
			str_copy(out->channel_id, sizeof out->channel_id, str_field(data, "channel_id"));
			str_copy(out->guild_id, sizeof out->guild_id, str_field(data, "guild_id"));
			str_copy(out->message_id, sizeof out->message_id, str_field(data, "id"));
			if (strcmp(out->type, "MESSAGE_DELETE") != 0) {
				out->has_message = discord_parse_message(data, NULL, &out->message);
			}
		}
		if (!strcmp(out->type, "CHANNEL_CREATE") || !strcmp(out->type, "CHANNEL_UPDATE")) {
			str_copy(out->channel_id, sizeof out->channel_id, str_field(data, "id"));
			str_copy(out->guild_id, sizeof out->guild_id, str_field(data, "guild_id"));
		}
	}
	return true;
}

void discord_dispatch_free(DiscordDispatch* dispatch) {
	if (!dispatch) {
		return;
	}
	message_free(&dispatch->message);
	json_decref(dispatch->root);
	dispatch->root = NULL;
}

const char* discord_message_content(const json_t* object) {
	return str_field(object, "content");
}
