/* media/pulse.h - PCM playback through the TV's PulseAudio simple API.
 *
 * The library is opened at runtime, so the TV build needs no PulseAudio headers or link dependency.
 */
#ifndef HOTARU_PULSE_H
#define HOTARU_PULSE_H

#include <stdbool.h>
#include <stddef.h>

bool pulse_open(int channels, int hz); /* S16LE, 60 ms target */
void pulse_close(void);
bool pulse_write(const void *pcm, size_t len);

#endif
