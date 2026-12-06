/* platform/tv.h - the TV's identity, as webOS publishes it.
 *
 * A log that names the TV is what turns "it does not work" into a version to check: webOS 4 and older have only
 * the v1 media API (media/ndl.h), and the model decides which firmware line a report belongs to. The values come
 * from the two files webOS keeps for this, /var/run/nyx/device_info.json (product_id, board_type) and
 * /var/run/nyx/os_info.json (webos_name, webos_release); both are world readable. Missing files or keys leave
 * the fields empty: this never fails, it only describes.
 *
 * The chip is what decides a webOS 4 TV's media quirks (moonlight-tv's ss4s turns NDL off or its audio off by
 * it): webOS names it in /etc/prefs/properties/machineName ("k5lp", "m16p3", "o18"). A second log line names it
 * with the kernel release and whether the app can read /dev/rtkmem, the device ss4s checks on k3lp/k5lp chips.
 * Nothing is decided by them yet; they are logged so a report carries them.
 */
#ifndef HOTARU_TV_H
#define HOTARU_TV_H

#include <stddef.h>

typedef struct {
    char model[40];   /* the product code, e.g. "50UP75003LF" */
    char board[40];   /* the board, e.g. "LM21A_DVB" */
    char os[40];      /* e.g. "webOS TV Lite" */
    char release[16]; /* e.g. "6.5.3" */
} tv_identity_t;

/* read `dir`'s device_info.json and os_info.json into out (empty fields when absent) */
void tv_identity_read(const char *dir, tv_identity_t *out);

/* the log lines naming the TV: "tv: 50UP75003LF (LM21A_DVB), webOS TV Lite 6.5.3", then
 * "tv: chip k5lp, kernel 4.4.84-..., /dev/rtkmem readable" (or "not readable (errno 13, Permission denied)") */
void tv_identity_log(void);

/* the machine name in the file at path, trimmed and lowercased ("K5LP\n" -> "k5lp"); "?" when the file is
 * missing or empty */
void tv_chip_read(const char *path, char *out, size_t cap);

/* the TV's chip: tv_chip_read() of /etc/prefs/properties/machineName, read once; "?" when unknown (the simulator,
 * the host tests). Any thread may call it. */
const char *tv_chip(void);

#endif
