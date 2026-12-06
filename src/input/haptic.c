/* input/haptic.c - a PS5's haptics turned into rumble (see haptic.h). */
#include "haptic.h"

#include <stdlib.h>
#include <string.h>

void haptic_reset(haptic_acc_t *acc) { memset(acc, 0, sizeof(*acc)); }

bool haptic_feed(haptic_acc_t *acc, const uint8_t *buf, size_t size, uint8_t *level) {
    const size_t frame = 2 * sizeof(int16_t); /* left, right */
    if (!acc || !buf || !level || size < frame) return false;
    size_t n = size / frame;
    if (n == 0) return false;
    uint32_t l = 0, r = 0;
    for (size_t i = 0; i < n; i++) {
        int16_t a, b;
        memcpy(&a, buf + i * frame, sizeof(a));
        memcpy(&b, buf + i * frame + sizeof(a), sizeof(b));
        l += (uint32_t)abs(a) * 2;
        r += (uint32_t)abs(b) * 2;
    }
    uint32_t s = (l > r ? l : r) / (uint32_t)n;
    acc->sum += s > HAPTIC_MIN ? s : 0;
    if (++acc->n < HAPTIC_FRAMES) return false;
    uint32_t avg = acc->sum / HAPTIC_FRAMES;
    acc->sum = 0;
    acc->n = 0;
    uint8_t v = avg >= 0xff00u ? 255 : (uint8_t)(avg >> 8);
    if (avg && v < 2) v = 2;
    if (v == acc->sent) return false;
    acc->sent = v;
    *level = v;
    return true;
}
