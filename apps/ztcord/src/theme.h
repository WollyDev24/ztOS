#pragma once

#include <zrnui/controls.h>
#include <zrnui/host.h>

/* Metro on an OLED: true black, a small accent, and text that is never pure
 * white. The values are 0xAARRGGBB, as the WP8 theme files write them. */
#define ZTC_BLACK 0xFF000000u
#define ZTC_WHITE 0xFFFFFFFFu
#define ZTC_TEXT 0xFFF2F2F2u
#define ZTC_SUBTLE 0x99F2F2F2u
#define ZTC_FAINT 0x55F2F2F2u
#define ZTC_SEPARATOR 0x1FFFFFFFu
#define ZTC_CARD 0xFF0B0B0Bu
#define ZTC_CARD_PRESSED 0xFF181818u
#define ZTC_ONLINE 0xFF23A559u
#define ZTC_IDLE 0xFFFAA81Au
#define ZTC_DND 0xFFED4245u
#define ZTC_OFFLINE 0xFF80848Eu
#define ZTC_BLURPLE 0xFF5865F2u
#define ZTC_GREEN 0xFF57F287u
#define ZTC_YELLOW 0xFFFEE75Cu
#define ZTC_RED 0xFFED4245u

/* ZColor is a struct in zrnui; these keep call sites short. */
static inline ZColor ztc(uint32_t argb) {
	return Zcolor_argb(argb);
}

void theme_apply(Zid root);
ZColor theme_accent(Zid root);
ZColor theme_accent_soft(Zid root);
ZColor theme_with_alpha(ZColor color, float alpha);
ZColor theme_mix(ZColor a, ZColor b, float t);
ZColor theme_presence_color(int presence);
const char* theme_presence_label(int presence);
