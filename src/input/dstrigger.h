/* input/dstrigger.h - a DualSense's adaptive triggers, as a raw HID output report.
 *
 * A PS5 sends the trigger effects of a game (the resistance of L2/R2) as their own event, apart from
 * rumble: per trigger one mode byte and 10 parameters, the bytes a DualSense takes as they are.
 * hid-playstation offers no evdev interface for them, so they go to the pad's hidraw node as an
 * output report that sets only the trigger fields (valid_flag0 bits 2 and 3): the kernel's own
 * reports (rumble, lightbar) do not set those bits, so the effect stays until the next one.
 *
 * Over Bluetooth this is report 0x31 (78 bytes: a sequence tag, the 0x10 tag, the 47-byte common
 * part, a CRC32 seeded with 0xA2 over the first 74 bytes); over USB report 0x02 (48 bytes, no CRC).
 */
#ifndef HOTARU_DSTRIGGER_H
#define HOTARU_DSTRIGGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DS_TRIGGER_PARAMS 10
#define DS_TRIGGER_OFF    0x05 /* the mode that frees a trigger */
#define DS_REPORT_MAX     78

typedef struct {
    uint8_t mode;
    uint8_t param[DS_TRIGGER_PARAMS];
} ds_trigger_t;

/* writes the report into out (DS_REPORT_MAX bytes); returns its length */
size_t ds_trigger_report(uint8_t *out, bool bluetooth, uint8_t seq, const ds_trigger_t *left,
                         const ds_trigger_t *right);

uint32_t ds_crc32(uint32_t crc, const uint8_t *buf, size_t len); /* zlib's CRC32, chainable from 0 */

#endif
