# ztConnect: lightweight KDE Connect v8 daemon + native ztMETRO app.
ZTMETRO ?= ../../ztmetro
APP_PKGS = xkbcommon wayland-client wayland-egl egl glesv2 cairo pangocairo gdk-pixbuf-2.0 jansson
DAEMON_PKGS = openssl jansson libsystemd
CFLAGS ?= -O2 -g
WARN = -std=c11 -Wall -Wno-unused-parameter

IAL_FLAGS := $(shell pkg-config --exists ztos-ial 2>/dev/null && echo -DHAVE_ZTOS_IAL $$(pkg-config --cflags ztos-ial))
IAL_LIBS := $(shell pkg-config --exists ztos-ial 2>/dev/null && pkg-config --libs --static ztos-ial)

DM_WRAP = $(ZTMETRO)/retro/dm-wrap.c
DM_WRAP_LDFLAGS = -Wl,--wrap=cairo_fill,--wrap=cairo_fill_preserve,--wrap=cairo_stroke,--wrap=cairo_stroke_preserve,--wrap=cairo_paint
CORE = $(ZTMETRO)/core/zrnmetrocore.c $(ZTMETRO)/core/zrnmetrogpu.c $(ZTMETRO)/core/xdg-shell-protocol.c $(ZTMETRO)/core/viewporter-protocol.c \
	$(ZTMETRO)/retro/dotmatrix.c $(ZTMETRO)/retro/dm-chrome.c $(DM_WRAP)
CORE_DEPS = $(CORE) $(ZTMETRO)/core/zrnboard.h $(ZTMETRO)/retro/dotmatrix.h $(ZTMETRO)/retro/dm-chrome.h $(ZTMETRO)/retro/dm-glyphs.h \
	$(ZTMETRO)/core/zrnmetrocore.h $(ZTMETRO)/core/zrnmetrogpu.h $(ZTMETRO)/core/zrnmetrorender.h \
	$(ZTMETRO)/core/xdg-shell-client-protocol.h $(ZTMETRO)/core/viewporter-client-protocol.h
APP_BUILD = $(CC) $(CFLAGS) $(WARN) -I$(ZTMETRO)/core $(shell pkg-config --cflags $(APP_PKGS)) $(IAL_FLAGS)
APP_LIBS = $(DM_WRAP_LDFLAGS) $(shell pkg-config --libs $(APP_PKGS)) $(IAL_LIBS) -lm

DAEMON_SRCS = ztconnectd.c daemon_tls.c daemon_dbus.c daemon_proto.c
DAEMON_HDRS = ipc.h daemon_tls.h daemon_dbus.h daemon_proto.h

all: ztconnectd ztconnect

ztconnectd: $(DAEMON_SRCS) $(DAEMON_HDRS)
	$(CC) $(CFLAGS) $(WARN) -pthread $(shell pkg-config --cflags $(DAEMON_PKGS)) \
		-o $@ $(DAEMON_SRCS) $(shell pkg-config --libs $(DAEMON_PKGS)) -pthread -lm

ztconnect: ztconnect.c ipc.h $(CORE_DEPS)
	$(APP_BUILD) -o $@ ztconnect.c $(CORE) $(APP_LIBS)

$(ZTMETRO)/core/xdg-shell-client-protocol.h $(ZTMETRO)/core/xdg-shell-protocol.c \
$(ZTMETRO)/core/viewporter-client-protocol.h $(ZTMETRO)/core/viewporter-protocol.c:
	$(MAKE) -C $(ZTMETRO) $(patsubst $(ZTMETRO)/%,%,$@)

install: ztconnectd ztconnect
	install -Dm755 ztconnectd $(DESTDIR)/usr/local/bin/ztconnectd
	install -Dm755 ztconnect $(DESTDIR)/usr/local/bin/ztconnect
	install -Dm644 ztconnectd.service $(DESTDIR)/usr/lib/systemd/user/ztconnectd.service
	install -Dm644 ztconnect.desktop $(DESTDIR)/usr/local/share/applications/ztconnect.desktop
	install -Dm644 ztconnect.svg $(DESTDIR)/usr/local/share/icons/hicolor/scalable/apps/ztconnect.svg

test: all
	python3 tests/test_kdeconnect.py

clean:
	rm -f ztconnectd ztconnect

.PHONY: all install test clean
