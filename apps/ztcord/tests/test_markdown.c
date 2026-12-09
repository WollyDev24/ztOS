#include <stdio.h>
#include <string.h>

#include "markdown.h"
#include "model.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

static bool spans_have(const MdDoc* doc, MdSpanKind kind, const char* text) {
	for (int b = 0; b < doc->count; b++) {
		for (int s = 0; s < doc->blocks[b].span_count; s++) {
			if (doc->blocks[b].spans[s].kind == kind) {
				if (!text || strstr(doc->blocks[b].spans[s].text, text)) {
					return true;
				}
			}
		}
	}
	return false;
}

static bool spans_target(const MdDoc* doc, MdSpanKind kind, const char* target) {
	for (int b = 0; b < doc->count; b++) {
		for (int s = 0; s < doc->blocks[b].span_count; s++) {
			if (doc->blocks[b].spans[s].kind == kind &&
			    strcmp(doc->blocks[b].spans[s].target, target) == 0) {
				return true;
			}
		}
	}
	return false;
}

int main(void) {
	Model model;
	model_init(&model);
	str_copy(model.me.id, sizeof model.me.id, "me");
	str_copy(model.me.name, sizeof model.me.name, "wolly");

	MdDoc doc;
	md_doc_init(&doc);
	CHECK(md_parse("hello **bold** and *italic* with `code`", &model, &doc));
	CHECK(doc.count == 1);
	CHECK(doc.blocks[0].kind == MD_BLOCK_PARAGRAPH);
	CHECK(spans_have(&doc, MD_SPAN_BOLD, "bold"));
	CHECK(spans_have(&doc, MD_SPAN_ITALIC, "italic"));
	CHECK(spans_have(&doc, MD_SPAN_CODE, "code"));
	char preview[128];
	md_plain_preview(&doc, preview, sizeof preview);
	CHECK(strstr(preview, "hello") != NULL);
	CHECK(strstr(preview, "bold") != NULL);
	md_doc_free(&doc);

	CHECK(md_parse("> a quote\nplain", &model, &doc));
	CHECK(doc.count == 2);
	CHECK(doc.blocks[0].kind == MD_BLOCK_QUOTE);
	CHECK(doc.blocks[1].kind == MD_BLOCK_PARAGRAPH);
	md_doc_free(&doc);

	CHECK(md_parse("```c\nint x = 1;\n```\nafter", &model, &doc));
	CHECK(doc.count == 2);
	CHECK(doc.blocks[0].kind == MD_BLOCK_CODE);
	CHECK(strcmp(doc.blocks[0].language, "c") == 0);
	CHECK(strstr(doc.blocks[0].spans[0].text, "int x = 1;") != NULL);
	CHECK(doc.blocks[1].kind == MD_BLOCK_PARAGRAPH);
	md_doc_free(&doc);

	CHECK(md_parse("hi <@123> and <#456> and <@&42>", &model, &doc));
	/* Span text is the resolved display name; the raw id lives in target. */
	CHECK(spans_have(&doc, MD_SPAN_MENTION_USER, "user"));
	CHECK(spans_target(&doc, MD_SPAN_MENTION_USER, "123"));
	CHECK(spans_target(&doc, MD_SPAN_MENTION_CHANNEL, "456"));
	CHECK(spans_target(&doc, MD_SPAN_MENTION_ROLE, "42"));
	md_doc_free(&doc);

	CHECK(md_parse("", &model, &doc));
	CHECK(doc.count == 0);
	md_doc_free(&doc);
	model_free(&model);
	return 0;
}
