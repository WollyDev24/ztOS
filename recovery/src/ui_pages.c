// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui_pages.h"
#include "gfx.h"
#include "metro.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

UiAppState g_ui;

enum {
    ACT_NONE = 0,
    ACT_BACK,
    ACT_PIVOT_TAB,
    ACT_OPEN_BROWSE,
    ACT_START_SIDELOAD,
    ACT_SELECT_FILE,
    ACT_TOGGLE_ZT_MODE,
    ACT_SELECT_IMG_ROLE,
    ACT_CONFIRM_FLASH,
    ACT_CONSOLE_DONE,
    ACT_REBOOT_SYSTEM,
    ACT_OPEN_SLOT_SAVE,
    ACT_SELECT_SLOT,
    ACT_CONFIRM_SLOT_SWITCH,
    ACT_DELETE_SLOT,
    ACT_SAVE_SLOT_SUBMIT,
    ACT_SELECT_ROOTFS,
    ACT_MOUNT_TOGGLE,
    ACT_OPEN_WIPE,
    ACT_SELECT_WIPE_KIND,
    ACT_CONFIRM_WIPE,
    ACT_OPEN_BACKUP,
    ACT_TOGGLE_BACKUP_ROLE,
    ACT_CONFIRM_BACKUP,
    ACT_OPEN_RESTORE,
    ACT_SELECT_BACKUP_DIR,
    ACT_TOGGLE_RESTORE_ROLE,
    ACT_CONFIRM_RESTORE,
    ACT_OPEN_FSCK,
    ACT_RUN_FSCK,
    ACT_OPEN_LOGS,
    ACT_SELECT_LOG,
    ACT_EXPORT_LOG,
    ACT_OPEN_TERM,
    ACT_TOGGLE_CHROOT,
    ACT_TERM_QUICK,
    ACT_OPEN_USB,
    ACT_SET_USB_MODE,
    ACT_OPEN_REBOOT,
    ACT_DO_REBOOT,
    ACT_LAUNCH_TWRP,
    ACT_OSK_KEY,
    ACT_BROWSE_UP,
    ACT_NAV_HOME,
    ACT_NAV_CONSOLE,
};

static const char *MAIN_TABS[4] = { "install", "os", "manage", "rescue" };

static void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b >= 1000000000ULL) {
        snprintf(out, cap, "%.1f GB", (double)b / 1e9);
    } else if (b >= 1000000ULL) {
        snprintf(out, cap, "%.1f MB", (double)b / 1e6);
    } else if (b >= 1000ULL) {
        snprintf(out, cap, "%.0f KB", (double)b / 1e3);
    } else {
        snprintf(out, cap, "%llu B", (unsigned long long)b);
    }
}

static bool has_ext_ci(const char *name, const char *ext) {
    size_t nl = strlen(name), el = strlen(ext);
    if (nl < el) return false;
    return strcasecmp(name + nl - el, ext) == 0;
}

static void show_toast(const char *msg) {
    snprintf(g_ui.toast, sizeof(g_ui.toast), "%s", msg);
    g_ui.toast_until_ms = backend_millis() + 3000;
}

static void scan_dir(const char *dir_path) {
    snprintf(g_ui.cur_dir, sizeof(g_ui.cur_dir), "%s", dir_path);
    g_ui.n_entries = 0;

    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_ui.n_entries < 128) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !has_ext_ci(de->d_name, ".zip") && !has_ext_ci(de->d_name, ".img")) {
            continue;
        }
        int idx = g_ui.n_entries++;
        snprintf(g_ui.entries[idx].name, sizeof(g_ui.entries[idx].name), "%s", de->d_name);
        snprintf(g_ui.entries[idx].path, sizeof(g_ui.entries[idx].path), "%s", full);
        g_ui.entries[idx].is_dir = is_dir;
        g_ui.entries[idx].size = is_dir ? 0 : (uint64_t)st.st_size;
    }
    closedir(d);

    /* Sort dirs first, then alphabetically */
    for (int i = 0; i < g_ui.n_entries; i++) {
        for (int j = i + 1; j < g_ui.n_entries; j++) {
            bool swap = false;
            if (g_ui.entries[i].is_dir != g_ui.entries[j].is_dir) {
                swap = g_ui.entries[j].is_dir;
            } else if (strcasecmp(g_ui.entries[i].name, g_ui.entries[j].name) > 0) {
                swap = true;
            }
            if (swap) {
                __typeof__(g_ui.entries[0]) tmp = g_ui.entries[i];
                g_ui.entries[i] = g_ui.entries[j];
                g_ui.entries[j] = tmp;
            }
        }
    }
}

static void scan_recent_dir(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_ui.n_recent < 8) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) continue;
        if (!has_ext_ci(de->d_name, ".zip") && !has_ext_ci(de->d_name, ".img")) continue;
        int idx = g_ui.n_recent++;
        snprintf(g_ui.recent[idx].name, sizeof(g_ui.recent[idx].name), "%s", de->d_name);
        snprintf(g_ui.recent[idx].path, sizeof(g_ui.recent[idx].path), "%s", full);
        g_ui.recent[idx].size = (uint64_t)st.st_size;
    }
    closedir(d);
}

static void scan_backups(void) {
    g_ui.n_backups = 0;
    char root[256], bdir[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(bdir, sizeof(bdir), "%s/ztRecovery/backups", root);
    DIR *d = opendir(bdir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_ui.n_backups < 16) {
        if (de->d_name[0] == '.') continue;
        char full[384];
        snprintf(full, sizeof(full), "%s/%s", bdir, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(g_ui.backup_names[g_ui.n_backups], 64, "%s", de->d_name);
            snprintf(g_ui.backups[g_ui.n_backups], 384, "%s", full);
            g_ui.n_backups++;
        }
    }
    closedir(d);
}

void ui_refresh_data(void) {
    os_mgr_probe(&g_ui.probe);
    g_ui.n_slots = os_mgr_list_slots(g_ui.slots, OS_MAX_SLOTS);
    g_ui.n_rootfs = os_mgr_list_rootfs_imgs(g_ui.rootfs, OS_MAX_ROOTFS);

    g_ui.n_recent = 0;
    char root[256], p1[320], p2[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(p1, sizeof(p1), "%s/ROMs", root);
    snprintf(p2, sizeof(p2), "%s/Download", root);
    scan_recent_dir(root);
    scan_recent_dir(p1);
    scan_recent_dir(p2);
    if (backend_is_sim() && backend_mock_root()) {
        char md[384];
        snprintf(md, sizeof(md), "%s/data/media/0/Download", backend_mock_root());
        scan_recent_dir(md);
    }

    g_ui.n_logs = rescue_list_logs(g_ui.logs, RESCUE_MAX_LOGS);
    scan_backups();
}

void ui_init(void) {
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.page = PAGE_MAIN;
    g_ui.main_tab = 0;
    g_ui.zt_mode = ZTOS_MODE_UPDATE;
    g_ui.img_target_role = ROLE_BOOT;
    g_ui.backup_mask = (1u << ROLE_BOOT) | (1u << ROLE_RECOVERY) | (1u << ROLE_EFS);
    g_ui.restore_mask = (1u << ROLE_BOOT);
    g_ui.wipe_kind = WIPE_CACHE_DALVIK;
    snprintf(g_ui.usb_status, sizeof(g_ui.usb_status), "ADB active");
    rescue_term_init();
    ui_refresh_data();
}

static void navigate_to(PageId next, bool going_back) {
    if (!backend_is_headless()) {
        metro_capture_from_surface();
    }
    g_ui.page = next;
    g_metro.scroll_y = 0.0f;
    g_metro.scroll_vel = 0.0f;
    g_metro.swipe_confirm_active = false;
    g_metro.swipe_confirm_frac = 0.0f;
    if (!backend_is_headless()) {
        metro_prepare_to_surface(ui_render, NULL, going_back);
    }
}

static void open_flash_file(const char *path) {
    snprintf(g_ui.selected_file, sizeof(g_ui.selected_file), "%s", path);
    g_ui.selected_is_img = has_ext_ci(path, ".img");
    if (!g_ui.selected_is_img) {
        ops_inspect_zip(path, &g_ui.zip_info);
        g_ui.zt_mode = g_ui.probe.has_ztos_on_data ? ZTOS_MODE_UPDATE : ZTOS_MODE_CLEAN;
    } else {
        if (strstr(path, "rootfs") || strstr(path, "root.img") || strstr(path, "arch")) {
            g_ui.img_target_role = ROLE_USERDATA;
        } else if (strstr(path, "recovery")) {
            g_ui.img_target_role = ROLE_RECOVERY;
        } else {
            g_ui.img_target_role = ROLE_BOOT;
        }
    }
    navigate_to(PAGE_FLASH_CONFIRM, false);
}

/* ---- Page Renderers ---- */

static float render_tab_install(float y) {
    float w = gfx_width_pt();
    float tile_w = (w - 2.0f * METRO_MARGIN - 8.0f) * 0.5f;
    float tile_h = 88.0f;

    metro_tile(METRO_MARGIN, y, tile_w, tile_h, "browse files", "zip & img",
               ICON_FOLDER, 0, ACT_OPEN_BROWSE, 0);
    metro_tile(METRO_MARGIN + tile_w + 8.0f, y, tile_w, tile_h, "adb sideload", "usb stream",
               ICON_SIDELOAD, 0x008A00u, ACT_START_SIDELOAD, 0);
    y += tile_h + 18.0f;

    y = metro_section_label(y, "STORAGE");
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (p->role != ROLE_USERDATA && p->role != ROLE_EXTERNAL_SD && p->role != ROLE_USB_OTG) continue;
        char sub[128], sz[32];
        if (p->size_bytes > 0) fmt_bytes(p->size_bytes, sz, sizeof(sz));
        else snprintf(sz, sizeof(sz), "not inserted");
        snprintf(sub, sizeof(sub), "%s  |  %s", p->mountpoint, sz);
        const char *label = (p->role == ROLE_USERDATA) ? "internal storage" :
                            (p->role == ROLE_EXTERNAL_SD) ? "micro sd card" : "usb-otg";
        y = metro_list_item(y, label, sub,
                            p->role == ROLE_EXTERNAL_SD ? ICON_SDCARD : ICON_FOLDER,
                            0, p->mounted ? "MOUNTED" : NULL, ACT_OPEN_BROWSE, i + 1);
    }

    y += 10.0f;
    y = metro_section_label(y, "RECENT PACKAGES");
    if (g_ui.n_recent == 0) {
        y = metro_list_item(y, "no packages found", "browse storage or use adb sideload",
                            ICON_ZIP, 0, NULL, 0, 0);
    } else {
        for (int i = 0; i < g_ui.n_recent; i++) {
            char sz[32];
            fmt_bytes(g_ui.recent[i].size, sz, sizeof(sz));
            bool is_img = has_ext_ci(g_ui.recent[i].name, ".img");
            y = metro_list_item(y, g_ui.recent[i].name, sz,
                                is_img ? ICON_IMG : ICON_ZIP,
                                0, is_img ? "IMG" : "ZIP", ACT_SELECT_FILE, i + 1000);
        }
    }
    return y;
}

static float render_tab_os(float y) {
    float w = gfx_width_pt();
    y = metro_section_label(y, "ACTIVE SYSTEM");

    const char *kind_badge = g_ui.probe.primary_kind == OS_KIND_ZTOS ? "ZTOS" :
                             g_ui.probe.primary_kind == OS_KIND_ANDROID ? "ANDROID" :
                             g_ui.probe.primary_kind == OS_KIND_LINUX ? "LINUX" : "NONE";
    y = metro_list_item(y, g_ui.probe.os_name, g_ui.probe.kernel_desc,
                        ICON_OS, g_metro.accent, kind_badge, 0, 0);

    const char *dvfs_sub = g_ui.probe.recovery_has_samsung_dvfs
        ? "samsung 4.4 DVFS plugin present in RECOVERY"
        : "warning: no Samsung DVFS plugin found in RECOVERY";
    y = metro_list_item(y, g_ui.probe.dvfs_fw_present ? "exynos 8895 dvfs active" : "dvfs firmware status",
                        dvfs_sub, g_ui.probe.recovery_has_samsung_dvfs ? ICON_CHECK : ICON_WARN,
                        g_ui.probe.recovery_has_samsung_dvfs ? 0x008A00u : 0xFA6800u,
                        g_ui.probe.recovery_has_samsung_dvfs ? "OK" : "CHECK", 0, 0);

    y += 6.0f;
    metro_button(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, 40.0f,
                 "save current boot slot", true, ACT_OPEN_SLOT_SAVE, 0);
    y += 52.0f;

    y = metro_section_label(y, "BOOT / OS SLOTS");
    if (g_ui.n_slots == 0) {
        y = metro_list_item(y, "no saved slots", "tap 'save current boot slot' to snapshot BOOT",
                            ICON_SLOT, 0, NULL, 0, 0);
    } else {
        for (int i = 0; i < g_ui.n_slots; i++) {
            char sub[160];
            snprintf(sub, sizeof(sub), "%s  |  %s", g_ui.slots[i].os_type, g_ui.slots[i].kernel);
            y = metro_list_item(y, g_ui.slots[i].name, sub, ICON_SLOT, 0, "BOOT", ACT_SELECT_SLOT, i);
        }
    }

    y += 10.0f;
    y = metro_section_label(y, "LINUX ROOTFS IMAGES");
    if (g_ui.n_rootfs == 0) {
        y = metro_list_item(y, "no rootfs images", "place .img files in ztRecovery/rootfs/",
                            ICON_IMG, 0, NULL, 0, 0);
    } else {
        for (int i = 0; i < g_ui.n_rootfs; i++) {
            char sz[32];
            fmt_bytes(g_ui.rootfs[i].size_bytes, sz, sizeof(sz));
            y = metro_list_item(y, g_ui.rootfs[i].name, sz, ICON_IMG, 0, "ROOTFS", ACT_SELECT_ROOTFS, i);
        }
    }
    return y;
}

static float render_tab_manage(float y) {
    float w = gfx_width_pt();
    float tw = (w - 2.0f * METRO_MARGIN - 16.0f) / 3.0f;
    float th = 82.0f;

    metro_tile(METRO_MARGIN, y, tw, th, "wipe", NULL, ICON_WIPE, 0xA20025u, ACT_OPEN_WIPE, 0);
    metro_tile(METRO_MARGIN + tw + 8.0f, y, tw, th, "backup", NULL, ICON_BACKUP, 0, ACT_OPEN_BACKUP, 0);
    metro_tile(METRO_MARGIN + 2.0f * (tw + 8.0f), y, tw, th, "restore", NULL, ICON_RESTORE, 0x008A00u, ACT_OPEN_RESTORE, 0);
    y += th + 18.0f;

    y = metro_section_label(y, "PARTITIONS & MOUNTS");
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        char sub[128], sz[32];
        if (p->size_bytes > 0) fmt_bytes(p->size_bytes, sz, sizeof(sz));
        else snprintf(sz, sizeof(sz), "-");
        snprintf(sub, sizeof(sub), "%s  |  %s  |  %s", p->mountpoint, p->fstype, sz);

        bool ro_lock = !fstab_is_writable(p);
        const char *badge = ro_lock ? "PROTECTED" :
                            (p->flags & PART_FLAG_RAW_EMMC) ? "EMMC" :
                            p->mounted ? (p->mount_ro ? "RO" : "MOUNTED") : "UNMOUNTED";
        uint32_t bcol = ro_lock ? 0xE51400u : (p->mounted ? 0x008A00u : 0x333333u);
        y = metro_list_item(y, p->name, sub,
                            ro_lock ? ICON_LOCK : ICON_MANAGE,
                            bcol, badge,
                            (ro_lock || (p->flags & PART_FLAG_RAW_EMMC)) ? 0 : ACT_MOUNT_TOGGLE, i);
    }
    return y;
}

static float render_tab_rescue(float y) {
    y = metro_section_label(y, "LINUX & ZTOS TOOLS");
    y = metro_list_item(y, "boot crash logs", "pstore / ramoops / last_kmsg / live dmesg",
                        ICON_LOG, 0, NULL, ACT_OPEN_LOGS, 0);
    y = metro_list_item(y, "filesystem repair", "run e2fsck -fy on ext4 partitions",
                        ICON_CHECK, 0, NULL, ACT_OPEN_FSCK, 0);
    y = metro_list_item(y, "terminal & chroot", "interactive shell with ztOS USERDATA chroot",
                        ICON_TERMINAL, 0, NULL, ACT_OPEN_TERM, 0);
    y = metro_list_item(y, "usb gadget mode", g_ui.usb_status,
                        ICON_USB, 0, NULL, ACT_OPEN_USB, 0);

    y += 10.0f;
    y = metro_section_label(y, "POWER & RECOVERY");
    y = metro_list_item(y, "reboot & fallback", "system, recovery, download mode, classic twrp",
                        ICON_REBOOT, g_metro.accent, "POWER", ACT_OPEN_REBOOT, 0);
    return y;
}

static void render_main_page(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float view_top = METRO_STATUS_H + METRO_PIVOT_HEADER_H;
    float view_h = h - view_top - METRO_NAV_H;
    metro_begin_layout(view_top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, view_top, w, view_h);
    float y = view_top + 6.0f - g_metro.scroll_y;
    float xoff = g_metro.pivot_dx;

    /* Subtle horizontal parallax offset on content during Pivot drag */
    if (fabsf(xoff) > 0.5f) {
        gfx_push_clip(0.0f, view_top, w, view_h);
    }

    float start_y = y;
    switch (g_ui.main_tab) {
    case 0: y = render_tab_install(y); break;
    case 1: y = render_tab_os(y); break;
    case 2: y = render_tab_manage(y); break;
    case 3: y = render_tab_rescue(y); break;
    }
    g_metro.content_h = (y - start_y) + 24.0f;

    if (fabsf(xoff) > 0.5f) {
        gfx_pop_clip();
    }
    gfx_pop_clip();

    metro_draw_pivot_header("ZTOS RECOVERY", MAIN_TABS, 4, g_ui.main_tab, g_metro.pivot_dx, ACT_PIVOT_TAB);
    metro_draw_status_bar(g_ui.usb_status);
}

static void render_file_browser(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    float start_y = y;

    y = metro_section_label(y, g_ui.cur_dir);
    y = metro_list_item(y, ".. (parent folder)", "go up one level", ICON_BACK, 0, NULL, ACT_BROWSE_UP, 0);

    for (int i = 0; i < g_ui.n_entries; i++) {
        char sub[64];
        if (g_ui.entries[i].is_dir) {
            snprintf(sub, sizeof(sub), "folder");
        } else {
            fmt_bytes(g_ui.entries[i].size, sub, sizeof(sub));
        }
        IconId ic = g_ui.entries[i].is_dir ? ICON_FOLDER :
                    has_ext_ci(g_ui.entries[i].name, ".img") ? ICON_IMG : ICON_ZIP;
        const char *badge = g_ui.entries[i].is_dir ? NULL :
                            has_ext_ci(g_ui.entries[i].name, ".img") ? "IMG" : "ZIP";
        y = metro_list_item(y, g_ui.entries[i].name, sub, ic, 0, badge, ACT_SELECT_FILE, i);
    }
    if (g_ui.n_entries == 0) {
        y = metro_list_item(y, "empty folder", "no .zip or .img files here", ICON_WARN, 0, NULL, 0, 0);
    }

    g_metro.content_h = (y - start_y) + 24.0f;
    gfx_pop_clip();

    metro_draw_subpage_header("INSTALL", "browse files", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_flash_confirm(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    float start_y = y;

    const char *base = strrchr(g_ui.selected_file, '/');
    base = base ? base + 1 : g_ui.selected_file;

    if (!g_ui.selected_is_img) {
        char sz[32];
        fmt_bytes(g_ui.zip_info.file_size, sz, sizeof(sz));
        const char *kind_s = g_ui.zip_info.kind == ZIP_ZTOS_INSTALLER ? "ztOS installer archive" :
                             g_ui.zip_info.kind == ZIP_ANDROID_ROM ? "Android ROM / update zip" : "flashable zip";
        y = metro_section_label(y, "PACKAGE");
        y = metro_list_item(y, base, kind_s, ICON_ZIP, g_metro.accent, sz, 0, 0);

        if (g_ui.zip_info.kind == ZIP_ZTOS_INSTALLER) {
            y += 8.0f;
            y = metro_section_label(y, "ZTOS INSTALL MODE");
            y = metro_toggle(y, "in-place update",
                             g_ui.zt_mode == ZTOS_MODE_UPDATE ? "keeps user files & home on USERDATA" : "clean install: overwrites USERDATA",
                             g_ui.zt_mode == ZTOS_MODE_UPDATE, ACT_TOGGLE_ZT_MODE, 0);
        }
    } else {
        struct stat st;
        char sz[32] = "-";
        if (stat(g_ui.selected_file, &st) == 0) fmt_bytes((uint64_t)st.st_size, sz, sizeof(sz));
        y = metro_section_label(y, "RAW IMAGE");
        y = metro_list_item(y, base, "raw partition image (SHA-256 verified)", ICON_IMG, g_metro.accent, sz, 0, 0);

        y += 8.0f;
        y = metro_section_label(y, "TARGET PARTITION (EFS LOCKED)");
        const PartRole targets[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_USERDATA, ROLE_SYSTEM, ROLE_VENDOR, ROLE_CACHE };
        for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
            const PartInfo *p = fstab_find_role(targets[i]);
            if (!p || !fstab_is_writable(p)) continue;
            y = metro_checkbox(y, p->name, p->blk_dev,
                               g_ui.img_target_role == (int)p->role, false, ACT_SELECT_IMG_ROLE, (int)p->role);
        }
    }

    y += 16.0f;
    y = metro_swipe_confirm(y, "swipe right to flash", ACT_CONFIRM_FLASH);
    g_metro.content_h = (y - start_y) + 24.0f;
    gfx_pop_clip();

    metro_draw_subpage_header("CONFIRM FLASH", g_ui.selected_is_img ? "flash image" : "flash zip", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_console(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - top - METRO_NAV_H);
    gfx_clear(g_metro.bg);

    OpSnapshot snap;
    ops_snapshot(&snap);

    float y = top + 2.0f;
    if (snap.running && snap.progress < 0.0f) {
        metro_draw_dots(y, backend_millis());
    } else if (snap.progress >= 0.0f) {
        metro_draw_progress(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, snap.progress);
    }
    y += 14.0f;

    gfx_draw_text_ellip(FONT_SEMIBOLD, 13.0f, METRO_MARGIN, y, w - 2.0f * METRO_MARGIN,
                        snap.done ? (snap.exit_code == 0 ? 0xFF60A917u : 0xFFE51400u) : g_metro.fg,
                        snap.status_line[0] ? snap.status_line : "Working...");
    y += 22.0f;

    float btn_area = snap.done ? 64.0f : 12.0f;
    float box_h = (h - METRO_NAV_H) - y - btn_area;
    gfx_fill_rect(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, box_h, g_metro.subtle);
    gfx_push_clip(METRO_MARGIN + 8.0f, y + 6.0f, w - 2.0f * METRO_MARGIN - 16.0f, box_h - 12.0f);

    float line_h = 15.0f;
    int max_vis = (int)((box_h - 12.0f) / line_h);
    int start = snap.n_lines > max_vis ? snap.n_lines - max_vis : 0;
    float ly = y + 8.0f;
    for (int i = start; i < snap.n_lines; i++) {
        gfx_draw_text_ellip(FONT_MONO, 10.5f, METRO_MARGIN + 8.0f, ly,
                            w - 2.0f * METRO_MARGIN - 16.0f, g_metro.fg, snap.lines[i]);
        ly += line_h;
    }
    gfx_pop_clip();

    if (snap.done) {
        float by = h - METRO_NAV_H - 54.0f;
        if (snap.can_reboot) {
            float bw = (w - 2.0f * METRO_MARGIN - 10.0f) * 0.5f;
            metro_button(METRO_MARGIN, by, bw, 42.0f, "done", false, ACT_CONSOLE_DONE, 0);
            metro_button(METRO_MARGIN + bw + 10.0f, by, bw, 42.0f, "reboot system", true, ACT_REBOOT_SYSTEM, 0);
        } else {
            metro_button(METRO_MARGIN, by, w - 2.0f * METRO_MARGIN, 42.0f, "done", true, ACT_CONSOLE_DONE, 0);
        }
    }

    metro_draw_subpage_header("OPERATION", snap.title[0] ? snap.title : "output", snap.running ? 0 : ACT_CONSOLE_DONE);
    metro_draw_status_bar(NULL);
}

static void render_slot_save(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float osk_h = metro_osk_height(false);
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - METRO_NAV_H - top - osk_h);
    gfx_clear(g_metro.bg);

    float y = top + 12.0f;
    y = metro_section_label(y, "SLOT NAME (SNAPSHOTS CURRENT BOOT)");
    gfx_stroke_rect(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, 42.0f, 2.0f, g_metro.fg);
    char shown[140];
    snprintf(shown, sizeof(shown), "%s_", g_ui.input_buf);
    gfx_draw_text_ellip(FONT_REGULAR, 17.0f, METRO_MARGIN + 10.0f, y + 10.0f,
                        w - 2.0f * METRO_MARGIN - 20.0f, g_metro.fg, shown);
    y += 56.0f;
    metro_button(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, 42.0f, "save slot", true, ACT_SAVE_SLOT_SUBMIT, 0);

    metro_draw_osk(false, g_ui.osk_shift, g_ui.osk_sym, ACT_OSK_KEY);
    metro_draw_subpage_header("OS MANAGER", "new boot slot", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_slot_confirm(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - top - METRO_NAV_H);
    gfx_clear(g_metro.bg);

    if (g_ui.selected_slot_idx < 0 || g_ui.selected_slot_idx >= g_ui.n_slots) {
        metro_draw_subpage_header("OS SLOT", "invalid slot", ACT_BACK);
        metro_draw_status_bar(NULL);
        return;
    }
    const OsSlot *s = &g_ui.slots[g_ui.selected_slot_idx];
    float y = top + 8.0f;
    y = metro_section_label(y, "SLOT DETAILS");
    y = metro_list_item(y, s->name, s->os_type, ICON_SLOT, g_metro.accent, "SLOT", 0, 0);
    y = metro_list_item(y, "kernel", s->kernel, ICON_NONE, 0, NULL, 0, 0);
    char sz[32];
    fmt_bytes(s->size_bytes, sz, sizeof(sz));
    char meta[96];
    snprintf(meta, sizeof(meta), "%s  |  %s", s->created, sz);
    y = metro_list_item(y, "created & size", meta, ICON_NONE, 0, NULL, 0, 0);
    y = metro_list_item(y, "sha-256", s->sha256, ICON_CHECK, 0, NULL, 0, 0);

    y += 14.0f;
    y = metro_swipe_confirm(y, "swipe to flash slot -> BOOT", ACT_CONFIRM_SLOT_SWITCH);
    y += 8.0f;
    metro_button(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, 40.0f, "delete slot", false, ACT_DELETE_SLOT, 0);

    metro_draw_subpage_header("OS MANAGER", "switch slot", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_wipe(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    float start_y = y;

    y = metro_section_label(y, "SELECT WIPE OPERATION (EFS PROTECTED)");
    y = metro_checkbox(y, "wipe cache & dalvik", "safe cleanup before or after ROM updates",
                       g_ui.wipe_kind == WIPE_CACHE_DALVIK, false, ACT_SELECT_WIPE_KIND, WIPE_CACHE_DALVIK);
    y = metro_checkbox(y, "factory reset", "wipes /data while preserving /data/media",
                       g_ui.wipe_kind == WIPE_FACTORY_RESET, false, ACT_SELECT_WIPE_KIND, WIPE_FACTORY_RESET);
    y = metro_checkbox(y, "format userdata (ext4)", "mkfs.ext4 clean wipe for ztOS / Linux rootfs",
                       g_ui.wipe_kind == WIPE_FORMAT_USERDATA, false, ACT_SELECT_WIPE_KIND, WIPE_FORMAT_USERDATA);
    y = metro_checkbox(y, "wipe system (ext4)", "formats /system before fresh Android ROM",
                       g_ui.wipe_kind == WIPE_SYSTEM, false, ACT_SELECT_WIPE_KIND, WIPE_SYSTEM);
    y = metro_checkbox(y, "efs (imei & calibration)", "permanently write-locked by ztRecovery",
                       false, true, 0, 0);

    y += 14.0f;
    y = metro_swipe_confirm(y, "swipe right to wipe", ACT_CONFIRM_WIPE);
    g_metro.content_h = (y - start_y) + 24.0f;
    gfx_pop_clip();

    metro_draw_subpage_header("MANAGE", "wipe & format", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_backup(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    float start_y = y;

    y = metro_section_label(y, "PARTITIONS TO BACK UP (READ-ONLY)");
    const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
        const PartInfo *p = fstab_find_role(roles[i]);
        if (!p) continue;
        char sz[32];
        fmt_bytes(p->size_bytes, sz, sizeof(sz));
        y = metro_checkbox(y, p->name, sz, (g_ui.backup_mask & (1u << roles[i])) != 0,
                           false, ACT_TOGGLE_BACKUP_ROLE, (int)roles[i]);
    }

    y += 16.0f;
    y = metro_swipe_confirm(y, "swipe right to backup", ACT_CONFIRM_BACKUP);
    g_metro.content_h = (y - start_y) + 24.0f;
    gfx_pop_clip();

    metro_draw_subpage_header("MANAGE", "backup", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_restore(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    float start_y = y;

    y = metro_section_label(y, "BACKUP SNAPSHOTS");
    if (g_ui.n_backups == 0) {
        y = metro_list_item(y, "no backups found", "create one under manage -> backup", ICON_BACKUP, 0, NULL, 0, 0);
    } else {
        for (int i = 0; i < g_ui.n_backups; i++) {
            y = metro_list_item(y, g_ui.backup_names[i], g_ui.backups[i], ICON_BACKUP,
                                i == g_ui.selected_backup_idx ? g_metro.accent : 0,
                                i == g_ui.selected_backup_idx ? "SELECTED" : NULL,
                                ACT_SELECT_BACKUP_DIR, i);
        }

        y += 8.0f;
        y = metro_section_label(y, "RESTORE PARTITIONS");
        const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
        for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
            const PartInfo *p = fstab_find_role(roles[i]);
            if (!p) continue;
            bool locked = !fstab_is_writable(p);
            y = metro_checkbox(y, p->name, locked ? "locked: EFS restore disabled for IMEI safety" : p->blk_dev,
                               !locked && (g_ui.restore_mask & (1u << roles[i])) != 0,
                               locked, ACT_TOGGLE_RESTORE_ROLE, (int)roles[i]);
        }
        y += 14.0f;
        y = metro_swipe_confirm(y, "swipe right to restore", ACT_CONFIRM_RESTORE);
    }

    g_metro.content_h = (y - start_y) + 24.0f;
    gfx_pop_clip();

    metro_draw_subpage_header("MANAGE", "restore", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_fsck(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    float view_h = h - top - METRO_NAV_H;
    metro_begin_layout(top, view_h);
    gfx_clear(g_metro.bg);

    gfx_push_clip(0.0f, top, w, view_h);
    float y = top + 6.0f - g_metro.scroll_y;
    y = metro_section_label(y, "SELECT EXT4 PARTITION TO CHECK (E2FSCK -FY)");
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (!fstab_is_writable(p) || (p->flags & PART_FLAG_RAW_EMMC) || (p->flags & PART_FLAG_REMOVABLE)) continue;
        y = metro_list_item(y, p->name, p->blk_dev, ICON_CHECK, 0, "FSCK", ACT_RUN_FSCK, i);
    }
    gfx_pop_clip();

    metro_draw_subpage_header("RESCUE", "fsck repair", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_log_viewer(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - top - METRO_NAV_H);
    gfx_clear(g_metro.bg);

    float y = top + 4.0f;
    for (int i = 0; i < g_ui.n_logs && i < 3; i++) {
        float bw = (w - 2.0f * METRO_MARGIN - 12.0f) / 3.0f;
        metro_button(METRO_MARGIN + (float)i * (bw + 6.0f), y, bw, 32.0f,
                     g_ui.logs[i].is_dmesg ? "dmesg" : (strstr(g_ui.logs[i].label, "pstore") ? "pstore" : "log"),
                     i == g_ui.selected_log_idx, ACT_SELECT_LOG, i);
    }
    y += 40.0f;

    float box_h = (h - METRO_NAV_H) - y - 58.0f;
    gfx_fill_rect(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, box_h, g_metro.subtle);
    gfx_push_clip(METRO_MARGIN + 8.0f, y + 6.0f, w - 2.0f * METRO_MARGIN - 16.0f, box_h - 12.0f);

    const char *p = g_ui.log_text;
    float ly = y + 8.0f - g_metro.scroll_y;
    float start_ly = ly;
    while (*p) {
        const char *nl = strchr(p, '\n');
        char line[256];
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        if (ly + 14.0f >= y && ly <= y + box_h) {
            gfx_draw_text_ellip(FONT_MONO, 10.0f, METRO_MARGIN + 8.0f, ly,
                                w - 2.0f * METRO_MARGIN - 16.0f, g_metro.fg, line);
        }
        ly += 14.0f;
        if (!nl) break;
        p = nl + 1;
    }
    g_metro.content_h = (ly - start_ly) + 24.0f;
    g_metro.view_h = box_h;
    gfx_pop_clip();

    metro_button(METRO_MARGIN, h - METRO_NAV_H - 48.0f, w - 2.0f * METRO_MARGIN, 38.0f,
                 "export log to storage", true, ACT_EXPORT_LOG, 0);

    metro_draw_subpage_header("RESCUE", "crash logs", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_terminal(void) {
    float w = gfx_width_pt();
    float h = gfx_height_pt();
    float osk_h = metro_osk_height(true);
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - METRO_NAV_H - top - osk_h);
    gfx_clear(g_metro.bg);

    float y = top + 2.0f;
    float bw = (w - 2.0f * METRO_MARGIN - 12.0f) / 3.0f;
    metro_button(METRO_MARGIN, y, bw, 30.0f,
                 g_ui.term_chroot ? "chroot: ON" : "chroot: OFF", g_ui.term_chroot, ACT_TOGGLE_CHROOT, 0);
    metro_button(METRO_MARGIN + bw + 6.0f, y, bw, 30.0f, "uname -a", false, ACT_TERM_QUICK, 0);
    metro_button(METRO_MARGIN + 2.0f * (bw + 6.0f), y, bw, 30.0f, "df -h", false, ACT_TERM_QUICK, 1);
    y += 36.0f;

    float box_h = (h - METRO_NAV_H - osk_h) - y - 40.0f;
    gfx_fill_rect(METRO_MARGIN, y, w - 2.0f * METRO_MARGIN, box_h, g_metro.subtle);
    gfx_push_clip(METRO_MARGIN + 8.0f, y + 6.0f, w - 2.0f * METRO_MARGIN - 16.0f, box_h - 12.0f);

    float line_h = 13.5f;
    int max_vis = (int)((box_h - 12.0f) / line_h);
    int total = rescue_term_line_count();
    int start = total > max_vis ? total - max_vis : 0;
    float ly = y + 6.0f;
    for (int i = start; i < total; i++) {
        gfx_draw_text_ellip(FONT_MONO, 10.0f, METRO_MARGIN + 8.0f, ly,
                            w - 2.0f * METRO_MARGIN - 16.0f, g_metro.fg, rescue_term_line(i));
        ly += line_h;
    }
    gfx_pop_clip();

    float in_y = h - METRO_NAV_H - osk_h - 34.0f;
    gfx_stroke_rect(METRO_MARGIN, in_y, w - 2.0f * METRO_MARGIN, 28.0f, 1.5f, g_metro.accent);
    char prompt[160];
    snprintf(prompt, sizeof(prompt), "%s# %s_", g_ui.term_chroot ? "(ztos) " : "", g_ui.input_buf);
    gfx_draw_text_ellip(FONT_MONO, 11.5f, METRO_MARGIN + 8.0f, in_y + 7.0f,
                        w - 2.0f * METRO_MARGIN - 16.0f, g_metro.fg, prompt);

    metro_draw_osk(true, g_ui.osk_shift, g_ui.osk_sym, ACT_OSK_KEY);
    metro_draw_subpage_header("RESCUE", "terminal", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_usb_mode(void) {
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - top - METRO_NAV_H);
    gfx_clear(g_metro.bg);

    float y = top + 6.0f;
    y = metro_section_label(y, "SELECT USB GADGET CONFIGURATION");
    y = metro_list_item(y, "adb only", "Android Debug Bridge shell & pull/push",
                        ICON_USB, 0, NULL, ACT_SET_USB_MODE, USB_ADB);
    y = metro_list_item(y, "mtp + adb", "browse storage over USB + ADB",
                        ICON_USB, 0, NULL, ACT_SET_USB_MODE, USB_MTP_ADB);
    y = metro_list_item(y, "usb-rndis networking", "configure 172.16.42.1/24 (if kernel supports RNDIS)",
                        ICON_USB, 0, "LINUX", ACT_SET_USB_MODE, USB_RNDIS);
    y += 10.0f;
    y = metro_section_label(y, "STATUS");
    y = metro_list_item(y, g_ui.usb_status, NULL, ICON_CHECK, 0, NULL, 0, 0);

    metro_draw_subpage_header("RESCUE", "usb mode", ACT_BACK);
    metro_draw_status_bar(NULL);
}

static void render_reboot(void) {
    float h = gfx_height_pt();
    float top = METRO_STATUS_H + METRO_SUB_HEADER_H;
    metro_begin_layout(top, h - top - METRO_NAV_H);
    gfx_clear(g_metro.bg);

    float y = top + 6.0f;
    y = metro_section_label(y, "POWER TARGETS");
    y = metro_list_item(y, "reboot system", "boot active OS on BOOT partition", ICON_REBOOT, g_metro.accent, NULL, ACT_DO_REBOOT, REBOOT_SYSTEM);
    y = metro_list_item(y, "reboot recovery", "restart ztRecovery", ICON_REBOOT, 0, NULL, ACT_DO_REBOOT, REBOOT_RECOVERY);
    y = metro_list_item(y, "download / odin mode", "Samsung flashing mode", ICON_REBOOT, 0, NULL, ACT_DO_REBOOT, REBOOT_DOWNLOAD);
    y = metro_list_item(y, "power off", "halt device cleanly", ICON_REBOOT, 0, NULL, ACT_DO_REBOOT, REBOOT_POWEROFF);

    y += 10.0f;
    y = metro_section_label(y, "RECOVERY FALLBACK");
    y = metro_list_item(y, "launch classic twrp",
                        rescue_has_classic_twrp() ? "hand over display to original TWRP binary" : "twrp-recovery not present",
                        ICON_TWRP, 0xFA6800u, "TWRP", ACT_LAUNCH_TWRP, 0);

    metro_draw_subpage_header("POWER", "reboot & fallback", ACT_BACK);
    metro_draw_status_bar(NULL);
}

void ui_render(void *unused) {
    (void)unused;
    switch (g_ui.page) {
    case PAGE_MAIN:          render_main_page(); break;
    case PAGE_FILE_BROWSER:  render_file_browser(); break;
    case PAGE_FLASH_CONFIRM: render_flash_confirm(); break;
    case PAGE_CONSOLE:       render_console(); break;
    case PAGE_SLOT_SAVE:     render_slot_save(); break;
    case PAGE_SLOT_CONFIRM:  render_slot_confirm(); break;
    case PAGE_WIPE:          render_wipe(); break;
    case PAGE_BACKUP:        render_backup(); break;
    case PAGE_RESTORE:       render_restore(); break;
    case PAGE_FSCK:          render_fsck(); break;
    case PAGE_LOG_VIEWER:    render_log_viewer(); break;
    case PAGE_TERMINAL:      render_terminal(); break;
    case PAGE_USB_MODE:      render_usb_mode(); break;
    case PAGE_REBOOT:        render_reboot(); break;
    }

    if (g_ui.toast[0] && backend_millis() < g_ui.toast_until_ms) {
        float w = gfx_width_pt();
        gfx_fill_rect(0.0f, METRO_STATUS_H, w, 28.0f, g_metro.accent);
        gfx_draw_text_ellip(FONT_SEMIBOLD, 11.5f, METRO_MARGIN, METRO_STATUS_H + 7.0f,
                            w - 2.0f * METRO_MARGIN, 0xFFFFFFFFu, g_ui.toast);
    }

    bool can_back = (g_ui.page != PAGE_MAIN) && !(g_ui.page == PAGE_CONSOLE && ops_is_running());
    bool term_on = (g_ui.page == PAGE_TERMINAL || g_ui.page == PAGE_CONSOLE);
    metro_draw_navbar(ACT_BACK, ACT_NAV_HOME, ACT_NAV_CONSOLE, can_back, term_on);
}

/* ---- Actions & Input Handling ---- */

static void handle_osk_key(int arg) {
    size_t len = strlen(g_ui.input_buf);
    if (arg == 200) {
        g_ui.osk_shift = !g_ui.osk_shift;
    } else if (arg == 201) {
        g_ui.osk_sym = !g_ui.osk_sym;
    } else if (arg == '\b') {
        if (len > 0) g_ui.input_buf[len - 1] = '\0';
    } else if (arg == '\n') {
        if (g_ui.page == PAGE_SLOT_SAVE) {
            if (g_ui.input_buf[0] && os_mgr_save_slot(g_ui.input_buf)) {
                show_toast("Boot slot saved.");
                ui_refresh_data();
                navigate_to(PAGE_MAIN, true);
            }
        } else if (g_ui.page == PAGE_TERMINAL) {
            rescue_term_exec(g_ui.input_buf, g_ui.term_chroot);
            g_ui.input_buf[0] = '\0';
        }
    } else if (arg >= 100 && arg <= 106) {
        static const char *sins[] = { "/", "-", "|", ".", "~", " ", "clear" };
        const char *s = sins[arg - 100];
        if (strcmp(s, "clear") == 0) {
            rescue_term_clear();
        } else if (len + strlen(s) < sizeof(g_ui.input_buf) - 1) {
            strcat(g_ui.input_buf, s);
        }
    } else if (arg >= 32 && arg < 127) {
        if (len + 1 < sizeof(g_ui.input_buf) - 1) {
            g_ui.input_buf[len] = (char)arg;
            g_ui.input_buf[len + 1] = '\0';
            if (g_ui.osk_shift && !g_ui.osk_sym) g_ui.osk_shift = false;
        }
    }
}

static void activate(int action, int arg) {
    backend_haptic(14);
    switch (action) {
    case ACT_BACK:
        if (g_ui.page == PAGE_CONSOLE && ops_is_running()) break;
        if (g_ui.page == PAGE_FLASH_CONFIRM) navigate_to(PAGE_MAIN, true);
        else navigate_to(PAGE_MAIN, true);
        break;
    case ACT_NAV_HOME:
        if (g_ui.page == PAGE_CONSOLE && ops_is_running()) break;
        if (g_ui.page != PAGE_MAIN) {
            navigate_to(PAGE_MAIN, true);
        } else {
            g_ui.main_tab = 0;
            g_metro.scroll_y = 0.0f;
            g_metro.pivot_dx = 0.0f;
        }
        break;
    case ACT_NAV_CONSOLE:
        if (ops_is_running()) {
            if (g_ui.page != PAGE_CONSOLE) navigate_to(PAGE_CONSOLE, false);
        } else if (g_ui.page == PAGE_TERMINAL) {
            navigate_to(PAGE_MAIN, true);
        } else {
            g_ui.input_buf[0] = '\0';
            navigate_to(PAGE_TERMINAL, false);
        }
        break;
    case ACT_PIVOT_TAB:
        if (arg >= 0 && arg < 4) {
            g_ui.main_tab = arg;
            g_metro.scroll_y = 0.0f;
            g_metro.pivot_dx = 0.0f;
        }
        break;
    case ACT_OPEN_BROWSE: {
        char path[256];
        if (arg > 0) {
            const PartInfo *p = fstab_get(arg - 1);
            if (p) {
                if (!p->mounted) fstab_mount(p, false);
                fstab_resolve_mount_path(p, path, sizeof(path));
            } else {
                fstab_storage_root(path, sizeof(path));
            }
        } else {
            fstab_storage_root(path, sizeof(path));
        }
        scan_dir(path);
        navigate_to(PAGE_FILE_BROWSER, false);
        break;
    }
    case ACT_BROWSE_UP: {
        char *sl = strrchr(g_ui.cur_dir, '/');
        if (sl && sl != g_ui.cur_dir) {
            *sl = '\0';
            scan_dir(g_ui.cur_dir);
        } else {
            scan_dir("/");
        }
        break;
    }
    case ACT_SELECT_FILE:
        if (arg >= 1000) {
            int idx = arg - 1000;
            if (idx >= 0 && idx < g_ui.n_recent) open_flash_file(g_ui.recent[idx].path);
        } else if (arg >= 0 && arg < g_ui.n_entries) {
            if (g_ui.entries[arg].is_dir) {
                char next[512];
                snprintf(next, sizeof(next), "%s", g_ui.entries[arg].path);
                scan_dir(next);
                g_metro.scroll_y = 0.0f;
            } else {
                open_flash_file(g_ui.entries[arg].path);
            }
        }
        break;
    case ACT_START_SIDELOAD:
        ops_start_sideload();
        navigate_to(PAGE_CONSOLE, false);
        break;
    case ACT_TOGGLE_ZT_MODE:
        g_ui.zt_mode = (g_ui.zt_mode == ZTOS_MODE_UPDATE) ? ZTOS_MODE_CLEAN : ZTOS_MODE_UPDATE;
        break;
    case ACT_SELECT_IMG_ROLE:
        g_ui.img_target_role = arg;
        break;
    case ACT_CONFIRM_FLASH:
        if (!g_ui.selected_is_img) {
            ops_start_flash_zip(g_ui.selected_file, g_ui.zt_mode);
        } else {
            const PartInfo *p = fstab_find_role((PartRole)g_ui.img_target_role);
            ops_start_flash_img(g_ui.selected_file, p);
        }
        navigate_to(PAGE_CONSOLE, false);
        break;
    case ACT_CONSOLE_DONE:
        ui_refresh_data();
        navigate_to(PAGE_MAIN, true);
        break;
    case ACT_REBOOT_SYSTEM:
        rescue_reboot(REBOOT_SYSTEM);
        break;
    case ACT_OPEN_SLOT_SAVE:
        snprintf(g_ui.input_buf, sizeof(g_ui.input_buf), "slot-%d", g_ui.n_slots + 1);
        navigate_to(PAGE_SLOT_SAVE, false);
        break;
    case ACT_SAVE_SLOT_SUBMIT:
        if (g_ui.input_buf[0] && os_mgr_save_slot(g_ui.input_buf)) {
            show_toast("Boot slot saved.");
            ui_refresh_data();
            navigate_to(PAGE_MAIN, true);
        } else {
            show_toast("Failed saving boot slot.");
        }
        break;
    case ACT_SELECT_SLOT:
        g_ui.selected_slot_idx = arg;
        navigate_to(PAGE_SLOT_CONFIRM, false);
        break;
    case ACT_CONFIRM_SLOT_SWITCH:
        if (g_ui.selected_slot_idx >= 0 && g_ui.selected_slot_idx < g_ui.n_slots) {
            os_mgr_switch_slot(&g_ui.slots[g_ui.selected_slot_idx]);
            navigate_to(PAGE_CONSOLE, false);
        }
        break;
    case ACT_DELETE_SLOT:
        if (g_ui.selected_slot_idx >= 0 && g_ui.selected_slot_idx < g_ui.n_slots) {
            os_mgr_delete_slot(&g_ui.slots[g_ui.selected_slot_idx]);
            ui_refresh_data();
            navigate_to(PAGE_MAIN, true);
        }
        break;
    case ACT_SELECT_ROOTFS:
        if (arg >= 0 && arg < g_ui.n_rootfs) {
            open_flash_file(g_ui.rootfs[arg].path);
            g_ui.img_target_role = ROLE_USERDATA;
        }
        break;
    case ACT_MOUNT_TOGGLE: {
        const PartInfo *p = fstab_get(arg);
        if (p) {
            if (p->mounted) fstab_umount(p);
            else fstab_mount(p, p->role == ROLE_SYSTEM || p->role == ROLE_VENDOR);
        }
        break;
    }
    case ACT_OPEN_WIPE:
        navigate_to(PAGE_WIPE, false);
        break;
    case ACT_SELECT_WIPE_KIND:
        g_ui.wipe_kind = (WipeKind)arg;
        break;
    case ACT_CONFIRM_WIPE:
        ops_start_wipe(g_ui.wipe_kind);
        navigate_to(PAGE_CONSOLE, false);
        break;
    case ACT_OPEN_BACKUP:
        navigate_to(PAGE_BACKUP, false);
        break;
    case ACT_TOGGLE_BACKUP_ROLE:
        g_ui.backup_mask ^= (1u << arg);
        break;
    case ACT_CONFIRM_BACKUP:
        ops_start_backup(g_ui.backup_mask);
        navigate_to(PAGE_CONSOLE, false);
        break;
    case ACT_OPEN_RESTORE:
        scan_backups();
        navigate_to(PAGE_RESTORE, false);
        break;
    case ACT_SELECT_BACKUP_DIR:
        g_ui.selected_backup_idx = arg;
        break;
    case ACT_TOGGLE_RESTORE_ROLE:
        if (arg != ROLE_EFS) g_ui.restore_mask ^= (1u << arg);
        break;
    case ACT_CONFIRM_RESTORE:
        if (g_ui.selected_backup_idx >= 0 && g_ui.selected_backup_idx < g_ui.n_backups) {
            ops_start_restore(g_ui.backups[g_ui.selected_backup_idx], g_ui.restore_mask);
            navigate_to(PAGE_CONSOLE, false);
        }
        break;
    case ACT_OPEN_FSCK:
        navigate_to(PAGE_FSCK, false);
        break;
    case ACT_RUN_FSCK: {
        const PartInfo *p = fstab_get(arg);
        if (p && rescue_run_fsck(p)) navigate_to(PAGE_CONSOLE, false);
        break;
    }
    case ACT_OPEN_LOGS:
        g_ui.n_logs = rescue_list_logs(g_ui.logs, RESCUE_MAX_LOGS);
        g_ui.selected_log_idx = 0;
        if (g_ui.n_logs > 0) rescue_read_log(&g_ui.logs[0], g_ui.log_text, sizeof(g_ui.log_text));
        navigate_to(PAGE_LOG_VIEWER, false);
        break;
    case ACT_SELECT_LOG:
        if (arg >= 0 && arg < g_ui.n_logs) {
            g_ui.selected_log_idx = arg;
            g_metro.scroll_y = 0.0f;
            rescue_read_log(&g_ui.logs[arg], g_ui.log_text, sizeof(g_ui.log_text));
        }
        break;
    case ACT_EXPORT_LOG:
        if (g_ui.selected_log_idx >= 0 && g_ui.selected_log_idx < g_ui.n_logs) {
            char out[320];
            if (rescue_export_log(&g_ui.logs[g_ui.selected_log_idx], out, sizeof(out))) {
                show_toast("Log exported to ztRecovery/logs/");
            } else {
                show_toast("Failed exporting log.");
            }
        }
        break;
    case ACT_OPEN_TERM:
        g_ui.input_buf[0] = '\0';
        navigate_to(PAGE_TERMINAL, false);
        break;
    case ACT_TOGGLE_CHROOT:
        g_ui.term_chroot = !g_ui.term_chroot;
        break;
    case ACT_TERM_QUICK:
        rescue_term_exec(arg == 0 ? "uname -a" : "df -h", g_ui.term_chroot);
        break;
    case ACT_OPEN_USB:
        navigate_to(PAGE_USB_MODE, false);
        break;
    case ACT_SET_USB_MODE:
        rescue_usb_mode((UsbMode)arg, g_ui.usb_status, sizeof(g_ui.usb_status));
        show_toast(g_ui.usb_status);
        break;
    case ACT_OPEN_REBOOT:
        navigate_to(PAGE_REBOOT, false);
        break;
    case ACT_DO_REBOOT:
        rescue_reboot((RebootTarget)arg);
        break;
    case ACT_LAUNCH_TWRP: {
        char err[160] = {0};
        if (!rescue_launch_classic_twrp(err, sizeof(err))) {
            show_toast(err);
        }
        break;
    }
    case ACT_OSK_KEY:
        handle_osk_key(arg);
        break;
    }
}

/* Touch gesture tracking */
static struct {
    bool down;
    bool moved;
    enum { DRAG_NONE = 0, DRAG_V, DRAG_H, DRAG_SWIPE_CONFIRM } mode;
    float down_x, down_y;
    float last_x, last_y;
    uint32_t down_ms, last_ms;
    float vx, vy;
    MetroHit hit;
    bool has_hit;
} g_touch;

bool ui_handle_event(const InputEvent *ev) {
    float scale = gfx_scale();
    float x = (float)ev->x / scale;
    float y = (float)ev->y / scale;

    switch (ev->type) {
    case EV_TOUCH_DOWN: {
        g_touch.down = true;
        g_touch.moved = false;
        g_touch.mode = DRAG_NONE;
        g_touch.down_x = g_touch.last_x = x;
        g_touch.down_y = g_touch.last_y = y;
        g_touch.down_ms = g_touch.last_ms = ev->time_ms;
        g_touch.vx = g_touch.vy = 0.0f;
        g_metro.scroll_vel = 0.0f;

        const MetroHit *h = metro_hit_test(x, y);
        g_touch.has_hit = (h != NULL);
        if (h) {
            g_touch.hit = *h;
            if (h->kind == HIT_SWIPE_CONFIRM) {
                g_touch.mode = DRAG_SWIPE_CONFIRM;
                g_metro.swipe_confirm_active = true;
                g_metro.swipe_confirm_action = h->action;
                g_metro.swipe_confirm_frac = 0.0f;
            } else {
                g_metro.pressing = true;
                g_metro.press_releasing = false;
                g_metro.press_action = h->action;
                g_metro.press_arg = h->arg;
                g_metro.press_x = x;
                g_metro.press_y = y;
                g_metro.press_down_ms = ev->time_ms;
            }
        }
        return true;
    }
    case EV_TOUCH_MOVE: {
        if (!g_touch.down) return false;
        float dx = x - g_touch.down_x;
        float dy = y - g_touch.down_y;
        float dt = (float)(ev->time_ms - g_touch.last_ms);
        if (dt > 0.5f) {
            g_touch.vx = (x - g_touch.last_x) / dt;
            g_touch.vy = (y - g_touch.last_y) / dt;
        }

        if (g_touch.mode == DRAG_SWIPE_CONFIRM) {
            float track_w = gfx_width_pt() - 2.0f * METRO_MARGIN - 56.0f;
            float frac = track_w > 1.0f ? (x - g_touch.down_x) / track_w : 0.0f;
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            g_metro.swipe_confirm_frac = frac;
            g_touch.moved = true;
        } else {
            if (g_touch.mode == DRAG_NONE && (fabsf(dx) > 8.0f || fabsf(dy) > 8.0f)) {
                g_touch.moved = true;
                g_metro.pressing = false;
                if (g_ui.page == PAGE_MAIN && fabsf(dx) > fabsf(dy) * 1.15f) {
                    g_touch.mode = DRAG_H;
                } else {
                    g_touch.mode = DRAG_V;
                }
            }
            if (g_touch.mode == DRAG_V) {
                g_metro.scroll_y -= (y - g_touch.last_y);
            } else if (g_touch.mode == DRAG_H) {
                g_metro.pivot_dx = dx;
            }
        }

        g_touch.last_x = x;
        g_touch.last_y = y;
        g_touch.last_ms = ev->time_ms;
        return true;
    }
    case EV_TOUCH_UP: {
        if (!g_touch.down) return false;
        g_touch.down = false;

        if (g_touch.mode == DRAG_SWIPE_CONFIRM) {
            if (g_metro.swipe_confirm_frac >= 0.85f) {
                int act = g_metro.swipe_confirm_action;
                g_metro.swipe_confirm_active = false;
                g_metro.swipe_confirm_frac = 0.0f;
                activate(act, 0);
            } else {
                g_metro.swipe_confirm_active = false;
                g_metro.swipe_confirm_frac = 0.0f;
            }
        } else if (g_touch.mode == DRAG_H) {
            if (g_metro.pivot_dx < -PIVOT_SWITCH_PT || g_touch.vx < -PIVOT_FLICK_PT_MS) {
                g_ui.main_tab = (g_ui.main_tab + 1) % 4;
                g_metro.scroll_y = 0.0f;
                g_metro.pivot_dx += 120.0f;
            } else if (g_metro.pivot_dx > PIVOT_SWITCH_PT || g_touch.vx > PIVOT_FLICK_PT_MS) {
                g_ui.main_tab = (g_ui.main_tab + 3) % 4;
                g_metro.scroll_y = 0.0f;
                g_metro.pivot_dx -= 120.0f;
            }
            g_metro.pivot_target = 0.0f;
            g_metro.pivot_vel = g_touch.vx;
            g_metro.pivot_animating = true;
        } else if (g_touch.mode == DRAG_V) {
            g_metro.scroll_vel = -g_touch.vy;
        } else if (!g_touch.moved && g_touch.has_hit) {
            /* Cancel sub-25ms stationary hardware touch spikes (except OSK typing) */
            bool is_osk = (g_touch.hit.kind == HIT_OSK_KEY);
            if (is_osk || (ev->time_ms - g_touch.down_ms) >= 25) {
                g_metro.pressing = false;
                g_metro.press_releasing = true;
                g_metro.press_up_ms = ev->time_ms;
                activate(g_touch.hit.action, g_touch.hit.arg);
            } else {
                g_metro.pressing = false;
            }
        } else {
            g_metro.pressing = false;
        }
        return true;
    }
    case EV_WHEEL:
        g_metro.scroll_y -= (float)ev->wheel_dy * 32.0f;
        return true;
    case EV_KEY_DOWN:
        if (ev->key == ZT_KEY_BACK && g_ui.page != PAGE_MAIN) {
            activate(ACT_BACK, 0);
            return true;
        } else if (ev->key == ZT_KEY_VOL_UP) {
            g_metro.scroll_y -= 60.0f;
            return true;
        } else if (ev->key == ZT_KEY_VOL_DOWN) {
            g_metro.scroll_y += 60.0f;
            return true;
        }
        break;
    default:
        break;
    }
    return false;
}

bool ui_tick(uint32_t now_ms, float dt_ms) {
    static bool was_running = false;
    bool anim = metro_tick(now_ms, dt_ms);
    bool now_running = ops_is_running();
    if (g_ui.page == PAGE_CONSOLE && (now_running || was_running)) anim = true;
    was_running = now_running;
    if (g_ui.toast[0] && now_ms < g_ui.toast_until_ms) anim = true;
    return anim;
}

bool ui_jump_to(int tab, const char *page_name) {
    if (tab >= 0 && tab < 4) g_ui.main_tab = tab;
    if (!page_name || strcmp(page_name, "main") == 0) {
        g_ui.page = PAGE_MAIN;
        return true;
    }
    if (strcmp(page_name, "files") == 0) {
        char root[256];
        fstab_storage_root(root, sizeof(root));
        scan_dir(root);
        g_ui.page = PAGE_FILE_BROWSER;
        return true;
    }
    if (strcmp(page_name, "flash_confirm") == 0) {
        if (g_ui.n_recent > 0) open_flash_file(g_ui.recent[0].path);
        g_ui.page = PAGE_FLASH_CONFIRM;
        return true;
    }
    if (strcmp(page_name, "console") == 0) {
        ops_reset_log("flashing zip package");
        ops_set_progress(0.62f, "Writing root filesystem...");
        ops_logf("Archive: /external_sd/ROMs/ztos-dreamlte.zip");
        ops_logf("Install mode: update (preserving /data/home)");
        ops_logf("ui_print Flashing boot.img -> BOOT...");
        ops_logf("ui_print Extracting update.tar.gz -> /data...");
        g_ui.page = PAGE_CONSOLE;
        return true;
    }
    if (strcmp(page_name, "wipe") == 0) { g_ui.page = PAGE_WIPE; return true; }
    if (strcmp(page_name, "backup") == 0) { g_ui.page = PAGE_BACKUP; return true; }
    if (strcmp(page_name, "restore") == 0) { g_ui.page = PAGE_RESTORE; return true; }
    if (strcmp(page_name, "logs") == 0) {
        g_ui.n_logs = rescue_list_logs(g_ui.logs, RESCUE_MAX_LOGS);
        if (g_ui.n_logs > 0) rescue_read_log(&g_ui.logs[0], g_ui.log_text, sizeof(g_ui.log_text));
        g_ui.page = PAGE_LOG_VIEWER;
        return true;
    }
    if (strcmp(page_name, "terminal") == 0) {
        rescue_term_exec("uname -a", true);
        snprintf(g_ui.input_buf, sizeof(g_ui.input_buf), "systemctl status ztmetro");
        g_ui.page = PAGE_TERMINAL;
        return true;
    }
    if (strcmp(page_name, "reboot") == 0) { g_ui.page = PAGE_REBOOT; return true; }
    if (strcmp(page_name, "slot_save") == 0) {
        snprintf(g_ui.input_buf, sizeof(g_ui.input_buf), "ztos-7.3-backup");
        g_ui.page = PAGE_SLOT_SAVE;
        return true;
    }
    return false;
}
