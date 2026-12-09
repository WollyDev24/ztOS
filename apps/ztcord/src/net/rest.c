#include "rest.h"

#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "discord_parse.h"
#include "http.h"
#include "util.h"

void rest_init(DiscordRest* rest, const char* token) {
	if (!rest) {
		return;
	}
	memset(rest, 0, sizeof *rest);
	str_copy(rest->token, sizeof rest->token, token);
	rl_init(&rest->limiter);
	pthread_mutex_init(&rest->lock, NULL);
	rest->initialized = true;
}

void rest_destroy(DiscordRest* rest) {
	if (rest && rest->initialized) {
		pthread_mutex_destroy(&rest->lock);
		rest->initialized = false;
	}
}

static void sleep_seconds(double seconds) {
	if (seconds <= 0) {
		return;
	}
	struct timespec ts;
	ts.tv_sec = (time_t)seconds;
	ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static bool api_call(DiscordRest* rest, const char* method, const char* path, const char* body,
                     const char* content_type, HttpResponse* out, char* err, size_t err_cap) {
	if (!rest || !rest->initialized) {
		snprintf(err, err_cap, "not signed in");
		return false;
	}
	char url[2048];
	if (str_starts_ci(path, "http")) {
		snprintf(url, sizeof url, "%s", path);
	} else {
		snprintf(url, sizeof url, "%s%s", DISCORD_API, path);
	}
	for (int attempt = 0; attempt < 3; attempt++) {
		pthread_mutex_lock(&rest->lock);
		const double wait = rl_delay_seconds(&rest->limiter, path, monotonic_seconds());
		if (wait > 0) {
			sleep_seconds(wait > 5.0 ? 5.0 : wait);
		}
		const bool ok = http_request(method, url, rest->token, body, content_type, NULL, out);
		out->rate.status = out->status;
		rl_update(&rest->limiter, path, &out->rate, monotonic_seconds());
		pthread_mutex_unlock(&rest->lock);
		if (!ok) {
			snprintf(err, err_cap, "%s", out->error[0] ? out->error : "network error");
			return false;
		}
		if (out->status == 429) {
			double after = out->rate.retry_after;
			if (after <= 0) {
				after = 1.0;
			}
			http_response_free(out);
			sleep_seconds(after > 10.0 ? 10.0 : after);
			continue;
		}
		if (out->status < 200 || out->status >= 300) {
			snprintf(err, err_cap, "Discord returned %ld", out->status);
			return false;
		}
		return true;
	}
	snprintf(err, err_cap, "rate limited");
	return false;
}

bool rest_get_me(DiscordRest* rest, User* out, char* err, size_t err_cap) {
	HttpResponse response;
	http_response_init(&response);
	if (!api_call(rest, "GET", "/users/@me", NULL, NULL, &response, err, err_cap)) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root) {
		snprintf(err, err_cap, "invalid user payload");
		return false;
	}
	const bool ok = discord_parse_user(root, out);
	json_decref(root);
	if (!ok) {
		snprintf(err, err_cap, "cannot read the user");
	}
	return ok;
}

bool rest_get_guilds(DiscordRest* rest, Model* model, char* err, size_t err_cap) {
	HttpResponse response;
	http_response_init(&response);
	if (!api_call(rest, "GET", "/users/@me/guilds", NULL, NULL, &response, err, err_cap)) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root || !json_is_array(root)) {
		json_decref(root);
		snprintf(err, err_cap, "invalid guild payload");
		return false;
	}
	size_t index;
	json_t* item;
	json_array_foreach(root, index, item) {
		const char* id = json_string_value(json_object_get(item, "id"));
		const char* name = json_string_value(json_object_get(item, "name"));
		if (!id) {
			continue;
		}
		Guild* guild = model_find_guild(model, id);
		if (!guild) {
			guild = model_add_guild(model, id, name ? name : "server");
		}
		if (guild && name) {
			str_copy(guild->name, sizeof guild->name, name);
		}
	}
	json_decref(root);
	return true;
}

static ChannelKind kind_from_type(const json_t* type) {
	const int value = json_is_integer(type) ? (int)json_integer_value(type) : 0;
	switch (value) {
		case 0:
			return CHANNEL_TEXT;
		case 5:
			return CHANNEL_ANNOUNCEMENT;
		case 1:
		case 3:
			return CHANNEL_DM;
		case 2:
		case 4:
			return CHANNEL_VOICE;
		default:
			return CHANNEL_TEXT;
	}
}

bool rest_get_guild_channels(DiscordRest* rest, Guild* guild, char* err, size_t err_cap) {
	if (!guild) {
		return false;
	}
	char path[256];
	snprintf(path, sizeof path, "/guilds/%s/channels", guild->id);
	HttpResponse response;
	http_response_init(&response);
	if (!api_call(rest, "GET", path, NULL, NULL, &response, err, err_cap)) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root || !json_is_array(root)) {
		json_decref(root);
		snprintf(err, err_cap, "invalid channel payload");
		return false;
	}
	size_t index;
	json_t* item;
	json_array_foreach(root, index, item) {
		const char* id = json_string_value(json_object_get(item, "id"));
		const char* name = json_string_value(json_object_get(item, "name"));
		if (!id) {
			continue;
		}
		Channel* existing = NULL;
		for (int i = 0; i < guild->channel_count; i++) {
			if (strcmp(guild->channels[i].id, id) == 0) {
				existing = &guild->channels[i];
				break;
			}
		}
		if (!existing) {
			existing = guild_add_channel(guild, id, name ? name : "channel", kind_from_type(json_object_get(item, "type")));
		}
		if (!existing) {
			continue;
		}
		str_copy(existing->name, sizeof existing->name, name ? name : "channel");
		str_copy(existing->topic, sizeof existing->topic, json_string_value(json_object_get(item, "topic")));
		const char* parent = json_string_value(json_object_get(item, "parent_id"));
		str_copy(existing->parent_id, sizeof existing->parent_id, parent);
		const json_t* position = json_object_get(item, "position");
		existing->position = json_is_integer(position) ? (int)json_integer_value(position) : 0;
		existing->nsfw = json_is_true(json_object_get(item, "nsfw"));
	}
	json_decref(root);
	guild->channels_loaded = true;
	return true;
}

bool rest_get_dms(DiscordRest* rest, Model* model, char* err, size_t err_cap) {
	HttpResponse response;
	http_response_init(&response);
	if (!api_call(rest, "GET", "/users/@me/channels", NULL, NULL, &response, err, err_cap)) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root || !json_is_array(root)) {
		json_decref(root);
		snprintf(err, err_cap, "invalid DM payload");
		return false;
	}
	size_t index;
	json_t* item;
	json_array_foreach(root, index, item) {
		const char* id = json_string_value(json_object_get(item, "id"));
		if (!id) {
			continue;
		}
		Channel* channel = model_find_dm(model, id);
		if (!channel) {
			channel = model_add_dm(model, id, "", CHANNEL_DM);
		}
		if (!channel) {
			continue;
		}
		json_t* recipients = json_object_get(item, "recipients");
		if (json_is_array(recipients) && json_array_size(recipients) > 0) {
			discord_parse_user(json_array_get(recipients, 0), &channel->dm_user);
			if (json_array_size(recipients) > 1) {
				channel->kind = CHANNEL_GROUP_DM;
				channel->is_group_dm = true;
				channel->dm_user_count = (int)json_array_size(recipients);
				const char* name = json_string_value(json_object_get(item, "name"));
				str_copy(channel->name, sizeof channel->name, name ? name : "group");
			}
			str_copy(channel->name, sizeof channel->name, json_string_value(json_object_get(item, "name")));
		}
	}
	json_decref(root);
	return true;
}

static int message_cmp(const void* a, const void* b) {
	const Message* ma = a;
	const Message* mb = b;
	const unsigned long long ia = strtoull(ma->id, NULL, 10);
	const unsigned long long ib = strtoull(mb->id, NULL, 10);
	return ia < ib ? -1 : (ia > ib ? 1 : 0);
}

bool rest_get_messages(DiscordRest* rest, Channel* channel, const char* before, int limit,
                       char* err, size_t err_cap) {
	if (!channel) {
		return false;
	}
	char path[512];
	if (before && *before) {
		snprintf(path, sizeof path, "/channels/%s/messages?limit=%d&before=%s", channel->id, limit > 0 ? limit : 50, before);
	} else {
		snprintf(path, sizeof path, "/channels/%s/messages?limit=%d", channel->id, limit > 0 ? limit : 50);
	}
	HttpResponse response;
	http_response_init(&response);
	if (!api_call(rest, "GET", path, NULL, NULL, &response, err, err_cap)) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root || !json_is_array(root)) {
		json_decref(root);
		snprintf(err, err_cap, "invalid message payload");
		return false;
	}
	const size_t count = json_array_size(root);
	Message* batch = count ? calloc(count, sizeof(Message)) : NULL;
	size_t parsed = 0;
	for (size_t i = 0; i < count; i++) {
		Message message;
		message_init(&message);
		if (discord_parse_message(json_array_get(root, i), NULL, &message)) {
			batch[parsed++] = message;
		}
	}
	json_decref(root);
	if (parsed > 1) {
		qsort(batch, parsed, sizeof(Message), message_cmp);
	}
	for (size_t i = 0; i < parsed; i++) {
		if (!channel_find_message(channel, batch[i].id)) {
			if (before && *before) {
				channel_prepend_message(channel, &batch[i]);
			} else {
				channel_append_message(channel, &batch[i]);
			}
		}
		message_free(&batch[i]);
	}
	free(batch);
	if (!before || !*before) {
		const size_t expected = (size_t)(limit > 0 ? limit : 50);
		channel->messages_loaded = true;
		channel->at_end = parsed < expected;
	}
	return true;
}

static json_t* message_payload(const char* content, const char* reply_to, const char* nonce, bool tts) {
	json_t* payload = json_object();
	if (content) {
		json_object_set_new(payload, "content", json_string(content));
	}
	if (nonce && *nonce) {
		json_object_set_new(payload, "nonce", json_string(nonce));
		json_object_set_new(payload, "enforce_nonce", json_true());
	}
	json_object_set_new(payload, "tts", tts ? json_true() : json_false());
	if (reply_to && *reply_to) {
		json_t* reference = json_object();
		json_object_set_new(reference, "message_id", json_string(reply_to));
		json_object_set_new(reference, "fail_if_not_exists", json_false());
		json_object_set_new(payload, "message_reference", reference);
	}
	return payload;
}

bool rest_send_message(DiscordRest* rest, Channel* channel, const char* content,
                       const char* reply_to, const char* nonce, Message* out,
                       char* err, size_t err_cap) {
	if (!channel) {
		return false;
	}
	json_t* payload = message_payload(content, reply_to, nonce, false);
	char* body = json_dumps(payload, 0);
	json_decref(payload);
	if (!body) {
		snprintf(err, err_cap, "out of memory");
		return false;
	}
	char path[256];
	snprintf(path, sizeof path, "/channels/%s/messages", channel->id);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = api_call(rest, "POST", path, body, "application/json", &response, err, err_cap);
	free(body);
	if (!ok) {
		http_response_free(&response);
		return false;
	}
	json_error_t error;
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, &error);
	http_response_free(&response);
	if (!root) {
		snprintf(err, err_cap, "invalid message response");
		return false;
	}
	Message message;
	message_init(&message);
	const bool parsed = discord_parse_message(root, NULL, &message);
	json_decref(root);
	if (!parsed) {
		snprintf(err, err_cap, "cannot read the sent message");
		return false;
	}
	if (out) {
		*out = message;
	} else {
		message_free(&message);
	}
	return true;
}

bool rest_edit_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                       const char* content, Message* out, char* err, size_t err_cap) {
	json_t* payload = json_object();
	json_object_set_new(payload, "content", json_string(content ? content : ""));
	char* body = json_dumps(payload, 0);
	json_decref(payload);
	char path[512];
	snprintf(path, sizeof path, "/channels/%s/messages/%s", channel_id, message_id);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = api_call(rest, "PATCH", path, body, "application/json", &response, err, err_cap);
	free(body);
	if (!ok) {
		http_response_free(&response);
		return false;
	}
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, NULL);
	http_response_free(&response);
	if (root && out) {
		Message message;
		message_init(&message);
		if (discord_parse_message(root, NULL, &message)) {
			*out = message;
		}
	}
	json_decref(root);
	return true;
}

bool rest_delete_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                         char* err, size_t err_cap) {
	char path[512];
	snprintf(path, sizeof path, "/channels/%s/messages/%s", channel_id, message_id);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = api_call(rest, "DELETE", path, NULL, NULL, &response, err, err_cap);
	http_response_free(&response);
	return ok;
}

bool rest_add_reaction(DiscordRest* rest, const char* channel_id, const char* message_id,
                       const char* emoji, char* err, size_t err_cap) {
	char encoded[256];
	url_encode(emoji ? emoji : "", encoded, sizeof encoded);
	char path[768];
	snprintf(path, sizeof path, "/channels/%s/messages/%s/reactions/%s/@me", channel_id, message_id, encoded);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = api_call(rest, "PUT", path, NULL, NULL, &response, err, err_cap);
	http_response_free(&response);
	return ok;
}

bool rest_upload(DiscordRest* rest, Channel* channel, const char* content, const char* path,
                 const char* filename, Message* out, char* err, size_t err_cap) {
	if (!channel || !path) {
		return false;
	}
	size_t len = 0;
	uint8_t* data = read_file(path, &len);
	if (!data) {
		snprintf(err, err_cap, "cannot read %s", path);
		return false;
	}
	json_t* payload = message_payload(content, NULL, NULL, false);
	json_t* attachments = json_array();
	json_t* descriptor = json_object();
	json_object_set_new(descriptor, "id", json_string("0"));
	json_object_set_new(descriptor, "filename", json_string(filename ? filename : basename_ptr(path)));
	json_array_append_new(attachments, descriptor);
	json_object_set_new(payload, "attachments", attachments);
	char* body = json_dumps(payload, 0);
	json_decref(payload);
	if (!body) {
		free(data);
		snprintf(err, err_cap, "out of memory");
		return false;
	}
	HttpFormPart parts[2];
	memset(parts, 0, sizeof parts);
	parts[0].name = "payload_json";
	parts[0].value = body;
	parts[1].name = "files[0]";
	parts[1].filename = filename ? filename : basename_ptr(path);
	parts[1].content_type = "application/octet-stream";
	parts[1].data = data;
	parts[1].len = len;
	char url[768];
	snprintf(url, sizeof url, "%s/channels/%s/messages", DISCORD_API, channel->id);
	pthread_mutex_lock(&rest->lock);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = http_multipart("POST", url, rest->token, parts, 2, &response);
	pthread_mutex_unlock(&rest->lock);
	free(body);
	free(data);
	if (!ok) {
		snprintf(err, err_cap, "%s", response.error[0] ? response.error : "upload failed");
		http_response_free(&response);
		return false;
	}
	if (response.status < 200 || response.status >= 300) {
		snprintf(err, err_cap, "Discord returned %ld", response.status);
		http_response_free(&response);
		return false;
	}
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, NULL);
	http_response_free(&response);
	if (!root) {
		snprintf(err, err_cap, "invalid upload response");
		return false;
	}
	Message message;
	message_init(&message);
	const bool parsed = discord_parse_message(root, NULL, &message);
	json_decref(root);
	if (!parsed) {
		snprintf(err, err_cap, "cannot read the uploaded message");
		return false;
	}
	if (out) {
		*out = message;
	} else {
		message_free(&message);
	}
	return true;
}

bool rest_ack_message(DiscordRest* rest, const char* channel_id, const char* message_id,
                      char* err, size_t err_cap) {
	char path[512];
	snprintf(path, sizeof path, "/channels/%s/messages/%s/ack", channel_id, message_id);
	HttpResponse response;
	http_response_init(&response);
	const bool ok = api_call(rest, "POST", path, "{\"mention_everyone\":false}", "application/json", &response, err, err_cap);
	http_response_free(&response);
	return ok;
}
