// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTRECOVERY_RESCUE_H
#define ZTRECOVERY_RESCUE_H

#include "fstab.h"
#include <stdbool.h>
#include <stddef.h>

#define RESCUE_MAX_LOGS 24
#define RESCUE_TERM_MAX_LINES 256
#define RESCUE_TERM_LINE_LEN  180

typedef struct {
    char label[64];
    char path[384];
    bool is_dmesg;
} LogSource;

typedef enum {
    USB_ADB = 0,
    USB_MTP_ADB,
    USB_RNDIS,
} UsbMode;

typedef enum {
    REBOOT_SYSTEM = 0,
    REBOOT_RECOVERY,
    REBOOT_DOWNLOAD,
    REBOOT_BOOTLOADER,
    REBOOT_POWEROFF,
} RebootTarget;

int rescue_list_logs(LogSource *out, int max_logs);
bool rescue_read_log(const LogSource *src, char *buf, size_t cap);
bool rescue_export_log(const LogSource *src, char *out_path, size_t cap);

bool rescue_run_fsck(const PartInfo *part);

void rescue_term_init(void);
void rescue_term_clear(void);
void rescue_term_exec(const char *cmd, bool use_chroot);
int rescue_term_line_count(void);
const char *rescue_term_line(int idx);

bool rescue_usb_mode(UsbMode mode, char *msg, size_t msg_cap);
void rescue_reboot(RebootTarget target);

bool rescue_has_classic_twrp(void);
bool rescue_launch_classic_twrp(char *err, size_t err_cap);

#endif /* ZTRECOVERY_RESCUE_H */
