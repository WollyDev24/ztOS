// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_OPS_H
#define ZTRECOVERY_OPS_H

#include "fstab.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OPS_MAX_LOG_LINES 1024
#define OPS_LINE_LEN      256

typedef enum {
    ZIP_UNKNOWN = 0,
    ZIP_ZTOS_INSTALLER,
    ZIP_ANDROID_ROM,
} ZipKind;

typedef enum {
    ZTOS_MODE_AUTO = 0,
    ZTOS_MODE_UPDATE,
    ZTOS_MODE_CLEAN,
} ZtFlashMode;

typedef struct {
    ZipKind kind;
    bool has_update_binary;
    bool has_update_tar;
    bool has_root_img;
    bool has_boot_img;
    bool has_system_img_or_dat;
    uint64_t file_size;
} ZipInfo;

typedef enum {
    WIPE_CACHE_DALVIK = 0,
    WIPE_FACTORY_RESET,
    WIPE_FORMAT_USERDATA,
    WIPE_SYSTEM,
} WipeKind;

typedef struct {
    bool running;
    bool done;
    int exit_code;
    bool can_reboot;
    char title[96];
    char status_line[160];
    float progress; /* < 0 => indeterminate, 0..1 => determinate */
    char lines[OPS_MAX_LOG_LINES][OPS_LINE_LEN];
    int n_lines;
    int total_lines_written;
} OpSnapshot;

void ops_init(void);
void ops_shutdown(void);

bool ops_is_running(void);
void ops_snapshot(OpSnapshot *out);
void ops_reset_log(const char *title);
void ops_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ops_set_progress(float p, const char *status);
void ops_parse_outfd_line(const char *line);

/* Self-contained SHA-256 helpers */
void ops_sha256_buf(const void *data, size_t len, char out_hex[65]);
bool ops_sha256_file(const char *path, uint64_t max_bytes, char out_hex[65]);

/* Zip classification via central directory or filename fallback */
bool ops_inspect_zip(const char *zip_path, ZipInfo *out);

/* Async operations (spawn background worker thread) */
bool ops_start_flash_zip(const char *zip_path, ZtFlashMode mode);
bool ops_start_flash_img(const char *img_path, const PartInfo *part);
bool ops_start_sideload(void);
bool ops_start_wipe(WipeKind kind);
bool ops_start_backup(uint32_t role_mask);
bool ops_start_restore(const char *backup_dir, uint32_t role_mask);
bool ops_start_command(const char *title, const char *cmd);

#endif /* ZTRECOVERY_OPS_H */
