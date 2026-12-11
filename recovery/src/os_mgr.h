// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_OS_MGR_H
#define ZTRECOVERY_OS_MGR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OS_MAX_SLOTS 16
#define OS_MAX_ROOTFS 16

typedef enum {
    OS_KIND_NONE = 0,
    OS_KIND_ZTOS,
    OS_KIND_ANDROID,
    OS_KIND_LINUX,
} OsKind;

typedef struct {
    OsKind primary_kind;
    char os_name[96];
    char os_version[64];
    char kernel_desc[96];
    bool has_ztos_on_data;
    bool has_android_on_sys;
    bool dvfs_fw_present;
    bool recovery_has_samsung_dvfs;
} OsProbeResult;

typedef struct {
    char name[48];
    char os_type[64];
    char kernel[64];
    char created[32];
    char sha256[65];
    char dir_path[384];
    uint64_t size_bytes;
} OsSlot;

typedef struct {
    char name[96];
    char path[384];
    uint64_t size_bytes;
} RootfsImg;

void os_mgr_probe(OsProbeResult *out);

bool os_mgr_parse_slot_ini(const char *path, OsSlot *out);
void os_mgr_format_slot_ini(const OsSlot *slot, char *buf, size_t cap);

int os_mgr_list_slots(OsSlot *out, int max_slots);
bool os_mgr_save_slot(const char *name);
bool os_mgr_switch_slot(const OsSlot *slot);
bool os_mgr_delete_slot(const OsSlot *slot);

int os_mgr_list_rootfs_imgs(RootfsImg *out, int max_imgs);

#endif /* ZTRECOVERY_OS_MGR_H */
