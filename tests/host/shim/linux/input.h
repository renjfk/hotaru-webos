/* tests/host/shim/linux/input.h - minimal <linux/input.h> for macOS host tests.
 * Declares the evdev bits input/gamepad.c uses and fakes the ioctls: FIFOs in
 * the test's INPUT_DIR answer like a DualShock 4, so the real gamepad.c code
 * (scan, grab, hotplug) runs against events the test writes into the FIFO.
 * SHIM_PAD_LAYOUT=linux makes the node report BTN_THUMBR, as hid-playstation does on webOS 11;
 * SHIM_PAD_LAYOUT=hid reports all of 0x130..0x13e, a pad on the generic driver in raw HID order;
 * SHIM_PAD_LAYOUT=ds3 reports a DualShock 3 on hid-sony: the Sixaxis keys from 0x120, no hat,
 * the trigger pressures on 0x30/0x31 and no force feedback. */
#pragma once
#include <stdint.h>
#include <sys/time.h>
struct input_event {
    struct timeval time;
    uint16_t type;
    uint16_t code;
    int32_t value;
};
struct input_absinfo { int32_t value, minimum, maximum, fuzz, flat, resolution; };
struct input_id { uint16_t bustype, vendor, product, version; };
#define EV_SYN             0x00
#define SYN_REPORT         0
#define EV_KEY             0x01
#define EV_MSC             0x04
#define MSC_TIMESTAMP      0x05
#define EV_ABS             0x03
#define ABS_X              0x00
#define ABS_Y              0x01
#define ABS_HAT0X          0x10
#define ABS_HAT0Y          0x11
#define ABS_CNT            0x40
#define KEY_CNT            0x300
#define BTN_A              0x130
#define BTN_B              0x131
#define BTN_X              0x133
#define BTN_GAMEPAD        0x130
#define BTN_JOYSTICK       0x120
#define BTN_C              0x132
#define BTN_Z              0x135
#define BTN_THUMBR         0x13e
#define BTN_LEFT           0x110
#define ABS_MT_SLOT        0x2f
#define EVIOCGUNIQ(len)    0x2100
#define EVIOCGBIT(ev, len) (0x1000 + (ev))
#define EVIOCGNAME(len)    0x2000
#define EVIOCGRAB          0x3000
#define EVIOCGABS(abs)     (0x4000 + (abs))
#define EVIOCGKEY(len)     0x6100
#define ABS_Z              0x02
#define ABS_RZ             0x05
#define ABS_RX             0x03 /* L2 analog on this TV */
#define ABS_RY             0x04 /* R2 analog on this TV */
#define ABS_MT_POSITION_X  0x35
#define ABS_MT_POSITION_Y  0x36
#define ABS_MT_TRACKING_ID 0x39
#define EVIOCGVERSION      0x5000
#define EV_FF              0x15
#define FF_RUMBLE          0x50
#define FF_PERIODIC        0x51
#define FF_CONSTANT        0x52
#define FF_CNT             0x80
#define BTN_MISC           0x100
#define EVIOCGID           0x6000
#define EVIOCSFF           0x40204580
#define EVIOCRMFF          0x40044581
struct ff_rumble_effect { uint16_t strong_magnitude, weak_magnitude; };
struct ff_effect {
    uint16_t type;
    int16_t id;
    uint16_t direction;
    struct { uint16_t length, delay; } replay;
    union { struct ff_rumble_effect rumble; } u;
};
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef HOTARU_HOST_TESTS
#include <unistd.h>
void shim_record_grab(int fd, dev_t dev, ino_t ino, bool on);
int shim_record_ff_upload(int fd, dev_t dev, ino_t ino, int16_t id);
int shim_record_ff_remove(int fd, int id);
void shim_record_close(int fd);
bool shim_grabbed(dev_t dev, ino_t ino);
int shim_ff_count(dev_t dev, ino_t ino);
#endif

static int shim_ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    bool int_arg = req == EVIOCGRAB || req == EVIOCRMFF;
    int iarg = int_arg ? va_arg(ap, int) : 0;
    void *arg = int_arg ? NULL : va_arg(ap, void *);
    va_end(ap);
    struct stat st;
    if (fstat(fd, &st) < 0) {
        errno = EBADF;
        return -1;
    }
    if (!S_ISFIFO(st.st_mode)) {
        errno = ENOTTY;
        return -1;
    }
    /* SHIM_PAD2_NODE names a second controller's FIFO, which takes SHIM_PAD2_NAME / SHIM_PAD2_LAYOUT */
    const char *layout = getenv("SHIM_PAD_LAYOUT"), *name_env = getenv("SHIM_PAD_NAME");
    const char *pad2 = getenv("SHIM_PAD2_NODE");
    struct stat st2;
    if (pad2 && stat(pad2, &st2) == 0 && st2.st_ino == st.st_ino && st2.st_dev == st.st_dev) {
        layout = getenv("SHIM_PAD2_LAYOUT");
        name_env = getenv("SHIM_PAD2_NAME");
    }
    bool nintendo = layout && !strcmp(layout, "nintendo"); /* Switch Pro on LG webOS 11: Capture on BTN_Z */
    /* SHIM_TOUCH_NODE names the FIFO that plays webOS 11's DualSense touchpad node: "<pad name>
     * Touchpad", BTN_LEFT and ABS_MT_* (1920 x 1080), no gamepad buttons */
    const char *touch_node = getenv("SHIM_TOUCH_NODE");
    struct stat st_touch;
    bool touch =
        touch_node && stat(touch_node, &st_touch) == 0 && st_touch.st_ino == st.st_ino && st_touch.st_dev == st.st_dev;
    /* SHIM_MOTION_NODE names the FIFO that plays its motion node: "<pad name> Motion Sensors", accel
     * on ABS_X/Y/Z (8192 per g) and gyro on ABS_RX/RY/RZ (1024 per degree/s), no buttons */
    const char *motion_node = getenv("SHIM_MOTION_NODE");
    struct stat st_motion;
    bool motion = motion_node && stat(motion_node, &st_motion) == 0 && st_motion.st_ino == st.st_ino &&
                  st_motion.st_dev == st.st_dev;
    if (req == EVIOCGRAB) {
#ifdef HOTARU_HOST_TESTS
        shim_record_grab(fd, st.st_dev, st.st_ino, iarg != 0);
#else
        (void)iarg;
#endif
        return 0;
    }
    if (req == 0x2100) { /* EVIOCGUNIQ: one controller, one Bluetooth address on all its nodes; */
        static const char uniq[] = "02:aa:bb:cc:dd:ee"; /* SHIM_TOUCH_UNIQ makes the touchpad another pad's */
        const char *other = getenv(motion ? "SHIM_MOTION_UNIQ" : "SHIM_TOUCH_UNIQ");
        if ((touch || motion) && other) snprintf(arg, 64, "%s", other);
        else memcpy(arg, uniq, sizeof(uniq));
        return 0;
    }
    if (motion) {
        const char *pad_name = getenv("SHIM_PAD_NAME") ? getenv("SHIM_PAD_NAME") : "Wireless Controller";
        if (req == 0x1000 + EV_KEY) {
            memset(arg, 0, (KEY_CNT + 7) / 8);
            return 0;
        }
        if (req == 0x1000 + EV_ABS) {
            memset(arg, 0, (ABS_CNT + 7) / 8);
            ((unsigned char *)arg)[0] |= 0x3f; /* ABS_X..ABS_RZ */
            return 0;
        }
        if (req == 0x2000) {
            snprintf(arg, 160, "%s Motion Sensors", pad_name);
            return 0;
        }
        if (req >= 0x4000 && req < 0x4040) {
            struct input_absinfo *ai = arg;
            memset(ai, 0, sizeof(*ai));
            ai->minimum = req < 0x4003 ? -32768 : -2097152;
            ai->maximum = -ai->minimum;
            ai->resolution = req < 0x4003 ? 8192 : 1024;
            return 0;
        }
        errno = ENOTTY;
        return -1;
    }
    if (touch) {
        const char *pad_name = getenv("SHIM_PAD_NAME") ? getenv("SHIM_PAD_NAME") : "Wireless Controller";
        if (req == 0x1000 + EV_KEY) {
            memset(arg, 0, (KEY_CNT + 7) / 8);
            ((unsigned char *)arg)[BTN_LEFT / 8] |= 1 << (BTN_LEFT % 8);
            return 0;
        }
        if (req == 0x1000 + EV_ABS) {
            memset(arg, 0, (ABS_CNT + 7) / 8);
            ((unsigned char *)arg)[0] |= 3;
            ((unsigned char *)arg)[ABS_MT_POSITION_X / 8] |= 1 << (ABS_MT_POSITION_X % 8);
            ((unsigned char *)arg)[ABS_MT_POSITION_Y / 8] |= 1 << (ABS_MT_POSITION_Y % 8);
            return 0;
        }
        if (req == 0x2000) {
            snprintf(arg, 160, "%s Touchpad", pad_name);
            return 0;
        }
        if (req >= 0x4000 && req < 0x4040) {
            struct input_absinfo *ai = arg;
            memset(ai, 0, sizeof(*ai));
            ai->maximum = req == 0x4000 + ABS_MT_POSITION_Y ? 1079 : 1919;
            return 0;
        }
        errno = ENOTTY;
        return -1;
    }
    if (req == 0x1000 + EV_KEY) {
        memset(arg, 0, (KEY_CNT + 7) / 8);
        if (layout && !strcmp(layout, "ds3")) {
            for (int k = 0x120; k <= 0x12f; k++) ((unsigned char *)arg)[k / 8] |= 1 << (k % 8);
            for (int k = 0x2c0; k <= 0x2c2; k++) ((unsigned char *)arg)[k / 8] |= 1 << (k % 8);
            return 0;
        }
        if (nintendo) {
            for (int k = 0x130; k <= BTN_THUMBR; k++) ((unsigned char *)arg)[k / 8] |= 1 << (k % 8);
            return 0;
        }
        ((unsigned char *)arg)[0x130 / 8] |= 1 << (0x130 % 8);
        if (layout && !strcmp(layout, "linux")) ((unsigned char *)arg)[BTN_THUMBR / 8] |= 1 << (BTN_THUMBR % 8);
        if (layout && !strcmp(layout, "hid"))
            for (int k = 0x130; k <= BTN_THUMBR; k++) ((unsigned char *)arg)[k / 8] |= 1 << (k % 8);
        return 0;
    }
    /* SHIM_PAD_NAME picks the controller; a DualSense on webOS 6 has no touches and no rumble, while
     * SHIM_PAD_LAYOUT=linux gives it webOS 11's hid-playstation rumble */
    const char *name = name_env ? name_env : "Wireless Controller";
    bool dualsense = strstr(name, "DualSense") != NULL, ds3 = layout && !strcmp(layout, "ds3");
    if (req == 0x1000 + EV_ABS) {
        memset(arg, 0, (ABS_CNT + 7) / 8);
        ((unsigned char *)arg)[0] |= 3;
        if (ds3) /* the sticks, then 19 button pressures from 0x28 and the motion axes from 0x3b */
            for (int k = 0x28; k <= 0x3e; k++) ((unsigned char *)arg)[k / 8] |= 1 << (k % 8);
        else if (!dualsense && !nintendo) ((unsigned char *)arg)[ABS_MT_POSITION_X / 8] |= 1 << (ABS_MT_POSITION_X % 8);
        return 0;
    }
    if (req == 0x1000 + EV_FF) {
        if (ds3) { /* LG's kernel builds hid-sony without CONFIG_SONY_FF: an empty bitmap */
            memset(arg, 0, (FF_CNT + 7) / 8);
            return 0;
        }
        if (dualsense && !(layout && !strcmp(layout, "linux"))) {
            errno = EINVAL;
            return -1;
        }
        memset(arg, 0, (FF_CNT + 7) / 8);
        ((unsigned char *)arg)[FF_RUMBLE / 8] |= 1 << (FF_RUMBLE % 8);
        return 0;
    }
    if (req == EVIOCSFF) {
        if (ds3 || (dualsense && !(layout && !strcmp(layout, "linux")))) {
            errno = EINVAL;
            return -1;
        }
        struct ff_effect *e = arg;
#ifdef HOTARU_HOST_TESTS
        int id = shim_record_ff_upload(fd, st.st_dev, st.st_ino, e->id);
        if (id < 0) {
            errno = ENOSPC;
            return -1;
        }
        e->id = (int16_t)id;
#else
        if (e->id < 0) e->id = 0;
#endif
        return 0;
    }
    if (req == EVIOCRMFF) {
#ifdef HOTARU_HOST_TESTS
        if (shim_record_ff_remove(fd, iarg) < 0) {
            errno = EINVAL;
            return -1;
        }
#endif
        return 0;
    }
    if (req == 0x2000) {
        snprintf(arg, 160, "%s", name);
        return 0;
    }
    if (req >= 0x4000 && req < 0x4040) {
        struct input_absinfo *ai = arg;
        memset(ai, 0, sizeof(*ai));
        ai->maximum = 255;
        ai->value = 128;
        if (req == 0x4000 + ABS_MT_POSITION_X || req == 0x4000 + ABS_MT_POSITION_Y) { /* a DS4's touchpad */
            ai->maximum = req == 0x4000 + ABS_MT_POSITION_X ? 1919 : 941;
            ai->value = 0;
        }
        /* the DS3's triggers travel on axes of their own: a range unlike the others tells a grab
         * that reads the right ones from one that asks for ABS_RX / ABS_RY */
        if (ds3 && (req == 0x4000 + 0x30 || req == 0x4000 + 0x31)) {
            ai->maximum = 100;
            ai->value = 0;
        }
        if (req == 0x4000 + ABS_HAT0X || req == 0x4000 + ABS_HAT0Y) { /* the D-pad at rest */
            ai->minimum = -1;
            ai->maximum = 1;
            ai->value = 0;
        }
        return 0;
    }
    if (req == 0x6100) { /* the buttons down now: SHIM_PAD_DOWN holds Cross (BTN_SOUTH) */
        memset(arg, 0, (KEY_CNT + 7) / 8);
        if (getenv("SHIM_PAD_DOWN")) ((unsigned char *)arg)[0x130 / 8] |= 1 << (0x130 % 8);
        return 0;
    }
    if (req == EVIOCGVERSION) {
        *(int *)arg = 0x10001;
        return 0;
    }
    if (req == EVIOCGID) {
        struct input_id *id = arg;
        const char *bus = getenv("SHIM_PAD_BUS"); /* 3 is USB; Bluetooth (5) without it */
        id->bustype = bus ? (uint16_t)atoi(bus) : 5;
        if (nintendo) {
            id->vendor = 0x057e;
            id->product = 0x2009;
        } else if (strstr(name, "Xbox")) {
            id->vendor = 0x045e;
            id->product = 0x0b13;
        } else {
            id->vendor = 0x054c;
            id->product = 0x09cc;
        }
        id->version = 0x8100;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}
#define ioctl shim_ioctl
#ifdef HOTARU_HOST_TESTS
static int shim_close(int fd) {
    shim_record_close(fd);
    return close(fd);
}
#define close shim_close
#endif
