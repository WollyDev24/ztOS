// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_UI_PAGES_H
#define ZTRECOVERY_UI_PAGES_H

#include "backend.h"
#include "fstab.h"
#include "ops.h"
#include "os_mgr.h"
#include "rescue.h"
#include <stdbool.h>

typedef enum {
    PAGE_MAIN = 0,
    PAGE_FILE_BROWSER,
    PAGE_FLASH_CONFIRM,
    PAGE_CONSOLE,
    PAGE_SLOT_SAVE,
    PAGE_SLOT_CONFIRM,
    PAGE_WIPE,
    PAGE_BACKUP,
    PAGE_RESTORE,
    PAGE_FSCK,
    PAGE_LOG_VIEWER,
    PAGE_TERMINAL,
    PAGE_USB_MODE,
    PAGE_REBOOT,
} PageId;

typedef struct {
    PageId page;
    int main_tab; /* 0: install, 1: os, 2: manage, 3: rescue */

    /* Cached probe & lists */
    OsProbeResult probe;
    OsSlot slots[OS_MAX_SLOTS];
    int n_slots;
    RootfsImg rootfs[OS_MAX_ROOTFS];
    int n_rootfs;

    /* File browser */
    char cur_dir[512];
    struct {
        char name[192];
        char path[512];
        bool is_dir;
        uint64_t size;
    } entries[128];
    int n_entries;

    /* Recent packages on main install hub */
    struct {
        char name[128];
        char path[512];
        uint64_t size;
    } recent[8];
    int n_recent;

    /* Flash confirm */
    char selected_file[512];
    bool selected_is_img;
    ZipInfo zip_info;
    ZtFlashMode zt_mode;
    int img_target_role; /* PartRole */

    /* Slot confirm & save */
    int selected_slot_idx;
    char input_buf[128];
    bool osk_shift;
    bool osk_sym;

    /* Wipe / Backup / Restore */
    WipeKind wipe_kind;
    uint32_t backup_mask;
    char backups[16][384];
    char backup_names[16][64];
    int n_backups;
    int selected_backup_idx;
    uint32_t restore_mask;

    /* Logs */
    LogSource logs[RESCUE_MAX_LOGS];
    int n_logs;
    int selected_log_idx;
    char log_text[32768];
    char toast[160];
    uint32_t toast_until_ms;

    /* Terminal */
    bool term_chroot;

    /* USB status message */
    char usb_status[160];
} UiAppState;

extern UiAppState g_ui;

void ui_init(void);
void ui_refresh_data(void);
void ui_render(void *unused);
bool ui_handle_event(const InputEvent *ev);
bool ui_tick(uint32_t now_ms, float dt_ms);

/* Direct jump helper for --tab / --page CLI flags */
bool ui_jump_to(int tab, const char *page_name);

#endif /* ZTRECOVERY_UI_PAGES_H */
