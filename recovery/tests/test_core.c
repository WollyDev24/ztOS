// SPDX-License-Identifier: GPL-2.0-or-later
#include "../src/backend.h"
#include "../src/fstab.h"
#include "../src/metro.h"
#include "../src/ops.h"
#include "../src/os_mgr.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_sha256(void) {
    char hex[65] = {0};
    ops_sha256_buf("", 0, hex);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    ops_sha256_buf("abc", 3, hex);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    printf("[PASS] test_sha256\n");
}

static void test_fstab_and_efs_lock(void) {
    const char *twrp_flags = "/tmp/zt_test_twrp.flags";
    FILE *f = fopen(twrp_flags, "w");
    assert(f != NULL);
    fprintf(f,
            "/boot emmc /dev/block/platform/11120000.ufs/by-name/BOOT\n"
            "/recovery emmc /dev/block/platform/11120000.ufs/by-name/RECOVERY flags=backup=1\n"
            "/system ext4 /dev/block/platform/11120000.ufs/by-name/SYSTEM flags=display=\"System\"\n"
            "/data ext4 /dev/block/platform/11120000.ufs/by-name/USERDATA flags=encryptable=footer\n"
            "/efs ext4 /dev/block/platform/11120000.ufs/by-name/EFS flags=backup=1;display=\"EFS\"\n"
            "/sec_efs ext4 /dev/block/platform/11120000.ufs/by-name/SEC_EFS flags=backup=1\n"
            "/external_sd vfat /dev/block/mmcblk0p1 /dev/block/mmcblk0 flags=removable\n");
    fclose(f);

    fstab_clear();
    assert(fstab_parse_file(twrp_flags, true));

    const PartInfo *boot = fstab_find_role(ROLE_BOOT);
    const PartInfo *data = fstab_find_role(ROLE_USERDATA);
    const PartInfo *efs  = fstab_find_role(ROLE_EFS);
    const PartInfo *sec_efs = fstab_find_name("/sec_efs");
    assert(boot != NULL && fstab_is_writable(boot));
    assert(data != NULL && fstab_is_writable(data));
    assert(efs != NULL);
    assert(!fstab_is_writable(efs));
    assert((efs->flags & PART_FLAG_PROTECTED_RO) != 0);
    assert(sec_efs != NULL);
    assert(!fstab_is_writable(sec_efs));

    /* ops_start_flash_img must also refuse writing EFS */
    assert(!ops_start_flash_img("/tmp/nonexistent.img", efs));

    unlink(twrp_flags);
    printf("[PASS] test_fstab_and_efs_lock\n");
}

static void test_outfd_parser(void) {
    ops_reset_log("test");
    ops_parse_outfd_line("ui_print Flashing ztOS root.img...");
    ops_parse_outfd_line("set_progress 0.42");
    OpSnapshot snap;
    ops_snapshot(&snap);
    assert(snap.n_lines == 1);
    assert(strcmp(snap.lines[0], "Flashing ztOS root.img...") == 0);
    assert(snap.progress > 0.41f && snap.progress < 0.43f);

    ops_parse_outfd_line("progress 0.85 10");
    ops_snapshot(&snap);
    assert(snap.progress > 0.84f && snap.progress < 0.86f);
    printf("[PASS] test_outfd_parser\n");
}

static void test_theme_accent_parser(void) {
    uint32_t rgb = 0;
    assert(metro_parse_accent_str("cobalt", &rgb) && rgb == 0x0050EFu);
    assert(metro_parse_accent_str("MAGENTA", &rgb) && rgb == 0xD80073u);
    assert(metro_parse_accent_str("#1ba1e2", &rgb) && rgb == 0x1BA1E2u);
    assert(!metro_parse_accent_str("notacolor", &rgb));

    const char *uconf = "/tmp/zt_test_user.conf";
    const char *mconf = "/tmp/zt_test_metro.conf";
    FILE *uf = fopen(uconf, "w");
    fprintf(uf, "ZTOS_USER='zerone'\n");
    fclose(uf);

    FILE *mf = fopen(mconf, "w");
    fprintf(mf, "accent = emerald\ntheme = light\n");
    fclose(mf);

    metro_init(360, 640);
    metro_load_theme_from_file(uconf, mconf);
    assert(strcmp(g_metro.theme.user_name, "zerone") == 0);
    assert(g_metro.theme.accent == 0x008A00u);
    assert(g_metro.theme.mode == METRO_LIGHT);
    assert(g_metro.bg == 0xFFFFFFFFu);

    metro_shutdown();
    unlink(uconf);
    unlink(mconf);
    printf("[PASS] test_theme_accent_parser\n");
}

static void test_slot_ini_roundtrip(void) {
    OsSlot in = {0}, out = {0};
    snprintf(in.name, sizeof(in.name), "ztos-7.3");
    snprintf(in.os_type, sizeof(in.os_type), "ztOS BETA-1.3");
    snprintf(in.kernel, sizeof(in.kernel), "Linux 7.3.0-ztos-dreamlte");
    snprintf(in.created, sizeof(in.created), "2026-12-11");
    snprintf(in.sha256, sizeof(in.sha256), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    in.size_bytes = 29898752ULL;

    char buf[512];
    os_mgr_format_slot_ini(&in, buf, sizeof(buf));
    const char *path = "/tmp/zt_test_slot.ini";
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(buf, f);
    fclose(f);

    assert(os_mgr_parse_slot_ini(path, &out));
    assert(strcmp(out.name, in.name) == 0);
    assert(strcmp(out.os_type, in.os_type) == 0);
    assert(strcmp(out.kernel, in.kernel) == 0);
    assert(strcmp(out.created, in.created) == 0);
    assert(strcmp(out.sha256, in.sha256) == 0);
    assert(out.size_bytes == in.size_bytes);
    unlink(path);
    printf("[PASS] test_slot_ini_roundtrip\n");
}

int main(void) {
    ops_init();
    test_sha256();
    test_fstab_and_efs_lock();
    test_outfd_parser();
    test_theme_accent_parser();
    test_slot_ini_roundtrip();
    ops_shutdown();
    printf("All ztRecovery unit tests passed!\n");
    return 0;
}
