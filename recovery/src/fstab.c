// SPDX-License-Identifier: GPL-2.0-or-later
#include "fstab.h"
#include "backend.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static PartInfo g_parts[FSTAB_MAX_PARTS];
static int g_n_parts = 0;
static char g_mock_root[512] = {0};

void fstab_clear(void) {
    memset(g_parts, 0, sizeof(g_parts));
    g_n_parts = 0;
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static PartRole classify_role(const char *name, const char *mp, const char *dev) {
    if (str_contains_ci(name, "efs") || str_contains_ci(mp, "efs") || str_contains_ci(dev, "efs")) {
        return ROLE_EFS;
    }
    if (strcasecmp(mp, "/boot") == 0 || strcasecmp(name, "boot") == 0) return ROLE_BOOT;
    if (strcasecmp(mp, "/recovery") == 0 || strcasecmp(name, "recovery") == 0) return ROLE_RECOVERY;
    if (strcasecmp(mp, "/data") == 0 || strcasecmp(name, "userdata") == 0) return ROLE_USERDATA;
    if (strcasecmp(mp, "/system") == 0 || strcasecmp(mp, "/system_root") == 0 || strcasecmp(name, "system") == 0) return ROLE_SYSTEM;
    if (strcasecmp(mp, "/vendor") == 0 || strcasecmp(name, "vendor") == 0) return ROLE_VENDOR;
    if (strcasecmp(mp, "/cache") == 0 || strcasecmp(name, "cache") == 0) return ROLE_CACHE;
    if (strcasecmp(mp, "/modem") == 0 || strcasecmp(name, "radio") == 0 || strcasecmp(name, "modem") == 0) return ROLE_RADIO;
    if (strcasecmp(mp, "/misc") == 0 || strcasecmp(name, "misc") == 0) return ROLE_MISC;
    if (str_contains_ci(mp, "external_sd") || str_contains_ci(mp, "sdcard")) return ROLE_EXTERNAL_SD;
    if (str_contains_ci(mp, "usb-otg") || str_contains_ci(mp, "usbotg") || str_contains_ci(mp, "usb_otg")) return ROLE_USB_OTG;
    return ROLE_NONE;
}

static void derive_name(const char *mp, const char *dev, char *out, size_t cap) {
    if (dev && dev[0] == '/') {
        const char *slash = strrchr(dev, '/');
        if (slash && slash[1]) {
            snprintf(out, cap, "%s", slash + 1);
            return;
        }
    }
    if (mp && mp[0] == '/' && mp[1]) {
        snprintf(out, cap, "%s", mp + 1);
        return;
    }
    snprintf(out, cap, "part");
}

static PartInfo *find_or_add(const char *mp, const char *name) {
    for (int i = 0; i < g_n_parts; i++) {
        if ((mp && mp[0] && strcmp(g_parts[i].mountpoint, mp) == 0) ||
            (name && name[0] && strcasecmp(g_parts[i].name, name) == 0)) {
            return &g_parts[i];
        }
    }
    if (g_n_parts >= FSTAB_MAX_PARTS) return NULL;
    PartInfo *p = &g_parts[g_n_parts++];
    memset(p, 0, sizeof(*p));
    return p;
}

static void apply_safety_and_flags(PartInfo *p, const char *flags_str) {
    if (p->role == ROLE_EFS || str_contains_ci(p->name, "efs") ||
        str_contains_ci(p->mountpoint, "efs") || str_contains_ci(p->blk_dev, "efs")) {
        p->role = ROLE_EFS;
        p->flags |= PART_FLAG_PROTECTED_RO | PART_FLAG_BACKUP;
        p->flags &= ~PART_FLAG_WIPEABLE;
        return;
    }
    if (strcmp(p->fstype, "emmc") == 0 || strcmp(p->fstype, "mtd") == 0) {
        p->flags |= PART_FLAG_RAW_EMMC;
    }
    if (p->role == ROLE_BOOT || p->role == ROLE_RECOVERY || p->role == ROLE_RADIO) {
        p->flags |= PART_FLAG_BACKUP;
    }
    if (p->role == ROLE_EXTERNAL_SD || p->role == ROLE_USB_OTG) {
        p->flags |= PART_FLAG_REMOVABLE;
    }
    if (flags_str) {
        if (strstr(flags_str, "backup=1")) p->flags |= PART_FLAG_BACKUP;
        if (strstr(flags_str, "removable")) p->flags |= PART_FLAG_REMOVABLE;
        if (strstr(flags_str, "wipeingui")) p->flags |= PART_FLAG_WIPEABLE;
    }
    if (p->role == ROLE_CACHE || p->role == ROLE_USERDATA || p->role == ROLE_SYSTEM) {
        p->flags |= PART_FLAG_WIPEABLE;
    }
}

bool fstab_parse_file(const char *path, bool is_twrp_flags) {
    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') continue;

        /* Tokenize whitespace */
        char *tok[8] = {0};
        int nt = 0;
        char *save = NULL;
        for (char *t = strtok_r(p, " \t\r\n", &save); t && nt < 8; t = strtok_r(NULL, " \t\r\n", &save)) {
            tok[nt++] = t;
        }
        if (nt < 3) continue;

        const char *mp = NULL;
        const char *fstype = NULL;
        const char *dev = NULL;
        const char *dev2 = NULL;
        const char *flags_tok = NULL;

        if (is_twrp_flags) {
            /* /mountpoint fstype device [device2] [flags=...] */
            mp = tok[0];
            fstype = tok[1];
            dev = tok[2];
            for (int i = 3; i < nt; i++) {
                if (strncmp(tok[i], "flags=", 6) == 0) flags_tok = tok[i];
                else if (!dev2 && tok[i][0] == '/') dev2 = tok[i];
            }
        } else {
            /* recovery.fstab: <src> <mnt_point> <type> <mnt_flags> <fs_mgr_flags> */
            dev = tok[0];
            mp = tok[1];
            fstype = tok[2];
            if (nt >= 5) flags_tok = tok[4];
        }

        if (!mp || mp[0] != '/') continue;
        /* Skip raw image mirror aliases like /system_image if /system already parsed unless needed */
        if (strcmp(mp, "/system_image") == 0) continue;

        char name[32];
        derive_name(mp, dev, name, sizeof(name));
        PartInfo *part = find_or_add(mp, name);
        if (!part) continue;

        snprintf(part->name, sizeof(part->name), "%s", name);
        snprintf(part->mountpoint, sizeof(part->mountpoint), "%s", mp);
        snprintf(part->fstype, sizeof(part->fstype), "%s", fstype);
        if (dev && dev[0] == '/') {
            snprintf(part->blk_dev, sizeof(part->blk_dev), "%s", dev);
        }
        if (dev2 && dev2[0] == '/') {
            snprintf(part->blk_dev2, sizeof(part->blk_dev2), "%s", dev2);
        }
        part->role = classify_role(part->name, part->mountpoint, part->blk_dev);
        apply_safety_and_flags(part, flags_tok);
    }

    fclose(f);
    return true;
}

static void probe_by_name_dir(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);

        if (strcasecmp(de->d_name, "BOOT") == 0 ||
            strcasecmp(de->d_name, "RECOVERY") == 0 ||
            strcasecmp(de->d_name, "USERDATA") == 0 ||
            strcasecmp(de->d_name, "SYSTEM") == 0 ||
            strcasecmp(de->d_name, "VENDOR") == 0 ||
            strcasecmp(de->d_name, "CACHE") == 0 ||
            strcasecmp(de->d_name, "EFS") == 0 ||
            strcasecmp(de->d_name, "SEC_EFS") == 0 ||
            strcasecmp(de->d_name, "RADIO") == 0) {
            char mp[64];
            if (strcasecmp(de->d_name, "USERDATA") == 0) snprintf(mp, sizeof(mp), "/data");
            else if (strcasecmp(de->d_name, "RADIO") == 0) snprintf(mp, sizeof(mp), "/modem");
            else {
                snprintf(mp, sizeof(mp), "/%s", de->d_name);
                for (char *c = mp + 1; *c; c++) *c = (char)tolower((unsigned char)*c);
            }
            PartInfo *p = find_or_add(mp, de->d_name);
            if (!p) continue;
            if (!p->name[0]) snprintf(p->name, sizeof(p->name), "%s", de->d_name);
            if (!p->mountpoint[0]) snprintf(p->mountpoint, sizeof(p->mountpoint), "%s", mp);
            if (!p->blk_dev[0]) snprintf(p->blk_dev, sizeof(p->blk_dev), "%s", full);
            if (!p->fstype[0]) {
                bool is_raw = (strcasecmp(de->d_name, "BOOT") == 0 ||
                               strcasecmp(de->d_name, "RECOVERY") == 0 ||
                               strcasecmp(de->d_name, "RADIO") == 0);
                snprintf(p->fstype, sizeof(p->fstype), "%s", is_raw ? "emmc" : "ext4");
            }
            p->role = classify_role(p->name, p->mountpoint, p->blk_dev);
            apply_safety_and_flags(p, NULL);
        }
    }
    closedir(d);
}

static void query_block_sizes(void) {
    for (int i = 0; i < g_n_parts; i++) {
        PartInfo *p = &g_parts[i];
        if (!p->blk_dev[0]) continue;
        int fd = open(p->blk_dev, O_RDONLY | O_CLOEXEC);
        if (fd < 0 && p->blk_dev2[0]) fd = open(p->blk_dev2, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        uint64_t sz = 0;
        if (ioctl(fd, BLKGETSIZE64, &sz) == 0) {
            p->size_bytes = sz;
        } else {
            struct stat st;
            if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                p->size_bytes = (uint64_t)st.st_size;
            }
        }
        close(fd);
    }
}

static void mkdir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void seed_mock_env(const char *mock_root) {
    char p[512];
    snprintf(p, sizeof(p), "%s/data/etc/ztos", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/data/home/zerone/.config/ztmetro", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/data/usr/local/bin", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/data/usr/lib/firmware", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/data/media/0/Download", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ROMs", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/ztos-mainline", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/lineage-21", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/rootfs", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/backups/20261210-2140", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/logs", mock_root); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/pstore", mock_root); mkdir_p(p);

    /* Sample ztOS config */
    snprintf(p, sizeof(p), "%s/data/etc/ztos/user.conf", mock_root);
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "ZTOS_USER=zerone\n"); fclose(f); }

    snprintf(p, sizeof(p), "%s/data/home/zerone/.config/ztmetro/config", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "w");
        if (f) { fprintf(f, "accent = cobalt\ntheme = dark\n"); fclose(f); }
    }

    /* Sample ztOS rootfs markers */
    snprintf(p, sizeof(p), "%s/data/usr/local/bin/ztmetro", mock_root);
    f = fopen(p, "w"); if (f) { fprintf(f, "#!/bin/sh\n"); fclose(f); }
    snprintf(p, sizeof(p), "%s/data/etc/os-release", mock_root);
    f = fopen(p, "w");
    if (f) { fprintf(f, "NAME=\"ztOS\"\nPRETTY_NAME=\"ztOS BETA-1.3 (Arch Linux ARM)\"\nVERSION=\"0.2.3\"\n"); fclose(f); }
    snprintf(p, sizeof(p), "%s/data/usr/lib/firmware/exynos8895_acpm_dvfs.fw", mock_root);
    f = fopen(p, "w"); if (f) { fprintf(f, "DVFS"); fclose(f); }

    /* Sample flashable files */
    snprintf(p, sizeof(p), "%s/external_sd/ROMs/ztos-dreamlte.zip", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "wb"); if (f) { fprintf(f, "PK\x03\x04MOCK_ZTOS_ZIP"); fclose(f); }
    }
    snprintf(p, sizeof(p), "%s/external_sd/ROMs/lineage-21.0-dreamlte.zip", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "wb"); if (f) { fprintf(f, "PK\x03\x04MOCK_ANDROID_ROM"); fclose(f); }
    }
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/rootfs/arch-arm64-plasma.img", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "wb"); if (f) { fprintf(f, "MOCK_ROOTFS_IMG"); fclose(f); }
    }

    /* Sample OS slots */
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/ztos-mainline/slot.ini", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "w");
        if (f) {
            fprintf(f, "name=ztos-mainline\nos=ztOS BETA-1.3\nkernel=Linux 7.3.0-ztos-dreamlte\ncreated=2026-12-10\nsha256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\nsize=29898752\n");
            fclose(f);
        }
        snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/ztos-mainline/boot.img", mock_root);
        f = fopen(p, "wb"); if (f) { fprintf(f, "ANDROID!MOCKBOOT"); fclose(f); }
    }
    snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/lineage-21/slot.ini", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "w");
        if (f) {
            fprintf(f, "name=lineage-21\nos=Android 14 (LineageOS 21)\nkernel=Linux 4.4.302-samsung\ncreated=2026-12-06\nsha256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\nsize=41943040\n");
            fclose(f);
        }
        snprintf(p, sizeof(p), "%s/external_sd/ztRecovery/slots/lineage-21/boot.img", mock_root);
        f = fopen(p, "wb"); if (f) { fprintf(f, "ANDROID!MOCKLINEAGE"); fclose(f); }
    }

    /* Sample pstore crash log */
    snprintf(p, sizeof(p), "%s/pstore/console-ramoops-0", mock_root);
    if (access(p, F_OK) != 0) {
        f = fopen(p, "w");
        if (f) {
            fprintf(f, "[    0.000000] Booting Linux on physical CPU 0x0000000100 [0x411fd032]\n"
                       "[    1.142881] exynos-ufshci 11120000.ufs: UFS link startup OK\n"
                       "[    2.408112] s6sy761 8-0048: touchscreen ready 1440x2960\n"
                       "[    3.019504] ztOS: systemd[1]: Reached target Graphical Interface.\n");
            fclose(f);
        }
    }

    /* Populate virtual partition list */
    static const struct {
        const char *name; const char *mp; const char *fs;
        PartRole role; uint32_t flags; uint64_t sz; bool mounted; bool ro;
    } mocks[] = {
        { "BOOT",        "/boot",        "emmc", ROLE_BOOT,        PART_FLAG_BACKUP | PART_FLAG_RAW_EMMC, 41943040ULL, false, false },
        { "RECOVERY",    "/recovery",    "emmc", ROLE_RECOVERY,    PART_FLAG_BACKUP | PART_FLAG_RAW_EMMC, 48234496ULL, false, false },
        { "USERDATA",    "/data",        "ext4", ROLE_USERDATA,    PART_FLAG_WIPEABLE, 56000000000ULL, true, false },
        { "SYSTEM",      "/system",      "ext4", ROLE_SYSTEM,      PART_FLAG_WIPEABLE, 4500000000ULL, false, true },
        { "VENDOR",      "/vendor",      "ext4", ROLE_VENDOR,      0, 800000000ULL, false, true },
        { "CACHE",       "/cache",       "ext4", ROLE_CACHE,       PART_FLAG_WIPEABLE, 600000000ULL, true, false },
        { "EFS",         "/efs",         "ext4", ROLE_EFS,         PART_FLAG_PROTECTED_RO | PART_FLAG_BACKUP, 20971520ULL, false, true },
        { "RADIO",       "/modem",       "emmc", ROLE_RADIO,       PART_FLAG_BACKUP | PART_FLAG_RAW_EMMC, 88000000ULL, false, false },
        { "external_sd", "/external_sd", "vfat", ROLE_EXTERNAL_SD, PART_FLAG_REMOVABLE, 64000000000ULL, true, false },
        { "usb-otg",     "/usb-otg",     "vfat", ROLE_USB_OTG,     PART_FLAG_REMOVABLE, 0ULL, false, false },
    };

    for (size_t i = 0; i < sizeof(mocks) / sizeof(mocks[0]); i++) {
        PartInfo *pt = &g_parts[g_n_parts++];
        snprintf(pt->name, sizeof(pt->name), "%s", mocks[i].name);
        snprintf(pt->mountpoint, sizeof(pt->mountpoint), "%s", mocks[i].mp);
        snprintf(pt->fstype, sizeof(pt->fstype), "%s", mocks[i].fs);
        snprintf(pt->blk_dev, sizeof(pt->blk_dev), "%s/dev/%s", mock_root, mocks[i].name);
        pt->role = mocks[i].role;
        pt->flags = mocks[i].flags;
        pt->size_bytes = mocks[i].sz;
        pt->mounted = mocks[i].mounted;
        pt->mount_ro = mocks[i].ro;
    }
}

void fstab_init(const char *mock_root) {
    fstab_clear();
    if (mock_root && mock_root[0]) {
        snprintf(g_mock_root, sizeof(g_mock_root), "%s", mock_root);
        seed_mock_env(mock_root);
        return;
    }
    g_mock_root[0] = '\0';
    fstab_parse_file("/etc/twrp.flags", true);
    fstab_parse_file("/etc/recovery.fstab", false);
    probe_by_name_dir("/dev/block/bootdevice/by-name");
    probe_by_name_dir("/dev/disk/by-partlabel");
    query_block_sizes();
    fstab_refresh_mounts();
}

int fstab_count(void) { return g_n_parts; }

const PartInfo *fstab_get(int idx) {
    if (idx < 0 || idx >= g_n_parts) return NULL;
    return &g_parts[idx];
}

const PartInfo *fstab_find_role(PartRole role) {
    for (int i = 0; i < g_n_parts; i++) {
        if (g_parts[i].role == role) return &g_parts[i];
    }
    return NULL;
}

const PartInfo *fstab_find_name(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_n_parts; i++) {
        if (strcasecmp(g_parts[i].name, name) == 0 ||
            strcmp(g_parts[i].mountpoint, name) == 0) {
            return &g_parts[i];
        }
    }
    return NULL;
}

bool fstab_is_writable(const PartInfo *p) {
    if (!p) return false;
    if (p->role == ROLE_EFS) return false;
    if (p->flags & PART_FLAG_PROTECTED_RO) return false;
    if (str_contains_ci(p->name, "efs") || str_contains_ci(p->mountpoint, "efs")) return false;
    return true;
}

void fstab_resolve_mount_path(const PartInfo *p, char *out, size_t cap) {
    if (!p) { out[0] = '\0'; return; }
    if (g_mock_root[0]) {
        snprintf(out, cap, "%s%s", g_mock_root, p->mountpoint);
    } else {
        snprintf(out, cap, "%s", p->mountpoint);
    }
}

void fstab_refresh_mounts(void) {
    if (g_mock_root[0]) return;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return;
    for (int i = 0; i < g_n_parts; i++) {
        g_parts[i].mounted = false;
        g_parts[i].mount_ro = false;
    }
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char dev[256], mp[256], fs[64], opts[256];
        if (sscanf(line, "%255s %255s %63s %255s", dev, mp, fs, opts) < 4) continue;
        for (int i = 0; i < g_n_parts; i++) {
            if (strcmp(g_parts[i].mountpoint, mp) == 0) {
                g_parts[i].mounted = true;
                g_parts[i].mount_ro = (strncmp(opts, "ro", 2) == 0 && (opts[2] == ',' || opts[2] == '\0'));
            }
        }
    }
    fclose(f);
}

bool fstab_mount(const PartInfo *p, bool ro) {
    if (!p || !p->mountpoint[0]) return false;
    if (p->role == ROLE_EFS) ro = true; /* Never mount EFS read-write */
    if (g_mock_root[0]) {
        for (int i = 0; i < g_n_parts; i++) {
            if (&g_parts[i] == p) {
                g_parts[i].mounted = true;
                g_parts[i].mount_ro = ro;
            }
        }
        return true;
    }
    if (p->flags & PART_FLAG_RAW_EMMC) return false;
    mkdir(p->mountpoint, 0755);
    unsigned long mflags = ro ? MS_RDONLY : 0;
    const char *devs[2] = { p->blk_dev, p->blk_dev2 };
    for (int d = 0; d < 2; d++) {
        if (!devs[d][0]) continue;
        if (mount(devs[d], p->mountpoint, p->fstype[0] ? p->fstype : "ext4", mflags,
                  ro && strcmp(p->fstype, "ext4") == 0 ? "noload" : NULL) == 0) {
            fstab_refresh_mounts();
            return true;
        }
        if (mount(devs[d], p->mountpoint, "vfat", mflags, NULL) == 0 ||
            mount(devs[d], p->mountpoint, "exfat", mflags, NULL) == 0 ||
            mount(devs[d], p->mountpoint, "erofs", MS_RDONLY, NULL) == 0) {
            fstab_refresh_mounts();
            return true;
        }
    }
    return false;
}

bool fstab_umount(const PartInfo *p) {
    if (!p || !p->mountpoint[0]) return false;
    if (g_mock_root[0]) {
        for (int i = 0; i < g_n_parts; i++) {
            if (&g_parts[i] == p) g_parts[i].mounted = false;
        }
        return true;
    }
    if (umount(p->mountpoint) == 0 || umount2(p->mountpoint, MNT_DETACH) == 0) {
        fstab_refresh_mounts();
        return true;
    }
    return errno == EINVAL;
}

void fstab_storage_root(char *out, size_t cap) {
    if (g_mock_root[0]) {
        snprintf(out, cap, "%s/external_sd", g_mock_root);
        return;
    }
    const PartInfo *sd = fstab_find_role(ROLE_EXTERNAL_SD);
    if (sd && (sd->mounted || fstab_mount(sd, false))) {
        snprintf(out, cap, "%s", sd->mountpoint);
        return;
    }
    const PartInfo *data = fstab_find_role(ROLE_USERDATA);
    if (data && (data->mounted || fstab_mount(data, false))) {
        struct stat st;
        if (stat("/data/media/0", &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(out, cap, "/data/media/0");
            return;
        }
        snprintf(out, cap, "/data");
        return;
    }
    snprintf(out, cap, "/tmp");
}
