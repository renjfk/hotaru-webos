/* input/dstrigger.c - see dstrigger.h */
#include "dstrigger.h"

#include <string.h>

#define DS_FLAG0_RIGHT_TRIGGER 0x04
#define DS_FLAG0_LEFT_TRIGGER  0x08
#define DS_FLAG1_POWER         0x40 /* valid_flag1: the motor and trigger power byte below */
#define DS_OFF_RIGHT_TRIGGER   10   /* in the common part */
#define DS_OFF_LEFT_TRIGGER    21
#define DS_OFF_POWER           36
#define DS_BT_LEN              78
#define DS_USB_LEN             48

uint32_t ds_crc32(uint32_t crc, const uint8_t *buf, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

size_t ds_trigger_report(uint8_t *out, bool bluetooth, uint8_t seq, const ds_trigger_t *left, const ds_trigger_t *right,
                         uint8_t power) {
    memset(out, 0, DS_REPORT_MAX);
    uint8_t *common;
    if (bluetooth) {
        out[0] = 0x31;
        out[1] = (uint8_t)((seq & 0x0f) << 4);
        out[2] = 0x10;
        common = out + 3;
    } else {
        out[0] = 0x02;
        common = out + 1;
    }
    common[0] = DS_FLAG0_RIGHT_TRIGGER | DS_FLAG0_LEFT_TRIGGER;
    common[1] = DS_FLAG1_POWER;
    common[DS_OFF_POWER] = power & 0xf0; /* the trigger part only: the rumble's lower nibble stays full */
    common[DS_OFF_RIGHT_TRIGGER] = right->mode;
    memcpy(common + DS_OFF_RIGHT_TRIGGER + 1, right->param, DS_TRIGGER_PARAMS);
    common[DS_OFF_LEFT_TRIGGER] = left->mode;
    memcpy(common + DS_OFF_LEFT_TRIGGER + 1, left->param, DS_TRIGGER_PARAMS);
    if (!bluetooth) return DS_USB_LEN;
    static const uint8_t seed = 0xA2; /* the HID output report header, part of the CRC */
    uint32_t crc = ds_crc32(ds_crc32(0, &seed, 1), out, DS_BT_LEN - 4);
    out[74] = (uint8_t)crc;
    out[75] = (uint8_t)(crc >> 8);
    out[76] = (uint8_t)(crc >> 16);
    out[77] = (uint8_t)(crc >> 24);
    return DS_BT_LEN;
}
