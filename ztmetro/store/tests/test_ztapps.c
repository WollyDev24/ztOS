#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../ztapps.h"

int main(void) {
	const char *mock = "/tmp/ztstore-test-ztos-apps";
	FILE *f = fopen(mock, "w");
	assert(f);
	fprintf(f,
		"#!/bin/sh\n"
		"case \"$1\" in\n"
		"  list)\n"
		"    printf '{\"ok\":true,\"index\":\"ok\",\"apps\":[{\"id\":\"discord\",\"name\":\"Discord\",\"summary\":\"Chat\",\"author\":\"ztOS\",\"licence\":\"GPL-2.0-or-later\",\"source\":\"https://example.com\",\"version\":\"1.0.0\",\"installed\":\"1.0.0\",\"update\":false,\"size\":12345,\"permissions\":[\"network\",\"audio\"],\"desktop\":\"/tmp/com.zerone.discord.desktop\",\"icon_b64\":\"\"}],\"revoked\":[]}\\n'\n"
		"    ;;\n"
		"  refresh)\n"
		"    printf '{\"ok\":true,\"apps\":1}\\n'\n"
		"    ;;\n"
		"  install)\n"
		"    if [ \"$2\" = \"bad\" ]; then\n"
		"      printf '{\"ok\":false,\"error\":{\"message\":\"unknown app: bad\"}}\\n'\n"
		"      exit 1\n"
		"    fi\n"
		"    printf '{\"ok\":true}\\n'\n"
		"    ;;\n"
		"  remove)\n"
		"    printf '{\"ok\":true}\\n'\n"
		"    ;;\n"
		"  *)\n"
		"    printf '{\"ok\":false,\"error\":{\"message\":\"unexpected command\"}}\\n'\n"
		"    exit 1\n"
		"    ;;\n"
		"esac\n");
	fclose(f);
	assert(chmod(mock, 0755) == 0);

	assert(setenv("ZTOS_APPS_BIN", mock, 1) == 0);
	assert(setenv("PATH", "/nonexistent", 1) == 0);

	struct zapps z;
	zapps_load(&z, false);
	assert(z.error[0] == '\0');
	assert(z.has_index);
	assert(z.n == 1);
	assert(z.apps[0].backend == ZAPP_ZTOS);
	assert(!strcmp(z.apps[0].id, "discord"));
	assert(!strcmp(z.apps[0].name, "Discord"));
	assert(!strcmp(z.apps[0].installed, "1.0.0"));
	assert(!strcmp(z.apps[0].desktop, "/tmp/com.zerone.discord.desktop"));
	assert(!strcmp(z.apps[0].permissions, "network, audio"));
	assert(z.apps[0].size == 12345);
	zapps_free(&z);

	zapps_load(&z, true);
	assert(z.error[0] == '\0');
	assert(z.n == 1);
	zapps_free(&z);

	const char *err = zapps_install("discord", ZAPP_ZTOS);
	assert(err && err[0] == '\0');

	err = zapps_install("bad", ZAPP_ZTOS);
	assert(err && !strcmp(err, "unknown app: bad"));

	err = zapps_remove("discord", ZAPP_ZTOS);
	assert(err && err[0] == '\0');

	/* Missing binary reports error */
	assert(setenv("ZTOS_APPS_BIN", "/nonexistent/ztos-apps", 1) == 0);
	zapps_load(&z, false);
	assert(z.n == 0);
	assert(!strcmp(z.error, "ztos-apps is not installed"));
	zapps_free(&z);

	unlink(mock);
	puts("ztapps: ok");
	return 0;
}
