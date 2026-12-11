// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json.h"
#include "util.h"
#include "ztapps.h"

static char *dup_or_empty(const char *s) { return strdup(s ? s : ""); }

static const char *ztos_apps_bin(void) {
	const char *env = getenv("ZTOS_APPS_BIN");
	return (env && *env) ? env : "ztos-apps";
}

/* --json: one object, with ok and error.message */
static struct json *ask(char *const argv[], char *err, size_t size, const char *missing_msg) {
	int status = -1;
	char *out = run_capture(argv, &status);
	struct json *j = out ? json_parse(out, strlen(out)) : NULL;
	free(out);
	if (!j) {
		snprintf(err, size, "%s", missing_msg);
		return NULL;
	}
	struct json *e = json_get(j, "error");
	if (e) {
		const char *m = json_str(e, "message");
		snprintf(err, size, "%s", m ? m : "the store did not answer");
		json_free(j);
		return NULL;
	}
	return j;
}

static bool has_app_id(const struct zapps *z, const char *id) {
	if (!id || !id[0]) return false;
	for (int i = 0; i < z->n; i++) {
		if (!strcmp(z->apps[i].id, id)) return true;
	}
	return false;
}

static void append_apps(struct zapps *z, struct json *j, enum zapp_backend backend) {
	const char *idx = json_str(j, "index");
	if (idx && !strcmp(idx, "ok")) {
		z->has_index = true;
	}
	struct json *apps = json_get(j, "apps");
	if (apps && apps->type == J_ARR && apps->n) {
		struct zapp *grown = realloc(z->apps, (size_t)(z->n + apps->n) * sizeof(*z->apps));
		if (!grown) return;
		z->apps = grown;
		for (int i = 0; i < apps->n; i++) {
			struct json *o = apps->items[i];
			const char *id = json_str(o, "id");
			if (has_app_id(z, id)) continue;
			struct zapp *a = &z->apps[z->n++];
			memset(a, 0, sizeof(*a));
			a->backend = backend;
			a->icon_b64 = dup_or_empty(json_str(o, "icon_b64"));
			a->id = dup_or_empty(id);
			a->name = dup_or_empty(json_str(o, "name"));
			a->summary = dup_or_empty(json_str(o, "summary"));
			a->author = dup_or_empty(json_str(o, "author"));
			a->licence = dup_or_empty(json_str(o, "licence"));
			a->source = dup_or_empty(json_str(o, "source"));
			a->version = dup_or_empty(json_str(o, "version"));
			a->installed = dup_or_empty(json_str(o, "installed"));
			a->desktop = dup_or_empty(json_str(o, "desktop"));
			a->size = json_num(o, "size");
			struct json *u = json_get(o, "update");
			a->update = u && u->type == J_BOOL && u->num != 0;
			char perms[300] = "";
			struct json *p = json_get(o, "permissions");
			for (int k = 0; p && p->type == J_ARR && k < p->n; k++)
				if (p->items[k]->type == J_STR) {
					size_t l = strlen(perms);
					snprintf(perms + l, sizeof(perms) - l, "%s%s", k ? ", " : "", p->items[k]->str);
				}
			a->permissions = strdup(perms);
		}
	}
	struct json *rv = json_get(j, "revoked");
	if (rv && rv->type == J_ARR && rv->n) {
		struct zrevoked *grown = realloc(z->revoked, (size_t)(z->n_revoked + rv->n) * sizeof(*z->revoked));
		if (!grown) return;
		z->revoked = grown;
		for (int i = 0; i < rv->n; i++) {
			struct zrevoked *r = &z->revoked[z->n_revoked++];
			r->id = dup_or_empty(json_str(rv->items[i], "id"));
			r->version = dup_or_empty(json_str(rv->items[i], "version"));
			r->reason = dup_or_empty(json_str(rv->items[i], "reason"));
		}
	}
}

void zapps_load(struct zapps *z, bool refresh) {
	memset(z, 0, sizeof(*z));
	char zerr[240] = "", rerr[240] = "";
	const char *zbin = ztos_apps_bin();

	if (refresh) {
		char *const a[] = { (char *)zbin, "refresh", "--json", NULL };
		struct json *r = ask(a, zerr, sizeof(zerr), "ztos-apps is not installed");
		if (r) json_free(r);
	}
	char zlist_err[240] = "";
	char *const b[] = { (char *)zbin, "list", "--json", NULL };
	struct json *jz = ask(b, zlist_err, sizeof(zlist_err), "ztos-apps is not installed");
	if (jz) {
		append_apps(z, jz, ZAPP_ZTOS);
		json_free(jz);
	} else if (!zerr[0]) {
		snprintf(zerr, sizeof(zerr), "%s", zlist_err);
	}

	if (refresh) {
		char *const ra[] = { "zrn", "store", "refresh", "--json", NULL };
		struct json *r = ask(ra, rerr, sizeof(rerr), "zrn is not available (it comes with ztOS BETA-1.1)");
		if (r) json_free(r);
	}
	char rlist_err[240] = "";
	char *const rb[] = { "zrn", "store", "list", "--json", NULL };
	struct json *jr = ask(rb, rlist_err, sizeof(rlist_err), "zrn is not available (it comes with ztOS BETA-1.1)");
	if (jr) {
		append_apps(z, jr, ZAPP_ZRN);
		json_free(jr);
	} else if (!rerr[0]) {
		snprintf(rerr, sizeof(rerr), "%s", rlist_err);
	}

	if (z->n == 0) {
		snprintf(z->error, sizeof(z->error), "%s", zerr[0] ? zerr : rerr);
	} else if (refresh && zerr[0]) {
		snprintf(z->error, sizeof(z->error), "%s", zerr);
	}
}

void zapps_free(struct zapps *z) {
	for (int i = 0; i < z->n; i++) {
		struct zapp *a = &z->apps[i];
		free(a->icon_b64); free(a->id); free(a->name); free(a->summary); free(a->author); free(a->licence);
		free(a->source); free(a->version); free(a->installed); free(a->permissions); free(a->desktop);
	}
	for (int i = 0; i < z->n_revoked; i++) {
		free(z->revoked[i].id); free(z->revoked[i].version); free(z->revoked[i].reason);
	}
	free(z->apps);
	free(z->revoked);
	memset(z, 0, sizeof(*z));
}

static const char *run(char *const argv[], const char *missing_msg) {
	static char err[240];
	err[0] = 0;
	struct json *j = ask(argv, err, sizeof(err), missing_msg);
	if (j) json_free(j);
	return err;
}

const char *zapps_install(const char *id, enum zapp_backend backend) {
	if (backend == ZAPP_ZTOS) {
		char *const a[] = { (char *)ztos_apps_bin(), "install", (char *)id, "--json", NULL };
		return run(a, "ztos-apps is not installed");
	}
	char *const a[] = { "zrn", "store", "install", (char *)id, "--json", NULL };
	return run(a, "zrn is not available (it comes with ztOS BETA-1.1)");
}
const char *zapps_remove(const char *id, enum zapp_backend backend) {
	if (backend == ZAPP_ZTOS) {
		char *const a[] = { (char *)ztos_apps_bin(), "remove", (char *)id, "--json", NULL };
		return run(a, "ztos-apps is not installed");
	}
	char *const a[] = { "zrn", "uninstall", (char *)id, "--json", NULL };
	return run(a, "zrn is not available (it comes with ztOS BETA-1.1)");
}
