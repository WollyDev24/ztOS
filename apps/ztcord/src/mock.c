#include "mock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "util.h"

static uint64_t g_next_id = 900000000000000000ull;

static const char* fixtures_dir(void) {
	const char* dir = getenv("ZTCORD_FIXTURES");
	return dir && *dir ? dir : "fixtures";
}

static void iso_now_offset(int minutes_ago, char out[40], uint64_t* ms_out) {
	const uint64_t now = now_ms();
	const uint64_t ms = now - (uint64_t)minutes_ago * 60000ull;
	if (ms_out) {
		*ms_out = ms;
	}
	const time_t t = (time_t)(ms / 1000u);
	struct tm tm;
	gmtime_r(&t, &tm);
	strftime(out, 40, "%Y-%m-%dT%H:%M:%S.000Z", &tm);
}

static void make_user(User* user, const char* id, const char* name, const char* global, Presence presence) {
	memset(user, 0, sizeof *user);
	str_copy(user->id, sizeof user->id, id);
	str_copy(user->name, sizeof user->name, name);
	str_copy(user->global_name, sizeof user->global_name, global);
	user->presence = presence;
}

static Attachment* add_attachment(Message* message, const char* name, const char* type,
                                  int width, int height, bool gif, bool video) {
	Attachment* attachment = message_add_attachment(message);
	if (!attachment) {
		return NULL;
	}
	char id[32];
	snprintf(id, sizeof id, "%llu", (unsigned long long)g_next_id++);
	str_copy(attachment->id, sizeof attachment->id, id);
	str_copy(attachment->filename, sizeof attachment->filename, name);
	str_copy(attachment->content_type, sizeof attachment->content_type, type);
	attachment->width = width;
	attachment->height = height;
	attachment->is_image = !video;
	attachment->is_gif = gif;
	attachment->is_animated_webp = false;
	attachment->is_video = video;
	char path[PATH_MAX];
	path_join(path, sizeof path, fixtures_dir(), name);
	str_copy(attachment->local_path, sizeof attachment->local_path, path);
	attachment->size = file_size(path);
	if (video) {
		attachment->duration_seconds = 6.0;
	}
	return attachment;
}

static Message* append_message(Channel* channel, const User* author, const char* content, int minutes_ago) {
	Message message;
	message_init(&message);
	snprintf(message.id, sizeof message.id, "%llu", (unsigned long long)(g_next_id++));
	str_copy(message.channel_id, sizeof message.channel_id, channel->id);
	message.author = *author;
	str_copy(message.content, sizeof message.content, content);
	iso_now_offset(minutes_ago, message.timestamp_iso, &message.timestamp_ms);
	message.own = strcmp(author->id, "100") == 0;
	message.pending = false;
	return channel_append_message(channel, &message);
}

static void add_reaction(const char* emoji, int count, bool me, Message* message) {
	Reaction* reaction = message_add_reaction(message);
	if (reaction) {
		str_copy(reaction->emoji, sizeof reaction->emoji, emoji);
		reaction->count = count;
		reaction->me = me;
	}
}

static void seed_general(Channel* channel, const User* me, const User* ava, const User* rin,
                         const User* noah, const User* mia) {
	Message* message = append_message(channel, ava,
		"morning. the new **ztCord** build is up — native, black, and finally smooth on the S8.",
		180);
	add_reaction("☕", 4, true, message);
	add_reaction("🖤", 2, false, message);

	append_message(channel, rin,
		"the long-press menu works with one finger now. 500 ms exactly, scroll takes over at 8 pt.",
		176);
	append_message(channel, noah,
		"> no voice, no WebRTC, no audio calls\nonly text, pictures and short video. that was the brief.",
		170);
	append_message(channel, mia,
		"I pushed the Metro pass last night: small caps category, 40 pt page title, `#000000` everywhere. "
		"<@100> the accent follows the system now.",
		164);

	Message* media = append_message(channel, ava, "", 158);
	Attachment* image = add_attachment(media, "aurora.png", "image/png", 960, 640, false, false);
	(void)image;

	append_message(channel, me,
		"that image pipeline is the part I was worried about. static, animated WebP, GIF, Tenor gifv…",
		150);
	append_message(channel, rin,
		"it is one cache: 250 MB LRU under `~/.cache/ztcord/media`. decode off the UI thread, upload the pixels once.",
		147);
	Message* code = append_message(channel, noah,
		"the gateway state machine, roughly:\n```c\nhello -> identify -> ready\n     \\-> resume -> resumed\n```\nheartbeat is jittered, ACK missed means zombie, so reconnect.",
		140);
	add_reaction("🧠", 3, false, code);

	Message* reply = append_message(channel, mia, "yes. that is the one.", 132);
	str_copy(reply->referenced_id, sizeof reply->referenced_id, channel->messages[channel->message_count - 2].id);
	str_copy(reply->referenced_author, sizeof reply->referenced_author, "Noah");
	str_copy(reply->referenced_preview, sizeof reply->referenced_preview, "the gateway state machine, roughly:");

	Message* gif = append_message(channel, ava, "loop test 👇", 124);
	add_attachment(gif, "loop.gif", "image/gif", 480, 320, true, false);

	Message* video = append_message(channel, rin, "and the poster for the video card.", 118);
	add_attachment(video, "space.mp4", "video/mp4", 640, 360, false, true);

	Message* embed = append_message(channel, noah, "", 110);
	Embed* card = message_add_embed(embed);
	if (card) {
		str_copy(card->type, sizeof card->type, "rich");
		str_copy(card->title, sizeof card->title, "ztCord — design notes");
		str_copy(card->description, sizeof card->description,
		        "Pure black OLED, one accent, no chrome. A pivot for servers and chats, a chat page that gets out of the way.");
		str_copy(card->provider, sizeof card->provider, "ztOS");
		str_copy(card->url, sizeof card->url, "https://ztos.online");
	}

	append_message(channel, me, "shipping it. <@&42> review the copy when you get a minute.", 96);
	channel->last_activity_ms = channel->messages[channel->message_count - 1].timestamp_ms;
	channel->unread_count = 3;
	channel->mention_count = 1;
}

static void seed_design(Channel* channel, const User* ava, const User* mia, const User* me) {
	append_message(channel, mia, "spacing: 18 left and right on a 360 pt grid. headers at 11 pt with 120 tracking.", 240);
	append_message(channel, ava, "keep the title light. the weight is what makes it Metro, not the size.", 232);
	append_message(channel, me, "agreed. Segoe WP Semilight for the title, semibold only for the small caps.", 225);
	append_message(channel, mia, "separators at 12% white. cards at `#0B0B0B`, never gray.", 210);
}

static void seed_media(Channel* channel, const User* rin, const User* noah, const User* me) {
	append_message(channel, noah, "the GIF decoder needs disposal method 3, by the way. previous frame, not background.", 300);
	append_message(channel, rin, "handled. and WebP demux gives us timestamps, so the clock is honest.", 291);
	Message* message = append_message(channel, me, "poster frames for video, then decode on play.", 280);
	add_attachment(message, "poster.png", "image/png", 640, 360, false, false);
	add_reaction("▶", 1, false, message);
}

void mock_set_me(App* app) {
	make_user(&app->model.me, "100", "wolly", "Wolly", PRESENCE_ONLINE);
	app->model.status = PRESENCE_ONLINE;
	app->model.ready = true;
	app->model.from_mock = true;
	app->ready = true;
}

void mock_populate(App* app) {
	model_free(&app->model);
	model_init(&app->model);
	mock_set_me(app);

	User ava, rin, noah, mia;
	make_user(&ava, "201", "ava", "Ava", PRESENCE_ONLINE);
	make_user(&rin, "202", "rin", "Rin", PRESENCE_IDLE);
	make_user(&noah, "203", "noah", "Noah", PRESENCE_DND);
	make_user(&mia, "204", "mia", "Mia", PRESENCE_ONLINE);

	Guild* ztos = model_add_guild(&app->model, "301", "ztOS");
	Guild* metro = model_add_guild(&app->model, "302", "Metro Design");
	Guild* night = model_add_guild(&app->model, "303", "Night Shift");

	if (ztos) {
		Channel* general = guild_add_channel(ztos, "401", "general", CHANNEL_TEXT);
		Channel* design = guild_add_channel(ztos, "402", "design", CHANNEL_TEXT);
		Channel* media = guild_add_channel(ztos, "403", "media", CHANNEL_TEXT);
		guild_add_channel(ztos, "404", "dev", CHANNEL_TEXT);
		guild_add_channel(ztos, "405", "announcements", CHANNEL_ANNOUNCEMENT);
		str_copy(general->topic, sizeof general->topic, "The native client for ztOS. Text, pictures, video.");
		str_copy(design->topic, sizeof design->topic, "Metro, type, spacing, and the colour black.");
		str_copy(media->topic, sizeof media->topic, "Images, GIFs and video posters.");
		if (general) {
			seed_general(general, &app->model.me, &ava, &rin, &noah, &mia);
		}
		if (design) {
			seed_design(design, &ava, &mia, &app->model.me);
		}
		if (media) {
			seed_media(media, &rin, &noah, &app->model.me);
		}
	}
	if (metro) {
		Channel* type = guild_add_channel(metro, "411", "typography", CHANNEL_TEXT);
		Channel* shots = guild_add_channel(metro, "412", "screenshots", CHANNEL_TEXT);
		if (type) {
			append_message(type, &mia, "Selawik is metric-compatible with Segoe. use it, the sizes stay true.", 400);
		}
		if (shots) {
			Message* shot = append_message(shots, &mia, "the first render.", 390);
			add_attachment(shot, "aurora.png", "image/png", 960, 640, false, false);
		}
	}
	if (night) {
		Channel* lounge = guild_add_channel(night, "421", "lounge", CHANNEL_TEXT);
		if (lounge) {
			append_message(lounge, &noah, "anyone else keep the phone at 1% brightness just for this app?", 500);
			append_message(lounge, &rin, "OLED black is a personality.", 492);
		}
	}

	Channel* ava_dm = model_add_dm(&app->model, "501", "Ava", CHANNEL_DM);
	if (ava_dm) {
		ava_dm->dm_user = ava;
		append_message(ava_dm, &ava, "send me the build when it lands.", 70);
		append_message(ava_dm, &app->model.me, "tonight. the cache still needs a pass.", 68);
		append_message(ava_dm, &ava, "❤", 67);
	}
	Channel* rin_dm = model_add_dm(&app->model, "502", "Rin", CHANNEL_DM);
	if (rin_dm) {
		rin_dm->dm_user = rin;
		append_message(rin_dm, &rin, "the gateway resumed on the first try. no duplicate messages.", 90);
	}
	Channel* crew = model_add_dm(&app->model, "503", "design crew", CHANNEL_GROUP_DM);
	if (crew) {
		crew->is_group_dm = true;
		crew->dm_user_count = 3;
		append_message(crew, &mia, "pivot, then list, then chat. three taps to anywhere.", 60);
	}

	model_recount(&app->model);
	app->current_guild[0] = '\0';
	if (ztos && ztos->channel_count > 0) {
		str_copy(app->current_guild, sizeof app->current_guild, ztos->id);
	}
}

void mock_seed_channel(App* app, Channel* channel) {
	if (!channel || channel->message_count > 0) {
		return;
	}
	User system;
	make_user(&system, "999", "ztcord", "ztCord", PRESENCE_OFFLINE);
	append_message(channel, &system, "This is the beginning of the channel. Say something.", 30);
	channel->messages_loaded = true;
	channel->at_end = true;
	(void)app;
}
