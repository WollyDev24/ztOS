#include <stdio.h>
#include <string.h>

#include "model.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

static void add_message(Channel* channel, const char* id, const char* author, uint64_t when) {
	Message message;
	message_init(&message);
	str_copy(message.id, sizeof message.id, id);
	str_copy(message.channel_id, sizeof message.channel_id, channel->id);
	str_copy(message.author.id, sizeof message.author.id, author);
	str_copy(message.author.name, sizeof message.author.name, author);
	snprintf(message.content, sizeof message.content, "message %s", id);
	message.timestamp_ms = when;
	channel_append_message(channel, &message);
	message_free(&message);
}

int main(void) {
	Model model;
	model_init(&model);
	str_copy(model.me.id, sizeof model.me.id, "me");
	str_copy(model.me.name, sizeof model.me.name, "wolly");

	Guild* guild = model_add_guild(&model, "g1", "ztOS");
	CHECK(guild != NULL);
	CHECK(model_find_guild(&model, "g1") == guild);
	Channel* general = guild_add_channel(guild, "c1", "general", CHANNEL_TEXT);
	Channel* design = guild_add_channel(guild, "c2", "design", CHANNEL_TEXT);
	CHECK(general != NULL && design != NULL);
	CHECK(guild->channel_count == 2);
	str_copy(general->guild_name, sizeof general->guild_name, guild->name);
	CHECK(strcmp(channel_display_name(general), "general") == 0);

	add_message(general, "m1", "ava", 1000);
	add_message(general, "m2", "ava", 2000);
	add_message(general, "m3", "rin", 3000);
	CHECK(general->message_count == 3);
	CHECK(channel_find_message(general, "m2") != NULL);
	CHECK(channel_find_message(general, "nope") == NULL);
	CHECK(message_is_compact(&general->messages[0], &general->messages[1]));
	CHECK(!message_is_compact(&general->messages[1], &general->messages[2]));

	Message copy;
	message_init(&copy);
	message_copy(&copy, &general->messages[2]);
	CHECK(strcmp(copy.id, "m3") == 0);
	CHECK(strcmp(copy.content, "message m3") == 0);
	message_free(&copy);

	Attachment* attachment = message_add_attachment(&general->messages[0]);
	CHECK(attachment != NULL);
	str_copy(attachment->filename, sizeof attachment->filename, "loop.gif");
	attachment->is_image = true;
	attachment->is_gif = true;
	CHECK(strcmp(attachment_kind_label(attachment), "GIF") == 0);
	Reaction* reaction = message_add_reaction(&general->messages[0]);
	CHECK(reaction != NULL);
	str_copy(reaction->emoji, sizeof reaction->emoji, "heart");
	reaction->count = 2;
	CHECK(general->messages[0].reaction_count == 1);

	Channel* dm = model_add_dm(&model, "d1", "Ava", CHANNEL_DM);
	CHECK(dm != NULL);
	str_copy(dm->dm_user.id, sizeof dm->dm_user.id, "ava");
	str_copy(dm->dm_user.name, sizeof dm->dm_user.name, "ava");
	CHECK(model_find_dm(&model, "d1") == dm);
	Guild* owner = NULL;
	CHECK(model_find_channel(&model, "c2", &owner) == design);
	CHECK(owner == guild);

	general->unread_count = 3;
	general->mention_count = 1;
	model_recount(&model);
	/* unread_total counts channels with unread messages, not messages. */
	CHECK(model.unread_total >= 1);
	CHECK(model.mention_total >= 1);
	model_mark_read(&model, general);
	CHECK(general->unread_count == 0 && general->mention_count == 0);

	CHECK(channel_remove_message(general, "m2"));
	CHECK(general->message_count == 2);
	CHECK(!channel_remove_message(general, "m2"));

	channel_clear_messages(general);
	CHECK(general->message_count == 0);
	model_free(&model);
	return 0;
}
