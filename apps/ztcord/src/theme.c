#include "theme.h"

#include "model.h"

void theme_apply(Zid root) {
	if (root == Z_INVALID_ID) {
		return;
	}
	Zroot_set_theme(root, Z_THEME_DARK);
	/* OLED black, everywhere. Cards and separators are painted on top of it.
	 * TextBox is the exception: its white sheet is a theme color, not a
	 * resource, so packaging/theme.ini turns it near-black before the root
	 * is created (app_theme_file in app.c). */
	Zroot_set_background(root, ztc(ZTC_BLACK));
	/* A Discord client is a messaging app: no window chrome and sharp text. */
	Zroot_set_animations(root, Z_ANIMATIONS_AUTO);
}

ZColor theme_accent(Zid root) {
	if (root == Z_INVALID_ID) {
		return ztc(ZTC_BLURPLE);
	}
	const ZColor color = Zroot_get_accent_color(root);
	if (color.a <= 0.0f) {
		return ztc(ZTC_BLURPLE);
	}
	return color;
}

ZColor theme_accent_soft(Zid root) {
	const ZColor accent = theme_accent(root);
	return Zcolor_rgba(accent.r * 0.22f, accent.g * 0.22f, accent.b * 0.22f, 1.0f);
}

ZColor theme_with_alpha(ZColor color, float alpha) {
	if (alpha < 0) {
		alpha = 0;
	}
	if (alpha > 1) {
		alpha = 1;
	}
	color.a = alpha;
	return color;
}

ZColor theme_mix(ZColor a, ZColor b, float t) {
	if (t < 0) {
		t = 0;
	}
	if (t > 1) {
		t = 1;
	}
	return Zcolor_rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
	                   a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}

ZColor theme_presence_color(int presence) {
	switch ((Presence)presence) {
		case PRESENCE_ONLINE:
			return ztc(ZTC_ONLINE);
		case PRESENCE_IDLE:
			return ztc(ZTC_IDLE);
		case PRESENCE_DND:
			return ztc(ZTC_DND);
		case PRESENCE_OFFLINE:
		default:
			return ztc(ZTC_OFFLINE);
	}
}

const char* theme_presence_label(int presence) {
	switch ((Presence)presence) {
		case PRESENCE_ONLINE:
			return "online";
		case PRESENCE_IDLE:
			return "idle";
		case PRESENCE_DND:
			return "do not disturb";
		case PRESENCE_OFFLINE:
		default:
			return "offline";
	}
}
