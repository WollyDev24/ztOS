#include "ui/attachments.h"

#include <stdio.h>
#include <string.h>

AttachmentMedia attachment_media_kind(const Attachment* attachment) {
	if (!attachment) {
		return ATTACHMENT_MEDIA_NONE;
	}
	if (attachment->is_video) {
		return ATTACHMENT_MEDIA_VIDEO;
	}
	if (attachment->is_gif || attachment->is_animated_webp) {
		return ATTACHMENT_MEDIA_GIF;
	}
	if (attachment->is_image) {
		return ATTACHMENT_MEDIA_IMAGE;
	}
	if (str_starts_ci(attachment->content_type, "image/")) {
		return ATTACHMENT_MEDIA_IMAGE;
	}
	if (str_starts_ci(attachment->content_type, "video/")) {
		return ATTACHMENT_MEDIA_VIDEO;
	}
	return ATTACHMENT_MEDIA_NONE;
}

const char* attachment_media_label(const Attachment* attachment) {
	switch (attachment_media_kind(attachment)) {
		case ATTACHMENT_MEDIA_IMAGE:
			return "image";
		case ATTACHMENT_MEDIA_GIF:
			return "animation";
		case ATTACHMENT_MEDIA_VIDEO:
			return "video";
		default:
			return "file";
	}
}

bool attachment_is_animated(const Attachment* attachment) {
	return attachment && (attachment->is_gif || attachment->is_animated_webp);
}

void attachment_size_label(const Attachment* attachment, char* out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	if (!attachment || attachment->size <= 0) {
		out[0] = '\0';
		return;
	}
	const double bytes = (double)attachment->size;
	if (bytes >= 1024.0 * 1024.0) {
		snprintf(out, cap, "%.1f MB", bytes / (1024.0 * 1024.0));
	} else if (bytes >= 1024.0) {
		snprintf(out, cap, "%.0f KB", bytes / 1024.0);
	} else {
		snprintf(out, cap, "%ld B", attachment->size);
	}
}
