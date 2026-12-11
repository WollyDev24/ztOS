// SPDX-License-Identifier: GPL-2.0-or-later
#include "ops.h"
#include "backend.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static struct {
    pthread_mutex_t mu;
    OpSnapshot st;
    pthread_t worker;
    bool has_worker;
    FILE *log_file;
} g_ops;

void ops_init(void) {
    pthread_mutex_init(&g_ops.mu, NULL);
    memset(&g_ops.st, 0, sizeof(g_ops.st));
    g_ops.st.progress = -1.0f;
}

void ops_shutdown(void) {
    if (g_ops.has_worker) {
        pthread_join(g_ops.worker, NULL);
        g_ops.has_worker = false;
    }
    if (g_ops.log_file) {
        fclose(g_ops.log_file);
        g_ops.log_file = NULL;
    }
    pthread_mutex_destroy(&g_ops.mu);
}

bool ops_is_running(void) {
    pthread_mutex_lock(&g_ops.mu);
    bool r = g_ops.st.running;
    pthread_mutex_unlock(&g_ops.mu);
    return r;
}

void ops_snapshot(OpSnapshot *out) {
    if (!out) return;
    pthread_mutex_lock(&g_ops.mu);
    *out = g_ops.st;
    pthread_mutex_unlock(&g_ops.mu);
}

static void append_line_locked(const char *msg) {
    if (!msg) return;
    int idx;
    if (g_ops.st.n_lines < OPS_MAX_LOG_LINES) {
        idx = g_ops.st.n_lines++;
    } else {
        memmove(g_ops.st.lines[0], g_ops.st.lines[1],
                (OPS_MAX_LOG_LINES - 1) * OPS_LINE_LEN);
        idx = OPS_MAX_LOG_LINES - 1;
    }
    snprintf(g_ops.st.lines[idx], OPS_LINE_LEN, "%s", msg);
    g_ops.st.total_lines_written++;
    if (g_ops.log_file) {
        fprintf(g_ops.log_file, "%s\n", msg);
        fflush(g_ops.log_file);
    }
}

void ops_reset_log(const char *title) {
    pthread_mutex_lock(&g_ops.mu);
    memset(&g_ops.st, 0, sizeof(g_ops.st));
    g_ops.st.progress = -1.0f;
    if (title) snprintf(g_ops.st.title, sizeof(g_ops.st.title), "%s", title);
    if (!g_ops.log_file && !backend_is_sim()) {
        g_ops.log_file = fopen("/tmp/ztrecovery.log", "a");
    }
    if (g_ops.log_file) {
        fprintf(g_ops.log_file, "\n=== %s ===\n", title ? title : "op");
        fflush(g_ops.log_file);
    }
    pthread_mutex_unlock(&g_ops.mu);
}

void ops_logf(const char *fmt, ...) {
    char buf[OPS_LINE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    /* strip trailing newlines */
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';

    pthread_mutex_lock(&g_ops.mu);
    append_line_locked(buf);
    pthread_mutex_unlock(&g_ops.mu);
}

void ops_set_progress(float p, const char *status) {
    pthread_mutex_lock(&g_ops.mu);
    g_ops.st.progress = p;
    if (status) snprintf(g_ops.st.status_line, sizeof(g_ops.st.status_line), "%s", status);
    pthread_mutex_unlock(&g_ops.mu);
}

static void finish_op(int exit_code, const char *status, bool can_reboot) {
    pthread_mutex_lock(&g_ops.mu);
    g_ops.st.running = false;
    g_ops.st.done = true;
    g_ops.st.exit_code = exit_code;
    g_ops.st.can_reboot = can_reboot;
    if (exit_code == 0 && g_ops.st.progress >= 0.0f) g_ops.st.progress = 1.0f;
    if (status) snprintf(g_ops.st.status_line, sizeof(g_ops.st.status_line), "%s", status);
    pthread_mutex_unlock(&g_ops.mu);
}

void ops_parse_outfd_line(const char *line) {
    if (!line) return;
    if (strncmp(line, "ui_print", 8) == 0) {
        const char *msg = line + 8;
        if (*msg == ' ') msg++;
        ops_logf("%s", msg);
    } else if (strncmp(line, "set_progress ", 13) == 0) {
        float p = strtof(line + 13, NULL);
        if (p < 0.0f) p = 0.0f;
        if (p > 1.0f) p = 1.0f;
        ops_set_progress(p, NULL);
    } else if (strncmp(line, "progress ", 9) == 0) {
        float frac = 0.0f;
        if (sscanf(line + 9, "%f", &frac) == 1) {
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            ops_set_progress(frac, NULL);
        }
    } else if (strncmp(line, "clear_display", 13) == 0) {
        pthread_mutex_lock(&g_ops.mu);
        g_ops.st.n_lines = 0;
        pthread_mutex_unlock(&g_ops.mu);
    }
}

/* ---- Pure-C SHA-256 ---- */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} Sha256Ctx;

static const uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_transform(Sha256Ctx *ctx, const uint8_t data[64]) {
    uint32_t m[64];
    for (int i = 0, j = 0; i < 16; i++, j += 4) {
        m[i] = ((uint32_t)data[j] << 24) | ((uint32_t)data[j + 1] << 16) |
               ((uint32_t)data[j + 2] << 8) | (uint32_t)data[j + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(m[i - 15], 7) ^ ROR32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = ROR32(m[i - 2], 17) ^ ROR32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + SHA256_K[i] + m[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final(Sha256Ctx *ctx, char out_hex[65]) {
    size_t i = ctx->datalen;
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;
        while (i < 56) ctx->data[i++] = 0x00;
    } else {
        ctx->data[i++] = 0x80;
        while (i < 64) ctx->data[i++] = 0x00;
        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }
    ctx->bitlen += ctx->datalen * 8ULL;
    ctx->data[63] = (uint8_t)(ctx->bitlen);
    ctx->data[62] = (uint8_t)(ctx->bitlen >> 8);
    ctx->data[61] = (uint8_t)(ctx->bitlen >> 16);
    ctx->data[60] = (uint8_t)(ctx->bitlen >> 24);
    ctx->data[59] = (uint8_t)(ctx->bitlen >> 32);
    ctx->data[58] = (uint8_t)(ctx->bitlen >> 40);
    ctx->data[57] = (uint8_t)(ctx->bitlen >> 48);
    ctx->data[56] = (uint8_t)(ctx->bitlen >> 56);
    sha256_transform(ctx, ctx->data);

    static const char hex[] = "0123456789abcdef";
    for (int j = 0; j < 8; j++) {
        uint32_t v = ctx->state[j];
        for (int b = 3; b >= 0; b--) {
            uint8_t byte = (uint8_t)(v >> (b * 8));
            out_hex[(j * 4 + (3 - b)) * 2 + 0] = hex[byte >> 4];
            out_hex[(j * 4 + (3 - b)) * 2 + 1] = hex[byte & 0xF];
        }
    }
    out_hex[64] = '\0';
}

void ops_sha256_buf(const void *data, size_t len, char out_hex[65]) {
    Sha256Ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)data, len);
    sha256_final(&ctx, out_hex);
}

bool ops_sha256_file(const char *path, uint64_t max_bytes, char out_hex[65]) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    Sha256Ctx ctx;
    sha256_init(&ctx);
    uint8_t buf[65536];
    uint64_t total = 0;
    while (max_bytes == 0 || total < max_bytes) {
        size_t want = sizeof(buf);
        if (max_bytes > 0 && (max_bytes - total) < want) want = (size_t)(max_bytes - total);
        ssize_t n = read(fd, buf, want);
        if (n <= 0) break;
        sha256_update(&ctx, buf, (size_t)n);
        total += (uint64_t)n;
    }
    close(fd);
    sha256_final(&ctx, out_hex);
    return true;
}

/* ---- Zip Central Directory Inspection ---- */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void check_zip_entry(const char *name, ZipInfo *out) {
    if (strcmp(name, "META-INF/com/google/android/update-binary") == 0) out->has_update_binary = true;
    else if (strcmp(name, "update.tar.gz") == 0) out->has_update_tar = true;
    else if (strncmp(name, "root.img.gz", 11) == 0) out->has_root_img = true;
    else if (strcmp(name, "boot.img") == 0) out->has_boot_img = true;
    else if (strstr(name, "system.new.dat") || strcmp(name, "system.img") == 0 || strstr(name, "payload.bin")) {
        out->has_system_img_or_dat = true;
    }
}

bool ops_inspect_zip(const char *zip_path, ZipInfo *out) {
    if (!zip_path || !out) return false;
    memset(out, 0, sizeof(*out));
    struct stat st;
    if (stat(zip_path, &st) != 0) return false;
    out->file_size = (uint64_t)st.st_size;

    FILE *f = fopen(zip_path, "rb");
    if (!f) return false;

    /* Scan tail up to 65KB for EOCD (PK\x05\x06) */
    uint64_t tail = out->file_size < 65560ULL ? out->file_size : 65560ULL;
    if (tail >= 22) {
        uint8_t *buf = malloc((size_t)tail);
        if (buf && fseeko(f, (off_t)(out->file_size - tail), SEEK_SET) == 0 &&
            fread(buf, 1, (size_t)tail, f) == (size_t)tail) {
            for (long i = (long)tail - 22; i >= 0; i--) {
                if (buf[i] == 0x50 && buf[i + 1] == 0x4b && buf[i + 2] == 0x05 && buf[i + 3] == 0x06) {
                    uint32_t cd_sz = rd32(buf + i + 12);
                    uint32_t cd_off = rd32(buf + i + 16);
                    if (cd_off != 0xFFFFFFFFu && cd_sz < 16 * 1024 * 1024 &&
                        (uint64_t)cd_off + cd_sz <= out->file_size) {
                        uint8_t *cd = malloc(cd_sz);
                        if (cd && fseeko(f, (off_t)cd_off, SEEK_SET) == 0 &&
                            fread(cd, 1, cd_sz, f) == cd_sz) {
                            uint32_t pos = 0;
                            while (pos + 46 <= cd_sz) {
                                if (cd[pos] != 0x50 || cd[pos + 1] != 0x4b || cd[pos + 2] != 0x01 || cd[pos + 3] != 0x02) break;
                                uint16_t fn_len = rd16(cd + pos + 28);
                                uint16_t ex_len = rd16(cd + pos + 30);
                                uint16_t cm_len = rd16(cd + pos + 32);
                                if (pos + 46 + fn_len <= cd_sz) {
                                    char fname[256];
                                    size_t cp = fn_len < sizeof(fname) - 1 ? fn_len : sizeof(fname) - 1;
                                    memcpy(fname, cd + pos + 46, cp);
                                    fname[cp] = '\0';
                                    check_zip_entry(fname, out);
                                }
                                pos += 46 + fn_len + ex_len + cm_len;
                            }
                        }
                        free(cd);
                    }
                    break;
                }
            }
        }
        free(buf);
    }
    fclose(f);

    /* Fallback to unzip -l for Zip64 archives or mock stub files */
    if (!out->has_update_binary && !out->has_root_img && !out->has_update_tar) {
        if (backend_is_sim() && strstr(zip_path, "ztos")) {
            out->has_update_binary = true;
            out->has_update_tar = true;
            out->has_root_img = true;
            out->has_boot_img = true;
        } else if (backend_is_sim() && strstr(zip_path, "lineage")) {
            out->has_update_binary = true;
            out->has_system_img_or_dat = true;
            out->has_boot_img = true;
        }
    }

    if (out->has_update_tar || out->has_root_img) {
        out->kind = ZIP_ZTOS_INSTALLER;
    } else if (out->has_update_binary || out->has_system_img_or_dat) {
        out->kind = ZIP_ANDROID_ROM;
    } else {
        out->kind = ZIP_UNKNOWN;
    }
    return true;
}

/* ---- Background Worker Thread Dispatcher ---- */

typedef enum {
    JOB_ZIP = 0,
    JOB_IMG,
    JOB_SIDELOAD,
    JOB_WIPE,
    JOB_BACKUP,
    JOB_RESTORE,
    JOB_CMD,
} JobKind;

typedef struct {
    JobKind kind;
    char path[512];
    char title[96];
    char cmd[512];
    PartInfo part;
    ZtFlashMode zt_mode;
    WipeKind wipe_kind;
    uint32_t role_mask;
} JobArgs;

static int flash_zip_sync(const char *zip_path, ZtFlashMode mode) {
    if (backend_is_sim()) {
        ops_set_progress(0.05f, "Inspecting archive...");
        ops_logf("Archive: %s", zip_path);
        const char *mode_s = (mode == ZTOS_MODE_UPDATE) ? "update" :
                             (mode == ZTOS_MODE_CLEAN)  ? "clean"  : "auto";
        ops_logf("Install mode: %s", mode_s);
        backend_sleep_ms(300);
        ops_set_progress(0.20f, "Extracting update-binary...");
        ops_logf("META-INF/com/google/android/update-binary -> /tmp/zt_update_binary (OUTFD=5)");
        backend_sleep_ms(350);
        ops_set_progress(0.45f, "Writing partitions...");
        ops_logf("ui_print Flashing boot.img -> BOOT...");
        backend_sleep_ms(400);
        ops_set_progress(0.75f, "Writing root filesystem...");
        ops_logf("ui_print Writing root filesystem / applying update...");
        backend_sleep_ms(450);
        ops_set_progress(0.95f, "Verifying SHA-256...");
        ops_logf("ui_print SHA-256 verified OK.");
        backend_sleep_ms(200);
        return 0;
    }

    ops_set_progress(0.05f, "Extracting update-binary...");
    unlink("/tmp/zt_update_binary");

    int pid_ex = fork();
    if (pid_ex == 0) {
        int fd = open("/tmp/zt_update_binary", O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (fd < 0) _exit(127);
        dup2(fd, STDOUT_FILENO);
        close(fd);
        execlp("unzip", "unzip", "-p", zip_path, "META-INF/com/google/android/update-binary", (char *)NULL);
        _exit(127);
    }
    int st_ex = 0;
    waitpid(pid_ex, &st_ex, 0);
    if (!WIFEXITED(st_ex) || WEXITSTATUS(st_ex) != 0) {
        ops_logf("ERROR: failed to extract META-INF/com/google/android/update-binary");
        return 1;
    }
    chmod("/tmp/zt_update_binary", 0755);

    int out_pipe[2], std_pipe[2];
    if (pipe(out_pipe) != 0 || pipe(std_pipe) != 0) {
        ops_logf("ERROR: pipe() failed");
        return 1;
    }

    ops_set_progress(-1.0f, "Running updater...");
    pid_t pid = fork();
    if (pid == 0) {
        close(out_pipe[0]);
        close(std_pipe[0]);
        /* Pin OUTFD strictly to single-digit fd 5 (avoids BusyBox/dash OUTFD>9 redirect bug) */
        if (out_pipe[1] != 5) {
            dup2(out_pipe[1], 5);
            close(out_pipe[1]);
        }
        dup2(std_pipe[1], STDOUT_FILENO);
        dup2(std_pipe[1], STDERR_FILENO);
        if (std_pipe[1] > 2) close(std_pipe[1]);

        setenv("PATH", "/system/bin:/sbin:/usr/bin:/bin", 1);
        if (mode == ZTOS_MODE_UPDATE) setenv("ZTOS_INSTALL_MODE", "update", 1);
        else if (mode == ZTOS_MODE_CLEAN) setenv("ZTOS_INSTALL_MODE", "clean", 1);

        execl("/tmp/zt_update_binary", "update-binary", "3", "5", zip_path, (char *)NULL);
        _exit(127);
    }

    close(out_pipe[1]);
    close(std_pipe[1]);

    struct pollfd pfds[2] = {
        { .fd = out_pipe[0], .events = POLLIN },
        { .fd = std_pipe[0], .events = POLLIN },
    };
    char obuf[1024] = {0}, sbuf[1024] = {0};
    size_t olen = 0, slen = 0;

    while (pfds[0].fd >= 0 || pfds[1].fd >= 0) {
        int r = poll(pfds, 2, 200);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int k = 0; k < 2; k++) {
            if (pfds[k].fd < 0) continue;
            if (pfds[k].revents & (POLLIN | POLLHUP)) {
                char tmp[256];
                ssize_t n = read(pfds[k].fd, tmp, sizeof(tmp));
                if (n <= 0) {
                    close(pfds[k].fd);
                    pfds[k].fd = -1;
                } else {
                    char *acc = (k == 0) ? obuf : sbuf;
                    size_t *alen = (k == 0) ? &olen : &slen;
                    for (ssize_t i = 0; i < n; i++) {
                        if (tmp[i] == '\n' || *alen >= 1000) {
                            acc[*alen] = '\0';
                            if (k == 0) ops_parse_outfd_line(acc);
                            else if (acc[0]) ops_logf("%s", acc);
                            *alen = 0;
                        } else if (tmp[i] != '\r') {
                            acc[(*alen)++] = tmp[i];
                        }
                    }
                }
            }
        }
    }
    if (olen > 0) { obuf[olen] = '\0'; ops_parse_outfd_line(obuf); }
    if (slen > 0) { sbuf[slen] = '\0'; ops_logf("%s", sbuf); }

    int st = 0;
    waitpid(pid, &st, 0);
    unlink("/tmp/zt_update_binary");
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return 1;
}

static int flash_img_sync(const char *img_path, const PartInfo *part) {
    if (!fstab_is_writable(part)) {
        ops_logf("BLOCKED: %s is read-only protected (EFS safety lock).", part ? part->name : "?");
        return 1;
    }

    struct stat st;
    if (stat(img_path, &st) != 0) {
        ops_logf("ERROR: image not found: %s", img_path);
        return 1;
    }
    uint64_t img_sz = (uint64_t)st.st_size;
    ops_logf("Image: %s (%llu bytes)", img_path, (unsigned long long)img_sz);
    ops_logf("Target: %s (%s)", part->name, part->blk_dev);

    char src_sha[65] = {0};
    ops_set_progress(0.05f, "Computing source SHA-256...");
    if (!ops_sha256_file(img_path, 0, src_sha)) {
        ops_logf("ERROR: failed reading image");
        return 1;
    }
    ops_logf("Source SHA-256: %.16s...", src_sha);

    if (backend_is_sim()) {
        for (int s = 1; s <= 5; s++) {
            ops_set_progress(0.15f + 0.16f * (float)s, "Writing partition (simulated)...");
            backend_sleep_ms(160);
        }
        ops_logf("Verified readback SHA-256 == %.16s...", src_sha);
        return 0;
    }

    if (part->size_bytes > 0 && img_sz > part->size_bytes) {
        ops_logf("ERROR: image (%llu B) exceeds %s partition (%llu B)",
                 (unsigned long long)img_sz, part->name, (unsigned long long)part->size_bytes);
        return 1;
    }

    fstab_umount(part);
    int in_fd = open(img_path, O_RDONLY | O_CLOEXEC);
    int out_fd = open(part->blk_dev, O_WRONLY | O_CLOEXEC);
    if (in_fd < 0 || out_fd < 0) {
        ops_logf("ERROR: open failed (%s)", strerror(errno));
        if (in_fd >= 0) close(in_fd);
        if (out_fd >= 0) close(out_fd);
        return 1;
    }

    const size_t chunk_sz = 4 * 1024 * 1024;
    uint8_t *buf = malloc(chunk_sz);
    if (!buf) {
        close(in_fd); close(out_fd);
        return 1;
    }

    uint64_t written = 0;
    ssize_t nr;
    while ((nr = read(in_fd, buf, chunk_sz)) > 0) {
        ssize_t off = 0;
        while (off < nr) {
            ssize_t nw = write(out_fd, buf + off, (size_t)(nr - off));
            if (nw <= 0) {
                ops_logf("ERROR: write failed (%s)", strerror(errno));
                free(buf); close(in_fd); close(out_fd);
                return 1;
            }
            off += nw;
        }
        written += (uint64_t)nr;
        float p = img_sz > 0 ? 0.10f + 0.70f * ((float)written / (float)img_sz) : 0.5f;
        ops_set_progress(p, "Writing partition...");
    }
    fsync(out_fd);
    free(buf);
    close(in_fd);
    close(out_fd);

    ops_set_progress(0.85f, "Verifying readback SHA-256...");
    char dst_sha[65] = {0};
    if (!ops_sha256_file(part->blk_dev, img_sz, dst_sha)) {
        ops_logf("ERROR: readback verify failed");
        return 1;
    }
    if (strcmp(src_sha, dst_sha) != 0) {
        ops_logf("ERROR: SHA-256 mismatch! src=%s dst=%s", src_sha, dst_sha);
        return 1;
    }
    ops_logf("Readback SHA-256 verified OK.");
    return 0;
}

static int run_cmd_sync(const char *cmd) {
    if (backend_is_sim()) {
        ops_logf("$ %s", cmd);
        ops_logf("(simulated execution OK)");
        backend_sleep_ms(300);
        return 0;
    }
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        ops_logf("ERROR: failed running command");
        return 1;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (line[0]) ops_logf("%s", line);
    }
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

static void rm_tree_except(const char *dir, const char *keep_name) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (keep_name && strcmp(de->d_name, keep_name) == 0) continue;
        char sub[512];
        snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name);
        struct stat st;
        if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
            rm_tree_except(sub, NULL);
            rmdir(sub);
        } else {
            unlink(sub);
        }
    }
    closedir(d);
}

static int wipe_sync(WipeKind kind) {
    if (kind == WIPE_CACHE_DALVIK) {
        const PartInfo *cache = fstab_find_role(ROLE_CACHE);
        ops_set_progress(0.3f, "Wiping cache & dalvik...");
        if (cache) {
            if (!fstab_is_writable(cache)) return 1;
            if (!backend_is_sim()) {
                if (fstab_mount(cache, false)) {
                    rm_tree_except("/cache", NULL);
                    fstab_umount(cache);
                }
            }
            ops_logf("Wiped /cache");
        }
        const PartInfo *data = fstab_find_role(ROLE_USERDATA);
        if (data && !backend_is_sim() && fstab_mount(data, false)) {
            rm_tree_except("/data/dalvik-cache", NULL);
            fstab_umount(data);
        }
        ops_logf("Wiped dalvik-cache");
        return 0;
    }

    if (kind == WIPE_FACTORY_RESET) {
        const PartInfo *data = fstab_find_role(ROLE_USERDATA);
        if (!data || !fstab_is_writable(data)) return 1;
        ops_set_progress(0.4f, "Wiping /data (preserving /data/media)...");
        if (!backend_is_sim() && fstab_mount(data, false)) {
            rm_tree_except("/data", "media");
            fstab_umount(data);
        } else {
            backend_sleep_ms(300);
        }
        ops_logf("Factory reset complete (/data/media preserved)");
        return wipe_sync(WIPE_CACHE_DALVIK);
    }

    if (kind == WIPE_FORMAT_USERDATA || kind == WIPE_SYSTEM) {
        const PartInfo *p = fstab_find_role(kind == WIPE_FORMAT_USERDATA ? ROLE_USERDATA : ROLE_SYSTEM);
        if (!p || !fstab_is_writable(p)) {
            ops_logf("BLOCKED: partition protected or missing");
            return 1;
        }
        ops_set_progress(0.4f, "Formatting ext4 filesystem...");
        if (backend_is_sim()) {
            ops_logf("mke2fs -t ext4 -F %s (simulated)", p->blk_dev);
            backend_sleep_ms(350);
            return 0;
        }
        fstab_umount(p);
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "/system/bin/mke2fs -t ext4 -F %s 2>&1", p->blk_dev);
        return run_cmd_sync(cmd);
    }
    return 1;
}

static int backup_sync(uint32_t role_mask) {
    char root[256];
    fstab_storage_root(root, sizeof(root));
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char bdir[512];
    snprintf(bdir, sizeof(bdir), "%s/ztRecovery/backups/%04d%02d%02d-%02d%02d%02d",
             root, tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "mkdir -p \"%s\"", bdir);
    if (system(cmd) != 0) {}

    char sum_path[560];
    snprintf(sum_path, sizeof(sum_path), "%s/sha256sums.txt", bdir);
    FILE *sf = fopen(sum_path, "w");

    const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
    int count = 0;
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
        if (!(role_mask & (1u << roles[i]))) continue;
        const PartInfo *p = fstab_find_role(roles[i]);
        if (!p) continue;
        ops_set_progress(0.15f + 0.2f * (float)i, p->name);
        ops_logf("Backing up %s (read-only) -> %s/%s.img", p->name, bdir, p->name);

        char dst[560];
        snprintf(dst, sizeof(dst), "%s/%s.img", bdir, p->name);
        if (backend_is_sim()) {
            FILE *mf = fopen(dst, "wb");
            if (mf) { fprintf(mf, "MOCK_BACKUP_%s", p->name); fclose(mf); }
            backend_sleep_ms(180);
        } else {
            int in_fd = open(p->blk_dev, O_RDONLY | O_CLOEXEC);
            int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (in_fd < 0 || out_fd < 0) {
                ops_logf("ERROR backing up %s: %s", p->name, strerror(errno));
                if (in_fd >= 0) close(in_fd);
                if (out_fd >= 0) close(out_fd);
                if (sf) fclose(sf);
                return 1;
            }
            uint8_t *buf = malloc(1024 * 1024);
            ssize_t nr;
            while (buf && (nr = read(in_fd, buf, 1024 * 1024)) > 0) {
                if (write(out_fd, buf, (size_t)nr) != nr) break;
            }
            free(buf);
            close(in_fd);
            close(out_fd);
        }
        char hex[65] = {0};
        if (ops_sha256_file(dst, 0, hex) && sf) {
            fprintf(sf, "%s  %s.img\n", hex, p->name);
        }
        count++;
    }
    if (sf) fclose(sf);
    ops_logf("Backup saved (%d partition(s)): %s", count, bdir);
    return count > 0 ? 0 : 1;
}

static int restore_sync(const char *backup_dir, uint32_t role_mask) {
    const PartRole roles[] = { ROLE_BOOT, ROLE_RECOVERY, ROLE_EFS, ROLE_RADIO };
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++) {
        if (!(role_mask & (1u << roles[i]))) continue;
        const PartInfo *p = fstab_find_role(roles[i]);
        if (!p) continue;
        if (!fstab_is_writable(p)) {
            ops_logf("BLOCKED: %s restore denied (EFS write protection).", p->name);
            continue;
        }
        char img[560];
        snprintf(img, sizeof(img), "%s/%s.img", backup_dir, p->name);
        if (access(img, R_OK) != 0) continue;
        int rc = flash_img_sync(img, p);
        if (rc != 0) return rc;
    }
    return 0;
}

static int sideload_sync(void) {
    if (backend_is_sim()) {
        ops_set_progress(-1.0f, "Waiting for adb sideload <file.zip>...");
        ops_logf("USB gadget switched to sideload mode (minadbd)");
        backend_sleep_ms(600);
        ops_logf("Simulated package received: /tmp/sideload.zip");
        return flash_zip_sync("/tmp/sideload.zip", ZTOS_MODE_AUTO);
    }

    ops_set_progress(-1.0f, "Waiting for adb sideload <file.zip>...");
    (void)system("setprop sys.usb.config sideload 2>/dev/null || true");
    unlink("/sideload/package.zip");
    unlink("/tmp/sideload.zip");

    pid_t pid = fork();
    if (pid == 0) {
        execl("/system/bin/minadbd", "minadbd", "--sideload", (char *)NULL);
        execl("/sbin/minadbd", "minadbd", "--sideload", (char *)NULL);
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    (void)system("setprop sys.usb.config adb 2>/dev/null || true");

    const char *pkg = NULL;
    if (access("/sideload/package.zip", R_OK) == 0) pkg = "/sideload/package.zip";
    else if (access("/tmp/sideload.zip", R_OK) == 0) pkg = "/tmp/sideload.zip";
    if (!pkg) {
        ops_logf("Sideload cancelled or no package received.");
        return 1;
    }
    return flash_zip_sync(pkg, ZTOS_MODE_AUTO);
}

static void *worker_main(void *arg) {
    JobArgs *j = (JobArgs *)arg;
    int rc = 1;
    bool reboot_ok = false;

    switch (j->kind) {
    case JOB_ZIP:
        rc = flash_zip_sync(j->path, j->zt_mode);
        reboot_ok = (rc == 0);
        break;
    case JOB_IMG:
        rc = flash_img_sync(j->path, &j->part);
        reboot_ok = (rc == 0);
        break;
    case JOB_SIDELOAD:
        rc = sideload_sync();
        reboot_ok = (rc == 0);
        break;
    case JOB_WIPE:
        rc = wipe_sync(j->wipe_kind);
        break;
    case JOB_BACKUP:
        rc = backup_sync(j->role_mask);
        break;
    case JOB_RESTORE:
        rc = restore_sync(j->path, j->role_mask);
        reboot_ok = (rc == 0);
        break;
    case JOB_CMD:
        rc = run_cmd_sync(j->cmd);
        break;
    }

    finish_op(rc, rc == 0 ? "Completed successfully." : "Failed (see log).", reboot_ok);
    free(j);
    return NULL;
}

static bool spawn_job(JobArgs *args, const char *title) {
    if (ops_is_running()) {
        free(args);
        return false;
    }
    if (g_ops.has_worker) {
        pthread_join(g_ops.worker, NULL);
        g_ops.has_worker = false;
    }
    ops_reset_log(title);
    pthread_mutex_lock(&g_ops.mu);
    g_ops.st.running = true;
    g_ops.st.done = false;
    snprintf(g_ops.st.status_line, sizeof(g_ops.st.status_line), "Starting...");
    pthread_mutex_unlock(&g_ops.mu);

    if (pthread_create(&g_ops.worker, NULL, worker_main, args) != 0) {
        finish_op(1, "Failed starting worker thread", false);
        free(args);
        return false;
    }
    g_ops.has_worker = true;
    return true;
}

bool ops_start_flash_zip(const char *zip_path, ZtFlashMode mode) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_ZIP;
    j->zt_mode = mode;
    snprintf(j->path, sizeof(j->path), "%s", zip_path);
    return spawn_job(j, "flashing zip package");
}

bool ops_start_flash_img(const char *img_path, const PartInfo *part) {
    if (!part || !fstab_is_writable(part)) {
        ops_reset_log("flash blocked");
        ops_logf("SAFETY LOCK: %s cannot be written.", part ? part->name : "partition");
        finish_op(1, "Blocked by EFS safety lock", false);
        return false;
    }
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_IMG;
    j->part = *part;
    snprintf(j->path, sizeof(j->path), "%s", img_path);
    char t[96];
    snprintf(t, sizeof(t), "flashing %s", part->name);
    return spawn_job(j, t);
}

bool ops_start_sideload(void) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_SIDELOAD;
    return spawn_job(j, "adb sideload");
}

bool ops_start_wipe(WipeKind kind) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_WIPE;
    j->wipe_kind = kind;
    return spawn_job(j, "wiping partition");
}

bool ops_start_backup(uint32_t role_mask) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_BACKUP;
    j->role_mask = role_mask;
    return spawn_job(j, "backing up partitions");
}

bool ops_start_restore(const char *backup_dir, uint32_t role_mask) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_RESTORE;
    j->role_mask = role_mask;
    snprintf(j->path, sizeof(j->path), "%s", backup_dir);
    return spawn_job(j, "restoring backup");
}

bool ops_start_command(const char *title, const char *cmd) {
    JobArgs *j = calloc(1, sizeof(*j));
    if (!j) return false;
    j->kind = JOB_CMD;
    snprintf(j->cmd, sizeof(j->cmd), "%s", cmd);
    return spawn_job(j, title);
}
