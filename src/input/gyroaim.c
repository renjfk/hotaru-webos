/* input/gyroaim.c - see gyroaim.h */
#include "gyroaim.h"

#include <math.h>

#define RAD2DEG    57.29578f
#define DEADZONE   1.5f  /* degrees per second: below it, nothing moves */
#define MIN_TRAVEL 0.12f /* of the full travel, just above the dead zone of most games */
#define SMOOTH     0.5f  /* one-pole filter at the pad rate (~120 Hz): takes the edge off sensor noise */
#define TILT_DEAD  4.0f  /* degrees of tilt that hold nothing over: a hand never returns exactly */

float gyro_aim_full_dps(gyro_aim_speed_t speed) {
    switch (speed) {
        case GYRO_SPEED_LOW: return 150.0f;
        case GYRO_SPEED_HIGH: return 45.0f;
        case GYRO_SPEED_MAX: return 25.0f;
        default: return 80.0f;
    }
}

float gyro_aim_full_tilt(gyro_aim_speed_t speed) {
    switch (speed) {
        case GYRO_SPEED_LOW: return 40.0f;
        case GYRO_SPEED_HIGH: return 20.0f;
        case GYRO_SPEED_MAX: return 12.0f;
        default: return 30.0f;
    }
}

/* travel (0..32767) along (x, y) for a magnitude past a dead zone, full at full: min travel, then a root */
static void travel(float x, float y, float dead, float full, float *ox, float *oy) {
    *ox = *oy = 0.0f;
    float mag = sqrtf(x * x + y * y);
    if (mag < dead) return;
    float t = (mag - dead) / (full - dead);
    if (t > 1.0f) t = 1.0f;
    t = sqrtf(t); /* against the game's own stick curve */
    float k = (MIN_TRAVEL + (1.0f - MIN_TRAVEL) * t) * 32767.0f / mag;
    *ox = x * k;
    *oy = y * k;
}

static int16_t add_clamp(int16_t a, float b) {
    float v = (float)a + b;
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32768.0f) v = -32768.0f;
    return (int16_t)lrintf(v);
}

bool gyro_aim_apply(gyro_aim_t *st, gyro_aim_mode_t mode, gyro_aim_speed_t speed, gyro_aim_style_t style, int invert,
                    bool motion, float gyro_x, float gyro_y, uint8_t l2, float dt, int16_t *rx, int16_t *ry) {
    bool on = motion && (mode == GYRO_AIM_ALWAYS || (mode == GYRO_AIM_L2 && l2 >= GYRO_L2_ON));
    if (!on) {
        *st = (gyro_aim_t){ 0 };
        return false;
    }
    if (!st->was_on) { /* a fresh start: no smoothing from an old turn, and the tilt starts here */
        st->yaw = gyro_y;
        st->pitch = gyro_x;
        st->ax = st->ay = 0.0f;
    }
    st->was_on = true;
    st->yaw += SMOOTH * (gyro_y - st->yaw);
    st->pitch += SMOOTH * (gyro_x - st->pitch);

    /* turning the pad left (yaw +) looks left (stick x -); tilting its front up (pitch +) looks up (stick y -) */
    float x = -st->yaw * RAD2DEG, y = -st->pitch * RAD2DEG;
    if (invert & GYRO_INVERT_X) x = -x;
    if (invert & GYRO_INVERT_Y) y = -y;
    float tx, ty;
    travel(x, y, DEADZONE, gyro_aim_full_dps(speed), &tx, &ty);
    if (style == GYRO_STYLE_TILT && dt > 0.0f && dt < 0.25f) {
        /* the angle adds up the rate past the same dead zone, with no decay: a held turn keeps its push,
         * turning back ends at nothing, and a resting offset under the dead zone adds nothing */
        float mag = sqrtf(x * x + y * y);
        if (mag > DEADZONE) {
            float k = (mag - DEADZONE) / mag;
            st->ax += x * k * dt;
            st->ay += y * k * dt;
        }
        float hx, hy;
        travel(st->ax, st->ay, TILT_DEAD, gyro_aim_full_tilt(speed), &hx, &hy);
        tx += hx;
        ty += hy;
    }
    *rx = add_clamp(*rx, tx);
    *ry = add_clamp(*ry, ty);
    return true;
}
