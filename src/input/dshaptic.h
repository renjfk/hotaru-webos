/* input/dshaptic.h - a PS5's haptics played as a DualSense's own haptics over Bluetooth.
 *
 * Over Bluetooth a DualSense takes its haptics as HID output report 0x32 (142 bytes): the 0x32 id, a tag
 * byte, sub-packet 0x11 (7 bytes: flags 0xFE, 0, 0, 0, 0, 0xFF, a counter) and sub-packet 0x12 (64 bytes,
 * 32 frames of signed 8-bit stereo at 3 kHz), zeros, then a CRC32 seeded with 0xA2 over the first 138
 * bytes. One report covers 10.67 ms. The format is the one SAxense (github.com/egormanga/SAxense) found.
 * Bit 0 of the 0x11 flags must stay clear: it starts the microphone, whose data then arrives as 0x31
 * input reports that hid-playstation reads as buttons.
 *
 * A PS5 sends the same 3 kHz stereo stream (16-bit, 30 frames every 10 ms) to the haptics sink, so the
 * samples go through as they are, only scaled to 8 bits. A thread sends one report every 10.67 ms while
 * samples are queued; the queue absorbs the different packet sizes and the network's jitter.
 */
#ifndef HOTARU_DSHAPTIC_H
#define HOTARU_DSHAPTIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DSH_REPORT_SIZE 142
#define DSH_FRAMES      32 /* stereo frames per report */
#define DSH_RATE        3000

/* builds one report from DSH_FRAMES interleaved signed 8-bit stereo frames; returns its size */
size_t dsh_report(uint8_t *out, uint8_t counter, const int8_t *frames);

/* starts the sender on a DualSense's hidraw node (Bluetooth only); false if the thread did not start */
bool dsh_start(int hidraw_fd);
void dsh_stop(void);   /* waits for the sender; the fd stays open */
bool dsh_active(void); /* the sender runs: haptics go to the pad, not to rumble */

/* from the session thread: one haptics frame of interleaved little-endian int16 stereo */
void dsh_push(const uint8_t *buf, size_t size);

#endif
