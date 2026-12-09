#include "markdown.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void md_doc_init(MdDoc* doc) {
	if (doc) {
		memset(doc, 0, sizeof *doc);
	}
}

void md_doc_free(MdDoc* doc) {
	if (!doc) {
		return;
	}
	for (int i = 0; i < doc->count; i++) {
		free(doc->blocks[i].spans);
	}
	free(doc->blocks);
	memset(doc, 0, sizeof *doc);
}

static MdBlock* md_add_block(MdDoc* doc, MdBlockKind kind) {
	if (!doc) {
		return NULL;
	}
	if (doc->count >= doc->cap) {
		const int next = doc->cap ? doc->cap * 2 : 8;
		MdBlock* blocks = realloc(doc->blocks, (size_t)next * sizeof(MdBlock));
		if (!blocks) {
			return NULL;
		}
		memset(blocks + doc->cap, 0, (size_t)(next - doc->cap) * sizeof(MdBlock));
		doc->blocks = blocks;
		doc->cap = next;
	}
	MdBlock* block = &doc->blocks[doc->count++];
	memset(block, 0, sizeof *block);
	block->kind = kind;
	return block;
}

static MdSpan* md_add_span(MdBlock* block, MdSpanKind kind) {
	if (!block) {
		return NULL;
	}
	if (block->span_count >= MD_BLOCK_SPAN_MAX) {
		return NULL;
	}
	if (block->span_count >= block->span_cap) {
		const int next = block->span_cap ? block->span_cap * 2 : 8;
		MdSpan* spans = realloc(block->spans, (size_t)next * sizeof(MdSpan));
		if (!spans) {
			return NULL;
		}
		memset(spans + block->span_cap, 0, (size_t)(next - block->span_cap) * sizeof(MdSpan));
		block->spans = spans;
		block->span_cap = next;
	}
	MdSpan* span = &block->spans[block->span_count++];
	memset(span, 0, sizeof *span);
	span->kind = kind;
	return span;
}

static void md_set_text(MdSpan* span, const char* text, size_t len) {
	if (!span) {
		return;
	}
	if (len >= sizeof span->text) {
		len = sizeof span->text - 1;
	}
	memcpy(span->text, text, len);
	span->text[len] = '\0';
}

static void md_append_text(MdBlock* block, const char* text, size_t len) {
	if (!block || len == 0) {
		return;
	}
	if (block->span_count > 0) {
		MdSpan* last = &block->spans[block->span_count - 1];
		if (last->kind == MD_SPAN_TEXT) {
			const size_t used = strlen(last->text);
			const size_t room = sizeof last->text - used - 1;
			const size_t take = len < room ? len : room;
			memcpy(last->text + used, text, take);
			last->text[used + take] = '\0';
			return;
		}
	}
	MdSpan* span = md_add_span(block, MD_SPAN_TEXT);
	md_set_text(span, text, len);
}

static const User* find_user(const Model* model, const char* id) {
	if (!model || !id) {
		return NULL;
	}
	if (strcmp(model->me.id, id) == 0) {
		return &model->me;
	}
	for (int i = 0; i < model->dm_count; i++) {
		const Channel* channel = &model->dms[i];
		if (strcmp(channel->dm_user.id, id) == 0) {
			return &channel->dm_user;
		}
		for (int m = 0; m < channel->message_count; m++) {
			if (strcmp(channel->messages[m].author.id, id) == 0) {
				return &channel->messages[m].author;
			}
		}
	}
	for (int g = 0; g < model->guild_count; g++) {
		const Guild* guild = &model->guilds[g];
		for (int c = 0; c < guild->channel_count; c++) {
			const Channel* channel = &guild->channels[c];
			for (int m = 0; m < channel->message_count; m++) {
				if (strcmp(channel->messages[m].author.id, id) == 0) {
					return &channel->messages[m].author;
				}
			}
		}
	}
	return NULL;
}

static const Channel* find_channel(const Model* model, const char* id) {
	if (!model || !id) {
		return NULL;
	}
	for (int i = 0; i < model->dm_count; i++) {
		if (strcmp(model->dms[i].id, id) == 0) {
			return &model->dms[i];
		}
	}
	for (int g = 0; g < model->guild_count; g++) {
		for (int c = 0; c < model->guilds[g].channel_count; c++) {
			if (strcmp(model->guilds[g].channels[c].id, id) == 0) {
				return &model->guilds[g].channels[c];
			}
		}
	}
	return NULL;
}

static size_t find_close(const char* text, size_t from, const char* needle) {
	const char* found = strstr(text + from, needle);
	return found ? (size_t)(found - text) : SIZE_MAX;
}

static void parse_inline(const char* text, size_t len, const Model* model, MdBlock* block) {
	size_t i = 0;
	while (i < len) {
		const char c = text[i];
		if (c == '\\' && i + 1 < len) {
			md_append_text(block, &text[i + 1], 1);
			i += 2;
			continue;
		}
		if (i + 1 < len && c == '*' && text[i + 1] == '*') {
			const size_t end = find_close(text, i + 2, "**");
			if (end != SIZE_MAX && end < len) {
				MdSpan* span = md_add_span(block, MD_SPAN_BOLD);
				md_set_text(span, text + i + 2, end - (i + 2));
				i = end + 2;
				continue;
			}
		}
		if (i + 1 < len && c == '~' && text[i + 1] == '~') {
			const size_t end = find_close(text, i + 2, "~~");
			if (end != SIZE_MAX && end < len) {
				MdSpan* span = md_add_span(block, MD_SPAN_STRIKE);
				md_set_text(span, text + i + 2, end - (i + 2));
				i = end + 2;
				continue;
			}
		}
		if (i + 1 < len && c == '_' && text[i + 1] == '_') {
			const size_t end = find_close(text, i + 2, "__");
			if (end != SIZE_MAX && end < len) {
				MdSpan* span = md_add_span(block, MD_SPAN_UNDERLINE);
				md_set_text(span, text + i + 2, end - (i + 2));
				i = end + 2;
				continue;
			}
		}
		if (c == '`') {
			const size_t end = find_close(text, i + 1, "`");
			if (end != SIZE_MAX && end < len) {
				MdSpan* span = md_add_span(block, MD_SPAN_CODE);
				md_set_text(span, text + i + 1, end - (i + 1));
				i = end + 1;
				continue;
			}
		}
		if (c == '[') {
			const size_t mid = find_close(text, i + 1, "](");
			const size_t end = mid == SIZE_MAX ? SIZE_MAX : find_close(text, mid + 2, ")");
			if (mid != SIZE_MAX && end != SIZE_MAX && end < len) {
				MdSpan* span = md_add_span(block, MD_SPAN_LINK);
				md_set_text(span, text + i + 1, mid - (i + 1));
				const size_t tlen = end - (mid + 2);
				const size_t take = tlen < sizeof span->target - 1 ? tlen : sizeof span->target - 1;
				memcpy(span->target, text + mid + 2, take);
				span->target[take] = '\0';
				i = end + 1;
				continue;
			}
		}
		if (c == '<' && i + 2 < len) {
			if (text[i + 1] == '@') {
				size_t j = i + 2;
				bool role = false;
				if (j < len && text[j] == '&') {
					role = true;
					j++;
				}
				if (j < len && text[j] == '!') {
					j++;
				}
				size_t k = j;
				while (k < len && text[k] != '>') {
					k++;
				}
				if (k < len && k > j) {
					char id[64];
					size_t idlen = k - j;
					if (idlen >= sizeof id) {
						idlen = sizeof id - 1;
					}
					memcpy(id, text + j, idlen);
					id[idlen] = '\0';
					if (role) {
						MdSpan* span = md_add_span(block, MD_SPAN_MENTION_ROLE);
						snprintf(span->text, sizeof span->text, "@role");
						str_copy(span->target, sizeof span->target, id);
					} else {
						const User* user = find_user(model, id);
						MdSpan* span = md_add_span(block, MD_SPAN_MENTION_USER);
						if (user) {
							snprintf(span->text, sizeof span->text, "@%s", user_display_name(user));
						} else {
							snprintf(span->text, sizeof span->text, "@user");
						}
						str_copy(span->target, sizeof span->target, id);
					}
					i = k + 1;
					continue;
				}
			}
			if (text[i + 1] == '#') {
				size_t k = i + 2;
				while (k < len && text[k] != '>') {
					k++;
				}
				if (k < len && k > i + 2) {
					char id[64];
					size_t idlen = k - (i + 2);
					if (idlen >= sizeof id) {
						idlen = sizeof id - 1;
					}
					memcpy(id, text + i + 2, idlen);
					id[idlen] = '\0';
					const Channel* channel = find_channel(model, id);
					MdSpan* span = md_add_span(block, MD_SPAN_MENTION_CHANNEL);
					snprintf(span->text, sizeof span->text, "#%s", channel ? channel->name : "channel");
					str_copy(span->target, sizeof span->target, id);
					i = k + 1;
					continue;
				}
			}
		}
		if (c == '@' && (strncmp(text + i, "@everyone", 9) == 0 || strncmp(text + i, "@here", 5) == 0)) {
			const size_t n = strncmp(text + i, "@everyone", 9) == 0 ? 9 : 5;
			MdSpan* span = md_add_span(block, MD_SPAN_MENTION_EVERYONE);
			md_set_text(span, text + i, n);
			i += n;
			continue;
		}
		if ((c == 'h' || c == 'H') && i + 8 <= len) {
			const bool https = strncasecmp(text + i, "https://", 8) == 0;
			const bool http = strncasecmp(text + i, "http://", 7) == 0;
			if (https || http) {
				size_t k = i;
				while (k < len && !isspace((unsigned char)text[k])) {
					k++;
				}
				size_t end = k;
				while (end > i && (text[end - 1] == '.' || text[end - 1] == ',' || text[end - 1] == ')' || text[end - 1] == ';')) {
					end--;
				}
				MdSpan* span = md_add_span(block, MD_SPAN_LINK);
				md_set_text(span, text + i, end - i);
				const size_t take = end - i < sizeof span->target - 1 ? end - i : sizeof span->target - 1;
				memcpy(span->target, text + i, take);
				span->target[take] = '\0';
				i = end;
				continue;
			}
		}
		if (c == '*' || c == '_') {
			const char needle[2] = {c, '\0'};
			const size_t end = find_close(text, i + 1, needle);
			if (end != SIZE_MAX && end < len && end > i + 1) {
				MdSpan* span = md_add_span(block, MD_SPAN_ITALIC);
				md_set_text(span, text + i + 1, end - (i + 1));
				i = end + 1;
				continue;
			}
		}
		size_t run = i;
		while (run < len) {
			const char r = text[run];
			if (r == '\\' || r == '`' || r == '[' || r == '<' || r == '*' || r == '_' || r == '~' || r == '@') {
				break;
			}
			if ((r == 'h' || r == 'H') && run + 7 <= len &&
			    (strncasecmp(text + run, "https://", 8) == 0 || strncasecmp(text + run, "http://", 7) == 0)) {
				break;
			}
			run++;
		}
		if (run == i) {
			run++;
		}
		md_append_text(block, text + i, run - i);
		i = run;
	}
}

bool md_parse(const char* source, const Model* model, MdDoc* out) {
	if (!out) {
		return false;
	}
	md_doc_init(out);
	if (!source || !*source) {
		return true;
	}
	const char* line = source;
	while (*line) {
		const char* eol = strchr(line, '\n');
		const size_t len = eol ? (size_t)(eol - line) : strlen(line);
		/* Trim a CR from CRLF. */
		size_t actual = len;
		if (actual > 0 && line[actual - 1] == '\r') {
			actual--;
		}
		const char* p = line;
		size_t remaining = actual;
		while (remaining > 0 && (*p == ' ' || *p == '\t')) {
			p++;
			remaining--;
		}
		if (remaining >= 3 && strncmp(p, "```", 3) == 0) {
			char language[32] = "";
			const char* lang = p + 3;
			while (*lang == ' ' || *lang == '\t') {
				lang++;
			}
			const size_t lang_len = remaining - (size_t)(lang - p);
			snprintf(language, sizeof language, "%.*s", (int)lang_len, lang);
			MdBlock* block = md_add_block(out, MD_BLOCK_CODE);
			str_copy(block->language, sizeof block->language, language);
			/* Gather to the closing fence, keeping the line breaks. */
			StrBuf code;
			sbuf_init(&code);
			line = eol ? eol + 1 : line + len;
			while (*line) {
				const char* next = strchr(line, '\n');
				const size_t nlen = next ? (size_t)(next - line) : strlen(line);
				size_t nactual = nlen;
				if (nactual > 0 && line[nactual - 1] == '\r') {
					nactual--;
				}
				const char* q = line;
				size_t qrem = nactual;
				while (qrem > 0 && (*q == ' ' || *q == '\t')) {
					q++;
					qrem--;
				}
				if (qrem >= 3 && strncmp(q, "```", 3) == 0) {
					line = next ? next + 1 : line + nlen;
					break;
				}
				if (code.len > 0) {
					sbuf_append(&code, "\n");
				}
				sbuf_append_n(&code, line, nactual);
				line = next ? next + 1 : line + nlen;
			}
			MdSpan* span = md_add_span(block, MD_SPAN_CODE);
			md_set_text(span, sbuf_cstr(&code), code.len);
			sbuf_free(&code);
			continue;
		}
		if (remaining > 0 && *p == '>') {
			p++;
			remaining--;
			if (remaining > 0 && *p == ' ') {
				p++;
				remaining--;
			}
			MdBlock* block = md_add_block(out, MD_BLOCK_QUOTE);
			parse_inline(p, remaining, model, block);
			line = eol ? eol + 1 : line + len;
			continue;
		}
		if (remaining == 0) {
			line = eol ? eol + 1 : line + len;
			continue;
		}
		MdBlock* block = md_add_block(out, MD_BLOCK_PARAGRAPH);
		parse_inline(p, remaining, model, block);
		line = eol ? eol + 1 : line + len;
	}
	return true;
}

const char* md_plain_preview(const MdDoc* doc, char* out, size_t cap) {
	if (!out || cap == 0) {
		return "";
	}
	out[0] = '\0';
	if (!doc) {
		return out;
	}
	size_t used = 0;
	for (int b = 0; b < doc->count && used + 1 < cap; b++) {
		if (b > 0) {
			out[used++] = ' ';
		}
		for (int s = 0; s < doc->blocks[b].span_count && used + 1 < cap; s++) {
			const char* text = doc->blocks[b].spans[s].text;
			const size_t len = strlen(text);
			const size_t take = len < cap - used - 1 ? len : cap - used - 1;
			memcpy(out + used, text, take);
			used += take;
		}
	}
	out[used] = '\0';
	return out;
}
