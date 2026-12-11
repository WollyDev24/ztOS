// SPDX-License-Identifier: GPL-2.0-or-later
/* ztstore: the "ztOS apps" source, merging on-demand first-party apps
 * (`ztos-apps`) with signed store apps (`zrn store`). */
#ifndef ZTSTORE_ZTAPPS_H
#define ZTSTORE_ZTAPPS_H
#include <stdbool.h>

enum zapp_backend { ZAPP_ZTOS = 0, ZAPP_ZRN = 1 };

struct zapp {
	enum zapp_backend backend;
	char *icon_b64, *id, *name, *summary, *author, *licence, *source, *version, *installed, *permissions, *desktop;
	bool update;
	double size;
};
struct zrevoked { char *id, *version, *reason; };
struct zapps {
	struct zapp *apps; int n;
	struct zrevoked *revoked; int n_revoked;
	bool has_index;
	char error[240];
};
/* slow: the network. Run off the main loop. refresh false: only what is held. */
void zapps_load(struct zapps *z, bool refresh);
void zapps_free(struct zapps *z);
/* "" on success, else why not (static) */
const char *zapps_install(const char *id, enum zapp_backend backend);
const char *zapps_remove(const char *id, enum zapp_backend backend);
#endif
