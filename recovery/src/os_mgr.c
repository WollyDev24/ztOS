// SPDX-License-Identifier: GPL-2.0-or-later
#include "os_mgr.h"
#include "backend.h"
#include "fstab.h"
#include "ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void trim_line(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = '\0';
}

static bool read_kv_file(const char *path, const char *key, char *val, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    size_t kl = strlen(key);
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        trim_line(line);
        if (strncmp(line, key, kl) == 0 && line[kl] == '=') {
            const char *v = line + kl + 1;
            size_t vl = strlen(v);
            if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') {
                v++;
                vl -= 2;
            }
            if (vl >= cap) vl = cap - 1;
            memcpy(val, v, vl);
            val[vl] = '\0';
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

static bool scan_file_for_bytes(const char *path, const char *needle, size_t max_scan) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t nl = strlen(needle);
    uint8_t *buf = malloc(65536);
    if (!buf) { close(fd); return false; }

    size_t scanned = 0;
    size_t carry = 0;
    bool hit = false;
    while (scanned < max_scan) {
        ssize_t n = read(fd, buf + carry, 65536 - carry);
        if (n <= 0) break;
        size_t total = carry + (size_t)n;
        for (size_t i = 0; i + nl <= total; i++) {
            if (memcmp(buf + i, needle, nl) == 0) {
                hit = true;
                break;
            }
        }
        if (hit) break;
        scanned += (size_t)n;
        if (total >= nl) {
            carry = nl - 1;
            memmove(buf, buf + total - carry, carry);
        } else {
            carry = total;
        }
    }
    free(buf);
    close(fd);
    return hit;
}

void os_mgr_probe(OsProbeResult *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->os_name, sizeof(out->os_name), "No OS detected");
    snprintf(out->kernel_desc, sizeof(out->kernel_desc), "Unknown kernel");

    const PartInfo *data = fstab_find_role(ROLE_USERDATA);
    const PartInfo *sys = fstab_find_role(ROLE_SYSTEM);
    const PartInfo *boot = fstab_find_role(ROLE_BOOT);

    if (backend_is_sim()) {
        out->primary_kind = OS_KIND_ZTOS;
        snprintf(out->os_name, sizeof(out->os_name), "ztOS BETA-1.3 (Arch Linux ARM)");
        snprintf(out->os_version, sizeof(out->os_version), "0.2.3");
        snprintf(out->kernel_desc, sizeof(out->kernel_desc), "Mainline Linux 7.3.0-ztos-dreamlte");
        out->has_ztos_on_data = true;
        out->dvfs_fw_present = true;
        out->recovery_has_samsung_dvfs = true;
        return;
    }

    if (data) {
        bool was_mounted = data->mounted;
        if (was_mounted || fstab_mount(data, true)) {
            char data_root[256];
            fstab_resolve_mount_path(data, data_root, sizeof(data_root));
            char p[384];
            snprintf(p, sizeof(p), "%s/usr/local/bin/ztmetro", data_root);
            if (access(p, X_OK) == 0 || access(p, F_OK) == 0) {
                out->has_ztos_on_data = true;
                out->primary_kind = OS_KIND_ZTOS;
                snprintf(out->os_name, sizeof(out->os_name), "ztOS (Arch Linux ARM)");
                snprintf(p, sizeof(p), "%s/etc/os-release", data_root);
                read_kv_file(p, "PRETTY_NAME", out->os_name, sizeof(out->os_name));
                read_kv_file(p, "VERSION", out->os_version, sizeof(out->os_version));
                snprintf(p, sizeof(p), "%s/usr/lib/firmware/exynos8895_acpm_dvfs.fw", data_root);
                out->dvfs_fw_present = (access(p, R_OK) == 0);
            } else {
                snprintf(p, sizeof(p), "%s/etc/os-release", data_root);
                if (read_kv_file(p, "PRETTY_NAME", out->os_name, sizeof(out->os_name))) {
                    out->primary_kind = OS_KIND_LINUX;
                    read_kv_file(p, "VERSION_ID", out->os_version, sizeof(out->os_version));
                }
            }
            if (!was_mounted) fstab_umount(data);
        }
    }

    if (sys) {
        bool was_mounted = sys->mounted;
        if (was_mounted || fstab_mount(sys, true)) {
            char sys_root[256], p[384];
            fstab_resolve_mount_path(sys, sys_root, sizeof(sys_root));
            snprintf(p, sizeof(p), "%s/system/build.prop", sys_root);
            if (access(p, R_OK) != 0) snprintf(p, sizeof(p), "%s/build.prop", sys_root);
            char disp[96] = {0}, rel[32] = {0};
            if (read_kv_file(p, "ro.build.display.id", disp, sizeof(disp)) ||
                read_kv_file(p, "ro.lineage.version", disp, sizeof(disp))) {
                out->has_android_on_sys = true;
                read_kv_file(p, "ro.build.version.release", rel, sizeof(rel));
                if (out->primary_kind == OS_KIND_NONE) {
                    out->primary_kind = OS_KIND_ANDROID;
                    snprintf(out->os_name, sizeof(out->os_name), "%s", disp[0] ? disp : "Android");
                    snprintf(out->os_version, sizeof(out->os_version), "%s", rel);
                }
            }
            if (!was_mounted) fstab_umount(sys);
        }
    }

    if (boot && boot->blk_dev[0]) {
        if (scan_file_for_bytes(boot->blk_dev, "ztos", 16 * 1024 * 1024)) {
            snprintf(out->kernel_desc, sizeof(out->kernel_desc), "ztOS Mainline Linux Kernel");
        } else if (scan_file_for_bytes(boot->blk_dev, "Linux version 4.4", 24 * 1024 * 1024)) {
            snprintf(out->kernel_desc, sizeof(out->kernel_desc), "Samsung / Android 4.4 Kernel");
        } else if (scan_file_for_bytes(boot->blk_dev, "Linux version ", 24 * 1024 * 1024)) {
            snprintf(out->kernel_desc, sizeof(out->kernel_desc), "Custom Linux / Android Kernel");
        }
    }

    const PartInfo *rec = fstab_find_role(ROLE_RECOVERY);
    if (rec && rec->blk_dev[0]) {
        out->recovery_has_samsung_dvfs =
            scan_file_for_bytes(rec->blk_dev, "exynos8895_acpm_dvfs", 32 * 1024 * 1024);
    }
}

bool os_mgr_parse_slot_ini(const char *path, OsSlot *out) {
    if (!path || !out) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    memset(out, 0, sizeof(*out));
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        trim_line(line);
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "name") == 0) snprintf(out->name, sizeof(out->name), "%s", v);
        else if (strcmp(k, "os") == 0) snprintf(out->os_type, sizeof(out->os_type), "%s", v);
        else if (strcmp(k, "kernel") == 0) snprintf(out->kernel, sizeof(out->kernel), "%s", v);
        else if (strcmp(k, "created") == 0) snprintf(out->created, sizeof(out->created), "%s", v);
        else if (strcmp(k, "sha256") == 0) snprintf(out->sha256, sizeof(out->sha256), "%s", v);
        else if (strcmp(k, "size") == 0) out->size_bytes = strtoull(v, NULL, 10);
    }
    fclose(f);
    return out->name[0] != '\0';
}

void os_mgr_format_slot_ini(const OsSlot *slot, char *buf, size_t cap) {
    snprintf(buf, cap,
             "name=%s\nos=%s\nkernel=%s\ncreated=%s\nsha256=%s\nsize=%llu\n",
             slot->name, slot->os_type, slot->kernel, slot->created, slot->sha256,
             (unsigned long long)slot->size_bytes);
}

int os_mgr_list_slots(OsSlot *out, int max_slots) {
    if (!out || max_slots <= 0) return 0;
    char root[256], slots_dir[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(slots_dir, sizeof(slots_dir), "%s/ztRecovery/slots", root);

    DIR *d = opendir(slots_dir);
    if (!d) return 0;

    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < max_slots) {
        if (de->d_name[0] == '.') continue;
        char ini[512];
        snprintf(ini, sizeof(ini), "%s/%s/slot.ini", slots_dir, de->d_name);
        if (os_mgr_parse_slot_ini(ini, &out[n])) {
            snprintf(out[n].dir_path, sizeof(out[n].dir_path), "%s/%s", slots_dir, de->d_name);
            n++;
        }
    }
    closedir(d);
    return n;
}

bool os_mgr_save_slot(const char *name) {
    if (!name || !name[0]) return false;
    char clean[48] = {0};
    int ci = 0;
    for (int i = 0; name[i] && ci < 46; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            clean[ci++] = c;
        } else if (c == ' ') {
            clean[ci++] = '-';
        }
    }
    if (!clean[0]) snprintf(clean, sizeof(clean), "slot");

    char root[256], sdir[384], boot_img[420], ini_path[420];
    fstab_storage_root(root, sizeof(root));
    snprintf(sdir, sizeof(sdir), "%s/ztRecovery/slots/%s", root, clean);
    char mkcmd[480];
    snprintf(mkcmd, sizeof(mkcmd), "mkdir -p \"%s\"", sdir);
    if (system(mkcmd) != 0) {}

    snprintf(boot_img, sizeof(boot_img), "%s/boot.img", sdir);
    uint64_t sz = 0;
    const PartInfo *boot = fstab_find_role(ROLE_BOOT);

    if (backend_is_sim()) {
        FILE *mf = fopen(boot_img, "wb");
        if (!mf) return false;
        fprintf(mf, "ANDROID!SIMULATED_SLOT_%s", clean);
        sz = (uint64_t)ftell(mf);
        fclose(mf);
    } else {
        if (!boot || !boot->blk_dev[0]) return false;
        int in_fd = open(boot->blk_dev, O_RDONLY | O_CLOEXEC);
        int out_fd = open(boot_img, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (in_fd < 0 || out_fd < 0) {
            if (in_fd >= 0) close(in_fd);
            if (out_fd >= 0) close(out_fd);
            return false;
        }
        uint8_t *buf = malloc(1024 * 1024);
        ssize_t nr;
        while (buf && (nr = read(in_fd, buf, 1024 * 1024)) > 0) {
            if (write(out_fd, buf, (size_t)nr) != nr) break;
            sz += (uint64_t)nr;
        }
        free(buf);
        close(in_fd);
        close(out_fd);
    }

    OsProbeResult probe;
    os_mgr_probe(&probe);

    OsSlot slot;
    memset(&slot, 0, sizeof(slot));
    snprintf(slot.name, sizeof(slot.name), "%s", clean);
    snprintf(slot.os_type, sizeof(slot.os_type), "%s", probe.os_name);
    snprintf(slot.kernel, sizeof(slot.kernel), "%s", probe.kernel_desc);
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    snprintf(slot.created, sizeof(slot.created), "%04d-%02d-%02d",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
    ops_sha256_file(boot_img, 0, slot.sha256);
    slot.size_bytes = sz;

    snprintf(ini_path, sizeof(ini_path), "%s/slot.ini", sdir);
    FILE *f = fopen(ini_path, "w");
    if (!f) return false;
    char formatted[512];
    os_mgr_format_slot_ini(&slot, formatted, sizeof(formatted));
    fputs(formatted, f);
    fclose(f);
    return true;
}

bool os_mgr_switch_slot(const OsSlot *slot) {
    if (!slot || !slot->dir_path[0]) return false;
    const PartInfo *boot = fstab_find_role(ROLE_BOOT);
    if (!boot) return false;

    char boot_img[440];
    snprintf(boot_img, sizeof(boot_img), "%s/boot.img", slot->dir_path);

    if (!backend_is_sim() && slot->sha256[0]) {
        char actual[65] = {0};
        if (!ops_sha256_file(boot_img, 0, actual) || strcmp(actual, slot->sha256) != 0) {
            ops_reset_log("slot integrity error");
            ops_logf("ERROR: %s/boot.img SHA-256 mismatch!", slot->name);
            return false;
        }
    }
    return ops_start_flash_img(boot_img, boot);
}

bool os_mgr_delete_slot(const OsSlot *slot) {
    if (!slot || !slot->dir_path[0]) return false;
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", slot->dir_path);
    return system(cmd) == 0;
}

static void scan_img_dir(const char *dir_path, RootfsImg *out, int *n, int max_imgs) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && *n < max_imgs) {
        if (de->d_name[0] == '.') continue;
        size_t nl = strlen(de->d_name);
        if (nl < 4 || strcasecmp(de->d_name + nl - 4, ".img") != 0) continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out[*n].name, sizeof(out[*n].name), "%s", de->d_name);
            snprintf(out[*n].path, sizeof(out[*n].path), "%s", full);
            out[*n].size_bytes = (uint64_t)st.st_size;
            (*n)++;
        }
    }
    closedir(d);
}

int os_mgr_list_rootfs_imgs(RootfsImg *out, int max_imgs) {
    if (!out || max_imgs <= 0) return 0;
    int n = 0;
    char root[256], rdir[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(rdir, sizeof(rdir), "%s/ztRecovery/rootfs", root);
    scan_img_dir(rdir, out, &n, max_imgs);
    if (n < max_imgs) scan_img_dir(root, out, &n, max_imgs);
    return n;
}
