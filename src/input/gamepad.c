/* input/gamepad.c - DualShock 4, DualSense, DualShock 3 and Switch Pro Controller via evdev.
 *
 * Four layouts feed one set of tables. On webOS 6 the pad is a uhid device with a NON-standard map
 * (HID button order shifted onto 0x130+, right stick on ABS_Z/ABS_RZ, triggers on ABS_RX/RY):
 * see docs/ds4-map-observed.txt. On webOS 11 hid-playstation reports the standard Linux order,
 * normalised to that map as events are read: docs/dualsense-map-linux-observed.txt. A DualShock 3
 * on the kernel's hid-sony driver is the Sixaxis layout, normalised the same way: its own button
 * order from 0x120, no hat switch and its triggers as pressures: docs/ds3-map-observed.txt. A
 * Switch Pro Controller (vendor 0x057e) is the fourth, mapped by physical position as observed on
 * LG webOS 11 (B bottom = Cross, A right = Circle).
 *
 * Hotplug and multiple controllers: while offline, INPUT_DIR is rescanned every PAD_RESCAN_MS (the
 * node number changes across reconnects). While attached, a read error or EOF drops the pad at
 * once, every PAD_HEALTH_MS the node is checked for ENODEV or for having disappeared/been replaced,
 * and every PAD_RECHECK_MS a directory fingerprint (/dev/input and /sys/class/input) watches for
 * added or removed pads so extra controllers stay held and a preferred PlayStation pad takes over.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/input.h>

#include "../log.h"
#include "dshaptic.h"
#include "dstrigger.h"
#include "input_internal.h"

#define VENDOR_SONY     0x054c
#define VENDOR_NINTENDO 0x057e

#define DS4_CROSS        0x131
#define DS4_CIRCLE       0x132
#define DS4_L1           0x134
#define DS4_R1           0x135
#define DS4_L2           0x136 /* the triggers' clicks; their travel is ABS_RX / ABS_RY */
#define DS4_R2           0x137
#define DS4_OPTIONS      0x139
#define DS4_RSTICK_X     ABS_Z /* not ABS_RX: that is the L2 trigger here */
#define DS4_RSTICK_Y     ABS_RZ
#define DS_TOUCHPAD_CODE 0x13d /* the Touchpad button in both tables (LG's order) */

/* A DualShock 3 on the kernel's hid-sony driver reports the Sixaxis layout instead
 * (docs/ds3-map-observed.txt): 19 buttons from 0x120 in the pad's own bit order, no hat switch (the
 * D-pad is four of those buttons), the triggers' travel as 0..255 pressures on ABS 0x30/0x31, and on
 * LG's kernel no force feedback (hid-sony without CONFIG_SONY_FF). Its codes are normalised to LG's
 * uhid order as they are read, like the standard layout's, and the D-pad's buttons become hat
 * events, so the tables and everything after them stay as they are. */
#define DS3_SELECT   0x120 /* Select: Share on a DualShock 4 */
#define DS3_L3       0x121
#define DS3_R3       0x122
#define DS3_START    0x123 /* Start: Options */
#define DS3_UP       0x124
#define DS3_RIGHT    0x125
#define DS3_DOWN     0x126
#define DS3_LEFT     0x127
#define DS3_L2       0x128 /* the click; its travel is ABS 0x30 */
#define DS3_R2       0x129 /* ... and ABS 0x31 */
#define DS3_L1       0x12a
#define DS3_R1       0x12b
#define DS3_TRIANGLE 0x12c
#define DS3_CIRCLE   0x12d
#define DS3_CROSS    0x12e
#define DS3_SQUARE   0x12f
#define DS3_PS       0x2c0
#define DS3_L2_AXIS  0x30
#define DS3_R2_AXIS  0x31

#define STICK_DEADZONE    0.15f
#define DPAD_REPEAT_DELAY 350 /* ms before a held D-pad starts repeating */
#define DPAD_REPEAT_MS    180
#define STICK_NAV_ON      0.5f /* left stick as a D-pad: deflection (after the curve) that presses */
#define STICK_NAV_OFF     0.3f /* ... and that releases, so a stick resting near the edge does not chatter */

#ifndef INPUT_DIR
#define INPUT_DIR "/dev/input"
#endif
#ifndef SYS_INPUT_DIR
#define SYS_INPUT_DIR "/sys/class/input"
#endif
#define PAD_RESCAN_MS 1500
#define PAD_HEALTH_MS 2000

static const char *input_dir(void) {
    const char *env = getenv("HOTARU_INPUT_DIR");
    return env && *env ? env : INPUT_DIR;
}

static const char *sys_input_dir(void) {
    const char *env = getenv("HOTARU_SYS_INPUT_DIR");
    return env && *env ? env : SYS_INPUT_DIR;
}

/* webOS maps a controller's HID button usages sequentially onto 0x130+ (see
 * docs/ds4-map-observed.txt): the map is a property of the webOS uhid stack, so each
 * controller kind has its own table, chosen by EVIOCGNAME. 0x136/0x137 (L2/R2 clicks) are
 * covered by the analog triggers. The DualSense has the DualShock 4's order and axes, as probed
 * on the TV (docs/dualsense-map-observed.txt); its Mute button is not reported. */
typedef struct {
    int code;
    uint32_t btn;
} pad_btn_map_t;
static const pad_btn_map_t g_ds4_buttons[] = {
    { 0x130, PAD_BTN_SQUARE }, { 0x131, PAD_BTN_CROSS }, { 0x132, PAD_BTN_CIRCLE }, { 0x133, PAD_BTN_TRIANGLE },
    { 0x134, PAD_BTN_L1 },     { 0x135, PAD_BTN_R1 },    { 0x138, PAD_BTN_SHARE },  { 0x139, PAD_BTN_OPTIONS },
    { 0x13a, PAD_BTN_L3 },     { 0x13b, PAD_BTN_R3 },    { 0x13c, PAD_BTN_PS },     { 0x13d, PAD_BTN_TOUCHPAD },
};
static const pad_btn_map_t g_dualsense_buttons[] = {
    { 0x130, PAD_BTN_SQUARE }, { 0x131, PAD_BTN_CROSS }, { 0x132, PAD_BTN_CIRCLE }, { 0x133, PAD_BTN_TRIANGLE },
    { 0x134, PAD_BTN_L1 },     { 0x135, PAD_BTN_R1 },    { 0x138, PAD_BTN_SHARE },  { 0x139, PAD_BTN_OPTIONS },
    { 0x13a, PAD_BTN_L3 },     { 0x13b, PAD_BTN_R3 },    { 0x13c, PAD_BTN_PS },     { 0x13d, PAD_BTN_TOUCHPAD },
};
static const pad_btn_map_t *g_btn_map = g_ds4_buttons;
static size_t g_btn_map_n = sizeof(g_ds4_buttons) / sizeof(g_ds4_buttons[0]);

/* The tables above are LG's uhid order (webOS 6, docs/ds4-map-observed.txt). Newer TVs bind
 * the stock hid-playstation driver instead (webOS 11, docs/dualsense-map-linux-observed.txt):
 * the standard Linux layout, BTN_SOUTH = Cross from 0x130 on, the right stick on ABS_RX/RY and
 * the triggers on ABS_Z/RZ. That node is told apart at grab by BTN_THUMBR (0x13e) without BTN_C
 * (0x132) or BTN_Z (0x135), the rule in docs/TV-CHECKS.md: the uhid order never sends 0x13e, and a
 * pad on the generic driver in raw HID order sends all of 0x130..0x13e (Mute on 0x13e) and stays
 * on the tables as they are. The standard layout's codes are normalised to the uhid ones as they
 * are read, so the tables and everything after them stay as they are. A DualShock 3 is the third
 * layout, told apart by name and normalised the same way (ds3_key(), ds3_abs()). */
typedef enum { LAYOUT_UHID, LAYOUT_STD, LAYOUT_DS3, LAYOUT_NINTENDO } layout_t;
static layout_t g_layout = LAYOUT_UHID;

static int std_key(int code) {
    switch (code) {
        case 0x130: return 0x131; /* BTN_SOUTH  Cross    */
        case 0x131: return 0x132; /* BTN_EAST   Circle   */
        case 0x133: return 0x133; /* BTN_NORTH  Triangle */
        case 0x134: return 0x130; /* BTN_WEST   Square   */
        case 0x136: return 0x134; /* BTN_TL     L1       */
        case 0x137: return 0x135; /* BTN_TR     R1       */
        case 0x138: return 0x136; /* BTN_TL2    L2 click */
        case 0x139: return 0x137; /* BTN_TR2    R2 click */
        case 0x13a: return 0x138; /* BTN_SELECT Create   */
        case 0x13b: return 0x139; /* BTN_START  Options  */
        case 0x13c: return 0x13c; /* BTN_MODE   PS       */
        case 0x13d: return 0x13a; /* BTN_THUMBL L3       */
        case 0x13e: return 0x13b; /* BTN_THUMBR R3       */
        default: return -1;
    }
}

/* the right stick and the triggers trade axes; the swap is its own inverse */
static int std_abs(int code) {
    switch (code) {
        case ABS_Z: return ABS_RX;
        case ABS_RZ: return ABS_RY;
        case ABS_RX: return ABS_Z;
        case ABS_RY: return ABS_RZ;
        default: return code;
    }
}

/* A Nintendo Switch Pro Controller as observed on LG webOS 11 (OLED48C55LA): the TV reports A on
 * 0x130 (BTN_SOUTH/BTN_A), B on 0x131 (BTN_EAST/BTN_B), X on 0x133, Y on 0x134 and Capture on
 * 0x135 (BTN_Z), which keeps it off the standard rule (docs/switch-pro-map-observed.txt; upstream
 * mainline hid-nintendo reports B on BTN_SOUTH and A on BTN_EAST instead). Hotaru maps the
 * face buttons by physical position like a PlayStation pad: B (bottom) is Cross, A (right) Circle,
 * Y (left) Square, X (top) Triangle. Capture is Create, Plus Options, Home PS, Minus the touchpad
 * click it lacks, and ZL/ZR are buttons only, counting as fully pressed triggers. */
static int nintendo_key(int code) {
    switch (code) {
        case 0x131: return 0x131; /* B, bottom  Cross    */
        case 0x130: return 0x132; /* A, right   Circle   */
        case 0x134: return 0x130; /* Y, left    Square   */
        case 0x133: return 0x133; /* X, top     Triangle */
        case 0x136: return 0x134; /* L          L1       */
        case 0x137: return 0x135; /* R          R1       */
        case 0x138: return 0x136; /* ZL         L2       */
        case 0x139: return 0x137; /* ZR         R2       */
        case 0x135: return 0x138; /* Capture    Create   */
        case 0x13b: return 0x139; /* +          Options  */
        case 0x13c: return 0x13c; /* Home       PS       */
        case 0x13a: return 0x13d; /* -          Touchpad */
        case 0x13d: return 0x13a; /* L stick    L3       */
        case 0x13e: return 0x13b; /* R stick    R3       */
        default: return -1;
    }
}

/* the Sixaxis layout's own bit order, as LG's uhid order (docs/ds3-map-observed.txt) */
static int ds3_key(int code) {
    switch (code) {
        case DS3_SQUARE: return 0x130;
        case DS3_CROSS: return 0x131;
        case DS3_CIRCLE: return 0x132;
        case DS3_TRIANGLE: return 0x133;
        case DS3_L1: return 0x134;
        case DS3_R1: return 0x135;
        case DS3_L2: return 0x136;
        case DS3_R2: return 0x137;
        case DS3_SELECT: return 0x138;
        case DS3_START: return 0x139;
        case DS3_L3: return 0x13a;
        case DS3_R3: return 0x13b;
        case DS3_PS: return 0x13c;
        default: return -1;
    }
}

/* the DS3's trigger travel is a pressure on its own axis, where the uhid map has ABS_RX / ABS_RY */
static int ds3_abs(int code) {
    switch (code) {
        case DS3_L2_AXIS: return ABS_RX;
        case DS3_R2_AXIS: return ABS_RY;
        default: return code;
    }
}

/* the layout's own codes, normalised to the uhid ones as they are read; -1: no table knows it */
static int layout_key(int code) {
    if (g_layout == LAYOUT_STD) return std_key(code);
    if (g_layout == LAYOUT_DS3) return ds3_key(code);
    if (g_layout == LAYOUT_NINTENDO) return nintendo_key(code);
    return code;
}

static int layout_abs(int code) {
    if (g_layout == LAYOUT_STD || g_layout == LAYOUT_NINTENDO) return std_abs(code);
    if (g_layout == LAYOUT_DS3) return ds3_abs(code);
    return code;
}

/* the raw code behind a uhid one, for the ranges read at grab: layout_abs() is not its own inverse
 * for the DS3, whose triggers travel on axes of their own */
static int layout_raw_abs(int code) {
    if (g_layout == LAYOUT_DS3) {
        if (code == ABS_RX) return DS3_L2_AXIS;
        if (code == ABS_RY) return DS3_R2_AXIS;
    }
    return layout_abs(code);
}

static const char *btn_name(uint32_t b) {
    static const char *const n[] = { "Cross", "Circle", "Square", "Triangle", "Left",    "Right", "Up",       "Down",
                                     "L1",    "R1",     "L3",     "R3",       "Options", "Share", "Touchpad", "PS" };
    for (int i = 0; i < 16; i++)
        if (b == 1u << i) return n[i];
    return "?";
}

typedef struct { int value, min, max; } axis_t;
static int g_pad_fd = -1;
static unsigned g_pad_serial; /* grabs so far: gamepad_serial() */
static axis_t g_lx = { 128, 0, 255 }, g_ly = { 128, 0, 255 }, g_rx = { 128, 0, 255 }, g_ry = { 128, 0, 255 };
static axis_t g_l2 = { 0, 0, 255 }, g_r2 = { 0, 0, 255 };

/* the raw state the session gets (see gamepad_get); the UI's own keys are driven
 * separately, from the same events */
static struct {
    uint32_t buttons; /* PAD_BTN_* */
    uint16_t touch_x, touch_y;
    bool touch_down;
    bool motion;
    uint32_t motion_seq, motion_ts;
    float gyro[3], accel[3]; /* rad/s and g */
} g_pad;

/* Share + Options = the stream menu. The session gets those two buttons PAD_CHORD_MS late (a
 * one-press delay line each), so a chord is taken out before the console sees either half.
 * `hidden` buttons stay away from the console until released: the chord, and whatever was
 * held when streaming started (the Circle that closed the menu). */
#define CHORD_BTNS (PAD_BTN_SHARE | PAD_BTN_OPTIONS)
static struct {
    Uint32 down_at[2], up_at[2]; /* [0] Share, [1] Options; down_at 0 = nothing to replay */
    uint32_t hidden;
} g_chord;

static int g_ff_id = -1;         /* uploaded FF_RUMBLE effect id, -1 when unavailable */
static uint8_t g_rum_l, g_rum_r; /* the magnitudes last applied */
static bool g_ff_warned;         /* log a failed rumble upload once */
static int g_hatx, g_haty;
static uint8_t g_ds3_dpad; /* the DS3's D-pad buttons held (no hat switch: they become hat events) */
static lv_key_t g_dpad_key;
static Uint32 g_dpad_next, g_last_tick;
static char g_pad_path[512], g_pad_name[160];
static uint16_t g_pad_vendor;
static pad_kind_t g_pad_kind = PAD_KIND_DS4;
static bool g_pad_seen; /* attached at least once: offline vs never found */
/* what the node offers: a DualSense on webOS 6 has neither (no EV_FF, no ABS_MT_*), a DualShock 4 both */
static bool g_can_rumble, g_can_touch;

/* webOS 11 (hid-playstation) gives a DualSense's touchpad a node of its own, "<pad name>
 * Touchpad" with the controller's Bluetooth address as its uniq: the click is BTN_LEFT there and
 * the touches ABS_MT_*. It is opened and grabbed next to the pad (docs/dualsense-map-linux-observed.txt). */
static int g_touch_fd = -1, g_touch_slot;
static axis_t g_tx, g_ty;        /* its ranges */
static Uint32 g_touch_next_scan; /* the node can show up just after the pad's */
static int g_touch_tries;        /* looks left for it; a pad without one stops looking */
#define TOUCH_TRIES 5
/* ... and its motion sensors on one more, "<pad name> Motion Sensors": accel on ABS_X/Y/Z, gyro on
 * ABS_RX/RY/RZ, each with its resolution (units per g, per degree/s) and MSC_TIMESTAMP in µs */
static int g_motion_fd = -1;
static int g_mres[6]; /* the resolutions */
static int g_mraw[6]; /* the last raw values */
static bool g_mdirty;
static uint32_t g_mts;
static Uint32 g_motion_next_scan;
static int g_motion_tries; /* looks left for it, as for the touchpad */
#define MOTION_TRIES 5
/* probe mode: the travel of each axis, read at grab, so a stick at full range logs a few lines and not hundreds */
static int g_abs_span[ABS_CNT];
static Uint32 g_pad_next_scan, g_pad_next_health;

pad_state_t gamepad_state(void) { return g_pad_fd >= 0 ? PAD_ONLINE : g_pad_seen ? PAD_OFFLINE : PAD_NONE; }
const char *gamepad_name(void) { return g_pad_name; }
pad_kind_t gamepad_kind(void) { return g_pad_kind; }

static void notify_state(void) {
    if (g_in.hooks.pad_changed) g_in.hooks.pad_changed(gamepad_state());
}

#define GETBIT(b, n) (((const unsigned char *)(b))[(n) / 8] >> ((n) % 8) & 1)
static int looks_like_gamepad(int fd) {
    unsigned char key[(KEY_CNT + 7) / 8] = { 0 }, abs[(ABS_CNT + 7) / 8] = { 0 };
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key)), key) < 0) return 0;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) < 0) return 0;
    int btn = GETBIT(key, BTN_GAMEPAD) || GETBIT(key, BTN_B) || GETBIT(key, BTN_X) || GETBIT(key, BTN_JOYSTICK);
    int sticks = GETBIT(abs, ABS_X) && GETBIT(abs, ABS_Y);
    return btn && sticks;
}

/* The names linux/input-event-codes.h gives a raw code, independent of the map above: a probe log
 * then says which layout the node reports (BTN_SOUTH..BTN_THUMBR is the standard one, see
 * docs/TV-CHECKS.md) and, next to it, what Hotaru made of it. */
static const char *linux_key_name(int code) {
    switch (code) {
        case 0x130: return "BTN_SOUTH";
        case 0x131: return "BTN_EAST";
        case 0x132: return "BTN_C";
        case 0x133: return "BTN_NORTH";
        case 0x134: return "BTN_WEST";
        case 0x135: return "BTN_Z";
        case 0x136: return "BTN_TL";
        case 0x137: return "BTN_TR";
        case 0x138: return "BTN_TL2";
        case 0x139: return "BTN_TR2";
        case 0x13a: return "BTN_SELECT";
        case 0x13b: return "BTN_START";
        case 0x13c: return "BTN_MODE";
        case 0x13d: return "BTN_THUMBL";
        case 0x13e: return "BTN_THUMBR";
        default: return NULL;
    }
}

/* what the webOS map above makes of an axis, for the same log line: a TV whose codes are standard is
 * exactly where ABS_Z and ABS_RX mean something else. Only the axes gamepad_tick() reads are named. */
static const char *axis_role(int code) {
    switch (code) {
        case ABS_X: return "left stick X";
        case ABS_Y: return "left stick Y";
        case DS4_RSTICK_X: return "right stick X";
        case DS4_RSTICK_Y: return "right stick Y";
        case ABS_RX: return "L2";
        case ABS_RY: return "R2";
        case ABS_HAT0X: return "D-pad X";
        case ABS_HAT0Y: return "D-pad Y";
        case ABS_MT_TRACKING_ID:
        case ABS_MT_POSITION_X:
        case ABS_MT_POSITION_Y: return g_can_touch ? "touchpad" : NULL; /* a DS3's pressures */
        default: return NULL;
    }
}

static const char *linux_abs_name(int code) {
    switch (code) {
        case 0x00: return "ABS_X";
        case 0x01: return "ABS_Y";
        case 0x02: return "ABS_Z";
        case 0x03: return "ABS_RX";
        case 0x04: return "ABS_RY";
        case 0x05: return "ABS_RZ";
        case 0x10: return "ABS_HAT0X";
        case 0x11: return "ABS_HAT0Y";
        case 0x2f: return "ABS_MT_SLOT";
        case 0x35: return "ABS_MT_POSITION_X";
        case 0x36: return "ABS_MT_POSITION_Y";
        case 0x39: return "ABS_MT_TRACKING_ID";
        case 0x3a: return "ABS_MT_PRESSURE";
        default: return NULL;
    }
}

/* the DS3's D-pad is four buttons where the other layouts have a hat switch: no table knows them,
 * and they become hat events (see ds3_dpad_event) */
static bool ds3_dpad_button(int code) { return code >= DS3_UP && code <= DS3_LEFT; }
static const char *ds3_dpad_name(int code) {
    switch (code) {
        case DS3_UP: return "D-pad up";
        case DS3_RIGHT: return "D-pad right";
        case DS3_DOWN: return "D-pad down";
        case DS3_LEFT: return "D-pad left";
        default: return NULL;
    }
}

/* probe mode: what the node reports, so a new controller's map can be written from the log */
static void probe_device(int fd) {
    if (!log_probe_on()) return;
    struct input_id id = { 0 };
    ioctl(fd, EVIOCGID, &id);
    log_probe("pad: bus 0x%04x vendor 0x%04x product 0x%04x version 0x%04x", id.bustype, id.vendor, id.product,
              id.version);
    unsigned char key[(KEY_CNT + 7) / 8] = { 0 }, abs[(ABS_CNT + 7) / 8] = { 0 }, ff[(FF_CNT + 7) / 8] = { 0 };
    char line[512];
    size_t n = 0;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key)), key) >= 0)
        for (int c = BTN_MISC; c < KEY_CNT && n < sizeof(line) - 8; c++)
            if (GETBIT(key, c)) n += (size_t)snprintf(line + n, sizeof(line) - n, " 0x%x", c);
    line[n] = 0;
    log_probe("pad: keys%s", n ? line : " none");
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) >= 0)
        for (int c = 0; c < ABS_CNT; c++) {
            struct input_absinfo ai;
            if (GETBIT(abs, c) && ioctl(fd, EVIOCGABS(c), &ai) == 0)
                log_probe("pad: abs 0x%02x %d..%d (flat %d, fuzz %d)", c, ai.minimum, ai.maximum, ai.flat, ai.fuzz);
        }
    if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ff)), ff) >= 0)
        log_probe("pad: force feedback%s%s%s", GETBIT(ff, FF_RUMBLE) ? " rumble" : "",
                  GETBIT(ff, FF_PERIODIC) ? " periodic" : "", GETBIT(ff, FF_CONSTANT) ? " constant" : "");
}

/* probe mode: every button, and an axis whenever it moves an eighth of its range */
/* code: as the node sent it, named in Linux's terms; mapped: what the tables are asked about
 * after the layout's normalisation (the same code on LG's order, -1 for a key they never know) */
static void probe_event(int type, int code, int mapped, int value) {
    if (!log_probe_on()) return;
    if (type == EV_KEY) {
        const char *std = linux_key_name(code), *read = "nothing";
        const char *verb = value == 1 ? "down" : value == 0 ? "up" : "repeat";
        for (size_t i = 0; i < g_btn_map_n; i++)
            if (g_btn_map[i].code == mapped) read = btn_name(g_btn_map[i].btn);
        if (g_layout == LAYOUT_DS3 && ds3_dpad_name(code)) read = ds3_dpad_name(code);
        log_probe("pad: key 0x%x %s %s, Hotaru reads %s", code, verb, std ? std : "unlisted", read);
    } else if (type == EV_ABS && code >= 0 && code < 64) {
        static int last[64];
        static bool seen[64];
        int step = g_abs_span[code] / 8; /* ranges are read at grab: 31 on a 0..255 axis, 1 on the hat */
        if (step < 1) step = 1;
        if (seen[code] && abs(value - last[code]) < step) return;
        seen[code] = true;
        last[code] = value;
        const char *std = linux_abs_name(code), *read = axis_role(mapped);
        log_probe("pad: abs 0x%02x%s%s = %d, Hotaru reads %s", code, std ? " " : "", std ? std : "", value,
                  read ? read : "nothing");
    }
}

/* ---------- battery (the HID device's power_supply) ---------- */

/* On webOS 6 hid-sony publishes the DualShock 4's level on the pad's uhid node, in
 * <hid device>/power_supply/<name>/capacity; on webOS 11 hid-playstation publishes the DualSense's
 * battery (ps-controller-battery-<mac>) and the same lookup finds it. Rather than enumerate
 * /sys/class/power_supply, the pad's own input node leads there: /sys/class/input/eventN/device
 * resolves to inputN, which sits in the HID device's input/ directory, so the HID device that owns
 * the power_supply is two levels up. A DualSense on webOS 6 is only hid-generic, which registers no
 * battery: no node, no reading. hid-nintendo (a Switch Pro Controller) gives no percentage, only a
 * capacity_level word, which is mapped to a rough share. See docs/pad-battery-observed.txt and
 * docs/dualsense-map-linux-observed.txt. */
static int battery_level(const char *word) {
    static const struct {
        const char *word;
        int pct;
    } levels[] = { { "Full", 100 }, { "High", 75 }, { "Normal", 50 }, { "Low", 25 }, { "Critical", 5 } };
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++)
        if (!strcmp(word, levels[i].word)) return levels[i].pct;
    return -1; /* "Unknown" */
}

bool gamepad_battery(int *pct) {
    if (g_pad_fd < 0 || !pct) return false;
    const char *node = strrchr(g_pad_path, '/');
    if (!node || !node[1]) return false;
    char dir[512], path[800];
    snprintf(dir, sizeof(dir), "%s/%s/device/../../power_supply", sys_input_dir(), node + 1);
    DIR *d = opendir(dir);
    if (!d) return false;
    bool ok = false;
    for (struct dirent *e; !ok && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        int v = -1;
        snprintf(path, sizeof(path), "%s/%s/capacity", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fscanf(f, "%d", &v) != 1) v = -1;
            fclose(f);
        } else {
            snprintf(path, sizeof(path), "%s/%s/capacity_level", dir, e->d_name);
            f = fopen(path, "r");
            if (!f) continue;
            char word[16] = { 0 };
            if (fscanf(f, "%15s", word) == 1) v = battery_level(word);
            fclose(f);
        }
        ok = v >= 0 && v <= 100;
        if (ok) *pct = v;
    }
    closedir(d);
    return ok;
}

/* the pad charges (or is full on a charger): its power_supply status, as hid-playstation and hid-sony
 * publish it. A DualSense on a charger can keep its last low level for a long time, so a low-battery
 * warning waits while this is true. */
unsigned gamepad_serial(void) { return g_pad_serial; }

bool gamepad_battery_charging(void) {
    if (g_pad_fd < 0) return false;
    const char *node = strrchr(g_pad_path, '/');
    if (!node || !node[1]) return false;
    char dir[512], path[800], word[24];
    snprintf(dir, sizeof(dir), "%s/%s/device/../../power_supply", sys_input_dir(), node + 1);
    DIR *d = opendir(dir);
    if (!d) return false;
    bool charging = false;
    for (struct dirent *e; !charging && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s/status", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fscanf(f, "%23s", word) == 1) charging = !strcmp(word, "Charging") || !strcmp(word, "Full");
        fclose(f);
    }
    closedir(d);
    return charging;
}

/* ---------- adaptive triggers (the pad's hidraw node) ---------- */

/* A DualSense's trigger effects have no evdev interface (see dstrigger.h): they go to the hidraw node
 * of the same HID device, found the way the battery is, in <hid device>/hidraw/. On webOS 11 the node is
 * root, group 505, 0660, and the app opens it for writing (docs/dualsense-map-linux-observed.txt, the hidraw
 * part). webOS 6 makes none (docs/dualsense-map-observed.txt). Without it, the triggers stay plain and
 * everything else works as before. */
#ifndef BUS_BLUETOOTH
#define BUS_BLUETOOTH 0x05
#endif
static int g_hidraw_fd = -1;
static bool g_hidraw_bt;
static uint8_t g_hidraw_seq;
static bool g_trig_set;                 /* an effect other than off was sent: free the triggers before letting go */
static ds_trigger_t g_trig_l, g_trig_r; /* what the pad plays now, as far as the writes went through */
/* what the game asked for last: written again when the node opens */
static ds_trigger_t g_want_l = { .mode = DS_TRIGGER_OFF }, g_want_r = { .mode = DS_TRIGGER_OFF };
static bool g_trig_allowed = true;             /* the console's trigger effect intensity is not Off */
static uint8_t g_trig_power = DS_POWER_STRONG; /* its strength, in the report */

static const char *hidraw_dev_dir(void) {
    const char *env = getenv("HOTARU_HIDRAW_DIR");
    return env && *env ? env : "/dev";
}

static void hidraw_send(const ds_trigger_t *l, const ds_trigger_t *r) {
    if (g_hidraw_fd < 0) return;
    uint8_t buf[DS_REPORT_MAX];
    size_t n = ds_trigger_report(buf, g_hidraw_bt, g_hidraw_seq++, l, r, g_trig_power);
    if (write(g_hidraw_fd, buf, n) != (ssize_t)n) return; /* best effort: the pad may be gone */
    g_trig_l = *l;
    g_trig_r = *r;
    g_trig_set = l->mode != DS_TRIGGER_OFF || r->mode != DS_TRIGGER_OFF;
}

static const ds_trigger_t g_trig_off = { .mode = DS_TRIGGER_OFF };

static void hidraw_close(void) {
    if (g_hidraw_fd < 0) return;
    dsh_stop(); /* the haptics sender writes to the same fd */
    if (g_trig_set)
        hidraw_send(&g_trig_off, &g_trig_off); /* no resistance left behind, in other apps or on the console */
    close(g_hidraw_fd);
    g_hidraw_fd = -1;
    g_trig_set = false;
    /* the write above fails when the node is already gone: a pad that comes back starts plain either way */
    g_trig_l = g_trig_r = g_trig_off;
}

static void hidraw_open(int pad_fd, const char *pad_path, const char *pad_name) {
    hidraw_close();
    if (!strstr(pad_name, "DualSense")) return;
    const char *node = strrchr(pad_path, '/');
    if (!node || !node[1]) return;
    struct input_id id;
    bool bt = ioctl(pad_fd, EVIOCGID, &id) == 0 && id.bustype == BUS_BLUETOOTH;
    char dir[512], dev[700];
    if (bt) {
        /* Over Bluetooth only on hid-playstation: on webOS 6 the pad sits on hid-generic behind LG's stack, and
         * a few output reports there stop its input until the pad is turned off and on */
        char link[512], target[512];
        snprintf(link, sizeof(link), "%s/%s/device/../../driver", sys_input_dir(), node + 1);
        ssize_t n = readlink(link, target, sizeof(target) - 1);
        target[n > 0 ? n : 0] = 0;
        const char *drv = strrchr(target, '/');
        drv = drv ? drv + 1 : target;
        if (strcmp(drv, "playstation") != 0) {
            log_msg("gamepad: adaptive triggers no (Bluetooth on %s, not hid-playstation)", drv[0] ? drv : "no driver");
            return;
        }
    }
    snprintf(dir, sizeof(dir), "%s/%s/device/../../hidraw", sys_input_dir(), node + 1);
    DIR *d = opendir(dir);
    if (!d) {
        log_msg("gamepad: adaptive triggers no (no hidraw node)");
        return;
    }
    dev[0] = 0;
    for (struct dirent *e; (e = readdir(d));)
        if (!strncmp(e->d_name, "hidraw", 6)) {
            snprintf(dev, sizeof(dev), "%s/%s", hidraw_dev_dir(), e->d_name);
            break;
        }
    closedir(d);
    if (!dev[0]) {
        log_msg("gamepad: adaptive triggers no (no hidraw node)");
        return;
    }
    g_hidraw_fd = open(dev, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (g_hidraw_fd < 0) {
        log_msg("gamepad: adaptive triggers no (%s: %s)", dev, strerror(errno));
        return;
    }
    g_hidraw_bt = bt;
    g_hidraw_seq = 0;
    g_trig_set = false;
    g_trig_l = g_trig_r = g_trig_off;
    log_msg("gamepad: adaptive triggers yes (%s, %s)", dev, g_hidraw_bt ? "Bluetooth" : "USB");
    /* over USB the haptics are a sound card (not done here); over Bluetooth they are report 0x32 */
    if (g_hidraw_bt)
        log_msg("gamepad: HD haptics %s", dsh_start(g_hidraw_fd) ? "yes (Bluetooth report 0x32)" : "no (no thread)");
    /* a pad switched off and on during a stream: the console may send an effect only when it changes, so the
     * last one goes out again now */
    if (g_trig_allowed && (g_want_l.mode != DS_TRIGGER_OFF || g_want_r.mode != DS_TRIGGER_OFF))
        hidraw_send(&g_want_l, &g_want_r);
}

void gamepad_triggers(const uint8_t left[11], const uint8_t right[11]) {
    ds_trigger_t l, r;
    l.mode = left[0];
    memcpy(l.param, left + 1, DS_TRIGGER_PARAMS);
    r.mode = right[0];
    memcpy(r.param, right + 1, DS_TRIGGER_PARAMS);
    g_want_l = l; /* kept with no node open too: a pad that comes back gets it (hidraw_open) */
    g_want_r = r;
    if (g_hidraw_fd < 0 || !g_trig_allowed) return;
    if (!memcmp(&l, &g_trig_l, sizeof(l)) && !memcmp(&r, &g_trig_r, sizeof(r))) return;
    hidraw_send(&l, &r);
}

void gamepad_triggers_off(void) {
    g_want_l = g_want_r = g_trig_off;
    if (g_hidraw_fd < 0 || !g_trig_set) return;
    hidraw_send(&g_trig_off, &g_trig_off);
}

/* the console's trigger effect intensity: Off frees the triggers and drops the effects that follow (as
 * chiaki-ng does); a new strength goes out with the effect the game asked for last */
void gamepad_triggers_power(trig_power_t power) {
    static const uint8_t bytes[] = { [TRIG_POWER_WEAK] = DS_POWER_WEAK,
                                     [TRIG_POWER_MEDIUM] = DS_POWER_MEDIUM,
                                     [TRIG_POWER_STRONG] = DS_POWER_STRONG };
    bool allowed = power != TRIG_POWER_OFF;
    uint8_t byte = allowed ? bytes[power] : g_trig_power;
    if (allowed == g_trig_allowed && byte == g_trig_power) return;
    g_trig_allowed = allowed;
    g_trig_power = byte;
    if (g_hidraw_fd < 0) return;
    if (!allowed) {
        if (g_trig_set) hidraw_send(&g_trig_off, &g_trig_off);
    } else if (g_want_l.mode != DS_TRIGGER_OFF || g_want_r.mode != DS_TRIGGER_OFF) {
        hidraw_send(&g_want_l, &g_want_r);
    }
}

static void motion_close(void) {
    if (g_motion_fd < 0) return;
    ioctl(g_motion_fd, EVIOCGRAB, 0);
    close(g_motion_fd);
    g_motion_fd = -1;
    g_pad.motion = false;
}

/* a node the pad's driver adds next to it: the pad's name with `suffix` (" Touchpad", " Motion Sensors"), the same
 * uniq when both have one, and the ABS bits it must have (bit_b < 0: one bit is enough). Opened non-blocking; its
 * fd, or -1, with its path and name for the log */
static int sibling_open(const char *pad_path, int pad_fd, const char *pad_name, const char *suffix, int bit_a,
                        int bit_b, char *path_out, size_t path_cap, char *name_out, size_t name_cap) {
    char want[200], uniq[64] = { 0 };
    snprintf(want, sizeof(want), "%s%s", pad_name, suffix);
    bool have_uniq = ioctl(pad_fd, EVIOCGUNIQ(sizeof(uniq) - 1), uniq) >= 0 && uniq[0];
    const char *in_dir = input_dir();
    DIR *d = opendir(in_dir);
    if (!d) return -1;
    int found = -1;
    struct dirent *e;
    while (found < 0 && (e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[512]; /* input_dir() + d_name (up to 255) */
        snprintf(path, sizeof(path), "%s/%s", in_dir, e->d_name);
        if (!strcmp(path, pad_path)) continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[200] = { 0 }, u[64] = { 0 };
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        unsigned char abs[(ABS_CNT + 7) / 8] = { 0 };
        bool mine = !strcmp(name, want) &&
                    (!have_uniq || (ioctl(fd, EVIOCGUNIQ(sizeof(u) - 1), u) >= 0 && !strcmp(u, uniq))) &&
                    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) >= 0 && GETBIT(abs, bit_a) &&
                    (bit_b < 0 || GETBIT(abs, bit_b));
        if (!mine) {
            close(fd);
            continue;
        }
        found = fd;
        snprintf(path_out, path_cap, "%s", path);
        snprintf(name_out, name_cap, "%s", name);
    }
    closedir(d);
    return found;
}

/* the pad's own motion node: accel on ABS_X/Y/Z and gyro on ABS_RX/RY/RZ */
static bool motion_open(const char *pad_path, int pad_fd, const char *pad_name) {
    char path[512], name[200];
    int fd = sibling_open(pad_path, pad_fd, pad_name, " Motion Sensors", ABS_RX, ABS_X, path, sizeof(path), name,
                          sizeof(name));
    if (fd < 0) return false;
    for (int a = 0; a < 6; a++) { /* ABS_X..ABS_RZ are 0..5 */
        struct input_absinfo ai;
        g_mres[a] = a < 3 ? 8192 : 1024; /* hid-playstation's, when the node does not say */
        if (ioctl(fd, EVIOCGABS(a), &ai) == 0 && ai.resolution > 0) g_mres[a] = ai.resolution;
        g_mraw[a] = a == ABS_Y ? g_mres[a] : 0; /* at rest: 1 g down */
    }
    if (ioctl(fd, EVIOCGRAB, 1) < 0) log_msg("gamepad: motion %s grab FAILED: %s", path, strerror(errno));
    g_motion_fd = fd;
    g_mdirty = false;
    log_msg("gamepad: motion %s \"%s\" (accel %d/g, gyro %d per degree/s)", path, name, g_mres[0], g_mres[3]);
    return true;
}

static void touch_close(void) {
    if (g_touch_fd < 0) return;
    ioctl(g_touch_fd, EVIOCGRAB, 0);
    close(g_touch_fd);
    g_touch_fd = -1;
}

/* the pad's own touchpad node: the same name with " Touchpad", the same uniq when both have one */
static bool touch_open(const char *pad_path, int pad_fd, const char *pad_name) {
    char path[512], name[200];
    int fd = sibling_open(pad_path, pad_fd, pad_name, " Touchpad", ABS_MT_POSITION_X, -1, path, sizeof(path), name,
                          sizeof(name));
    if (fd < 0) return false;
    struct input_absinfo ai;
    g_tx = (axis_t){ .min = 0, .max = 1919 }; /* hid-playstation's 1920 x 1080 when the node does not say */
    g_ty = (axis_t){ .min = 0, .max = 1079 };
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > ai.minimum) {
        g_tx.min = ai.minimum;
        g_tx.max = ai.maximum;
    }
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > ai.minimum) {
        g_ty.min = ai.minimum;
        g_ty.max = ai.maximum;
    }
    if (ioctl(fd, EVIOCGRAB, 1) < 0) log_msg("gamepad: touchpad %s grab FAILED: %s", path, strerror(errno));
    g_touch_fd = fd;
    g_touch_slot = 0;
    log_msg("gamepad: touchpad %s \"%s\" (x %d..%d, y %d..%d)", path, name, g_tx.min, g_tx.max, g_ty.min, g_ty.max);
    return true;
}

/* every touch leaves here in one range, a PS5's 0..1919 x 0..1079 (chiaki-ng gui/src/streamsession.cpp),
 * whichever node and pad it came from; app.c rescales it for a PS4 */
static uint16_t touch_scale(const axis_t *a, int v, int top) {
    if (a->max <= a->min) return 0;
    if (v < a->min) v = a->min;
    if (v > a->max) v = a->max;
    return (uint16_t)((int32_t)(v - a->min) * top / (a->max - a->min));
}

/* ---------- more than one controller ----------
 * A session carries one controller. With several attached the scan used to take the first in
 * directory order (in practice the one switched on last), and webOS read the others as arrow keys.
 * Now a PlayStation pad goes first (DualSense, DualShock 4, DualShock 3, then any other), the
 * others are held too (grabbed and their input dropped, so webOS does not act on them), and a
 * better one that turns up later takes over. */
#define PAD_HELD_MAX   4
#define PAD_RECHECK_MS 3000 /* attached: look for a better or an extra controller this often */
static struct {
    bool used;
    int fd;
    char path[512];
} g_held[PAD_HELD_MAX];
static Uint32 g_pad_next_recheck;
static unsigned g_nodes_sig; /* the event nodes input_dir() listed at the last look */
static int g_relooks;        /* looks left after a change: a new node can take a moment to open */
#define PAD_RELOOKS 3
/* A controller is grabbed a moment after webOS has seen it: a button pressed then is a key down whose
 * key up never comes, and SDL repeats it in the UI on its own. After each grab the keyboard is reset,
 * three times: a key down webOS had queued can still arrive after the first reset (seen 16 ms later). */
static const Uint32 k_keys_reset_ms[] = { 800, 1600, 3000 };
static Uint32 g_keys_reset_at, g_keys_grab_at;
static int g_keys_reset_step;
static void keys_reset(void) {
    static void (*reset)(void);
    static bool looked;
    if (!looked) { /* SDL 2.24+: looked up, so an older SDL on the TV still loads the app */
        looked = true;
        void *self = SDL_LoadObject(NULL);
        if (self) reset = (void (*)(void))SDL_LoadFunction(self, "SDL_ResetKeyboard");
    }
    int n = 0;
    const Uint8 *ks = SDL_GetKeyboardState(&n);
    bool any = false;
    for (int i = 0; i < n && !any; i++) any = ks[i] != 0;
    if (!any) return;
    log_msg("gamepad: keys still down after a grab: released (%s)", reset ? "SDL_ResetKeyboard" : "not available");
    if (reset) reset();
}

static void keys_reset_soon(void) {
    g_keys_grab_at = SDL_GetTicks();
    g_keys_reset_step = 0;
    g_keys_reset_at = g_keys_grab_at + k_keys_reset_ms[0];
}

/* a cheap fingerprint of the input devices present: names only, nothing is opened. Opening every
 * node on a timer stalled the pad on webOS 11, so the full look runs only when this changes.
 * webOS keeps event0..31 in /dev/input whether a device is there or not; /sys/class/input lists
 * only the ones that are, so both are hashed */
static unsigned dir_sig(const char *dir, unsigned h) {
    DIR *d = opendir(dir);
    if (!d) return h;
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        unsigned x = 0;
        for (const char *c = e->d_name; *c; c++) x = x * 31u + (unsigned char)*c;
        h ^= x * 16777619u; /* order-free: directory order may change */
    }
    closedir(d);
    return h;
}
static unsigned nodes_sig(void) { return dir_sig(sys_input_dir(), dir_sig(input_dir(), 2166136261u) * 2654435761u); }

static int pad_rank(const char *name, uint16_t vendor) {
    if (strstr(name, "DualSense")) return 0;
    /* DualShock 4: "Wireless Controller" over Bluetooth, "Sony ... Wireless Controller" over USB;
     * requiring Sony's vendor id (or exact BT name if EVIOCGID gave 0) keeps "Xbox Wireless Controller" out */
    if ((vendor == VENDOR_SONY && strstr(name, "Wireless Controller")) ||
        (vendor == 0 && strcmp(name, "Wireless Controller") == 0))
        return 1;
    if (strstr(name, "PLAYSTATION(R)3")) return 2;
    return 3;
}

static bool is_tv_node(const char *name) {
    return strncmp(name, "LGE", 3) == 0 || strncmp(name, "LG ", 3) == 0 || strcmp(name, "Smart Remote RCU Input") == 0;
}

/* the best controller in input_dir(): its path into best ("" when none), its rank, and how many there are */
static int pick_pad(char *best, size_t cap, int *count) {
    int rank = 99;
    *count = 0;
    best[0] = '\0';
    const char *in_dir = input_dir();
    DIR *d = opendir(in_dir);
    if (!d) return rank;
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[512]; /* input_dir() + d_name (up to 255) */
        snprintf(path, sizeof(path), "%s/%s", in_dir, e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[160] = { 0 };
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        struct input_id id = { 0 };
        bool pad = !is_tv_node(name) && looks_like_gamepad(fd);
        if (pad && ioctl(fd, EVIOCGID, &id) < 0) id.vendor = 0;
        close(fd);
        if (!pad) continue;
        (*count)++;
        int r = pad_rank(name, id.vendor);
        if (r < rank) {
            rank = r;
            snprintf(best, cap, "%s", path);
        }
    }
    closedir(d);
    return rank;
}

static bool held(const char *path) {
    for (int i = 0; i < PAD_HELD_MAX; i++)
        if (g_held[i].used && !strcmp(g_held[i].path, path)) return true;
    return false;
}

/* a held controller's fd, out of its slot (still grabbed): -1 when the path is not held */
static int take_held(const char *path) {
    for (int i = 0; i < PAD_HELD_MAX; i++)
        if (g_held[i].used && !strcmp(g_held[i].path, path)) {
            g_held[i].used = false;
            return g_held[i].fd;
        }
    return -1;
}

/* the controller in use, moved to the held ones without letting go of its grab: webOS never
 * sees its buttons in between (they would turn into arrow keys that stay pressed in the UI) */
static bool hold_fd(int fd, const char *path) {
    for (int i = 0; i < PAD_HELD_MAX; i++)
        if (!g_held[i].used) {
            g_held[i].used = true;
            g_held[i].fd = fd;
            snprintf(g_held[i].path, sizeof(g_held[i].path), "%s", path);
            return true;
        }
    return false;
}

/* nothing on the controller is held: no button, the D-pad at rest and both sticks near the middle. A
 * grab while webOS has a press from it keeps the release from webOS, which then repeats that key
 * for good, also in its home screen and in other apps after Hotaru closed (Right, on an OLED48C55LA).
 * So a controller is grabbed only once it is idle, and a later scan grabs it then. */
static bool pad_idle(int fd, const char *path) {
    unsigned char down[(KEY_CNT + 7) / 8] = { 0 };
    if (ioctl(fd, EVIOCGKEY(sizeof(down)), down) >= 0)
        for (size_t i = 0; i < sizeof(down); i++)
            if (down[i]) {
                log_msg("gamepad %s: a button is down, grabbed once it is released", path);
                return false;
            }
    static const int axes[] = { ABS_HAT0X, ABS_HAT0Y, ABS_X, ABS_Y, ABS_RX, ABS_RY };
    for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
        struct input_absinfo ai;
        if (ioctl(fd, EVIOCGABS(axes[i]), &ai) != 0 || ai.maximum <= ai.minimum) continue;
        int mid = (ai.minimum + ai.maximum) / 2, span = ai.maximum - ai.minimum;
        bool hat = axes[i] == ABS_HAT0X || axes[i] == ABS_HAT0Y;
        /* a stick past 40% of its half range is a direction to webOS; a trigger on RX/RY (LG uhid) rests
         * at its minimum, so only a hat and a stick centred in its range count */
        bool centred_axis = hat || (ai.value - ai.minimum) * 4 > span; /* not a trigger at rest */
        int off = ai.value > mid ? ai.value - mid : mid - ai.value;
        if (centred_axis && (hat ? ai.value != 0 : off * 5 > span)) {
            log_msg("gamepad %s: axis 0x%02x off centre (%d), grabbed once it is back", path, axes[i], ai.value);
            return false;
        }
    }
    return true;
}

static bool g_hold_busy; /* hold_others() skipped a controller that was in use: look again */

/* grab every other controller, so webOS does not turn its buttons into arrow keys */
static void hold_others(void) {
    const char *in_dir = input_dir();
    DIR *d = opendir(in_dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[512]; /* input_dir() + d_name (up to 255) */
        snprintf(path, sizeof(path), "%s/%s", in_dir, e->d_name);
        if (!strcmp(path, g_pad_path) || held(path)) continue;
        int slot = -1;
        for (int i = 0; i < PAD_HELD_MAX && slot < 0; i++)
            if (!g_held[i].used) slot = i;
        if (slot < 0) break;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st_fd; /* writable, as the pad in use is: a held one can take over with its rumble */
        if (fstat(fd, &st_fd) == 0 && !S_ISFIFO(st_fd.st_mode)) {
            int rw = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (rw >= 0) {
                close(fd);
                fd = rw;
            }
        }
        char name[160] = { 0 };
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        if (is_tv_node(name) || !looks_like_gamepad(fd)) {
            close(fd);
            continue;
        }
        if (!pad_idle(fd, path)) {
            g_hold_busy = true;
            close(fd);
            continue;
        }
        if (ioctl(fd, EVIOCGRAB, 1) < 0) {
            close(fd);
            continue;
        }
        g_held[slot].used = true;
        g_held[slot].fd = fd;
        snprintf(g_held[slot].path, sizeof(g_held[slot].path), "%s", path);
        log_msg("gamepad %s \"%s\" held, not used (one controller at a time)", path, name);
        keys_reset_soon(); /* webOS may have read it before the grab, as with the one in use */
        log_event(LOG_OK, "INPUT", "Two controllers: using %s", g_pad_name);
    }
    closedir(d);
}

/* drop what the held controllers send; one that is gone frees its slot */
static void drain_held(void) {
    struct input_event ev;
    for (int i = 0; i < PAD_HELD_MAX; i++) {
        if (!g_held[i].used) continue;
        ssize_t n;
        while ((n = read(g_held[i].fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {}
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            close(g_held[i].fd);
            g_held[i].used = false;
        }
    }
}

bool gamepad_try_acquire(void) {
    int count = 0;
    char want[512];
    pick_pad(want, sizeof(want), &count);
    const char *in_dir = input_dir();
    DIR *d = opendir(in_dir);
    if (!d) return false;
    struct dirent *e;
    while (g_pad_fd < 0 && (e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[512]; /* input_dir() + d_name (up to 255) */
        snprintf(path, sizeof(path), "%s/%s", in_dir, e->d_name);
        /* a held controller is taken as it is, still grabbed; the other held ones stay held */
        int fd = want[0] && !strcmp(path, want) ? take_held(path) : -1;
        bool adopted = fd >= 0;
        if (!adopted && held(path)) continue;
        if (!adopted) fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        /* rumble needs a writable fd (the probe uploaded an FF_RUMBLE effect). A FIFO
         * (host tests) stays read-only: an extra writer would hide EOF on unplug. */
        struct stat st_fd;
        if (!adopted && fstat(fd, &st_fd) == 0 && !S_ISFIFO(st_fd.st_mode)) {
            int rw = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (rw >= 0) {
                close(fd);
                fd = rw;
            }
        }
        char name[160] = { 0 };
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        /* the TV's own nodes: "LGE ..." / "LG ..." and, on webOS 11, the virtual "Smart Remote RCU Input"
         * (keys 0x100..0x153 and ABS_X/Y, so it passes looks_like_gamepad) */
        bool lg = is_tv_node(name), pad = !lg && looks_like_gamepad(fd);
        log_probe("pad: %s \"%s\": %s", path, name, lg ? "the TV's own, skipped" : pad ? "a gamepad" : "not a gamepad");
        if (!pad || (want[0] && strcmp(path, want) != 0)) { /* not a pad, or not the best of several */
            close(fd);
            continue;
        }
        if (!adopted && !pad_idle(fd, path)) { /* the next scan, PAD_RESCAN_MS on, tries again */
            close(fd);
            continue;
        }
        unsigned char keys[(KEY_CNT + 7) / 8] = { 0 };
        bool std = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 && GETBIT(keys, BTN_THUMBR) &&
                   !GETBIT(keys, BTN_Z) && !GETBIT(keys, BTN_C);
        struct input_id id = { 0 };
        bool have_id = ioctl(fd, EVIOCGID, &id) >= 0;
        bool nintendo = have_id && id.vendor == VENDOR_NINTENDO && GETBIT(keys, BTN_THUMBR);
        g_layout = LAYOUT_UHID;
        if (std) g_layout = LAYOUT_STD;
        else if (nintendo) g_layout = LAYOUT_NINTENDO;
        else if (strstr(name, "PLAYSTATION(R)3")) g_layout = LAYOUT_DS3;
        g_pad_vendor = have_id ? id.vendor : 0;
        /* One classification for layout, kind, UI title, art and menu chord hint */
        if (strstr(name, "DualSense")) g_pad_kind = PAD_KIND_DUALSENSE;
        else if (strstr(name, "PLAYSTATION(R)3")) g_pad_kind = PAD_KIND_DS3;
        else if (g_layout == LAYOUT_NINTENDO) g_pad_kind = PAD_KIND_SWITCH_PRO;
        else g_pad_kind = PAD_KIND_DS4;
        log_msg("gamepad %s: %s layout", path,
                g_layout == LAYOUT_STD        ? "standard Linux (BTN_THUMBR, no BTN_C/Z)"
                : g_layout == LAYOUT_NINTENDO ? "Switch Pro Controller (vendor 0x057e), mapped by position"
                : g_layout == LAYOUT_DS3      ? "hid-sony Sixaxis (DualShock 3)"
                                              : "LG uhid");
        if (adopted) log_msg("gamepad %s \"%s\" taken from the held ones, still grabbed", path, name);
        else if (ioctl(fd, EVIOCGRAB, 1) < 0) log_msg("gamepad %s grab FAILED: %s", path, strerror(errno));
        else log_msg("gamepad %s \"%s\" grabbed", path, name);
        struct {
            int code;
            axis_t *axis;
        } axes[] = { { ABS_X, &g_lx },        { ABS_Y, &g_ly },  { DS4_RSTICK_X, &g_rx },
                     { DS4_RSTICK_Y, &g_ry }, { ABS_RX, &g_l2 }, { ABS_RY, &g_r2 } };
        for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
            struct input_absinfo ai;
            int code = layout_raw_abs(axes[i].code);
            if (ioctl(fd, EVIOCGABS(code), &ai) == 0 && ai.maximum > ai.minimum) {
                axes[i].axis->min = ai.minimum;
                axes[i].axis->max = ai.maximum;
                axes[i].axis->value = (ai.minimum + ai.maximum) / 2;
            }
        }
        g_l2.value = g_l2.min; /* a released trigger is at the axis minimum, not the middle */
        g_r2.value = g_r2.min;
        /* named by the code each range came from: on the standard layout the right stick is RX/RY
         * and the triggers Z/RZ; a DualShock 3's triggers are pressures on 0x30/0x31 */
        bool std_axes = g_layout == LAYOUT_STD || g_layout == LAYOUT_NINTENDO;
        const char *rsx = std_axes ? "RX" : "Z", *rsy = std_axes ? "RY" : "RZ";
        const char *l2 = g_layout == LAYOUT_NINTENDO ? "ZL" : std_axes ? "Z" : g_layout == LAYOUT_DS3 ? "0x30" : "RX";
        const char *r2 = g_layout == LAYOUT_NINTENDO ? "ZR" : std_axes ? "RZ" : g_layout == LAYOUT_DS3 ? "0x31" : "RY";
        log_msg("pad abs X %d..%d Y %d..%d %s %d..%d %s %d..%d %s %d..%d %s %d..%d", g_lx.min, g_lx.max, g_ly.min,
                g_ly.max, rsx, g_rx.min, g_rx.max, rsy, g_ry.min, g_ry.max, l2, g_l2.min, g_l2.max, r2, g_r2.min,
                g_r2.max);
        snprintf(g_pad_path, sizeof(g_pad_path), "%s", path);
        snprintf(g_pad_name, sizeof(g_pad_name), "%s", name);
        if (strstr(name, "DualSense")) {
            g_btn_map = g_dualsense_buttons;
            g_btn_map_n = sizeof(g_dualsense_buttons) / sizeof(g_dualsense_buttons[0]);
        } else {
            g_btn_map = g_ds4_buttons;
            g_btn_map_n = sizeof(g_ds4_buttons) / sizeof(g_ds4_buttons[0]);
        }
        unsigned char ff[(FF_CNT + 7) / 8] = { 0 }, abs_bits[(ABS_CNT + 7) / 8] = { 0 };
        g_can_rumble = ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ff)), ff) >= 0 && GETBIT(ff, FF_RUMBLE);
        /* A DualShock 3 has no touchpad, but it sends its button pressures on axes named ABS_MT_*
         * too (0x35 among them), so its kind decides, not the bitmap (docs/ds3-map-observed.txt) */
        bool has_mt =
            ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) >= 0 && GETBIT(abs_bits, ABS_MT_POSITION_X);
        g_can_touch = has_mt && g_layout != LAYOUT_DS3;
        touch_close();
        if (g_can_touch) { /* touches on the pad's own node (a DualShock 4 on LG's uhid): a DS4's range */
            struct input_absinfo ai;
            g_tx = (axis_t){ .min = 0, .max = 1919 };
            g_ty = (axis_t){ .min = 0, .max = 941 };
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > ai.minimum)
                g_tx = (axis_t){ .min = ai.minimum, .max = ai.maximum };
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > ai.minimum)
                g_ty = (axis_t){ .min = ai.minimum, .max = ai.maximum };
        }
        if (!g_can_touch && g_layout == LAYOUT_STD) g_can_touch = touch_open(path, fd, name);
        motion_close();
        if (g_layout == LAYOUT_STD) motion_open(path, fd, name);
        hidraw_open(fd, path, name);
        g_motion_next_scan = SDL_GetTicks() + PAD_RESCAN_MS;
        g_motion_tries = MOTION_TRIES;
        memset(g_abs_span, 0, sizeof(g_abs_span));
        for (int c = 0; c < ABS_CNT; c++) {
            struct input_absinfo ai;
            if (GETBIT(abs_bits, c) && ioctl(fd, EVIOCGABS(c), &ai) == 0 && ai.maximum > ai.minimum)
                g_abs_span[c] = ai.maximum - ai.minimum;
        }
        log_msg("gamepad: rumble %s, touchpad %s", g_can_rumble ? "yes" : "no",
                g_touch_fd >= 0               ? "touches and click (own node)"
                : g_can_touch                 ? "touches and click"
                : g_layout == LAYOUT_STD      ? "on its own node, not found yet"
                : g_layout == LAYOUT_DS3      ? "none"
                : g_layout == LAYOUT_NINTENDO ? "none (Minus is its click)"
                                              : "click only");
        probe_device(fd);
        memset(&g_pad, 0, sizeof(g_pad));
        g_ds3_dpad = 0;
        g_ff_id = -1;
        g_rum_l = g_rum_r = 0;
        g_pad_fd = fd;
        g_pad_serial++;
        g_pad_seen = true;
        int pct;
        if (gamepad_battery(&pct)) log_msg("gamepad: battery %d%%", pct);
        g_pad_next_health = SDL_GetTicks() + PAD_HEALTH_MS;
        g_touch_next_scan = SDL_GetTicks() + PAD_RESCAN_MS;
        g_touch_tries = TOUCH_TRIES;
        g_last_tick = 0;
    }
    closedir(d);
    if (g_pad_fd >= 0) {
        if (count > 1) {
            g_hold_busy = false;
            hold_others();
            if (g_hold_busy) g_relooks = 1; /* look again until the busy one is idle */
        }
        keys_reset_soon();
        g_pad_next_recheck = SDL_GetTicks() + PAD_RECHECK_MS;
        g_nodes_sig = nodes_sig();
        notify_state();
    }
    return g_pad_fd >= 0;
}

/* Drop the pad and reset transient input so nothing stays held. With hold=true (a better
 * controller took over), the fd stays grabbed in the held list, its rumble effect is removed
 * because the fd stays open, and the swap stays quiet (no offline error or PAD_OFFLINE state). */
static void gamepad_drop(const char *why, bool hold) {
    if (g_pad_fd < 0) return;
    bool kept = hold && hold_fd(g_pad_fd, g_pad_path);
    if (kept) {
        if (g_ff_id >= 0) ioctl(g_pad_fd, EVIOCRMFF, g_ff_id);
    } else {
        ioctl(g_pad_fd, EVIOCGRAB, 0);
        close(g_pad_fd);
    }
    touch_close();
    motion_close();
    hidraw_close();
    g_pad_fd = -1; /* the held ones stay held: the next scan takes the best of them as it is */
    scroll_reset();
    g_hatx = g_haty = 0;
    g_ds3_dpad = 0;
    g_dpad_key = 0;
    memset(&g_pad, 0, sizeof(g_pad)); /* nothing stays held on the console side either */
    memset(&g_chord, 0, sizeof(g_chord));
    g_ff_id = -1; /* removed above when held, or dead with the closed fd */
    g_rum_l = g_rum_r = 0;
    g_can_rumble = g_can_touch = false;
    g_lx.value = (g_lx.min + g_lx.max) / 2;
    g_ly.value = (g_ly.min + g_ly.max) / 2;
    g_rx.value = (g_rx.min + g_rx.max) / 2;
    g_ry.value = (g_ry.min + g_ry.max) / 2;
    g_l2.value = g_l2.min;
    g_r2.value = g_r2.min;
    g_pad_next_scan = SDL_GetTicks() + PAD_RESCAN_MS;
    if (kept) {
        log_msg("gamepad %s parked: %s", g_pad_path, why);
    } else {
        log_msg("gamepad %s lost: %s", g_pad_path, why);
        log_event(LOG_ERR, "INPUT", "gamepad offline");
        notify_state();
    }
}

static bool gamepad_healthy(void) {
    int ver;
    struct stat st_path, st_fd;
    if (ioctl(g_pad_fd, EVIOCGVERSION, &ver) < 0 && (errno == ENODEV || errno == EBADF)) return false;
    if (stat(g_pad_path, &st_path) < 0 || fstat(g_pad_fd, &st_fd) < 0) return false;
    return st_path.st_rdev == st_fd.st_rdev && st_path.st_ino == st_fd.st_ino;
}

/* D-pad -> the raw bits, and (unless streaming) the same keypad queue as the TV remote */
static void pad_dpad_bits(void) {
    g_pad.buttons &= ~(PAD_BTN_DPAD_UP | PAD_BTN_DPAD_DOWN | PAD_BTN_DPAD_LEFT | PAD_BTN_DPAD_RIGHT);
    if (g_haty < 0) g_pad.buttons |= PAD_BTN_DPAD_UP;
    else if (g_haty > 0) g_pad.buttons |= PAD_BTN_DPAD_DOWN;
    if (g_hatx < 0) g_pad.buttons |= PAD_BTN_DPAD_LEFT;
    else if (g_hatx > 0) g_pad.buttons |= PAD_BTN_DPAD_RIGHT;
    g_chord.hidden &= g_pad.buttons;
}

static void dpad_event(int code, int value) {
    int *axis = code == ABS_HAT0X ? &g_hatx : &g_haty;
    if (*axis == value) return;
    *axis = value;
    pad_dpad_bits();
    if (g_in.streaming) return; /* the D-pad drives the console, not the UI */
    lv_key_t k = 0;
    if (value)
        k = code == ABS_HAT0X ? (value < 0 ? LV_KEY_LEFT : LV_KEY_RIGHT) : (value < 0 ? LV_KEY_PREV : LV_KEY_NEXT);
    else if (g_haty) k = g_haty < 0 ? LV_KEY_PREV : LV_KEY_NEXT; /* other axis still held */
    else if (g_hatx) k = g_hatx < 0 ? LV_KEY_LEFT : LV_KEY_RIGHT;
    if (value) keypad_push(k);
    g_dpad_key = k;
    g_dpad_next = SDL_GetTicks() + DPAD_REPEAT_DELAY;
}

/* The DS3's D-pad: four buttons where the other layouts have a hat switch. They are turned into
 * hat events, so the bits, the UI keys and their repeat stay in one place (dpad_event()). */
#define DS3_DPAD_UP    1
#define DS3_DPAD_RIGHT 2
#define DS3_DPAD_DOWN  4
#define DS3_DPAD_LEFT  8

static void ds3_dpad_event(int code, int value) {
    static const struct {
        int code;
        uint8_t bit;
    } pad[] = {
        { DS3_UP, DS3_DPAD_UP }, { DS3_RIGHT, DS3_DPAD_RIGHT }, { DS3_DOWN, DS3_DPAD_DOWN }, { DS3_LEFT, DS3_DPAD_LEFT }
    };
    for (size_t i = 0; i < sizeof(pad) / sizeof(pad[0]); i++) {
        if (pad[i].code != code) continue;
        if (value) g_ds3_dpad |= pad[i].bit;
        else g_ds3_dpad = (uint8_t)(g_ds3_dpad & ~pad[i].bit);
        break;
    }
    dpad_event(ABS_HAT0X, (g_ds3_dpad & DS3_DPAD_RIGHT ? 1 : 0) - (g_ds3_dpad & DS3_DPAD_LEFT ? 1 : 0));
    dpad_event(ABS_HAT0Y, (g_ds3_dpad & DS3_DPAD_DOWN ? 1 : 0) - (g_ds3_dpad & DS3_DPAD_UP ? 1 : 0));
}

/* normalised stick axis in -1..1 with deadzone and a soft response curve */
static float stick_axis(const axis_t *a) {
    int c = (a->min + a->max) / 2, h = (a->max - a->min) / 2;
    float v = (float)(a->value - c) / (float)(h < 1 ? 1 : h);
    if (v > -STICK_DEADZONE && v < STICK_DEADZONE) return 0;
    if (v > 1) v = 1;
    if (v < -1) v = -1;
    return v * (0.4f + 0.6f * (v < 0 ? -v : v));
}

/* Share/Options press or release: feed the delay line, and fire the menu once both are down */
static void chord_button(uint32_t btn, int value) {
    int i = btn == PAD_BTN_SHARE ? 0 : btn == PAD_BTN_OPTIONS ? 1 : -1;
    if (i < 0 || value == 2) return; /* 2: evdev auto-repeat */
    Uint32 now = SDL_GetTicks();
    if (!value) {
        g_chord.up_at[i] = now ? now : 1;
        return;
    }
    g_chord.down_at[i] = now ? now : 1;
    g_chord.up_at[i] = 0;
    if ((g_pad.buttons & CHORD_BTNS) != CHORD_BTNS) return;
    g_chord.hidden |= CHORD_BTNS;
    g_chord.down_at[0] = g_chord.down_at[1] = 0; /* neither half is replayed to the console */
    log_msg("gamepad: Share + Options -> menu");
    if (g_in.hooks.menu) g_in.hooks.menu();
}

/* the delay line: the button's state PAD_CHORD_MS ago (its last press only) */
static bool chord_delayed(int i, Uint32 now) {
    Uint32 down = g_chord.down_at[i], up = g_chord.up_at[i];
    if (!down || now - down < PAD_CHORD_MS) return false;
    return !up || now - up < PAD_CHORD_MS;
}

void gamepad_streaming(bool on) {
    if (!on) return;
    g_chord.hidden = g_pad.buttons;
    g_chord.down_at[0] = g_chord.down_at[1] = 0;
}

/* keep the raw button bits in step with the evdev stream, whatever the mode */
static void pad_button_bits(int code, int value) {
    for (size_t i = 0; i < g_btn_map_n; i++)
        if (g_btn_map[i].code == code) {
            if (value) g_pad.buttons |= g_btn_map[i].btn;
            else g_pad.buttons &= ~g_btn_map[i].btn;
            g_chord.hidden &= g_pad.buttons;
            chord_button(g_btn_map[i].btn, value);
            return;
        }
}

static void gamepad_button(int code, int value) {
    pad_button_bits(code, value);
    if (g_in.streaming || value != 1) return; /* streaming: the pad drives the console, not the UI */
    if (code == DS4_CROSS) {
        keypad_push(LV_KEY_ENTER);
    } else if (code == DS4_L1) {
        if (g_in.hooks.tab_step) g_in.hooks.tab_step(-1, "L1");
    } else if (code == DS4_R1) {
        if (g_in.hooks.tab_step) g_in.hooks.tab_step(+1, "R1");
    } else if (code == DS4_CIRCLE) {
        if (g_in.hooks.back) g_in.hooks.back();
    } else if (code == DS4_L2 || code == DS4_R2) {
        if (g_in.hooks.shift) g_in.hooks.shift();
    }
}

/* Left stick as a second D-pad: the dominant axis past STICK_NAV_ON presses that
 * direction, with the D-pad's auto-repeat; back under STICK_NAV_OFF releases it. */
static lv_key_t g_stick_key;
static Uint32 g_stick_next;

static void stick_nav(float x, float y, Uint32 now) {
    float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    lv_key_t k = 0;
    if (ax >= STICK_NAV_ON || ay >= STICK_NAV_ON) {
        if (ax > ay) k = x < 0 ? LV_KEY_LEFT : LV_KEY_RIGHT;
        else k = y < 0 ? LV_KEY_PREV : LV_KEY_NEXT;
    } else if (g_stick_key && (ax >= STICK_NAV_OFF || ay >= STICK_NAV_OFF)) {
        k = g_stick_key; /* still held in the hysteresis band */
    }
    if (k != g_stick_key) {
        g_stick_key = k;
        if (!k) return;
        keypad_push(k);
        g_stick_next = now + DPAD_REPEAT_DELAY;
    } else if (k && (Sint32)(now - g_stick_next) >= 0) {
        keypad_push(k);
        g_stick_next = now + DPAD_REPEAT_MS;
    }
}

/* the touchpad node next to a standard-layout pad: its click is the Touchpad button, slot 0 the touch */
static void touch_tick(Uint32 now) {
    if (g_touch_fd < 0) {
        if (g_layout != LAYOUT_STD || g_can_touch || g_touch_tries <= 0 || (Sint32)(now - g_touch_next_scan) < 0)
            return;
        g_touch_next_scan = now + PAD_RESCAN_MS;
        g_touch_tries--; /* each look opens every node: a pad without a touchpad node stops after a few */
        if (touch_open(g_pad_path, g_pad_fd, g_pad_name)) {
            g_can_touch = true;
            notify_state(); /* Settings > Controller > Touchpad changes its caption */
        }
        return;
    }
    struct input_event ev;
    ssize_t n;
    while ((n = read(g_touch_fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY && ev.code == BTN_LEFT) {
            probe_event(ev.type, ev.code, DS_TOUCHPAD_CODE, ev.value);
            gamepad_button(DS_TOUCHPAD_CODE, ev.value);
        } else if (ev.type == EV_ABS) {
            if (ev.code == ABS_MT_SLOT) g_touch_slot = ev.value;
            else if (g_touch_slot != 0) continue; /* one finger: the first */
            else if (ev.code == ABS_MT_TRACKING_ID) g_pad.touch_down = ev.value >= 0;
            else if (ev.code == ABS_MT_POSITION_X) g_pad.touch_x = touch_scale(&g_tx, ev.value, 1919);
            else if (ev.code == ABS_MT_POSITION_Y) g_pad.touch_y = touch_scale(&g_ty, ev.value, 1079);
        }
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        log_msg("gamepad: touchpad lost: %s", n == 0 ? "end of stream" : strerror(errno));
        touch_close();
        g_can_touch = false;
        g_pad.touch_down = false;
        g_pad.buttons &= ~PAD_BTN_TOUCHPAD; /* a click held as the node went is released with it */
        g_touch_next_scan = now + PAD_RESCAN_MS;
        g_touch_tries = TOUCH_TRIES;
        notify_state();
    }
}

/* the motion node next to a standard-layout pad: a report is complete at SYN_REPORT */
static void motion_tick(Uint32 now) {
    if (g_motion_fd < 0) {
        if (g_layout != LAYOUT_STD || g_motion_tries <= 0 || (Sint32)(now - g_motion_next_scan) < 0) return;
        g_motion_next_scan = now + PAD_RESCAN_MS;
        g_motion_tries--; /* each look opens every node: a pad without one stops after a few */
        motion_open(g_pad_path, g_pad_fd, g_pad_name);
        return;
    }
    struct input_event ev;
    ssize_t n;
    while ((n = read(g_motion_fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_ABS && ev.code <= ABS_RZ) {
            g_mraw[ev.code] = ev.value;
            g_mdirty = true;
        } else if (ev.type == EV_MSC && ev.code == MSC_TIMESTAMP) {
            g_mts = (uint32_t)ev.value;
            g_mdirty = true;
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT && g_mdirty) {
            const float deg2rad = 3.14159265f / 180.0f;
            for (int a = 0; a < 3; a++) {
                g_pad.accel[a] = (float)g_mraw[a] / (float)g_mres[a];
                g_pad.gyro[a] = deg2rad * (float)g_mraw[a + 3] / (float)g_mres[a + 3];
            }
            g_pad.motion_ts = g_mts;
            g_pad.motion_seq++;
            g_pad.motion = true;
            g_mdirty = false;
        }
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        log_msg("gamepad: motion lost: %s", n == 0 ? "end of stream" : strerror(errno));
        motion_close();
        g_motion_next_scan = now + PAD_RESCAN_MS;
        g_motion_tries = MOTION_TRIES;
    }
}

void gamepad_tick(void) {
    Uint32 now = SDL_GetTicks();
    if (g_pad_fd < 0) {
        if ((Sint32)(now - g_pad_next_scan) < 0) return;
        g_pad_next_scan = now + PAD_RESCAN_MS;
        bool again = g_pad_seen;
        if (!gamepad_try_acquire()) return;
        log_event(LOG_OK, "INPUT", "gamepad %s: %s \"%s\"", again ? "reconnected" : "connected", g_pad_path,
                  g_pad_name);
    }
    if ((Sint32)(now - g_pad_next_health) >= 0) {
        g_pad_next_health = now + PAD_HEALTH_MS;
        if (!gamepad_healthy()) {
            gamepad_drop("node gone", false);
            return;
        }
    }
    drain_held();
    if (g_keys_reset_at && (Sint32)(now - g_keys_reset_at) >= 0) {
        keys_reset();
        int n = (int)(sizeof(k_keys_reset_ms) / sizeof(k_keys_reset_ms[0]));
        g_keys_reset_at = ++g_keys_reset_step < n ? g_keys_grab_at + k_keys_reset_ms[g_keys_reset_step] : 0;
    }
    /* a better controller, or one more to hold: only when a node came or went (nodes_sig opens
     * nothing), so also while streaming: a DualSense turned off and on again mid-game takes back
     * over from the controller that stood in for it */
    if ((Sint32)(now - g_pad_next_recheck) >= 0) {
        g_pad_next_recheck = now + PAD_RECHECK_MS;
        unsigned sig = nodes_sig();
        if (sig != g_nodes_sig) {
            g_nodes_sig = sig;
            g_relooks = PAD_RELOOKS;
        }
        if (g_relooks > 0) {
            g_relooks--;
            int count = 0;
            char want[512];
            int rank = pick_pad(want, sizeof(want), &count);
            log_probe("pad: nodes changed, %d controller(s), best %s (rank %d, using rank %d)", count,
                      want[0] ? want : "none", rank, pad_rank(g_pad_name, g_pad_vendor));
            if (want[0] && strcmp(want, g_pad_path) != 0 && rank < pad_rank(g_pad_name, g_pad_vendor)) {
                log_msg("gamepad: %s is preferred over %s", want, g_pad_path);
                gamepad_drop("a PlayStation controller took over", true);
                if (gamepad_try_acquire()) {
                    log_event(LOG_OK, "INPUT", "gamepad switched: %s \"%s\"", g_pad_path, g_pad_name);
                } else {
                    notify_state(); /* new pad could not be acquired yet: offline until the next scan */
                }
                return;
            }
            if (count > 1) {
                g_hold_busy = false;
                hold_others();
                if (g_hold_busy && g_relooks < 1) g_relooks = 1; /* until the busy one is idle */
            }
        }
    }
    struct input_event ev;
    ssize_t n;
    while ((n = read(g_pad_fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
        int raw = ev.code;
        /* the DS3's D-pad: four buttons where a hat switch would be (no table knows them) */
        if (ev.type == EV_KEY && g_layout == LAYOUT_DS3 && ds3_dpad_button(raw)) {
            probe_event(ev.type, raw, -1, ev.value);
            ds3_dpad_event(raw, ev.value);
            continue;
        }
        if (ev.type == EV_KEY && g_layout != LAYOUT_UHID) {
            int code = layout_key(ev.code);
            probe_event(ev.type, raw, code, ev.value);
            if (code < 0) continue; /* no button the tables know */
            ev.code = (uint16_t)code;
        } else {
            if (ev.type == EV_ABS) ev.code = (uint16_t)layout_abs(ev.code);
            probe_event(ev.type, raw, ev.code, ev.value);
        }
        /* ZL/ZR have no travel: pressed is a full trigger */
        if (ev.type == EV_KEY && g_layout == LAYOUT_NINTENDO && (ev.code == 0x136 || ev.code == 0x137) &&
            ev.value != 2) {
            axis_t *t = ev.code == 0x136 ? &g_l2 : &g_r2;
            t->value = ev.value ? t->max : t->min;
        }
        if (ev.type == EV_KEY) gamepad_button(ev.code, ev.value);
        else if (ev.type == EV_ABS) {
            if (ev.code == ABS_X) g_lx.value = ev.value;
            else if (ev.code == ABS_Y) g_ly.value = ev.value;
            else if (ev.code == DS4_RSTICK_X) g_rx.value = ev.value;
            else if (ev.code == DS4_RSTICK_Y) g_ry.value = ev.value;
            else if (ev.code == ABS_RX) g_l2.value = ev.value; /* L2 analog is ABS_RX here */
            else if (ev.code == ABS_RY) g_r2.value = ev.value; /* R2 analog is ABS_RY here */
            else if (ev.code == ABS_HAT0X || ev.code == ABS_HAT0Y) dpad_event(ev.code, ev.value);
            /* a DS3 sends button pressures on axes named like these: g_can_touch is off for it */
            else if (g_can_touch && ev.code == ABS_MT_TRACKING_ID) g_pad.touch_down = ev.value >= 0;
            else if (g_can_touch && ev.code == ABS_MT_POSITION_X) g_pad.touch_x = touch_scale(&g_tx, ev.value, 1919);
            else if (g_can_touch && ev.code == ABS_MT_POSITION_Y) g_pad.touch_y = touch_scale(&g_ty, ev.value, 1079);
        }
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        gamepad_drop(n == 0 ? "end of stream" : strerror(errno), false);
        return;
    }
    touch_tick(now);
    motion_tick(now);
    if (g_in.streaming) return; /* no scrolling or key repeat: the pad is the console's */
    float dt = g_last_tick ? (float)(now - g_last_tick) / 1000.0f : 0.0f;
    g_last_tick = now;
    if (dt > 0.1f) dt = 0.1f;

    if (g_dpad_key && now >= g_dpad_next) {
        keypad_push(g_dpad_key);
        g_dpad_next = now + DPAD_REPEAT_MS;
    }
    scroll_tick(stick_axis(&g_rx), stick_axis(&g_ry), dt);
    stick_nav(stick_axis(&g_lx), stick_axis(&g_ly), now);
}

/* ---------- raw state for the session ---------- */

static int16_t axis_i16(const axis_t *a) {
    int c = (a->min + a->max) / 2, h = (a->max - a->min) / 2;
    if (h < 1) return 0;
    int32_t v = (int32_t)(a->value - c) * 32767 / h;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return (int16_t)v;
}

static uint8_t axis_u8(const axis_t *a, uint8_t dflt) {
    int span = a->max - a->min;
    if (span < 1) return dflt;
    int32_t v = (int32_t)(a->value - a->min) * 255 / span;
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (uint8_t)v;
}

bool gamepad_get(input_pad_t *out) {
    if (g_pad_fd < 0 || !out) return false;
    Uint32 now = SDL_GetTicks();
    out->buttons = g_pad.buttons & ~g_chord.hidden & ~CHORD_BTNS;
    if (chord_delayed(0, now)) out->buttons |= PAD_BTN_SHARE;
    if (chord_delayed(1, now)) out->buttons |= PAD_BTN_OPTIONS;
    out->l2 = axis_u8(&g_l2, 0);
    out->r2 = axis_u8(&g_r2, 0);
    out->left_x = axis_i16(&g_lx);
    out->left_y = axis_i16(&g_ly);
    out->right_x = axis_i16(&g_rx);
    out->right_y = axis_i16(&g_ry);
    out->touch_down = g_pad.touch_down;
    out->touch_x = g_pad.touch_x;
    out->touch_y = g_pad.touch_y;
    out->motion = g_pad.motion;
    out->motion_seq = g_pad.motion_seq;
    out->motion_ts = g_pad.motion_ts;
    out->gyro_x = g_pad.gyro[0];
    out->gyro_y = g_pad.gyro[1];
    out->gyro_z = g_pad.gyro[2];
    out->accel_x = g_pad.accel[0];
    out->accel_y = g_pad.accel[1];
    out->accel_z = g_pad.accel[2];
    return true;
}

/* ---------- rumble (FF_RUMBLE over evdev) ---------- */

/* The motor strength is part of the effect, so a magnitude change needs a fresh
 * upload (remove the old effect, add the new one). A node without FF fails once. */
static void ff_upload(uint8_t left, uint8_t right) {
    if (g_pad_fd < 0) return;
    if (g_ff_id >= 0) {
        ioctl(g_pad_fd, EVIOCRMFF, g_ff_id);
        g_ff_id = -1;
    }
    struct ff_effect e;
    memset(&e, 0, sizeof(e));
    e.type = FF_RUMBLE;
    e.id = -1;
    e.replay.length = 0; /* infinite; play/stop with an EV_FF value of 1/0 */
    e.u.rumble.strong_magnitude = (uint16_t)(left * 257);
    e.u.rumble.weak_magnitude = (uint16_t)(right * 257);
    if (ioctl(g_pad_fd, EVIOCSFF, &e) < 0) {
        if (!g_ff_warned) {
            g_ff_warned = true;
            log_msg("gamepad: node has no force feedback");
        }
        return;
    }
    g_ff_id = e.id;
}

bool gamepad_can_rumble(void) { return g_pad_fd >= 0 && g_can_rumble; }
bool gamepad_can_touch(void) { return g_pad_fd >= 0 && g_can_touch; }

void gamepad_rumble(uint8_t left, uint8_t right) {
    if (g_pad_fd < 0 || !g_can_rumble) return;
    if (left != g_rum_l || right != g_rum_r) {
        g_rum_l = left;
        g_rum_r = right;
        ff_upload(left, right);
    }
    if (g_ff_id < 0) return;
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = EV_FF;
    ev.code = (uint16_t)g_ff_id;
    ev.value = (left || right) ? 1 : 0;
    if (write(g_pad_fd, &ev, sizeof(ev)) < 0) return; /* best effort */
}
