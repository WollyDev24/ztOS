// SPDX-License-Identifier: GPL-2.0-or-later
#include "rescue.h"
#include "backend.h"
#include "ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char g_term_lines[RESCUE_TERM_MAX_LINES][RESCUE_TERM_LINE_LEN];
static int g_term_n = 0;

void rescue_term_init(void) {
    g_term_n = 0;
    snprintf(g_term_lines[g_term_n++], RESCUE_TERM_LINE_LEN, "ztRecovery shell ready. Toggle 'chroot /data' for ztOS/Linux maintenance.");
}

void rescue_term_clear(void) {
    g_term_n = 0;
}

static void term_push(const char *s) {
    if (!s) return;
    if (g_term_n >= RESCUE_TERM_MAX_LINES) {
        memmove(g_term_lines[0], g_term_lines[1], (RESCUE_TERM_MAX_LINES - 1) * RESCUE_TERM_LINE_LEN);
        g_term_n = RESCUE_TERM_MAX_LINES - 1;
    }
    snprintf(g_term_lines[g_term_n++], RESCUE_TERM_LINE_LEN, "%s", s);
}

int rescue_term_line_count(void) { return g_term_n; }
const char *rescue_term_line(int idx) {
    if (idx < 0 || idx >= g_term_n) return "";
    return g_term_lines[idx];
}

void rescue_term_exec(const char *cmd, bool use_chroot) {
    if (!cmd || !cmd[0]) return;
    char prompt[200];
    snprintf(prompt, sizeof(prompt), "%s# %s", use_chroot ? "(ztos) " : "", cmd);
    term_push(prompt);

    if (strcmp(cmd, "clear") == 0) {
        rescue_term_clear();
        return;
    }

    if (backend_is_sim()) {
        if (strcmp(cmd, "uname -a") == 0) {
            term_push("Linux ztOS-dreamlte 7.3.0-ztos-dreamlte #1 SMP PREEMPT aarch64 GNU/Linux");
        } else if (strcmp(cmd, "df -h") == 0) {
            term_push("Filesystem      Size  Used Avail Use% Mounted on");
            term_push("/dev/sda18       52G  4.2G   47G   9% /data");
            term_push("/dev/mmcblk0p1   59G   11G   48G  19% /external_sd");
        } else if (strcmp(cmd, "ls /sys/fs/pstore") == 0) {
            term_push("console-ramoops-0");
        } else {
            term_push("[sim] command executed OK");
        }
        return;
    }

    if (use_chroot) {
        const PartInfo *data = fstab_find_role(ROLE_USERDATA);
        if (!data) {
            term_push("ERROR: USERDATA partition not found");
            return;
        }
        mkdir("/mnt/ztos", 0755);
        fstab_umount(data);
        if (mount(data->blk_dev, "/mnt/ztos", "ext4", 0, NULL) != 0) {
            term_push("ERROR: failed mounting USERDATA at /mnt/ztos");
            return;
        }
        mount("proc", "/mnt/ztos/proc", "proc", 0, NULL);
        mount("sysfs", "/mnt/ztos/sys", "sysfs", 0, NULL);
        mount("/dev", "/mnt/ztos/dev", NULL, MS_BIND, NULL);
        mount("/dev/pts", "/mnt/ztos/dev/pts", NULL, MS_BIND, NULL);

        char full[512];
        snprintf(full, sizeof(full), "chroot /mnt/ztos /bin/sh -c \"%s\" 2>&1", cmd);
        FILE *fp = popen(full, "r");
        if (fp) {
            char line[256];
            while (fgets(line, sizeof(line), fp)) {
                size_t l = strlen(line);
                while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
                term_push(line);
            }
            pclose(fp);
        }
        umount2("/mnt/ztos/dev/pts", MNT_DETACH);
        umount2("/mnt/ztos/dev", MNT_DETACH);
        umount2("/mnt/ztos/sys", MNT_DETACH);
        umount2("/mnt/ztos/proc", MNT_DETACH);
        umount2("/mnt/ztos", MNT_DETACH);
        return;
    }

    char full[512];
    snprintf(full, sizeof(full), "%s 2>&1", cmd);
    FILE *fp = popen(full, "r");
    if (!fp) {
        term_push("ERROR: popen failed");
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        term_push(line);
    }
    pclose(fp);
}

int rescue_list_logs(LogSource *out, int max_logs) {
    if (!out || max_logs <= 0) return 0;
    int n = 0;

    const char *pstore_dir = "/sys/fs/pstore";
    char sim_pstore[512];
    if (backend_is_sim() && backend_mock_root()) {
        snprintf(sim_pstore, sizeof(sim_pstore), "%s/pstore", backend_mock_root());
        pstore_dir = sim_pstore;
    } else {
        mkdir("/sys/fs/pstore", 0755);
        mount("pstore", "/sys/fs/pstore", "pstore", 0, NULL);
    }

    DIR *d = opendir(pstore_dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && n < max_logs) {
            if (de->d_name[0] == '.') continue;
            snprintf(out[n].label, sizeof(out[n].label), "pstore: %s", de->d_name);
            snprintf(out[n].path, sizeof(out[n].path), "%s/%s", pstore_dir, de->d_name);
            out[n].is_dmesg = false;
            n++;
        }
        closedir(d);
    }

    if (n < max_logs && access("/proc/last_kmsg", R_OK) == 0) {
        snprintf(out[n].label, sizeof(out[n].label), "last_kmsg");
        snprintf(out[n].path, sizeof(out[n].path), "/proc/last_kmsg");
        out[n].is_dmesg = false;
        n++;
    }
    if (n < max_logs && access("/tmp/ztrecovery.log", R_OK) == 0) {
        snprintf(out[n].label, sizeof(out[n].label), "ztrecovery.log");
        snprintf(out[n].path, sizeof(out[n].path), "/tmp/ztrecovery.log");
        out[n].is_dmesg = false;
        n++;
    }
    if (n < max_logs) {
        snprintf(out[n].label, sizeof(out[n].label), "live kernel dmesg");
        snprintf(out[n].path, sizeof(out[n].path), "dmesg");
        out[n].is_dmesg = true;
        n++;
    }
    return n;
}

bool rescue_read_log(const LogSource *src, char *buf, size_t cap) {
    if (!src || !buf || cap == 0) return false;
    buf[0] = '\0';
    if (src->is_dmesg) {
        if (backend_is_sim()) {
            snprintf(buf, cap,
                     "[    0.000000] Booting ztRecovery simulator\n"
                     "[    0.120042] fb0: 450x925 ARGB8888 Metro OLED\n"
                     "[    0.250000] fstab: EFS write protection active\n");
            return true;
        }
        FILE *fp = popen("dmesg | tail -n 120", "r");
        if (!fp) return false;
        size_t pos = 0;
        while (pos + 1 < cap) {
            size_t r = fread(buf + pos, 1, cap - 1 - pos, fp);
            if (r == 0) break;
            pos += r;
        }
        buf[pos] = '\0';
        pclose(fp);
        return true;
    }

    FILE *f = fopen(src->path, "rb");
    if (!f) return false;
    size_t r = fread(buf, 1, cap - 1, f);
    buf[r] = '\0';
    fclose(f);
    return true;
}

bool rescue_export_log(const LogSource *src, char *out_path, size_t cap) {
    if (!src) return false;
    char root[256], ldir[320];
    fstab_storage_root(root, sizeof(root));
    snprintf(ldir, sizeof(ldir), "%s/ztRecovery/logs", root);
    char mk[360];
    snprintf(mk, sizeof(mk), "mkdir -p \"%s\"", ldir);
    if (system(mk) != 0) {}

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char dst[420];
    snprintf(dst, sizeof(dst), "%s/log-%04d%02d%02d-%02d%02d%02d.txt",
             ldir, tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);

    char *buf = malloc(128 * 1024);
    if (!buf) return false;
    bool ok = rescue_read_log(src, buf, 128 * 1024);
    if (ok) {
        FILE *f = fopen(dst, "w");
        if (f) {
            fputs(buf, f);
            fclose(f);
            if (out_path) snprintf(out_path, cap, "%s", dst);
        } else {
            ok = false;
        }
    }
    free(buf);
    return ok;
}

bool rescue_run_fsck(const PartInfo *part) {
    if (!part || !fstab_is_writable(part)) return false;
    if (backend_is_sim()) {
        return ops_start_command("fsck repair", "e2fsck -fy (simulated)");
    }
    fstab_umount(part);
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "/system/bin/e2fsck -fy %s 2>&1", part->blk_dev);
    return ops_start_command("e2fsck repair", cmd);
}

static bool write_sysfs(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return n > 0;
}

bool rescue_usb_mode(UsbMode mode, char *msg, size_t msg_cap) {
    if (backend_is_sim()) {
        const char *m = mode == USB_ADB ? "USB mode set to ADB" :
                        mode == USB_MTP_ADB ? "USB mode set to MTP + ADB" :
                        "USB mode set to RNDIS (172.16.42.1)";
        snprintf(msg, msg_cap, "%s (simulated)", m);
        return true;
    }

    if (mode == USB_ADB) {
        (void)system("setprop sys.usb.config adb");
        snprintf(msg, msg_cap, "USB gadget switched to ADB");
        return true;
    } else if (mode == USB_MTP_ADB) {
        (void)system("setprop sys.usb.config mtp,adb");
        snprintf(msg, msg_cap, "USB gadget switched to MTP + ADB");
        return true;
    }

    /* USB RNDIS via configfs g1 */
    const char *rndis_dir = "/sys/kernel/config/usb_gadget/g1/functions/rndis.usb0";
    if (mkdir(rndis_dir, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, msg_cap, "Kernel lacks CONFIG_USB_CONFIGFS_RNDIS (%s)", strerror(errno));
        return false;
    }
    write_sysfs("/sys/kernel/config/usb_gadget/g1/UDC", "");
    (void)symlink(rndis_dir, "/sys/kernel/config/usb_gadget/g1/configs/c.1/rndis.usb0");
    write_sysfs("/sys/kernel/config/usb_gadget/g1/idVendor", "0x18D1");
    write_sysfs("/sys/kernel/config/usb_gadget/g1/idProduct", "0x4EE3");
    write_sysfs("/sys/kernel/config/usb_gadget/g1/UDC", "10c00000.dwc3");
    (void)system("ip addr add 172.16.42.1/24 dev rndis0 2>/dev/null; ip link set rndis0 up 2>/dev/null");
    snprintf(msg, msg_cap, "USB-RNDIS active on 172.16.42.1/24");
    return true;
}

void rescue_reboot(RebootTarget target) {
    if (backend_is_sim()) {
        exit(0);
    }
    sync();
    switch (target) {
    case REBOOT_SYSTEM:
        (void)system("/system/bin/reboot");
        reboot(RB_AUTOBOOT);
        break;
    case REBOOT_RECOVERY:
        (void)system("/system/bin/reboot recovery");
        break;
    case REBOOT_DOWNLOAD:
        (void)system("/system/bin/reboot download");
        break;
    case REBOOT_BOOTLOADER:
        (void)system("/system/bin/reboot bootloader");
        break;
    case REBOOT_POWEROFF:
        (void)system("/system/bin/reboot -p");
        reboot(RB_POWER_OFF);
        break;
    }
}

bool rescue_has_classic_twrp(void) {
    if (backend_is_sim()) return true;
    return access("/system/bin/twrp-recovery", X_OK) == 0 ||
           access("/sbin/twrp-recovery", X_OK) == 0;
}

bool rescue_launch_classic_twrp(char *err, size_t err_cap) {
    if (backend_is_sim()) {
        snprintf(err, err_cap, "Classic TWRP fallback is device-only (/system/bin/twrp-recovery).");
        return false;
    }
    const char *bin = NULL;
    if (access("/system/bin/twrp-recovery", X_OK) == 0) bin = "/system/bin/twrp-recovery";
    else if (access("/sbin/twrp-recovery", X_OK) == 0) bin = "/sbin/twrp-recovery";
    if (!bin) {
        snprintf(err, err_cap, "twrp-recovery binary not found in ramdisk.");
        return false;
    }

    backend_release_for_exec();
    execl(bin, "recovery", (char *)NULL);
    snprintf(err, err_cap, "execl(%s) failed: %s", bin, strerror(errno));
    return false;
}
