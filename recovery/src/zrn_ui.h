// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_ZRN_UI_H
#define ZTRECOVERY_ZRN_UI_H

#include <zrnui/controls.h>
#include <zrnui/host.h>
#include <stdbool.h>
#include <stdint.h>

void zrn_ui_init(Zid root);
void zrn_ui_tick(uint32_t now_ms);
void zrn_ui_load_theme_from_config(void);
bool zrn_ui_jump_to(int tab, const char *page_name);

#endif /* ZTRECOVERY_ZRN_UI_H */
