/* input/haptic.h - a PS5's haptics turned into rumble the evdev motors can play.
 *
 * A PS5 sends no rumble to a DualShock 4 (none came in Astro's Playroom on an OLED48C55LA), and it sends a
 * DualSense's vibration as haptics: a 3 kHz stereo stream of 16-bit samples, 10 ms a frame. As chiaki-ng
 * does, each frame's mean amplitude (twice the mean |sample| of the louder side) is taken, frames under
 * HAPTIC_MIN count as silence, and HAPTIC_FRAMES frames are averaged into one level for both motors.
 */
#ifndef HOTARU_HAPTIC_H
#define HOTARU_HAPTIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HAPTIC_FRAMES 3   /* frames averaged into one level: 30 ms */
#define HAPTIC_MIN    100 /* chiaki-ng's floor: a frame below it is silence */

typedef struct {
    uint32_t sum;
    int n;
    uint8_t sent; /* the last level returned */
} haptic_acc_t;

/* zero the accumulator: a new stream, or one that paused, must not average in an old partial batch */
void haptic_reset(haptic_acc_t *acc);

/* one frame of interleaved little-endian int16 stereo; true with *level (0..255, both motors) when the
 * level to play changed. A level above 0 is at least 2, the least that still turns the motors */
bool haptic_feed(haptic_acc_t *acc, const uint8_t *buf, size_t size, uint8_t *level);

#endif
