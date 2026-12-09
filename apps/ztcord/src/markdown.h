#pragma once

#include <stdbool.h>
#include "model.h"

typedef enum MdSpanKind {
	MD_SPAN_TEXT = 0,
	MD_SPAN_BOLD,
	MD_SPAN_ITALIC,
	MD_SPAN_UNDERLINE,
	MD_SPAN_STRIKE,
	MD_SPAN_CODE,
	MD_SPAN_LINK,
	MD_SPAN_MENTION_USER,
	MD_SPAN_MENTION_CHANNEL,
	MD_SPAN_MENTION_ROLE,
	MD_SPAN_MENTION_EVERYONE
} MdSpanKind;

typedef enum MdBlockKind {
	MD_BLOCK_PARAGRAPH = 0,
	MD_BLOCK_QUOTE,
	MD_BLOCK_CODE
} MdBlockKind;

#define MD_SPAN_TEXT_MAX 4096
#define MD_SPAN_TARGET_MAX 1024
#define MD_BLOCK_SPAN_MAX 512

typedef struct MdSpan {
	MdSpanKind kind;
	char text[MD_SPAN_TEXT_MAX];
	char target[MD_SPAN_TARGET_MAX];
} MdSpan;

typedef struct MdBlock {
	MdBlockKind kind;
	char language[32];
	MdSpan* spans;
	int span_count;
	int span_cap;
} MdBlock;

typedef struct MdDoc {
	MdBlock* blocks;
	int count;
	int cap;
} MdDoc;

void md_doc_init(MdDoc* doc);
void md_doc_free(MdDoc* doc);
bool md_parse(const char* source, const Model* model, MdDoc* out);
const char* md_plain_preview(const MdDoc* doc, char* out, size_t cap);
