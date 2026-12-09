#pragma once

#include "app.h"

/* Attachment helpers that are not about a single widget: the media kind,
 * a human readable size, and how the file should be opened. */
typedef enum AttachmentMedia {
	ATTACHMENT_MEDIA_NONE = 0,
	ATTACHMENT_MEDIA_IMAGE,
	ATTACHMENT_MEDIA_GIF,
	ATTACHMENT_MEDIA_VIDEO
} AttachmentMedia;

AttachmentMedia attachment_media_kind(const Attachment* attachment);
const char* attachment_media_label(const Attachment* attachment);
void attachment_size_label(const Attachment* attachment, char* out, size_t cap);
bool attachment_is_animated(const Attachment* attachment);
