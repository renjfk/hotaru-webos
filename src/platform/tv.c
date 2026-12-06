/* platform/tv.c - the TV's identity, as webOS publishes it (see platform/tv.h). */
#include "tv.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "../log.h"

#define TV_INFO_DIR     "/var/run/nyx"
#define TV_MACHINE_NAME "/etc/prefs/properties/machineName"
#define TV_RTKMEM       "/dev/rtkmem"

/* the value of "key": "value" in one of webOS's small flat JSON files. A hand-rolled reader rather than a JSON
 * library: the app links none for this, and the two files hold one flat object each. */
static void json_string(const char *path, const char *key, char *out, size_t cap) {
    out[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return;
    p = strchr(p + strlen(pat), ':');
    if (!p) return;
    for (p++; *p == ' ' || *p == '\t'; p++) {}
    if (*p != '"') return;
    size_t o = 0;
    for (p++; *p && *p != '"' && *p != '\\'; p++)
        if (o + 1 < cap) out[o++] = *p;
    out[o] = '\0';
}

void tv_identity_read(const char *dir, tv_identity_t *out) {
    memset(out, 0, sizeof(*out));
    char path[256];
    snprintf(path, sizeof(path), "%s/device_info.json", dir);
    json_string(path, "product_id", out->model, sizeof(out->model));
    json_string(path, "board_type", out->board, sizeof(out->board));
    snprintf(path, sizeof(path), "%s/os_info.json", dir);
    json_string(path, "webos_name", out->os, sizeof(out->os));
    json_string(path, "webos_release", out->release, sizeof(out->release));
}

void tv_chip_read(const char *path, char *out, size_t cap) {
    if (!out || !cap) return;
    snprintf(out, cap, "?");
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return;
    char buf[64];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    const char *p = buf;
    while (*p && isspace((unsigned char)*p)) p++;
    size_t o = 0;
    for (; *p && !isspace((unsigned char)*p) && o + 1 < cap; p++) out[o++] = (char)tolower((unsigned char)*p);
    if (o) out[o] = '\0'; /* an empty file keeps "?" */
}

static char g_chip[16];
static pthread_once_t g_chip_once = PTHREAD_ONCE_INIT;

static void chip_load(void) { tv_chip_read(TV_MACHINE_NAME, g_chip, sizeof(g_chip)); }

const char *tv_chip(void) {
    pthread_once(&g_chip_once, chip_load);
    return g_chip;
}

void tv_identity_log(void) {
    tv_identity_t id;
    tv_identity_read(TV_INFO_DIR, &id);
    if (!id.model[0] && !id.os[0] && !id.release[0]) {
        log_msg("tv: no identity in " TV_INFO_DIR " (model and webOS version unknown)");
    } else {
        char model[96], os[96];
        if (id.model[0] && id.board[0]) snprintf(model, sizeof(model), "%s (%s)", id.model, id.board);
        else snprintf(model, sizeof(model), "%s", id.model[0] ? id.model : "unknown model");
        if (id.os[0] && id.release[0]) snprintf(os, sizeof(os), "%s %s", id.os, id.release);
        else snprintf(os, sizeof(os), "%s", id.os[0] ? id.os : id.release[0] ? id.release : "unknown webOS");
        log_msg("tv: %s, %s", model, os);
    }
    /* checked from inside the app's jail, which the Developer Mode shell is not */
    struct utsname u;
    char rtkmem[96];
    if (access(TV_RTKMEM, R_OK) == 0) {
        snprintf(rtkmem, sizeof(rtkmem), "readable");
    } else {
        int e = errno;
        snprintf(rtkmem, sizeof(rtkmem), "not readable (errno %d, %s)", e, strerror(e));
    }
    log_msg("tv: chip %s, kernel %s, " TV_RTKMEM " %s", tv_chip(), uname(&u) == 0 ? u.release : "unknown", rtkmem);
}
