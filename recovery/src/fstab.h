// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_FSTAB_H
#define ZTRECOVERY_FSTAB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FSTAB_MAX_PARTS 32

typedef enum {
    ROLE_NONE = 0,
    ROLE_BOOT,
    ROLE_RECOVERY,
    ROLE_USERDATA,
    ROLE_SYSTEM,
    ROLE_VENDOR,
    ROLE_CACHE,
    ROLE_EFS,
    ROLE_RADIO,
    ROLE_MISC,
    ROLE_EXTERNAL_SD,
    ROLE_USB_OTG,
} PartRole;

enum {
    PART_FLAG_PROTECTED_RO = 1 << 0,
    PART_FLAG_BACKUP       = 1 << 1,
    PART_FLAG_REMOVABLE    = 1 << 2,
    PART_FLAG_WIPEABLE     = 1 << 3,
    PART_FLAG_RAW_EMMC     = 1 << 4,
};

typedef struct {
    char name[32];
    char mountpoint[128];
    char fstype[24];
    char blk_dev[256];
    char blk_dev2[256];
    PartRole role;
    uint32_t flags;
    uint64_t size_bytes;
    bool mounted;
    bool mount_ro;
} PartInfo;

void fstab_init(const char *mock_root);
void fstab_clear(void);

/* Parse a TWRP flags or Android recovery.fstab file into the partition list. */
bool fstab_parse_file(const char *path, bool is_twrp_flags);

int fstab_count(void);
const PartInfo *fstab_get(int idx);
const PartInfo *fstab_find_role(PartRole role);
const PartInfo *fstab_find_name(const char *name);

/* Hard safety check: ALWAYS false for EFS / PART_PROTECTED_RO partitions. */
bool fstab_is_writable(const PartInfo *p);

bool fstab_mount(const PartInfo *p, bool ro);
bool fstab_umount(const PartInfo *p);
void fstab_refresh_mounts(void);

/* Returns best writable storage root (e.g. /external_sd, /data/media/0, or mock root). */
void fstab_storage_root(char *out, size_t cap);

/* Resolves physical path for a mountpoint (respects simulator mock_root). */
void fstab_resolve_mount_path(const PartInfo *p, char *out, size_t cap);

#endif /* ZTRECOVERY_FSTAB_H */
