# YouTube Metro client: InnerTube + TV code / browser cookie login + mpv playback.
ZTMETRO ?= ../../ztmetro
APP_PKGS = xkbcommon wayland-client wayland-egl egl glesv2 cairo pangocairo gdk-pixbuf-2.0
BROWSER_PKGS = wpe-webkit-2.0 wpe-platform-2.0 wpe-platform-headless-2.0 glib-2.0 gobject-2.0 libdrm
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

all: ztyoutube

ztyoutube: ztyoutube.c $(CORE_DEPS)
	$(APP_BUILD) $(shell pkg-config --cflags gdk-pixbuf-2.0 mpv) -o $@ ztyoutube.c $(CORE) $(APP_LIBS) $(shell pkg-config --libs gdk-pixbuf-2.0 mpv) -lEGL -lGLESv2 -lm

ztyoutube-login: ztyoutube-login.c $(ZTMETRO)/browser/webview.c $(ZTMETRO)/browser/webview.h $(ZTMETRO)/browser/linux-dmabuf-v1-client-protocol.h $(ZTMETRO)/browser/linux-dmabuf-v1-protocol.c $(CORE_DEPS)
	$(APP_BUILD) -I$(ZTMETRO)/browser $(shell pkg-config --cflags $(BROWSER_PKGS)) -o $@ ztyoutube-login.c $(ZTMETRO)/browser/webview.c $(ZTMETRO)/browser/linux-dmabuf-v1-protocol.c $(CORE) $(APP_LIBS) \
		$(shell pkg-config --libs $(BROWSER_PKGS))

$(ZTMETRO)/core/xdg-shell-client-protocol.h $(ZTMETRO)/core/xdg-shell-protocol.c \
$(ZTMETRO)/core/viewporter-client-protocol.h $(ZTMETRO)/core/viewporter-protocol.c:
	$(MAKE) -C $(ZTMETRO) $(patsubst $(ZTMETRO)/%,%,$@)

$(ZTMETRO)/browser/linux-dmabuf-v1-client-protocol.h $(ZTMETRO)/browser/linux-dmabuf-v1-protocol.c:
	$(MAKE) -C $(ZTMETRO) $(patsubst $(ZTMETRO)/%,%,$@)

install: ztyoutube
	install -Dm755 ztyoutube $(DESTDIR)/usr/local/bin/ztyoutube
	install -Dm755 ztyoutube-backend $(DESTDIR)/usr/local/libexec/ztyoutube-backend
	install -Dm644 ztyoutube.desktop $(DESTDIR)/usr/local/share/applications/ztyoutube.desktop
	install -Dm644 ztyoutube.svg $(DESTDIR)/usr/local/share/icons/hicolor/scalable/apps/ztyoutube.svg

install-login: ztyoutube-login
	install -Dm755 ztyoutube-login $(DESTDIR)/usr/local/libexec/ztyoutube-login

clean:
	rm -f ztyoutube ztyoutube-login

.PHONY: all install install-login clean
