// SPDX-License-Identifier: GPL-2.0-or-later
#include "zrn_ui.h"
#include "backend.h"
#include "fstab.h"
#include "ops.h"
#include "os_mgr.h"
#include "rescue.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>

/* ---- SVG Path Data matching original thin-stroked Metro icons from gfx.c ---- */
static const char *PATH_BACK =
    "M19 11.2 H7.8 L12.2 6.8 L11 5.6 L4.6 12 L11 18.4 L12.2 17.2 L7.8 12.8 H19 Z";
static const char *PATH_ZTOS_LOGO =
    "M46.47 10.87 L0 18.23 L0 65.35 Z M73.65 68.49 L23.23 61.63 L73.64 0 Z";
static const char *PATH_TERMINAL =
    "M3 4 H21 V5.6 H3 Z M3 18.4 H21 V20 H3 Z M3 5.6 H4.6 V18.4 H3 Z M19.4 5.6 H21 V18.4 H19.4 Z "
    "M6.8 8.7 L10.8 12 L6.8 15.3 L7.8 16.4 L12.8 12 L7.8 7.6 Z "
    "M13 14.4 H18 V16 H13 Z";
static const char *PATH_FOLDER =
    "M3 5 H11 V7 H3 Z "
    "M3 7 H21 V8.6 H3 Z M3 17.4 H21 V19 H3 Z M3 8.6 H4.6 V17.4 H3 Z M19.4 8.6 H21 V17.4 H19.4 Z";
static const char *PATH_SIDELOAD =
    "M4 5 H5.7 V19 H4 Z "
    "M6.5 11.2 H16.6 L12.9 7.5 L14.1 6.3 L19.8 12 L14.1 17.7 L12.9 16.5 L16.6 12.8 H6.5 Z";
static const char *PATH_WIPE =
    "M9 3.5 H15 V5.1 H9 Z M5 5.8 H19 V7.4 H5 Z "
    "M6.5 7.4 H8 V18.5 H6.5 Z M16 7.4 H17.5 V18.5 H16 Z M6.5 18.5 H17.5 V20 H6.5 Z "
    "M9.5 9.8 H11 V16.8 H9.5 Z M13 9.8 H14.5 V16.8 H13 Z";
static const char *PATH_BACKUP =
    "M4 4 H20 V5.6 H4 Z M4 18.4 H20 V20 H4 Z M4 5.6 H5.6 V18.4 H4 Z M18.4 5.6 H20 V18.4 H18.4 Z "
    "M7 5.6 H17 V10 H7 Z M8 14 H16 V18.4 H8 Z";
static const char *PATH_RESTORE =
    "M12 3.8 L6.4 9.4 L7.6 10.6 L11.2 7 V16.2 H12.8 V7 L16.4 10.6 L17.6 9.4 Z "
    "M4 18 H20 V19.7 H4 Z";
static const char *PATH_SDCARD =
    "M5 3 H19 V4.6 H5 Z M5 19.4 H19 V21 H5 Z M5 4.6 H6.6 V19.4 H5 Z M17.4 4.6 H19 V19.4 H17.4 Z "
    "M8 6.4 H9.8 V10.6 H8 Z M11.1 6.4 H12.9 V10.6 H11.1 Z M14.2 6.4 H16 V10.6 H14.2 Z";
static const char *PATH_USB =
    "M12 2.4 L8.4 6 L9.5 7.1 L11.2 5.4 V18.5 H12.8 V5.4 L14.5 7.1 L15.6 6 Z "
    "M11.4 14.6 L6.4 10.6 L7.4 9.4 L12.4 13.4 Z "
    "M12.6 16.6 L17.6 12.6 L16.6 11.4 L11.6 15.4 Z "
    "M11 17.8 H13 L14.2 19 V21 L13 22.2 H11 L9.8 21 V19 Z";
static const char *PATH_ZIP =
    "M11.2 3 H12.8 V12.8 L16.2 9.4 L17.4 10.6 L12 16 L6.6 10.6 L7.8 9.4 L11.2 12.8 Z "
    "M4 14 H5.7 V18 H4 Z M18.3 14 H20 V18 H18.3 Z M4 18 H20 V19.7 H4 Z";
static const char *PATH_IMG =
    "M3 4 H21 V5.5 H3 Z M3 9 H21 V10.5 H3 Z M3 5.5 H4.5 V9 H3 Z M19.5 5.5 H21 V9 H19.5 Z "
    "M15.8 6.4 H18.2 V8.1 H15.8 Z "
    "M3 13.5 H21 V15 H3 Z M3 18.5 H21 V20 H3 Z M3 15 H4.5 V18.5 H3 Z M19.5 15 H21 V18.5 H19.5 Z "
    "M15.8 15.9 H18.2 V17.6 H15.8 Z";
static const char *PATH_OS =
    "M3 3 H11 V11 H3 Z M13 3 H21 V11 H13 Z M3 13 H11 V21 H3 Z M13 13 H21 V21 H13 Z";
static const char *PATH_SLOT =
    "M3 3 H11 V11 H3 Z M13 3 H21 V11 H13 Z M3 13 H11 V21 H3 Z M13 13 H21 V21 H13 Z";
static const char *PATH_PARTITION =
    "M3 4 H21 V5.5 H3 Z M3 9 H21 V10.5 H3 Z M3 5.5 H4.5 V9 H3 Z M19.5 5.5 H21 V9 H19.5 Z "
    "M15.8 6.4 H18.2 V8.1 H15.8 Z "
    "M3 13.5 H21 V15 H3 Z M3 18.5 H21 V20 H3 Z M3 15 H4.5 V18.5 H3 Z M19.5 15 H21 V18.5 H19.5 Z "
    "M15.8 15.9 H18.2 V17.6 H15.8 Z";
static const char *PATH_LOCK =
    "M8.2 10 V5.5 H15.8 V10 H14.2 V7.1 H9.8 V10 Z "
    "M6 10 H18 V11.6 H6 Z M6 18.4 H18 V20 H6 Z M6 11.6 H7.6 V18.4 H6 Z M16.4 11.6 H18 V18.4 H16.4 Z";
static const char *PATH_CHECK =
    "M4.5 12.6 L5.7 11.4 L10 15.7 L18.3 6.4 L19.6 7.6 L10 18.2 Z";
static const char *PATH_WARN =
    "M12 3.6 L13.4 4.5 L4.8 19.6 L3.2 19.6 Z "
    "M12 3.6 L20.8 19.6 L19.2 19.6 L10.6 4.5 Z "
    "M3.2 18.5 H20.8 V20.1 H3.2 Z "
    "M11.2 9.5 H12.8 V14.8 H11.2 Z M11.2 16 H12.8 V17.6 H11.2 Z";
static const char *PATH_LOG =
    "M5 3 H19 V4.6 H5 Z M5 19.4 H19 V21 H5 Z M5 4.6 H6.6 V19.4 H5 Z M17.4 4.6 H19 V19.4 H17.4 Z "
    "M8.2 7.5 H15.8 V9 H8.2 Z M8.2 11.5 H15.8 V13 H8.2 Z M8.2 15.5 H13.2 V17 H8.2 Z";
static const char *PATH_REBOOT =
    "M11.1 3 H12.9 V12.2 H11.1 Z "
    "M17.6 7.4 L19.9 13 L17.6 18.6 L12 20.9 L6.4 18.6 L4.1 13 L6.4 7.4 "
    "L7.6 8.6 L5.8 13 L7.6 17.4 L12 19.2 L16.4 17.4 L18.2 13 L16.4 8.6 Z";
static const char *PATH_TWRP =
    "M3 3 H21 V4.6 H3 Z M3 19.4 H21 V21 H3 Z M3 4.6 H4.6 V19.4 H3 Z M19.4 4.6 H21 V19.4 H19.4 Z "
    "M7 7 H17 V8.8 H7 Z M11.1 8.8 H12.9 V17 H11.1 Z";
static const char *PATH_CHEVRON_R =
    "M8.8 5.2 L16.2 12 L8.8 18.8 L7.6 17.6 L13.7 12 L7.6 6.4 Z";

typedef struct {
    Zid root;
    Zid frame;
    Zid main_pivot;

    /* Chrome labels & navbar buttons */
    Zid lbl_status_right;
    Zid lbl_clock;
    Zid lbl_toast;
    Zid btn_nav_back;
    Zid btn_nav_home;
    Zid btn_nav_term;

    /* Live data & state */
    OsProbeResult probe;
    OsSlot slots[OS_MAX_SLOTS];
    int n_slots;
    RootfsImg rootfs[OS_MAX_ROOTFS];
    int n_rootfs;

    char cur_dir[512];
    struct {
        char name[260];
        char path[512];
        bool is_dir;
        uint64_t size;
    } entries[128];
    int n_entries;

    struct {
        char name[128];
        char path[512];
        uint64_t size;
    } recent[8];
    int n_recent;

    char selected_file[512];
    bool selected_is_img;
    ZipInfo zip_info;
    ZtFlashMode zt_mode;
    PartRole img_target_role;

    int selected_slot_idx;

    WipeKind wipe_kind;
    uint32_t backup_mask;
    char backups[16][384];
    char backup_names[16][64];
    int n_backups;
    int selected_backup_idx;
    uint32_t restore_mask;

    LogSource logs[RESCUE_MAX_LOGS];
    int n_logs;
    int selected_log_idx;
    char log_text[32768];
    Zid log_viewer_text;

    bool term_chroot;
    Zid term_output_text;
    Zid term_input_box;
    bool osk_shift;
    bool osk_sym;

    /* Bold swipe-to-confirm widgets */
    Zid swipe_track;
    Zid swipe_fill;
    Zid swipe_handle;
    ZValueChangedCallback swipe_cb;
    void *swipe_ud;
    bool swipe_armed;

    /* Console live widgets */
    Zid console_progress;
    Zid console_status;
    Zid console_log;
    Zid console_btn_row;
    Zid console_btn_reboot;
    int last_console_total;
    bool last_console_done;
    bool console_seeded;
    char last_console_status[160];
    double last_console_prog;

    char usb_status[160];
    uint32_t toast_until_ms;
    uint32_t last_clock_tick;
    int current_page_tag;
} ZrnUiState;

enum {
    PAGE_TAG_MAIN = 0,
    PAGE_TAG_FILES,
    PAGE_TAG_FLASH_CONFIRM,
    PAGE_TAG_CONSOLE,
    PAGE_TAG_SLOT_SAVE,
    PAGE_TAG_SLOT_CONFIRM,
    PAGE_TAG_WIPE,
    PAGE_TAG_BACKUP,
    PAGE_TAG_RESTORE,
    PAGE_TAG_FSCK,
    PAGE_TAG_LOGS,
    PAGE_TAG_TERMINAL,
    PAGE_TAG_USB,
    PAGE_TAG_REBOOT,
};

static ZrnUiState g_z;

/* Forward declarations for page factories */
static Zid page_main_factory(Zid frame, void *param);
static Zid page_files_factory(Zid frame, void *param);
static Zid page_flash_confirm_factory(Zid frame, void *param);
static Zid page_console_factory(Zid frame, void *param);
static Zid page_slot_save_factory(Zid frame, void *param);
static Zid page_slot_confirm_factory(Zid frame, void *param);
static Zid page_wipe_factory(Zid frame, void *param);
static Zid page_backup_factory(Zid frame, void *param);
static Zid page_restore_factory(Zid frame, void *param);
static Zid page_fsck_factory(Zid frame, void *param);
static Zid page_logs_factory(Zid frame, void *param);
static Zid page_terminal_factory(Zid frame, void *param);
static Zid page_usb_factory(Zid frame, void *param);
static Zid page_reboot_factory(Zid frame, void *param);

/* ---- Utility helpers ---- */

static void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b >= 1000000000ULL) snprintf(out, cap, "%.1f GB", (double)b / 1e9);
    else if (b >= 1000000ULL) snprintf(out, cap, "%.1f MB", (double)b / 1e6);
    else if (b >= 1000ULL) snprintf(out, cap, "%.0f KB", (double)b / 1e3);
    else snprintf(out, cap, "%llu B", (unsigned long long)b);
}

static bool has_ext_ci(const char *name, const char *ext) {
    size_t nl = strlen(name), el = strlen(ext);
    return nl >= el && strcasecmp(name + nl - el, ext) == 0;
}

static void show_toast(const char *msg) {
    if (g_z.lbl_toast != Z_INVALID_ID) {
        Ztext_block_set_text(g_z.lbl_toast, msg);
        Zelement_set_visibility(g_z.lbl_toast, Z_VISIBLE);
    }
    g_z.toast_until_ms = backend_millis() + 3000;
}

static void trim_ws(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i > 0) memmove(s, s + i, n - i + 1);
}

void zrn_ui_load_theme_from_config(void) {
    static const struct { const char *name; ZAccent acc; } ACCENTS[] = {
        { "lime",    Z_ACCENT_LIME },    { "green",   Z_ACCENT_GREEN },
        { "emerald", Z_ACCENT_EMERALD }, { "teal",    Z_ACCENT_TEAL },
        { "cyan",    Z_ACCENT_CYAN },    { "cobalt",  Z_ACCENT_COBALT },
        { "indigo",  Z_ACCENT_INDIGO },  { "violet",  Z_ACCENT_VIOLET },
        { "pink",    Z_ACCENT_PINK },    { "magenta", Z_ACCENT_MAGENTA },
        { "crimson", Z_ACCENT_CRIMSON }, { "red",     Z_ACCENT_RED },
        { "orange",  Z_ACCENT_ORANGE },  { "amber",   Z_ACCENT_AMBER },
        { "yellow",  Z_ACCENT_YELLOW },  { "brown",   Z_ACCENT_BROWN },
        { "olive",   Z_ACCENT_OLIVE },   { "steel",   Z_ACCENT_STEEL },
        { "mauve",   Z_ACCENT_MAUVE },   { "taupe",   Z_ACCENT_TAUPE },
    };

    const char *mock = backend_mock_root();
    char user_conf[512], metro_conf[512], user[64] = {0};
    if (mock && mock[0]) snprintf(user_conf, sizeof(user_conf), "%s/data/etc/ztos/user.conf", mock);
    else snprintf(user_conf, sizeof(user_conf), "/data/etc/ztos/user.conf");

    FILE *uf = fopen(user_conf, "r");
    if (uf) {
        char line[256];
        while (fgets(line, sizeof(line), uf)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            trim_ws(line); trim_ws(eq + 1);
            if (strcmp(line, "ZTOS_USER") == 0) {
                char *v = eq + 1;
                size_t vl = strlen(v);
                if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') || (v[0] == '\'' && v[vl - 1] == '\''))) {
                    v[vl - 1] = '\0'; v++;
                }
                snprintf(user, sizeof(user), "%s", v);
                break;
            }
        }
        fclose(uf);
    }

    if (mock && mock[0]) {
        snprintf(metro_conf, sizeof(metro_conf), "%s/data/home/%s/.config/ztmetro/config",
                 mock, user[0] ? user : "zerone");
    } else {
        snprintf(metro_conf, sizeof(metro_conf), "/data/home/%s/.config/ztmetro/config",
                 user[0] ? user : "zerone");
    }

    Zroot_set_theme(g_z.root, Z_THEME_DARK);
    Zroot_set_accent(g_z.root, Z_ACCENT_COBALT);

    FILE *mf = fopen(metro_conf, "r");
    if (!mf) mf = fopen("/cache/ztrecovery.conf", "r");
    if (!mf) return;

    char line[256];
    while (fgets(line, sizeof(line), mf)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line, *v = eq + 1;
        trim_ws(k); trim_ws(v);
        if (strcmp(k, "theme") == 0) {
            Zroot_set_theme(g_z.root, strcasecmp(v, "light") == 0 ? Z_THEME_LIGHT : Z_THEME_DARK);
        } else if (strcmp(k, "accent") == 0) {
            bool matched = false;
            for (size_t i = 0; i < sizeof(ACCENTS) / sizeof(ACCENTS[0]); i++) {
                if (strcasecmp(v, ACCENTS[i].name) == 0) {
                    Zroot_set_accent(g_z.root, ACCENTS[i].acc);
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                const char *hx = v[0] == '#' ? v + 1 : v;
                if (strlen(hx) == 6) {
                    char *end = NULL;
                    unsigned long rgb = strtoul(hx, &end, 16);
                    if (end && *end == '\0') {
                        Zroot_set_accent_color(g_z.root, Zcolor_argb(0xFF000000u | (uint32_t)rgb));
                    }
                }
            }
        }
    }
    fclose(mf);
}

static void scan_dir(const char *dir_path) {
    snprintf(g_z.cur_dir, sizeof(g_z.cur_dir), "%s", dir_path);
    g_z.n_entries = 0;
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_z.n_entries < 128) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !has_ext_ci(de->d_name, ".zip") && !has_ext_ci(de->d_name, ".img")) continue;
        int idx = g_z.n_entries++;
        snprintf(g_z.entries[idx].name, sizeof(g_z.entries[idx].name), "%s", de->d_name);
        snprintf(g_z.entries[idx].path, sizeof(g_z.entries[idx].path), "%s", full);
        g_z.entries[idx].is_dir = is_dir;
        g_z.entries[idx].size = is_dir ? 0 : (uint64_t)st.st_size;
    }
    closedir(d);
    for (int i = 0; i < g_z.n_entries; i++) {
        for (int j = i + 1; j < g_z.n_entries; j++) {
            bool swap = (g_z.entries[i].is_dir != g_z.entries[j].is_dir)
                ? g_z.entries[j].is_dir
                : (strcasecmp(g_z.entries[i].name, g_z.entries[j].name) > 0);
            if (swap) {
                __typeof__(g_z.entries[0]) tmp = g_z.entries[i];
                g_z.entries[i] = g_z.entries[j];
                g_z.entries[j] = tmp;
            }
        }
    }
}

static void scan_recent_dir(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_z.n_recent < 8) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || S_ISDIR(st.st_mode)) continue;
        if (!has_ext_ci(de->d_name, ".zip") && !has_ext_ci(de->d_name, ".img")) continue;
        int idx = g_z.n_recent++;
        snprintf(g_z.recent[idx].name, sizeof(g_z.recent[idx].name), "%s", de->d_name);
        snprintf(g_z.recent[idx].path, sizeof(g_z.recent[idx].path), "%s", full);
        g_z.recent[idx].size = (uint64_t)st.st_size;
    }
    closedir(d);
}

static void scan_backups(void) {
    g_z.n_backups = 0;
    char root[256], bdir[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(bdir, sizeof(bdir), "%s/ztRecovery/backups", root);
    DIR *d = opendir(bdir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_z.n_backups < 16) {
        if (de->d_name[0] == '.') continue;
        char full[384];
        snprintf(full, sizeof(full), "%s/%s", bdir, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(g_z.backup_names[g_z.n_backups], 64, "%s", de->d_name);
            snprintf(g_z.backups[g_z.n_backups], 384, "%s", full);
            g_z.n_backups++;
        }
    }
    closedir(d);
}

static void refresh_data(void) {
    os_mgr_probe(&g_z.probe);
    g_z.n_slots = os_mgr_list_slots(g_z.slots, OS_MAX_SLOTS);
    g_z.n_rootfs = os_mgr_list_rootfs_imgs(g_z.rootfs, OS_MAX_ROOTFS);
    g_z.n_recent = 0;
    char root[256], p1[320], p2[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(p1, sizeof(p1), "%s/ROMs", root);
    snprintf(p2, sizeof(p2), "%s/Download", root);
    scan_recent_dir(root);
    scan_recent_dir(p1);
    scan_recent_dir(p2);
    g_z.n_logs = rescue_list_logs(g_z.logs, RESCUE_MAX_LOGS);
    scan_backups();
}

/* ---- Shared WP8.1 UI Builders ---- */

static void add_section_header(Zid stack, const char *text) {
    const Zid lbl = Ztext_block_create(text);
    Ztext_block_set_style(lbl, Z_TEXT_STYLE_TITLE);
    Ztext_block_bind_foreground(lbl, Z_RES_PHONE_ACCENT_BRUSH);
    Zelement_set_margin(lbl, Zthickness(0, 14, 0, 6));
    Zpanel_add(stack, lbl);
}

static Zid make_list_row(const char *title, const char *sub,
                         const char *icon_path, ZColor icon_bg,
                         const char *badge, ZColor badge_col) {
    const bool has_icon = (icon_path && icon_path[0]);
    const Zid row = Zgrid_create();
    int txt_col = 0;
    int badge_col_idx = 1;
    if (has_icon) {
        Zgrid_add_column(row, Z_GRID_AUTO, 0);
        Zgrid_add_column(row, Z_GRID_STAR, 1);
        Zgrid_add_column(row, Z_GRID_AUTO, 0);
        txt_col = 1;
        badge_col_idx = 2;
    } else {
        Zgrid_add_column(row, Z_GRID_STAR, 1);
        Zgrid_add_column(row, Z_GRID_AUTO, 0);
    }
    Zelement_set_margin(row, Zthickness(0, 4, 0, 8));

    if (has_icon) {
        const Zid box = Zborder_create();
        Zelement_set_width(box, 38);
        Zelement_set_height(box, 38);
        Zelement_set_vertical_alignment(box, Z_VALIGN_CENTER);
        Zelement_set_margin(box, Zthickness(0, 0, 12, 0));

        ZColor fg;
        if (icon_bg.a != 0) {
            Zborder_set_background(box, icon_bg);
            fg = Zcolor_argb(0xFFFFFFFFu);
        } else {
            Zborder_set_background(box, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_CHROME_BRUSH));
            fg = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_FOREGROUND_BRUSH);
        }

        const Zid ico = Zpath_icon_create(icon_path);
        Zelement_set_width(ico, 20);
        Zelement_set_height(ico, 20);
        Zelement_set_horizontal_alignment(ico, Z_HALIGN_CENTER);
        Zelement_set_vertical_alignment(ico, Z_VALIGN_CENTER);
        Zicon_element_set_foreground(ico, fg);
        Zborder_set_child(box, ico);
        Zgrid_place(row, box, 0, 0);
    }

    const Zid txt_stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_vertical_alignment(txt_stack, Z_VALIGN_CENTER);
    Zgrid_place(row, txt_stack, txt_col, 0);

    const Zid t = Ztext_block_create(title);
    Ztext_block_set_style(t, Z_TEXT_STYLE_LIST_VIEW_ITEM);
    Ztext_block_set_text_trimming(t, Z_TRIM_WORD_ELLIPSIS);
    Zpanel_add(txt_stack, t);

    if (sub && sub[0]) {
        const Zid s = Ztext_block_create(sub);
        Ztext_block_set_style(s, Z_TEXT_STYLE_LIST_VIEW_ITEM_SUBHEADER);
        Ztext_block_set_text_trimming(s, Z_TRIM_WORD_ELLIPSIS);
        Zpanel_add(txt_stack, s);
    }

    if (badge && badge[0]) {
        const Zid b = Zborder_create();
        Zborder_set_background(b, badge_col);
        Zborder_set_padding(b, Zthickness(8, 3, 8, 3));
        Zelement_set_vertical_alignment(b, Z_VALIGN_CENTER);
        Zelement_set_margin(b, Zthickness(8, 0, 0, 0));
        const Zid bt = Ztext_block_create(badge);
        Ztext_block_set_style(bt, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
        Ztext_block_set_font_family(bt, Z_FONT_SEMIBOLD);
        Ztext_block_set_foreground(bt, Zcolor_argb(0xFFFFFFFFu));
        Zborder_set_child(b, bt);
        Zgrid_place(row, b, badge_col_idx, 0);
    }
    return row;
}

static Zid make_tile(const char *title, const char *sub, const char *svg_path, ZColor bg, ZRoutedCallback cb, void *ud) {
    const Zid btn = Zbutton_create("");
    Zcontrol_set_background(btn, bg);
    Zcontrol_set_border_thickness(btn, Zthickness_uniform(0));
    Zcontrol_set_padding(btn, Zthickness(12, 12, 12, 10));
    Zelement_set_min_size(btn, 0, 108);
    Zelement_set_horizontal_alignment(btn, Z_HALIGN_STRETCH);
    Zcontrol_set_horizontal_content_alignment(btn, Z_HALIGN_STRETCH);
    Zcontrol_set_vertical_content_alignment(btn, Z_VALIGN_STRETCH);
    Zelement_set_tilt(btn, true);
    if (cb) Zbutton_on_click(btn, cb, ud);

    const Zid g = Zgrid_create();
    Zgrid_add_row(g, Z_GRID_STAR, 1);
    Zgrid_add_row(g, Z_GRID_AUTO, 0);

    const Zid ico = Zpath_icon_create(svg_path);
    Zelement_set_width(ico, 34);
    Zelement_set_height(ico, 34);
    Zelement_set_horizontal_alignment(ico, Z_HALIGN_CENTER);
    Zelement_set_vertical_alignment(ico, Z_VALIGN_CENTER);
    Zicon_element_set_foreground(ico, Zcolor_argb(0xFFFFFFFFu));
    Zgrid_place(g, ico, 0, 0);

    const Zid bottom = Zstack_panel_create(Z_VERTICAL);
    const Zid tl = Ztext_block_create(title);
    Ztext_block_set_style(tl, Z_TEXT_STYLE_BASE);
    Ztext_block_set_font_family(tl, Z_FONT_SEMIBOLD);
    Ztext_block_set_foreground(tl, Zcolor_argb(0xFFFFFFFFu));
    Zpanel_add(bottom, tl);

    if (sub && sub[0]) {
        const Zid sl = Ztext_block_create(sub);
        Ztext_block_set_style(sl, Z_TEXT_STYLE_LIST_VIEW_ITEM_SUBHEADER);
        Ztext_block_set_foreground(sl, Zcolor_argb(0xDDFFFFFFu));
        Zpanel_add(bottom, sl);
    }
    Zgrid_place(g, bottom, 0, 1);

    Zcontent_control_set_content(btn, g);
    return btn;
}

static Zid make_subpage_shell(const char *caps, const char *title, Zid *out_content_slot) {
    const Zid page = Zpage_create();
    const Zid grid = Zgrid_create();
    Zgrid_add_row(grid, Z_GRID_AUTO, 0);
    Zgrid_add_row(grid, Z_GRID_STAR, 1);
    Zpage_set_content(page, grid);

    const Zid hdr = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(hdr, Zthickness(19, 4, 19, 12));
    Zgrid_place(grid, hdr, 0, 0);

    const Zid cap_lbl = Ztext_block_create(caps);
    Ztext_block_set_style(cap_lbl, Z_TEXT_STYLE_TITLE);
    Ztext_block_bind_foreground(cap_lbl, Z_RES_PHONE_ACCENT_BRUSH);
    Zpanel_add(hdr, cap_lbl);

    const Zid big = Ztext_block_create(title);
    Ztext_block_set_style(big, Z_TEXT_STYLE_HEADER);
    Ztext_block_set_font_size(big, 42.0f);
    Ztext_block_set_text_trimming(big, Z_TRIM_WORD_ELLIPSIS);
    Zpanel_add(hdr, big);

    if (out_content_slot) *out_content_slot = grid;
    return page;
}

static void on_bold_swipe_changed(Zid s, double old_v, double new_v, void *ud) {
    (void)ud;
    if (!g_z.swipe_armed) {
        if (new_v <= 40.0) {
            g_z.swipe_armed = true;
        } else {
            Zrange_base_set_value(s, 0.0);
            return;
        }
    }

    float frac = (float)(new_v / 100.0);
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    float track_w = (g_z.swipe_track != Z_INVALID_ID) ? Zelement_get_actual_width(g_z.swipe_track) : 0.0f;
    if (track_w < 120.0f) track_w = 442.0f;
    const float handle_w = 60.0f;
    float hx = frac * (track_w - handle_w);
    ZColor acc = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    if (g_z.swipe_fill != Z_INVALID_ID) {
        Zelement_set_width(g_z.swipe_fill, handle_w + hx);
        Zborder_set_background(g_z.swipe_fill, Zcolor_rgba(acc.r, acc.g, acc.b, (uint8_t)(90.0f + 165.0f * frac)));
    }
    if (g_z.swipe_handle != Z_INVALID_ID) {
        Zelement_set_margin(g_z.swipe_handle, Zthickness(hx, 0, 0, 0));
    }

    if (g_z.swipe_armed && new_v >= 90.0) {
        g_z.swipe_armed = false;
        if (g_z.swipe_cb) g_z.swipe_cb(s, old_v, new_v, g_z.swipe_ud);
    }
}

static Zid make_swipe_slider(const char *header, ZValueChangedCallback on_val, void *ud) {
    const Zid box = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(box, Zthickness(0, 18, 0, 12));

    const ZColor acc = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
    const Zid track_box = Zgrid_create();
    Zelement_set_height(track_box, 52);
    Zelement_set_horizontal_alignment(track_box, Z_HALIGN_STRETCH);

    /* Layer 1: bold framed Metro track */
    const Zid bg = Zborder_create();
    Zborder_bind_background(bg, Z_RES_PHONE_CHROME_BRUSH);
    Zborder_set_border_thickness(bg, Zthickness_uniform(1.5f));
    Zborder_bind_border_brush(bg, Z_RES_PHONE_LOW_BRUSH);
    Zelement_set_horizontal_alignment(bg, Z_HALIGN_STRETCH);
    Zelement_set_vertical_alignment(bg, Z_VALIGN_STRETCH);
    Zgrid_place(track_box, bg, 0, 0);

    /* Layer 2: accent progress fill trailing the handle */
    const Zid fill = Zborder_create();
    Zelement_set_width(fill, 60);
    Zelement_set_height(fill, 52);
    Zelement_set_horizontal_alignment(fill, Z_HALIGN_LEFT);
    Zelement_set_vertical_alignment(fill, Z_VALIGN_CENTER);
    Zborder_set_background(fill, Zcolor_rgba(acc.r, acc.g, acc.b, 90));
    Zgrid_place(track_box, fill, 0, 0);

    /* Layer 3: bold prompt text inside the track */
    const Zid lbl = Ztext_block_create(header);
    Ztext_block_set_style(lbl, Z_TEXT_STYLE_BASE);
    Ztext_block_set_font_family(lbl, Z_FONT_SEMIBOLD);
    Ztext_block_set_font_size(lbl, 16.0f);
    Ztext_block_set_text_trimming(lbl, Z_TRIM_WORD_ELLIPSIS);
    Zelement_set_vertical_alignment(lbl, Z_VALIGN_CENTER);
    Zelement_set_margin(lbl, Zthickness(74, 0, 14, 0));
    Zgrid_place(track_box, lbl, 0, 0);

    /* Layer 4: chunky accent handle + chevron */
    const Zid handle = Zborder_create();
    Zelement_set_width(handle, 60);
    Zelement_set_height(handle, 52);
    Zelement_set_horizontal_alignment(handle, Z_HALIGN_LEFT);
    Zelement_set_vertical_alignment(handle, Z_VALIGN_CENTER);
    Zborder_set_background(handle, acc);
    const Zid chev = Zpath_icon_create(PATH_CHEVRON_R);
    Zelement_set_width(chev, 22);
    Zelement_set_height(chev, 22);
    Zelement_set_horizontal_alignment(chev, Z_HALIGN_CENTER);
    Zelement_set_vertical_alignment(chev, Z_VALIGN_CENTER);
    Zicon_element_set_foreground(chev, Zcolor_argb(0xFFFFFFFFu));
    Zborder_set_child(handle, chev);
    Zgrid_place(track_box, handle, 0, 0);

    /* Layer 5: invisible full-height slider capturing touch/pointer drag */
    const Zid sl = Zslider_create(Z_HORIZONTAL);
    Zrange_base_set_range(sl, 0.0, 100.0);
    Zrange_base_set_value(sl, 0.0);
    Zcontrol_set_padding(sl, Zthickness(24, 0, 24, 0));
    Zelement_set_height(sl, 52);
    Zelement_set_horizontal_alignment(sl, Z_HALIGN_STRETCH);
    Zelement_set_vertical_alignment(sl, Z_VALIGN_STRETCH);
    Zelement_set_opacity(sl, 0.004f);
    Zrange_base_on_value_changed(sl, on_bold_swipe_changed, NULL);
    Zgrid_place(track_box, sl, 0, 0);

    g_z.swipe_track = track_box;
    g_z.swipe_fill = fill;
    g_z.swipe_handle = handle;
    g_z.swipe_cb = on_val;
    g_z.swipe_ud = ud;
    g_z.swipe_armed = false;

    Zpanel_add(box, track_box);

    const Zid hint = Ztext_block_create("drag slider all the way right to confirm");
    Ztext_block_set_style(hint, Z_TEXT_STYLE_LIST_VIEW_ITEM_SUBHEADER);
    Zelement_set_margin(hint, Zthickness(0, 6, 0, 0));
    Zpanel_add(box, hint);
    return box;
}

static void nav_go(ZPageFactory factory, int tag) {
    g_z.current_page_tag = tag;
    Zframe_navigate(g_z.frame, factory, NULL);
}

static void open_flash_file(const char *path) {
    snprintf(g_z.selected_file, sizeof(g_z.selected_file), "%s", path);
    g_z.selected_is_img = has_ext_ci(path, ".img");
    if (!g_z.selected_is_img) {
        ops_inspect_zip(path, &g_z.zip_info);
        g_z.zt_mode = g_z.probe.has_ztos_on_data ? ZTOS_MODE_UPDATE : ZTOS_MODE_CLEAN;
    } else {
        if (strstr(path, "rootfs") || strstr(path, "root.img") || strstr(path, "arch")) g_z.img_target_role = ROLE_USERDATA;
        else if (strstr(path, "recovery")) g_z.img_target_role = ROLE_RECOVERY;
        else g_z.img_target_role = ROLE_BOOT;
    }
    nav_go(page_flash_confirm_factory, PAGE_TAG_FLASH_CONFIRM);
}

/* ---- Callbacks ---- */

static void on_nav_back(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.current_page_tag == PAGE_TAG_CONSOLE && ops_is_running()) return;
    if (Zframe_can_go_back(g_z.frame)) Zframe_go_back(g_z.frame);
}

static void on_nav_home(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.current_page_tag == PAGE_TAG_CONSOLE && ops_is_running()) return;
    while (Zframe_can_go_back(g_z.frame)) Zframe_go_back(g_z.frame);
    if (g_z.main_pivot != Z_INVALID_ID) Zpivot_set_selected_index(g_z.main_pivot, 0);
}

static void on_nav_term(Zid s, void *ud) {
    (void)s; (void)ud;
    if (ops_is_running()) {
        if (g_z.current_page_tag != PAGE_TAG_CONSOLE) nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    } else if (g_z.current_page_tag == PAGE_TAG_TERMINAL) {
        if (Zframe_can_go_back(g_z.frame)) Zframe_go_back(g_z.frame);
    } else {
        nav_go(page_terminal_factory, PAGE_TAG_TERMINAL);
    }
}

static void on_frame_navigated(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.btn_nav_back != Z_INVALID_ID) {
        Zelement_set_enabled(g_z.btn_nav_back, Zframe_can_go_back(g_z.frame));
    }
}

static void on_browse_storage(Zid s, void *ud) {
    (void)s;
    int idx = (int)(intptr_t)ud;
    char path[256];
    if (idx > 0) {
        const PartInfo *p = fstab_get(idx - 1);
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
    nav_go(page_files_factory, PAGE_TAG_FILES);
}

static void on_sideload_click(Zid s, void *ud) {
    (void)s; (void)ud;
    ops_start_sideload();
    nav_go(page_console_factory, PAGE_TAG_CONSOLE);
}

static void on_recent_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    if (idx >= 0 && idx < g_z.n_recent) open_flash_file(g_z.recent[idx].path);
}

static void on_storage_list_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    int count = 0;
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (p->role != ROLE_USERDATA && p->role != ROLE_EXTERNAL_SD && p->role != ROLE_USB_OTG) continue;
        if (count == idx) {
            on_browse_storage(s, (void *)(intptr_t)(i + 1));
            return;
        }
        count++;
    }
}

static void on_open_slot_save(Zid s, void *ud) { (void)s; (void)ud; nav_go(page_slot_save_factory, PAGE_TAG_SLOT_SAVE); }
static void on_slot_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    if (idx >= 0 && idx < g_z.n_slots) {
        g_z.selected_slot_idx = idx;
        nav_go(page_slot_confirm_factory, PAGE_TAG_SLOT_CONFIRM);
    }
}
static void on_rootfs_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    if (idx >= 0 && idx < g_z.n_rootfs) {
        open_flash_file(g_z.rootfs[idx].path);
        g_z.img_target_role = ROLE_USERDATA;
    }
}

static void on_open_wipe(Zid s, void *ud) { (void)s; (void)ud; nav_go(page_wipe_factory, PAGE_TAG_WIPE); }
static void on_open_backup(Zid s, void *ud) { (void)s; (void)ud; nav_go(page_backup_factory, PAGE_TAG_BACKUP); }
static void on_open_restore(Zid s, void *ud) { (void)s; (void)ud; scan_backups(); nav_go(page_restore_factory, PAGE_TAG_RESTORE); }

static void on_partition_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    const PartInfo *p = fstab_get(idx);
    if (!p) return;
    if (!fstab_is_writable(p)) {
        show_toast("EFS is permanently write-protected.");
        return;
    }
    if (p->flags & PART_FLAG_RAW_EMMC) return;
    if (p->mounted) fstab_umount(p);
    else fstab_mount(p, p->role == ROLE_SYSTEM || p->role == ROLE_VENDOR);
    show_toast(p->mounted ? "Partition mounted." : "Partition unmounted.");
}

static void on_rescue_list_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    switch (idx) {
    case 0:
        g_z.n_logs = rescue_list_logs(g_z.logs, RESCUE_MAX_LOGS);
        g_z.selected_log_idx = 0;
        if (g_z.n_logs > 0) rescue_read_log(&g_z.logs[0], g_z.log_text, sizeof(g_z.log_text));
        nav_go(page_logs_factory, PAGE_TAG_LOGS);
        break;
    case 1: nav_go(page_fsck_factory, PAGE_TAG_FSCK); break;
    case 2: nav_go(page_terminal_factory, PAGE_TAG_TERMINAL); break;
    case 3: nav_go(page_usb_factory, PAGE_TAG_USB); break;
    default: break;
    }
}

static void on_open_reboot(Zid s, int idx, void *ud) { (void)s; (void)idx; (void)ud; nav_go(page_reboot_factory, PAGE_TAG_REBOOT); }

/* ---- Page 0: Main 4-Tab Pivot ---- */

static Zid build_install_tab(void) {
    const Zid viewer = Zscroll_viewer_create();
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const Zid tiles = Zgrid_create();
    Zgrid_add_column(tiles, Z_GRID_STAR, 1);
    Zgrid_add_column(tiles, Z_GRID_STAR, 1);
    Zelement_set_margin(tiles, Zthickness(0, 4, 0, 8));

    const Zid t_browse = make_tile("browse files", "zip & img", PATH_FOLDER,
                                   Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH),
                                   on_browse_storage, (void *)(intptr_t)0);
    Zelement_set_margin(t_browse, Zthickness(0, 0, 6, 0));
    Zgrid_place(tiles, t_browse, 0, 0);

    const Zid t_side = make_tile("adb sideload", "usb stream", PATH_SIDELOAD,
                                 Zcolor_argb(0xFF008A00u), on_sideload_click, NULL);
    Zelement_set_margin(t_side, Zthickness(6, 0, 0, 0));
    Zgrid_place(tiles, t_side, 1, 0);
    Zpanel_add(stack, tiles);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    add_section_header(stack, "STORAGE");
    const Zid stor_list = Zlist_view_create();
    Zlist_view_set_selection_mode(stor_list, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(stor_list, true);
    Zlist_view_on_item_click(stor_list, on_storage_list_click, NULL);
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (p->role != ROLE_USERDATA && p->role != ROLE_EXTERNAL_SD && p->role != ROLE_USB_OTG) continue;
        char sub[320], sz[32];
        if (p->size_bytes > 0) fmt_bytes(p->size_bytes, sz, sizeof(sz));
        else snprintf(sz, sizeof(sz), "not inserted");
        snprintf(sub, sizeof(sub), "%s  |  %s", p->mountpoint, sz);
        const char *label = (p->role == ROLE_USERDATA) ? "internal storage" :
                            (p->role == ROLE_EXTERNAL_SD) ? "micro sd card" : "usb-otg";
        const char *icon = (p->role == ROLE_EXTERNAL_SD) ? PATH_SDCARD :
                           (p->role == ROLE_USB_OTG) ? PATH_USB : PATH_FOLDER;
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(label, sub, icon, no_bg,
                                                         p->mounted ? "MOUNTED" : NULL, accent));
        Zitems_control_add(stor_list, item);
    }
    Zpanel_add(stack, stor_list);

    add_section_header(stack, "RECENT PACKAGES");
    if (g_z.n_recent == 0) {
        Zpanel_add(stack, make_list_row("no packages found", "browse storage or use adb sideload",
                                        PATH_ZIP, no_bg, NULL, no_bg));
    } else {
        const Zid pkg_list = Zlist_view_create();
        Zlist_view_set_selection_mode(pkg_list, Z_LIST_VIEW_SELECTION_NONE);
        Zlist_view_set_is_item_click_enabled(pkg_list, true);
        Zlist_view_on_item_click(pkg_list, on_recent_click, NULL);
        for (int i = 0; i < g_z.n_recent; i++) {
            char sz[32];
            fmt_bytes(g_z.recent[i].size, sz, sizeof(sz));
            bool is_img = has_ext_ci(g_z.recent[i].name, ".img");
            const Zid item = Zlist_view_item_create("");
            Zcontent_control_set_content(item, make_list_row(g_z.recent[i].name, sz,
                                                             is_img ? PATH_IMG : PATH_ZIP, no_bg,
                                                             is_img ? "IMG" : "ZIP", accent));
            Zitems_control_add(pkg_list, item);
        }
        Zpanel_add(stack, pkg_list);
    }
    return viewer;
}

static bool is_ztos_slot(const OsSlot *s) {
    if (!s) return false;
    return (strncasecmp(s->os_type, "ztos", 4) == 0) ||
           (strcasestr(s->name, "ztos") != NULL);
}

static Zid build_os_tab(void) {
    const Zid viewer = Zscroll_viewer_create();
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    add_section_header(stack, "ACTIVE SYSTEM");
    const char *kind_badge = g_z.probe.primary_kind == OS_KIND_ZTOS ? "ZTOS" :
                             g_z.probe.primary_kind == OS_KIND_ANDROID ? "ANDROID" :
                             g_z.probe.primary_kind == OS_KIND_LINUX ? "LINUX" : "NONE";
    const char *os_icon = g_z.probe.primary_kind == OS_KIND_ZTOS ? PATH_ZTOS_LOGO : PATH_OS;
    Zpanel_add(stack, make_list_row(g_z.probe.os_name, g_z.probe.kernel_desc,
                                    os_icon, accent, kind_badge, accent));

    const char *dvfs_sub = g_z.probe.recovery_has_samsung_dvfs
        ? "samsung 4.4 DVFS plugin present in RECOVERY"
        : "warning: no Samsung DVFS plugin found in RECOVERY";
    const ZColor dvfs_col = Zcolor_argb(g_z.probe.recovery_has_samsung_dvfs ? 0xFF008A00u : 0xFFFA6800u);
    Zpanel_add(stack, make_list_row(
        g_z.probe.dvfs_fw_present ? "exynos 8895 dvfs active" : "dvfs firmware status",
        dvfs_sub,
        g_z.probe.recovery_has_samsung_dvfs ? PATH_CHECK : PATH_WARN, dvfs_col,
        g_z.probe.recovery_has_samsung_dvfs ? "OK" : "CHECK", dvfs_col));

    const Zid save_btn = Zbutton_create("save current boot slot");
    Zcontrol_set_background(save_btn, accent);
    Zcontrol_set_border_thickness(save_btn, Zthickness_uniform(0));
    Zcontrol_set_foreground(save_btn, Zcolor_argb(0xFFFFFFFFu));
    Zelement_set_horizontal_alignment(save_btn, Z_HALIGN_STRETCH);
    Zelement_set_margin(save_btn, Zthickness(0, 10, 0, 8));
    Zbutton_on_click(save_btn, on_open_slot_save, NULL);
    Zpanel_add(stack, save_btn);

    add_section_header(stack, "BOOT / OS SLOTS");
    if (g_z.n_slots == 0) {
        Zpanel_add(stack, make_list_row("no saved slots", "tap 'save current boot slot' to snapshot BOOT",
                                        PATH_SLOT, no_bg, NULL, no_bg));
    } else {
        const Zid slist = Zlist_view_create();
        Zlist_view_set_selection_mode(slist, Z_LIST_VIEW_SELECTION_NONE);
        Zlist_view_set_is_item_click_enabled(slist, true);
        Zlist_view_on_item_click(slist, on_slot_click, NULL);
        for (int i = 0; i < g_z.n_slots; i++) {
            char sub[160];
            snprintf(sub, sizeof(sub), "%s  |  %s", g_z.slots[i].os_type, g_z.slots[i].kernel);
            const Zid item = Zlist_view_item_create("");
            Zcontent_control_set_content(item, make_list_row(g_z.slots[i].name, sub,
                                                             is_ztos_slot(&g_z.slots[i]) ? PATH_ZTOS_LOGO : PATH_SLOT,
                                                             no_bg, "BOOT", accent));
            Zitems_control_add(slist, item);
        }
        Zpanel_add(stack, slist);
    }

    add_section_header(stack, "LINUX ROOTFS IMAGES");
    if (g_z.n_rootfs == 0) {
        Zpanel_add(stack, make_list_row("no rootfs images", "place .img files in ztRecovery/rootfs/",
                                        PATH_IMG, no_bg, NULL, no_bg));
    } else {
        const Zid rlist = Zlist_view_create();
        Zlist_view_set_selection_mode(rlist, Z_LIST_VIEW_SELECTION_NONE);
        Zlist_view_set_is_item_click_enabled(rlist, true);
        Zlist_view_on_item_click(rlist, on_rootfs_click, NULL);
        for (int i = 0; i < g_z.n_rootfs; i++) {
            char sz[32];
            fmt_bytes(g_z.rootfs[i].size_bytes, sz, sizeof(sz));
            const Zid item = Zlist_view_item_create("");
            Zcontent_control_set_content(item, make_list_row(g_z.rootfs[i].name, sz,
                                                             PATH_IMG, no_bg, "ROOTFS", accent));
            Zitems_control_add(rlist, item);
        }
        Zpanel_add(stack, rlist);
    }
    return viewer;
}

static Zid build_manage_tab(void) {
    const Zid viewer = Zscroll_viewer_create();
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const Zid tiles = Zgrid_create();
    Zgrid_add_column(tiles, Z_GRID_STAR, 1);
    Zgrid_add_column(tiles, Z_GRID_STAR, 1);
    Zgrid_add_column(tiles, Z_GRID_STAR, 1);
    Zelement_set_margin(tiles, Zthickness(0, 4, 0, 8));

    const Zid tw = make_tile("wipe", NULL, PATH_WIPE, Zcolor_argb(0xFFA20025u), on_open_wipe, NULL);
    Zelement_set_margin(tw, Zthickness(0, 0, 5, 0));
    Zgrid_place(tiles, tw, 0, 0);

    const Zid tb = make_tile("backup", NULL, PATH_BACKUP, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH), on_open_backup, NULL);
    Zelement_set_margin(tb, Zthickness(3, 0, 3, 0));
    Zgrid_place(tiles, tb, 1, 0);

    const Zid tr = make_tile("restore", NULL, PATH_RESTORE, Zcolor_argb(0xFF008A00u), on_open_restore, NULL);
    Zelement_set_margin(tr, Zthickness(5, 0, 0, 0));
    Zgrid_place(tiles, tr, 2, 0);
    Zpanel_add(stack, tiles);

    add_section_header(stack, "PARTITIONS & MOUNTS");
    const Zid plist = Zlist_view_create();
    Zlist_view_set_selection_mode(plist, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(plist, true);
    Zlist_view_on_item_click(plist, on_partition_click, NULL);
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        char sub[320], sz[32];
        if (p->size_bytes > 0) fmt_bytes(p->size_bytes, sz, sizeof(sz));
        else snprintf(sz, sizeof(sz), "-");
        snprintf(sub, sizeof(sub), "%s  |  %s  |  %s", p->mountpoint, p->fstype, sz);
        bool ro_lock = !fstab_is_writable(p);
        const char *badge = ro_lock ? "PROTECTED" :
                            (p->flags & PART_FLAG_RAW_EMMC) ? "EMMC" :
                            p->mounted ? (p->mount_ro ? "RO" : "MOUNTED") : "UNMOUNTED";
        ZColor bcol = Zcolor_argb(ro_lock ? 0xFFE51400u : (p->mounted ? 0xFF008A00u : 0xFF333333u));
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(p->name, sub,
                                                         ro_lock ? PATH_LOCK : PATH_PARTITION, bcol,
                                                         badge, bcol));
        Zitems_control_add(plist, item);
    }
    Zpanel_add(stack, plist);
    return viewer;
}

static Zid build_rescue_tab(void) {
    const Zid viewer = Zscroll_viewer_create();
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    add_section_header(stack, "LINUX & ZTOS TOOLS");
    const Zid rlist = Zlist_view_create();
    Zlist_view_set_selection_mode(rlist, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(rlist, true);
    Zlist_view_on_item_click(rlist, on_rescue_list_click, NULL);

    const struct { const char *t; const char *s; const char *ico; const char *b; } rows[] = {
        { "boot crash logs", "pstore / ramoops / last_kmsg / live dmesg", PATH_LOG, NULL },
        { "filesystem repair", "run e2fsck -fy on ext4 partitions", PATH_CHECK, "FSCK" },
        { "terminal & chroot", "interactive shell with ztOS USERDATA chroot", PATH_TERMINAL, "SHELL" },
        { "usb gadget mode", g_z.usb_status, PATH_USB, "USB" },
    };
    for (int i = 0; i < 4; i++) {
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(rows[i].t, rows[i].s,
                                                         rows[i].ico, no_bg,
                                                         rows[i].b, accent));
        Zitems_control_add(rlist, item);
    }
    Zpanel_add(stack, rlist);

    add_section_header(stack, "POWER & RECOVERY");
    const Zid plist = Zlist_view_create();
    Zlist_view_set_selection_mode(plist, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(plist, true);
    Zlist_view_on_item_click(plist, on_open_reboot, NULL);
    const Zid pitem = Zlist_view_item_create("");
    Zcontent_control_set_content(pitem, make_list_row("reboot & fallback",
                                                      "system, recovery, download mode, classic twrp",
                                                      PATH_REBOOT, accent, "POWER", accent));
    Zitems_control_add(plist, pitem);
    Zpanel_add(stack, plist);
    return viewer;
}

static void read_device_props(char *dev, size_t dcap, char *model, size_t mcap) {
    dev[0] = '\0';
    model[0] = '\0';
    if (backend_is_sim()) {
        snprintf(dev, dcap, "dreamlte");
        snprintf(model, mcap, "Galaxy S8 (Simulator)");
        return;
    }

    FILE *dc = fopen("/res/ztrecovery/device.conf", "r");
    if (dc) {
        char line[256];
        while (fgets(line, sizeof(line), dc)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            trim_ws(line);
            trim_ws(eq + 1);
            if (strcmp(line, "device") == 0 && !dev[0]) snprintf(dev, dcap, "%s", eq + 1);
            else if (strcmp(line, "model") == 0 && !model[0]) snprintf(model, mcap, "%s", eq + 1);
        }
        fclose(dc);
    }

    const char *prop_files[] = { "/prop.default", "/default.prop" };
    for (int fidx = 0; fidx < 2 && (!dev[0] || !model[0]); fidx++) {
        FILE *pf = fopen(prop_files[fidx], "r");
        if (!pf) continue;
        char line[256];
        while (fgets(line, sizeof(line), pf)) {
            if (line[0] == '#') continue;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            trim_ws(line);
            trim_ws(eq + 1);
            if ((strcmp(line, "ro.product.device") == 0 || strcmp(line, "ro.build.product") == 0) && !dev[0]) {
                snprintf(dev, dcap, "%s", eq + 1);
            } else if (strcmp(line, "ro.product.model") == 0 && !model[0]) {
                snprintf(model, mcap, "%s", eq + 1);
            }
        }
        fclose(pf);
    }

    if (!dev[0]) snprintf(dev, dcap, "aarch64 device");
    if (!model[0]) snprintf(model, mcap, "ztRecovery");
}

static Zid build_about_tab(void) {
    const Zid viewer = Zscroll_viewer_create();
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    /* Hero Brand Block */
    const Zid hero = Zgrid_create();
    Zgrid_add_column(hero, Z_GRID_AUTO, 0);
    Zgrid_add_column(hero, Z_GRID_STAR, 1);
    Zelement_set_margin(hero, Zthickness(0, 6, 0, 12));

    const Zid logo_box = Zborder_create();
    Zelement_set_width(logo_box, 60);
    Zelement_set_height(logo_box, 60);
    Zborder_set_background(logo_box, accent);
    const Zid logo_ico = Zpath_icon_create(PATH_ZTOS_LOGO);
    Zelement_set_width(logo_ico, 34);
    Zelement_set_height(logo_ico, 34);
    Zelement_set_horizontal_alignment(logo_ico, Z_HALIGN_CENTER);
    Zelement_set_vertical_alignment(logo_ico, Z_VALIGN_CENTER);
    Zicon_element_set_foreground(logo_ico, Zcolor_argb(0xFFFFFFFFu));
    Zborder_set_child(logo_box, logo_ico);
    Zgrid_place(hero, logo_box, 0, 0);

    const Zid hero_txt = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_vertical_alignment(hero_txt, Z_VALIGN_CENTER);
    Zelement_set_margin(hero_txt, Zthickness(14, 0, 0, 0));

    const Zid ht = Ztext_block_create("ztRecovery");
    Ztext_block_set_style(ht, Z_TEXT_STYLE_LIST_VIEW_ITEM);
    Ztext_block_set_font_family(ht, Z_FONT_SEMIBOLD);
    Ztext_block_set_font_size(ht, 26.0f);
    Zpanel_add(hero_txt, ht);

    const Zid hs = Ztext_block_create("custom recovery for ztOS & Android");
    Ztext_block_set_style(hs, Z_TEXT_STYLE_LIST_VIEW_ITEM_SUBHEADER);
    Zpanel_add(hero_txt, hs);

    const Zid hb = Ztext_block_create("zrnSDK v2 (zrnui)  |  built " __DATE__);
    Ztext_block_set_style(hb, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
    Ztext_block_bind_foreground(hb, Z_RES_PHONE_MID_BRUSH);
    Zpanel_add(hero_txt, hb);

    Zgrid_place(hero, hero_txt, 1, 0);
    Zpanel_add(stack, hero);

    /* Section: DEVICE & ENVIRONMENT */
    add_section_header(stack, "DEVICE & ENVIRONMENT");
    char dev[96], model[128];
    read_device_props(dev, sizeof(dev), model, sizeof(model));
    Zpanel_add(stack, make_list_row(model, dev, PATH_OS, no_bg,
                                    backend_is_sim() ? "SIM" : "ARM64", accent));

    struct utsname u;
    memset(&u, 0, sizeof(u));
    if (uname(&u) == 0) {
        char ksub[160];
        snprintf(ksub, sizeof(ksub), "%s  %s", u.sysname, u.machine);
        Zpanel_add(stack, make_list_row(u.release, ksub, PATH_TERMINAL, no_bg, NULL, no_bg));
    }

    char res[64];
    snprintf(res, sizeof(res), "%dx%d", backend_fb_width(), backend_fb_height());
    Zpanel_add(stack, make_list_row(res, "zrnui software renderer (RGBA8888)",
                                    PATH_PARTITION, no_bg, NULL, no_bg));

    const ZColor efs_col = Zcolor_argb(0xFF008A00u);
    Zpanel_add(stack, make_list_row("efs write protection",
                                    "IMEI & calibration partitions locked read-only",
                                    PATH_LOCK, efs_col, "ACTIVE", efs_col));

    bool has_twrp = rescue_has_classic_twrp();
    const ZColor twrp_col = Zcolor_argb(has_twrp ? 0xFFFA6800u : 0xFF333333u);
    Zpanel_add(stack, make_list_row("classic twrp fallback",
                                    has_twrp ? "bundled at /system/bin/twrp-recovery" : "not present in this environment",
                                    PATH_TWRP, twrp_col, has_twrp ? "READY" : "NONE", twrp_col));

    /* Section: SOFTWARE & CREDITS */
    add_section_header(stack, "SOFTWARE & CREDITS");
    Zpanel_add(stack, make_list_row("zrnSDK v2 (zrnui)",
                                    "native WP8.1 / Metro UI toolkit for ztOS",
                                    PATH_ZTOS_LOGO, accent, "ZRNUI", accent));
    Zpanel_add(stack, make_list_row("Selawik typography",
                                    "SIL Open Font License 1.1",
                                    PATH_LOG, no_bg, NULL, no_bg));
    Zpanel_add(stack, make_list_row("GNU GPL v2.0+",
                                    "built on TWRP recovery base  |  ztOS project",
                                    PATH_CHECK, no_bg, NULL, no_bg));
    return viewer;
}

static Zid page_main_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_MAIN;
    const Zid page = Zpage_create();
    const Zid pivot = Zpivot_create();
    g_z.main_pivot = pivot;
    Zpivot_set_title(pivot, "ZTOS RECOVERY");
    Zpage_set_content(page, pivot);

    const struct { const char *name; Zid (*fn)(void); } tabs[] = {
        { "install", build_install_tab },
        { "os",      build_os_tab },
        { "manage",  build_manage_tab },
        { "rescue",  build_rescue_tab },
        { "about",   build_about_tab },
    };
    const int n_tabs = (int)(sizeof(tabs) / sizeof(tabs[0]));
    for (int i = 0; i < n_tabs; i++) {
        const Zid pi = Zpivot_item_create(tabs[i].name);
        Zcontent_control_set_content(pi, tabs[i].fn());
        Zpivot_add_item(pivot, pi);
    }
    return page;
}

/* ---- Sub-pages ---- */

static void on_file_up(Zid s, void *ud) {
    (void)s; (void)ud;
    char *sl = strrchr(g_z.cur_dir, '/');
    if (sl && sl != g_z.cur_dir) *sl = '\0';
    else strcpy(g_z.cur_dir, "/");
    scan_dir(g_z.cur_dir);
    Zframe_go_back(g_z.frame);
    nav_go(page_files_factory, PAGE_TAG_FILES);
}

static void on_file_item_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    if (idx < 0 || idx >= g_z.n_entries) return;
    if (g_z.entries[idx].is_dir) {
        char next[512];
        snprintf(next, sizeof(next), "%s", g_z.entries[idx].path);
        scan_dir(next);
        Zframe_go_back(g_z.frame);
        nav_go(page_files_factory, PAGE_TAG_FILES);
    } else {
        open_flash_file(g_z.entries[idx].path);
    }
}

static Zid page_files_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_FILES;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("INSTALL", "browse files", &grid);

    const Zid viewer = Zscroll_viewer_create();
    Zgrid_place(grid, viewer, 0, 1);
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    add_section_header(stack, g_z.cur_dir);
    const Zid up = Zbutton_create(".. (parent folder)");
    Zelement_set_horizontal_alignment(up, Z_HALIGN_STRETCH);
    Zelement_set_margin(up, Zthickness(0, 0, 0, 8));
    Zbutton_on_click(up, on_file_up, NULL);
    Zpanel_add(stack, up);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    const Zid flist = Zlist_view_create();
    Zlist_view_set_selection_mode(flist, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(flist, true);
    Zlist_view_on_item_click(flist, on_file_item_click, NULL);
    for (int i = 0; i < g_z.n_entries; i++) {
        char sub[64];
        if (g_z.entries[i].is_dir) snprintf(sub, sizeof(sub), "folder");
        else fmt_bytes(g_z.entries[i].size, sub, sizeof(sub));
        bool is_img = has_ext_ci(g_z.entries[i].name, ".img");
        const char *icon = g_z.entries[i].is_dir ? PATH_FOLDER : (is_img ? PATH_IMG : PATH_ZIP);
        const char *badge = g_z.entries[i].is_dir ? NULL : (is_img ? "IMG" : "ZIP");
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(g_z.entries[i].name, sub, icon, no_bg, badge, accent));
        Zitems_control_add(flist, item);
    }
    Zpanel_add(stack, flist);
    if (g_z.n_entries == 0) {
        Zpanel_add(stack, make_list_row("empty folder", "no .zip or .img files here", PATH_WARN, no_bg, NULL, no_bg));
    }
    return page;
}

static void on_zt_mode_toggled(Zid s, void *ud) {
    (void)ud;
    g_z.zt_mode = Ztoggle_switch_get_is_on(s) ? ZTOS_MODE_UPDATE : ZTOS_MODE_CLEAN;
}

static void on_img_role_checked(Zid s, void *ud) {
    (void)s;
    g_z.img_target_role = (PartRole)(intptr_t)ud;
}

static void on_flash_swipe(Zid s, double old_v, double new_v, void *ud) {
    (void)old_v; (void)ud;
    if (new_v >= 90.0) {
        Zrange_base_set_value(s, 0.0);
        if (!g_z.selected_is_img) {
            ops_start_flash_zip(g_z.selected_file, g_z.zt_mode);
        } else {
            const PartInfo *p = fstab_find_role(g_z.img_target_role);
            ops_start_flash_img(g_z.selected_file, p);
        }
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    }
}

static Zid page_flash_confirm_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_FLASH_CONFIRM;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("CONFIRM FLASH", g_z.selected_is_img ? "flash image" : "flash zip", &grid);

    const Zid viewer = Zscroll_viewer_create();
    Zgrid_place(grid, viewer, 0, 1);
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const char *base = strrchr(g_z.selected_file, '/');
    base = base ? base + 1 : g_z.selected_file;

    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
    if (!g_z.selected_is_img) {
        char sz[32];
        fmt_bytes(g_z.zip_info.file_size, sz, sizeof(sz));
        const char *kind_s = g_z.zip_info.kind == ZIP_ZTOS_INSTALLER ? "ztOS installer archive" :
                             g_z.zip_info.kind == ZIP_ANDROID_ROM ? "Android ROM / update zip" : "flashable zip";
        add_section_header(stack, "PACKAGE");
        Zpanel_add(stack, make_list_row(base, kind_s, PATH_ZIP, accent, sz, accent));

        if (g_z.zip_info.kind == ZIP_ZTOS_INSTALLER) {
            add_section_header(stack, "ZTOS INSTALL MODE");
            const Zid sw = Ztoggle_switch_create();
            Ztoggle_switch_set_header(sw, "in-place update (keep user data)");
            Ztoggle_switch_set_on_content(sw, "Update");
            Ztoggle_switch_set_off_content(sw, "Clean Install");
            Ztoggle_switch_set_is_on(sw, g_z.zt_mode == ZTOS_MODE_UPDATE);
            Ztoggle_switch_on_toggled(sw, on_zt_mode_toggled, NULL);
            Zpanel_add(stack, sw);
        }
    } else {
        struct stat st;
        char sz[32] = "-";
        if (stat(g_z.selected_file, &st) == 0) fmt_bytes((uint64_t)st.st_size, sz, sizeof(sz));
        add_section_header(stack, "RAW IMAGE");
        Zpanel_add(stack, make_list_row(base, "raw partition image (SHA-256 verified)",
                                        PATH_IMG, accent, sz, accent));

        add_section_header(stack, "TARGET PARTITION (EFS LOCKED)");
        const PartRole targets[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_USERDATA, ROLE_SYSTEM, ROLE_VENDOR, ROLE_CACHE };
        for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
            const PartInfo *p = fstab_find_role(targets[i]);
            if (!p || !fstab_is_writable(p)) continue;
            const Zid rb = Zradio_button_create(p->name, "flash_img_target");
            Ztoggle_button_set_is_checked(rb, g_z.img_target_role == p->role);
            Zelement_on(rb, Z_EVENT_CHECKED, on_img_role_checked, (void *)(intptr_t)p->role);
            Zpanel_add(stack, rb);
        }
    }

    Zpanel_add(stack, make_swipe_slider("swipe right to flash", on_flash_swipe, NULL));
    return page;
}

static void on_console_done(Zid s, void *ud) {
    (void)s; (void)ud;
    refresh_data();
    on_nav_home(s, ud);
}

static void on_console_reboot(Zid s, void *ud) {
    (void)s; (void)ud;
    rescue_reboot(REBOOT_SYSTEM);
}

static Zid page_console_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_CONSOLE;
    g_z.last_console_total = -1;
    g_z.last_console_done = false;
    g_z.last_console_status[0] = '\0';
    g_z.last_console_prog = -2.0;

    OpSnapshot snap;
    ops_snapshot(&snap);

    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("OPERATION", snap.title[0] ? snap.title : "output", &grid);

    const Zid body = Zgrid_create();
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zgrid_add_row(body, Z_GRID_STAR, 1);
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zelement_set_margin(body, Zthickness(19, 0, 19, 12));
    Zgrid_place(grid, body, 0, 1);

    g_z.console_progress = Zprogress_bar_create();
    Zrange_base_set_range(g_z.console_progress, 0.0, 100.0);
    Zgrid_place(body, g_z.console_progress, 0, 0);

    g_z.console_status = Ztext_block_create(snap.status_line[0] ? snap.status_line : "Working...");
    Ztext_block_set_style(g_z.console_status, Z_TEXT_STYLE_BASE);
    Zelement_set_margin(g_z.console_status, Zthickness(0, 8, 0, 8));
    Zgrid_place(body, g_z.console_status, 0, 1);

    const Zid log_box = Zborder_create();
    Zborder_set_background(log_box, Zcolor_argb(0xFF141414u));
    Zborder_set_padding(log_box, Zthickness_uniform(10));
    const Zid viewer = Zscroll_viewer_create();
    g_z.console_log = Ztext_block_create("");
    Ztext_block_set_style(g_z.console_log, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
    Ztext_block_set_text_wrapping(g_z.console_log, Z_WRAP);
    Zscroll_viewer_set_content(viewer, g_z.console_log);
    Zborder_set_child(log_box, viewer);
    Zgrid_place(body, log_box, 0, 2);

    g_z.console_btn_row = Zgrid_create();
    Zgrid_add_column(g_z.console_btn_row, Z_GRID_STAR, 1);
    Zgrid_add_column(g_z.console_btn_row, Z_GRID_STAR, 1);
    Zelement_set_margin(g_z.console_btn_row, Zthickness(0, 10, 0, 0));
    Zelement_set_visibility(g_z.console_btn_row, snap.done ? Z_VISIBLE : Z_COLLAPSED);

    const Zid b_done = Zbutton_create("done");
    Zelement_set_horizontal_alignment(b_done, Z_HALIGN_STRETCH);
    Zelement_set_margin(b_done, Zthickness(0, 0, 6, 0));
    Zbutton_on_click(b_done, on_console_done, NULL);
    Zgrid_place(g_z.console_btn_row, b_done, 0, 0);

    g_z.console_btn_reboot = Zbutton_create("reboot system");
    Zcontrol_set_background(g_z.console_btn_reboot, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH));
    Zcontrol_set_border_thickness(g_z.console_btn_reboot, Zthickness_uniform(0));
    Zcontrol_set_foreground(g_z.console_btn_reboot, Zcolor_argb(0xFFFFFFFFu));
    Zelement_set_horizontal_alignment(g_z.console_btn_reboot, Z_HALIGN_STRETCH);
    Zelement_set_margin(g_z.console_btn_reboot, Zthickness(6, 0, 0, 0));
    Zbutton_on_click(g_z.console_btn_reboot, on_console_reboot, NULL);
    Zgrid_place(g_z.console_btn_row, g_z.console_btn_reboot, 1, 0);

    Zgrid_place(body, g_z.console_btn_row, 0, 3);
    return page;
}

static Zid g_slot_box = Z_INVALID_ID;
static void on_slot_save_submit(Zid s, void *ud) {
    (void)s; (void)ud;
    const char *name = g_slot_box != Z_INVALID_ID ? Ztext_box_get_text(g_slot_box) : "";
    if (name && name[0] && os_mgr_save_slot(name)) {
        show_toast("Boot slot saved.");
        refresh_data();
        Zframe_go_back(g_z.frame);
    } else {
        show_toast("Failed saving boot slot.");
    }
}

static Zid page_slot_save_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_SLOT_SAVE;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("OS MANAGER", "new boot slot", &grid);

    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 8, 19, 16));
    Zgrid_place(grid, stack, 0, 1);

    char def[48];
    snprintf(def, sizeof(def), "slot-%d", g_z.n_slots + 1);
    g_slot_box = Ztext_box_create(def);
    Ztext_box_set_header(g_slot_box, "slot name (snapshots BOOT partition)");
    Zpanel_add(stack, g_slot_box);

    const Zid btn = Zbutton_create("save slot");
    Zcontrol_set_background(btn, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH));
    Zcontrol_set_border_thickness(btn, Zthickness_uniform(0));
    Zcontrol_set_foreground(btn, Zcolor_argb(0xFFFFFFFFu));
    Zelement_set_horizontal_alignment(btn, Z_HALIGN_STRETCH);
    Zelement_set_margin(btn, Zthickness(0, 14, 0, 0));
    Zbutton_on_click(btn, on_slot_save_submit, NULL);
    Zpanel_add(stack, btn);
    return page;
}

static void on_slot_switch_swipe(Zid s, double old_v, double new_v, void *ud) {
    (void)old_v; (void)ud;
    if (new_v >= 90.0 && g_z.selected_slot_idx >= 0 && g_z.selected_slot_idx < g_z.n_slots) {
        Zrange_base_set_value(s, 0.0);
        os_mgr_switch_slot(&g_z.slots[g_z.selected_slot_idx]);
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    }
}

static void on_slot_delete(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.selected_slot_idx >= 0 && g_z.selected_slot_idx < g_z.n_slots) {
        os_mgr_delete_slot(&g_z.slots[g_z.selected_slot_idx]);
        refresh_data();
        Zframe_go_back(g_z.frame);
    }
}

static Zid page_slot_confirm_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_SLOT_CONFIRM;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("OS MANAGER", "switch slot", &grid);

    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zgrid_place(grid, stack, 0, 1);

    if (g_z.selected_slot_idx >= 0 && g_z.selected_slot_idx < g_z.n_slots) {
        const ZColor no_bg = Zcolor_argb(0);
        const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
        const OsSlot *s = &g_z.slots[g_z.selected_slot_idx];
        char sz[32], meta[96];
        fmt_bytes(s->size_bytes, sz, sizeof(sz));
        snprintf(meta, sizeof(meta), "%s  |  %s", s->created, sz);
        add_section_header(stack, "SLOT DETAILS");
        Zpanel_add(stack, make_list_row(s->name, s->os_type,
                                        is_ztos_slot(s) ? PATH_ZTOS_LOGO : PATH_SLOT,
                                        accent, "SLOT", accent));
        Zpanel_add(stack, make_list_row("kernel", s->kernel, PATH_OS, no_bg, NULL, no_bg));
        Zpanel_add(stack, make_list_row("created & size", meta, PATH_LOG, no_bg, NULL, no_bg));
        Zpanel_add(stack, make_list_row("sha-256", s->sha256, PATH_CHECK, no_bg, NULL, no_bg));
        Zpanel_add(stack, make_swipe_slider("swipe to flash slot -> BOOT", on_slot_switch_swipe, NULL));

        const Zid del = Zbutton_create("delete slot");
        Zelement_set_horizontal_alignment(del, Z_HALIGN_STRETCH);
        Zbutton_on_click(del, on_slot_delete, NULL);
        Zpanel_add(stack, del);
    }
    return page;
}

static void on_wipe_kind_checked(Zid s, void *ud) { (void)s; g_z.wipe_kind = (WipeKind)(intptr_t)ud; }
static void on_wipe_swipe(Zid s, double old_v, double new_v, void *ud) {
    (void)old_v; (void)ud;
    if (new_v >= 90.0) {
        Zrange_base_set_value(s, 0.0);
        ops_start_wipe(g_z.wipe_kind);
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    }
}

static Zid page_wipe_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_WIPE;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("MANAGE", "wipe & format", &grid);

    const Zid viewer = Zscroll_viewer_create();
    Zgrid_place(grid, viewer, 0, 1);
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    add_section_header(stack, "SELECT WIPE OPERATION (EFS PROTECTED)");
    const struct { WipeKind k; const char *lbl; } opts[] = {
        { WIPE_CACHE_DALVIK,    "wipe cache & dalvik (safe cleanup)" },
        { WIPE_FACTORY_RESET,   "factory reset (preserves /data/media)" },
        { WIPE_FORMAT_USERDATA, "format userdata ext4 (clean ztOS/Linux)" },
        { WIPE_SYSTEM,          "wipe system ext4 (for fresh Android ROM)" },
    };
    for (int i = 0; i < 4; i++) {
        const Zid rb = Zradio_button_create(opts[i].lbl, "wipe_kind");
        Ztoggle_button_set_is_checked(rb, g_z.wipe_kind == opts[i].k);
        Zelement_on(rb, Z_EVENT_CHECKED, on_wipe_kind_checked, (void *)(intptr_t)opts[i].k);
        Zpanel_add(stack, rb);
    }

    const Zid efs_lock = Zcheck_box_create("efs (imei & calibration — permanently write-locked)");
    Zelement_set_enabled(efs_lock, false);
    Zpanel_add(stack, efs_lock);

    Zpanel_add(stack, make_swipe_slider("swipe right to wipe", on_wipe_swipe, NULL));
    return page;
}

static void on_backup_cb_chg(Zid s, void *ud) {
    PartRole role = (PartRole)(intptr_t)ud;
    if (Ztoggle_button_get_is_checked(s)) g_z.backup_mask |= (1u << role);
    else g_z.backup_mask &= ~(1u << role);
}
static void on_backup_swipe(Zid s, double old_v, double new_v, void *ud) {
    (void)old_v; (void)ud;
    if (new_v >= 90.0) {
        Zrange_base_set_value(s, 0.0);
        ops_start_backup(g_z.backup_mask);
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    }
}

static Zid page_backup_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_BACKUP;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("MANAGE", "backup", &grid);

    const Zid viewer = Zscroll_viewer_create();
    Zgrid_place(grid, viewer, 0, 1);
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    add_section_header(stack, "PARTITIONS TO BACK UP (READ-ONLY)");
    const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
        const PartInfo *p = fstab_find_role(roles[i]);
        if (!p) continue;
        char lbl[96], sz[32];
        fmt_bytes(p->size_bytes, sz, sizeof(sz));
        snprintf(lbl, sizeof(lbl), "%s (%s)", p->name, sz);
        const Zid cb = Zcheck_box_create(lbl);
        Ztoggle_button_set_is_checked(cb, (g_z.backup_mask & (1u << roles[i])) != 0);
        Zelement_on(cb, Z_EVENT_CHECKED, on_backup_cb_chg, (void *)(intptr_t)roles[i]);
        Zelement_on(cb, Z_EVENT_UNCHECKED, on_backup_cb_chg, (void *)(intptr_t)roles[i]);
        Zpanel_add(stack, cb);
    }
    Zpanel_add(stack, make_swipe_slider("swipe right to backup", on_backup_swipe, NULL));
    return page;
}

static void on_backup_dir_click(Zid s, int idx, void *ud) { (void)s; (void)ud; g_z.selected_backup_idx = idx; }
static void on_restore_cb_chg(Zid s, void *ud) {
    PartRole role = (PartRole)(intptr_t)ud;
    if (role == ROLE_EFS) return;
    if (Ztoggle_button_get_is_checked(s)) g_z.restore_mask |= (1u << role);
    else g_z.restore_mask &= ~(1u << role);
}
static void on_restore_swipe(Zid s, double old_v, double new_v, void *ud) {
    (void)old_v; (void)ud;
    if (new_v >= 90.0 && g_z.selected_backup_idx >= 0 && g_z.selected_backup_idx < g_z.n_backups) {
        Zrange_base_set_value(s, 0.0);
        ops_start_restore(g_z.backups[g_z.selected_backup_idx], g_z.restore_mask);
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
    }
}

static Zid page_restore_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_RESTORE;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("MANAGE", "restore", &grid);

    const Zid viewer = Zscroll_viewer_create();
    Zgrid_place(grid, viewer, 0, 1);
    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zscroll_viewer_set_content(viewer, stack);

    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);

    add_section_header(stack, "BACKUP SNAPSHOTS");
    if (g_z.n_backups == 0) {
        Zpanel_add(stack, make_list_row("no backups found", "create one under manage -> backup",
                                        PATH_BACKUP, no_bg, NULL, no_bg));
    } else {
        const Zid blist = Zlist_view_create();
        Zlist_view_set_is_item_click_enabled(blist, true);
        Zlist_view_on_item_click(blist, on_backup_dir_click, NULL);
        for (int i = 0; i < g_z.n_backups; i++) {
            const Zid item = Zlist_view_item_create("");
            Zcontent_control_set_content(item, make_list_row(g_z.backup_names[i], g_z.backups[i],
                                                             PATH_BACKUP, i == g_z.selected_backup_idx ? accent : no_bg,
                                                             NULL, no_bg));
            Zitems_control_add(blist, item);
        }
        Zpanel_add(stack, blist);

        add_section_header(stack, "RESTORE PARTITIONS");
        const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
        for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
            const PartInfo *p = fstab_find_role(roles[i]);
            if (!p) continue;
            bool locked = !fstab_is_writable(p);
            char lbl[96];
            snprintf(lbl, sizeof(lbl), locked ? "%s (LOCKED: EFS write protected)" : "%s", p->name);
            const Zid cb = Zcheck_box_create(lbl);
            if (locked) {
                Zelement_set_enabled(cb, false);
            } else {
                Ztoggle_button_set_is_checked(cb, (g_z.restore_mask & (1u << roles[i])) != 0);
                Zelement_on(cb, Z_EVENT_CHECKED, on_restore_cb_chg, (void *)(intptr_t)roles[i]);
                Zelement_on(cb, Z_EVENT_UNCHECKED, on_restore_cb_chg, (void *)(intptr_t)roles[i]);
            }
            Zpanel_add(stack, cb);
        }
        Zpanel_add(stack, make_swipe_slider("swipe right to restore", on_restore_swipe, NULL));
    }
    return page;
}

static void on_fsck_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    int cnt = 0;
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (!fstab_is_writable(p) || (p->flags & PART_FLAG_RAW_EMMC) || (p->flags & PART_FLAG_REMOVABLE)) continue;
        if (cnt == idx) {
            if (rescue_run_fsck(p)) nav_go(page_console_factory, PAGE_TAG_CONSOLE);
            return;
        }
        cnt++;
    }
}

static Zid page_fsck_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_FSCK;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("RESCUE", "fsck repair", &grid);

    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zgrid_place(grid, stack, 0, 1);

    add_section_header(stack, "SELECT EXT4 PARTITION (E2FSCK -FY)");
    const Zid list = Zlist_view_create();
    Zlist_view_set_selection_mode(list, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(list, true);
    Zlist_view_on_item_click(list, on_fsck_click, NULL);
    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
    for (int i = 0; i < fstab_count(); i++) {
        const PartInfo *p = fstab_get(i);
        if (!fstab_is_writable(p) || (p->flags & PART_FLAG_RAW_EMMC) || (p->flags & PART_FLAG_REMOVABLE)) continue;
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(p->name, p->blk_dev,
                                                         PATH_CHECK, no_bg, "FSCK", accent));
        Zitems_control_add(list, item);
    }
    Zpanel_add(stack, list);
    return page;
}

static void on_select_log_btn(Zid s, void *ud) {
    (void)s;
    int idx = (int)(intptr_t)ud;
    if (idx >= 0 && idx < g_z.n_logs) {
        g_z.selected_log_idx = idx;
        rescue_read_log(&g_z.logs[idx], g_z.log_text, sizeof(g_z.log_text));
        if (g_z.log_viewer_text != Z_INVALID_ID) Ztext_block_set_text(g_z.log_viewer_text, g_z.log_text);
    }
}

static void on_export_log_btn(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.selected_log_idx >= 0 && g_z.selected_log_idx < g_z.n_logs) {
        char out[320];
        if (rescue_export_log(&g_z.logs[g_z.selected_log_idx], out, sizeof(out))) show_toast("Log exported to ztRecovery/logs/");
        else show_toast("Failed exporting log.");
    }
}

static Zid page_logs_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_LOGS;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("RESCUE", "crash logs", &grid);

    const Zid body = Zgrid_create();
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zgrid_add_row(body, Z_GRID_STAR, 1);
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zelement_set_margin(body, Zthickness(19, 0, 19, 12));
    Zgrid_place(grid, body, 0, 1);

    const Zid tabs = Zstack_panel_create(Z_HORIZONTAL);
    Zelement_set_margin(tabs, Zthickness(0, 0, 0, 8));
    for (int i = 0; i < g_z.n_logs && i < 3; i++) {
        const char *lbl = g_z.logs[i].is_dmesg ? "dmesg" : (strstr(g_z.logs[i].label, "pstore") ? "pstore" : "log");
        const Zid b = Zbutton_create(lbl);
        Zelement_set_min_size(b, 90, 40);
        Zelement_set_margin(b, Zthickness(0, 0, 8, 0));
        Zbutton_on_click(b, on_select_log_btn, (void *)(intptr_t)i);
        Zpanel_add(tabs, b);
    }
    Zgrid_place(body, tabs, 0, 0);

    const Zid box = Zborder_create();
    Zborder_set_background(box, Zcolor_argb(0xFF141414u));
    Zborder_set_padding(box, Zthickness_uniform(10));
    const Zid viewer = Zscroll_viewer_create();
    g_z.log_viewer_text = Ztext_block_create(g_z.log_text);
    Ztext_block_set_style(g_z.log_viewer_text, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
    Ztext_block_set_text_wrapping(g_z.log_viewer_text, Z_WRAP);
    Zscroll_viewer_set_content(viewer, g_z.log_viewer_text);
    Zborder_set_child(box, viewer);
    Zgrid_place(body, box, 0, 1);

    const Zid exp = Zbutton_create("export log to storage");
    Zcontrol_set_background(exp, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH));
    Zcontrol_set_border_thickness(exp, Zthickness_uniform(0));
    Zcontrol_set_foreground(exp, Zcolor_argb(0xFFFFFFFFu));
    Zelement_set_horizontal_alignment(exp, Z_HALIGN_STRETCH);
    Zelement_set_margin(exp, Zthickness(0, 10, 0, 0));
    Zbutton_on_click(exp, on_export_log_btn, NULL);
    Zgrid_place(body, exp, 0, 2);
    return page;
}

static void sync_terminal_text(void) {
    if (g_z.term_output_text == Z_INVALID_ID) return;
    char buf[16384] = {0};
    int n = rescue_term_line_count();
    int start = n > 64 ? n - 64 : 0;
    size_t pos = 0;
    for (int i = start; i < n; i++) {
        const char *ln = rescue_term_line(i);
        size_t l = strlen(ln);
        if (pos + l + 2 >= sizeof(buf)) break;
        memcpy(buf + pos, ln, l);
        pos += l;
        buf[pos++] = '\n';
    }
    buf[pos] = '\0';
    Ztext_block_set_text(g_z.term_output_text, buf);
}

static void on_term_chroot(Zid s, void *ud) { (void)ud; g_z.term_chroot = Ztoggle_switch_get_is_on(s); }
static void on_term_quick(Zid s, void *ud) {
    (void)s;
    const char *cmd = (const char *)ud;
    rescue_term_exec(cmd, g_z.term_chroot);
    sync_terminal_text();
}
static void on_term_run(Zid s, void *ud) {
    (void)s; (void)ud;
    if (g_z.term_input_box == Z_INVALID_ID) return;
    const char *cmd = Ztext_box_get_text(g_z.term_input_box);
    if (cmd && cmd[0]) {
        rescue_term_exec(cmd, g_z.term_chroot);
        Ztext_box_set_text(g_z.term_input_box, "");
        sync_terminal_text();
    }
}
static void on_osk_char(Zid s, void *ud) {
    (void)s;
    if (g_z.term_input_box == Z_INVALID_ID) return;
    const char *ch = (const char *)ud;
    const char *cur = Ztext_box_get_text(g_z.term_input_box);
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", cur ? cur : "");
    size_t len = strlen(buf);
    if (strcmp(ch, "DEL") == 0) {
        if (len > 0) buf[len - 1] = '\0';
        Ztext_box_set_text(g_z.term_input_box, buf);
    } else if (strcmp(ch, "ENTER") == 0) {
        on_term_run(Z_INVALID_ID, NULL);
    } else if (strcmp(ch, "CLR") == 0) {
        rescue_term_clear();
        sync_terminal_text();
    } else if (len + strlen(ch) < sizeof(buf) - 1) {
        strcat(buf, ch);
        Ztext_box_set_text(g_z.term_input_box, buf);
    }
}

static Zid build_touch_osk(void) {
    const Zid osk = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(osk, Zthickness(0, 6, 0, 0));

    static const char *rows[4][10] = {
        { "/", "-", "|", ".", "~", "ls", "df", "CLR", "DEL", "ENTER" },
        { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p" },
        { "a", "s", "d", "f", "g", "h", "j", "k", "l", " " },
        { "z", "x", "c", "v", "b", "n", "m", "_", "=", ";" },
    };
    for (int r = 0; r < 4; r++) {
        const Zid row = Zgrid_create();
        for (int c = 0; c < 10; c++) Zgrid_add_column(row, Z_GRID_STAR, 1);
        for (int c = 0; c < 10; c++) {
            const char *lbl = rows[r][c];
            const Zid b = Zbutton_create(strcmp(lbl, " ") == 0 ? "SPC" : lbl);
            Zelement_set_min_size(b, 0, 36);
            Zcontrol_set_font_size(b, r == 0 ? 12.0f : 15.0f);
            Zcontrol_set_padding(b, Zthickness_uniform(2));
            Zcontrol_set_border_thickness(b, Zthickness_uniform(1));
            Zcontrol_set_background(b, strcmp(lbl, "ENTER") == 0
                ? Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH)
                : Zcolor_argb(0xFF242424u));
            Zelement_set_horizontal_alignment(b, Z_HALIGN_STRETCH);
            Zelement_set_margin(b, Zthickness(1.5f, 1.5f, 1.5f, 1.5f));
            Zbutton_on_click(b, on_osk_char, (void *)lbl);
            Zgrid_place(row, b, c, 0);
        }
        Zpanel_add(osk, row);
    }
    return osk;
}

static Zid page_terminal_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_TERMINAL;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("RESCUE", "terminal", &grid);

    const Zid body = Zgrid_create();
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zgrid_add_row(body, Z_GRID_STAR, 1);
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zgrid_add_row(body, Z_GRID_AUTO, 0);
    Zelement_set_margin(body, Zthickness(12, 0, 12, 6));
    Zgrid_place(grid, body, 0, 1);

    const Zid bar = Zgrid_create();
    Zgrid_add_column(bar, Z_GRID_STAR, 1);
    Zgrid_add_column(bar, Z_GRID_AUTO, 0);
    Zgrid_add_column(bar, Z_GRID_AUTO, 0);
    Zelement_set_margin(bar, Zthickness(0, 0, 0, 6));

    const Zid ch = Ztoggle_switch_create();
    Ztoggle_switch_set_header(ch, "chroot /data");
    Ztoggle_switch_set_is_on(ch, g_z.term_chroot);
    Ztoggle_switch_on_toggled(ch, on_term_chroot, NULL);
    Zgrid_place(bar, ch, 0, 0);

    const Zid q1 = Zbutton_create("uname -a");
    Zelement_set_min_size(q1, 88, 38);
    Zelement_set_vertical_alignment(q1, Z_VALIGN_BOTTOM);
    Zelement_set_margin(q1, Zthickness(8, 0, 6, 0));
    Zbutton_on_click(q1, on_term_quick, (void *)"uname -a");
    Zgrid_place(bar, q1, 1, 0);

    const Zid q2 = Zbutton_create("df -h");
    Zelement_set_min_size(q2, 68, 38);
    Zelement_set_vertical_alignment(q2, Z_VALIGN_BOTTOM);
    Zbutton_on_click(q2, on_term_quick, (void *)"df -h");
    Zgrid_place(bar, q2, 2, 0);
    Zgrid_place(body, bar, 0, 0);

    const Zid out_box = Zborder_create();
    Zborder_set_background(out_box, Zcolor_argb(0xFF141414u));
    Zborder_set_padding(out_box, Zthickness_uniform(8));
    const Zid viewer = Zscroll_viewer_create();
    g_z.term_output_text = Ztext_block_create("");
    Ztext_block_set_style(g_z.term_output_text, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
    Ztext_block_set_text_wrapping(g_z.term_output_text, Z_WRAP);
    Zscroll_viewer_set_content(viewer, g_z.term_output_text);
    Zborder_set_child(out_box, viewer);
    Zgrid_place(body, out_box, 0, 1);
    sync_terminal_text();

    const Zid in_row = Zgrid_create();
    Zgrid_add_column(in_row, Z_GRID_STAR, 1);
    Zgrid_add_column(in_row, Z_GRID_AUTO, 0);
    Zelement_set_margin(in_row, Zthickness(0, 6, 0, 0));
    g_z.term_input_box = Ztext_box_create("systemctl status ztmetro");
    Ztext_box_set_placeholder_text(g_z.term_input_box, "enter shell command...");
    Zgrid_place(in_row, g_z.term_input_box, 0, 0);

    const Zid run_b = Zbutton_create("run");
    Zcontrol_set_background(run_b, Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH));
    Zcontrol_set_border_thickness(run_b, Zthickness_uniform(0));
    Zcontrol_set_foreground(run_b, Zcolor_argb(0xFFFFFFFFu));
    Zelement_set_min_size(run_b, 64, 42);
    Zelement_set_margin(run_b, Zthickness(6, 0, 0, 0));
    Zbutton_on_click(run_b, on_term_run, NULL);
    Zgrid_place(in_row, run_b, 1, 0);
    Zgrid_place(body, in_row, 0, 2);

    Zgrid_place(body, build_touch_osk(), 0, 3);
    return page;
}

static void on_usb_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    rescue_usb_mode((UsbMode)idx, g_z.usb_status, sizeof(g_z.usb_status));
    show_toast(g_z.usb_status);
}

static Zid page_usb_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_USB;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("RESCUE", "usb mode", &grid);

    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zgrid_place(grid, stack, 0, 1);

    add_section_header(stack, "SELECT USB GADGET CONFIGURATION");
    const Zid list = Zlist_view_create();
    Zlist_view_set_selection_mode(list, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(list, true);
    Zlist_view_on_item_click(list, on_usb_click, NULL);
    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
    const char *titles[] = { "adb only", "mtp + adb", "usb-rndis networking" };
    const char *subs[]   = { "Android Debug Bridge shell & pull/push", "browse storage over USB + ADB", "configure 172.16.42.1/24 (Linux)" };
    for (int i = 0; i < 3; i++) {
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(titles[i], subs[i],
                                                         PATH_USB, no_bg,
                                                         i == 2 ? "LINUX" : NULL, accent));
        Zitems_control_add(list, item);
    }
    Zpanel_add(stack, list);
    add_section_header(stack, "CURRENT STATUS");
    Zpanel_add(stack, make_list_row(g_z.usb_status, NULL, PATH_CHECK, no_bg, NULL, no_bg));
    return page;
}

static void on_reboot_click(Zid s, int idx, void *ud) {
    (void)s; (void)ud;
    switch (idx) {
    case 0: rescue_reboot(REBOOT_SYSTEM); break;
    case 1: rescue_reboot(REBOOT_RECOVERY); break;
    case 2: rescue_reboot(REBOOT_DOWNLOAD); break;
    case 3: rescue_reboot(REBOOT_POWEROFF); break;
    case 4: {
        char err[160] = {0};
        if (!rescue_launch_classic_twrp(err, sizeof(err))) show_toast(err);
        break;
    }
    default: break;
    }
}

static Zid page_reboot_factory(Zid frame, void *param) {
    (void)frame; (void)param;
    g_z.current_page_tag = PAGE_TAG_REBOOT;
    Zid grid = Z_INVALID_ID;
    const Zid page = make_subpage_shell("POWER", "reboot & fallback", &grid);

    const Zid stack = Zstack_panel_create(Z_VERTICAL);
    Zelement_set_margin(stack, Zthickness(19, 0, 19, 16));
    Zgrid_place(grid, stack, 0, 1);

    add_section_header(stack, "POWER & RECOVERY FALLBACK");
    const Zid list = Zlist_view_create();
    Zlist_view_set_selection_mode(list, Z_LIST_VIEW_SELECTION_NONE);
    Zlist_view_set_is_item_click_enabled(list, true);
    Zlist_view_on_item_click(list, on_reboot_click, NULL);
    const ZColor no_bg = Zcolor_argb(0);
    const ZColor accent = Zroot_get_theme_color(g_z.root, Z_RES_PHONE_ACCENT_BRUSH);
    const struct { const char *t; const char *s; const char *ico; ZColor ico_bg; const char *b; ZColor bc; } rows[] = {
        { "reboot system", "boot active OS on BOOT partition", PATH_REBOOT, accent, NULL, no_bg },
        { "reboot recovery", "restart ztRecovery", PATH_REBOOT, no_bg, NULL, no_bg },
        { "download / odin mode", "Samsung flashing mode", PATH_REBOOT, no_bg, NULL, no_bg },
        { "power off", "halt device cleanly", PATH_REBOOT, no_bg, NULL, no_bg },
        { "launch classic twrp",
          rescue_has_classic_twrp() ? "hand over display to original TWRP binary" : "twrp-recovery not present",
          PATH_TWRP, Zcolor_argb(0xFFFA6800u), "TWRP", Zcolor_argb(0xFFFA6800u) },
    };
    for (int i = 0; i < 5; i++) {
        const Zid item = Zlist_view_item_create("");
        Zcontent_control_set_content(item, make_list_row(rows[i].t, rows[i].s,
                                                         rows[i].ico, rows[i].ico_bg,
                                                         rows[i].b, rows[i].bc));
        Zitems_control_add(list, item);
    }
    Zpanel_add(stack, list);
    return page;
}

/* ---- Shell Initialization & Live Tick ---- */

static void update_status_clock(void) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clk[16];
    snprintf(clk, sizeof(clk), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    if (g_z.lbl_clock != Z_INVALID_ID) Ztext_block_set_text(g_z.lbl_clock, clk);

    int pct = -1;
    bool chg = false;
    backend_battery_info(&pct, &chg);
    char stat[256];
    if (pct >= 0) snprintf(stat, sizeof(stat), "%s   %d%%%s", g_z.usb_status, pct, chg ? "+" : "");
    else snprintf(stat, sizeof(stat), "%s", g_z.usb_status);
    if (g_z.lbl_status_right != Z_INVALID_ID) Ztext_block_set_text(g_z.lbl_status_right, stat);
}

static Zid make_nav_btn(const char *svg_path, float ico_w, float ico_h, ZRoutedCallback cb) {
    const Zid b = Zbutton_create("");
    Zcontrol_set_background(b, Zcolor_rgba(0, 0, 0, 0));
    Zcontrol_set_border_thickness(b, Zthickness_uniform(0));
    Zcontrol_set_padding(b, Zthickness_uniform(0));
    Zelement_set_min_size(b, 0, 48);
    Zelement_set_horizontal_alignment(b, Z_HALIGN_STRETCH);
    Zelement_set_vertical_alignment(b, Z_VALIGN_STRETCH);
    Zcontrol_set_horizontal_content_alignment(b, Z_HALIGN_CENTER);
    Zcontrol_set_vertical_content_alignment(b, Z_VALIGN_CENTER);
    Zelement_set_tilt(b, true);
    Zbutton_on_click(b, cb, NULL);

    const Zid ico = Zpath_icon_create(svg_path);
    Zelement_set_width(ico, ico_w);
    Zelement_set_height(ico, ico_h);
    Zcontent_control_set_content(b, ico);
    return b;
}

void zrn_ui_init(Zid root) {
    memset(&g_z, 0, sizeof(g_z));
    g_z.root = root;
    g_z.zt_mode = ZTOS_MODE_UPDATE;
    g_z.img_target_role = ROLE_BOOT;
    g_z.backup_mask = (1u << ROLE_BOOT) | (1u << ROLE_RECOVERY) | (1u << ROLE_EFS);
    g_z.restore_mask = (1u << ROLE_BOOT);
    g_z.wipe_kind = WIPE_CACHE_DALVIK;
    snprintf(g_z.usb_status, sizeof(g_z.usb_status), "ADB active");

    zrn_ui_load_theme_from_config();
    rescue_term_init();
    refresh_data();

    const Zid shell = Zgrid_create();
    Zgrid_add_row(shell, Z_GRID_AUTO, 0); /* Status bar */
    Zgrid_add_row(shell, Z_GRID_STAR, 1); /* Frame */
    Zgrid_add_row(shell, Z_GRID_AUTO, 0); /* Metro bottom navbar */

    /* Row 0: Status Bar */
    {
        const Zid sb = Zgrid_create();
        Zgrid_add_column(sb, Z_GRID_STAR, 1);
        Zgrid_add_column(sb, Z_GRID_AUTO, 0);
        Zgrid_add_column(sb, Z_GRID_AUTO, 0);
        Zelement_set_margin(sb, Zthickness(19, 6, 19, 2));

        g_z.lbl_toast = Ztext_block_create("");
        Ztext_block_set_style(g_z.lbl_toast, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
        Ztext_block_bind_foreground(g_z.lbl_toast, Z_RES_PHONE_ACCENT_BRUSH);
        Zelement_set_visibility(g_z.lbl_toast, Z_COLLAPSED);
        Zgrid_place(sb, g_z.lbl_toast, 0, 0);

        g_z.lbl_status_right = Ztext_block_create("");
        Ztext_block_set_style(g_z.lbl_status_right, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
        Ztext_block_bind_foreground(g_z.lbl_status_right, Z_RES_PHONE_MID_BRUSH);
        Zelement_set_margin(g_z.lbl_status_right, Zthickness(0, 0, 12, 0));
        Zgrid_place(sb, g_z.lbl_status_right, 1, 0);

        g_z.lbl_clock = Ztext_block_create("");
        Ztext_block_set_style(g_z.lbl_clock, Z_TEXT_STYLE_CONTROL_CONTEXTUAL_INFO);
        Ztext_block_set_font_family(g_z.lbl_clock, Z_FONT_SEMIBOLD);
        Zgrid_place(sb, g_z.lbl_clock, 2, 0);

        Zgrid_place(shell, sb, 0, 0);
    }

    /* Row 1: Frame with native WP8.1 Turnstile transitions */
    g_z.frame = Zframe_create();
    Zframe_set_transition(g_z.frame, Z_TRANSITION_TURNSTILE);
    Zframe_on_navigated(g_z.frame, on_frame_navigated, NULL);
    Zgrid_place(shell, g_z.frame, 0, 1);

    /* Row 2: Metro Bottom Navbar (Back | ztOS Logo | Terminal) */
    {
        const Zid nav_border = Zborder_create();
        Zborder_set_border_thickness(nav_border, Zthickness(0, 1, 0, 0));
        Zborder_bind_border_brush(nav_border, Z_RES_PHONE_CHROME_BRUSH);
        Zborder_bind_background(nav_border, Z_RES_PHONE_BACKGROUND_BRUSH);

        const Zid nav = Zgrid_create();
        Zgrid_add_column(nav, Z_GRID_STAR, 1);
        Zgrid_add_column(nav, Z_GRID_STAR, 1);
        Zgrid_add_column(nav, Z_GRID_STAR, 1);

        g_z.btn_nav_back = make_nav_btn(PATH_BACK, 20, 20, on_nav_back);
        g_z.btn_nav_home = make_nav_btn(PATH_ZTOS_LOGO, 22, 20, on_nav_home);
        g_z.btn_nav_term = make_nav_btn(PATH_TERMINAL, 20, 20, on_nav_term);
        Zelement_set_enabled(g_z.btn_nav_back, false);

        Zgrid_place(nav, g_z.btn_nav_back, 0, 0);
        Zgrid_place(nav, g_z.btn_nav_home, 1, 0);
        Zgrid_place(nav, g_z.btn_nav_term, 2, 0);
        Zborder_set_child(nav_border, nav);
        Zgrid_place(shell, nav_border, 0, 2);
    }

    Zroot_set_visual(root, shell);
    Zframe_navigate(g_z.frame, page_main_factory, NULL);
    update_status_clock();
}

void zrn_ui_tick(uint32_t now_ms) {
    if (now_ms - g_z.last_clock_tick >= 1000) {
        g_z.last_clock_tick = now_ms;
        update_status_clock();
    }
    if (g_z.toast_until_ms && now_ms >= g_z.toast_until_ms && g_z.lbl_toast != Z_INVALID_ID) {
        g_z.toast_until_ms = 0;
        Zelement_set_visibility(g_z.lbl_toast, Z_COLLAPSED);
    }
    if (g_z.current_page_tag == PAGE_TAG_CONSOLE && g_z.console_progress != Z_INVALID_ID) {
        OpSnapshot snap;
        ops_snapshot(&snap);
        double want_prog = (snap.running && snap.progress < 0.0f)
            ? -1.0
            : (double)((snap.progress >= 0.0f ? snap.progress : 1.0f) * 100.0f);
        if (want_prog != g_z.last_console_prog) {
            g_z.last_console_prog = want_prog;
            if (want_prog < 0.0) {
                Zprogress_bar_set_is_indeterminate(g_z.console_progress, true);
            } else {
                Zprogress_bar_set_is_indeterminate(g_z.console_progress, false);
                Zrange_base_set_value(g_z.console_progress, want_prog);
            }
        }
        if (strcmp(snap.status_line, g_z.last_console_status) != 0 || snap.done != g_z.last_console_done) {
            snprintf(g_z.last_console_status, sizeof(g_z.last_console_status), "%s", snap.status_line);
            Ztext_block_set_text(g_z.console_status, snap.status_line[0] ? snap.status_line : "Working...");
            if (snap.done) {
                Ztext_block_set_foreground(g_z.console_status,
                                           Zcolor_argb(snap.exit_code == 0 ? 0xFF60A917u : 0xFFE51400u));
            }
        }
        if (snap.total_lines_written != g_z.last_console_total || snap.done != g_z.last_console_done) {
            g_z.last_console_total = snap.total_lines_written;
            g_z.last_console_done = snap.done;

            char buf[16384] = {0};
            size_t pos = 0;
            int start = snap.n_lines > 80 ? snap.n_lines - 80 : 0;
            for (int i = start; i < snap.n_lines; i++) {
                size_t l = strlen(snap.lines[i]);
                if (pos + l + 2 >= sizeof(buf)) break;
                memcpy(buf + pos, snap.lines[i], l);
                pos += l;
                buf[pos++] = '\n';
            }
            buf[pos] = '\0';
            Ztext_block_set_text(g_z.console_log, buf);
            Zelement_set_visibility(g_z.console_btn_row, snap.done ? Z_VISIBLE : Z_COLLAPSED);
            if (g_z.console_btn_reboot != Z_INVALID_ID) {
                Zelement_set_visibility(g_z.console_btn_reboot, snap.can_reboot ? Z_VISIBLE : Z_COLLAPSED);
            }
        }
    }
}

bool zrn_ui_jump_to(int tab, const char *page_name) {
    if (tab >= 0 && tab < 5 && g_z.main_pivot != Z_INVALID_ID) {
        Zpivot_set_selected_index(g_z.main_pivot, tab);
    }
    if (!page_name || strcmp(page_name, "main") == 0) return true;
    if (strcmp(page_name, "files") == 0) {
        char root[256];
        fstab_storage_root(root, sizeof(root));
        scan_dir(root);
        nav_go(page_files_factory, PAGE_TAG_FILES);
        return true;
    }
    if (strcmp(page_name, "flash_confirm") == 0) {
        if (g_z.n_recent > 0) open_flash_file(g_z.recent[0].path);
        else nav_go(page_flash_confirm_factory, PAGE_TAG_FLASH_CONFIRM);
        return true;
    }
    if (strcmp(page_name, "console") == 0) {
        ops_reset_log("flashing zip package");
        ops_set_progress(0.62f, "Writing root filesystem...");
        ops_logf("Archive: /external_sd/ROMs/ztos-dreamlte.zip");
        ops_logf("Install mode: update (preserving /data/home)");
        ops_logf("ui_print Flashing boot.img -> BOOT...");
        ops_logf("ui_print Extracting update.tar.gz -> /data...");
        nav_go(page_console_factory, PAGE_TAG_CONSOLE);
        return true;
    }
    if (strcmp(page_name, "wipe") == 0) { nav_go(page_wipe_factory, PAGE_TAG_WIPE); return true; }
    if (strcmp(page_name, "backup") == 0) { nav_go(page_backup_factory, PAGE_TAG_BACKUP); return true; }
    if (strcmp(page_name, "restore") == 0) { scan_backups(); nav_go(page_restore_factory, PAGE_TAG_RESTORE); return true; }
    if (strcmp(page_name, "logs") == 0) {
        g_z.n_logs = rescue_list_logs(g_z.logs, RESCUE_MAX_LOGS);
        if (g_z.n_logs > 0) rescue_read_log(&g_z.logs[0], g_z.log_text, sizeof(g_z.log_text));
        nav_go(page_logs_factory, PAGE_TAG_LOGS);
        return true;
    }
    if (strcmp(page_name, "terminal") == 0) {
        rescue_term_exec("uname -a", true);
        nav_go(page_terminal_factory, PAGE_TAG_TERMINAL);
        return true;
    }
    if (strcmp(page_name, "reboot") == 0) { nav_go(page_reboot_factory, PAGE_TAG_REBOOT); return true; }
    if (strcmp(page_name, "slot_save") == 0) { nav_go(page_slot_save_factory, PAGE_TAG_SLOT_SAVE); return true; }
    return false;
}
