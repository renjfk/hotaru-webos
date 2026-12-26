/* input/gyroaim.h - gyro aim: the pad's turn rate added to the right stick, for games without motion.
 *
 * A game that reads the gyro gets it from the motion data that Hotaru already sends. A game without motion
 * (GTA 6, issue #34) ignores that data, so this turns the controller's yaw and pitch rate into right-stick
 * travel, as Steam Input's "gyro to joystick camera" does. A stick moves the camera at a rate, and a gyro
 * measures a rate, so no orientation or calibration is involved.
 *
 * Below a small deadzone (hand tremor, sensor noise) nothing moves. Above it the travel starts at a
 * minimum (the game's own stick deadzone would eat small turns) and is full at the speed's rate. Between
 * them the travel follows a square root: most games give a stick a curve that slows a part travel down
 * (GTA 6 on aim felt that way), so a part turn gets more travel than its share.
 *
 * In the tilt style the angle turned since aiming began is added as travel too, so a pad held turned keeps
 * the camera moving, as a held stick does. The angle adds up the turn rate past the same dead zone, so
 * turning back to the start ends at nothing and a resting sensor offset below the dead zone adds nothing.
 * It starts at 0 when aiming starts: on each L2 press in L2 mode, and after the menu, a gap between
 * streams or a pad change (app.c).
 *
 * A game with its own motion support gets both: the motion data and this stick travel.
 */
#ifndef HOTARU_GYROAIM_H
#define HOTARU_GYROAIM_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { GYRO_AIM_OFF, GYRO_AIM_L2, GYRO_AIM_ALWAYS, GYRO_AIM__N } gyro_aim_mode_t;
typedef enum { GYRO_SPEED_LOW, GYRO_SPEED_MID, GYRO_SPEED_HIGH, GYRO_SPEED_MAX, GYRO_SPEED__N } gyro_aim_speed_t;
/* turn: only the turn rate moves the stick; tilt: the angle from where aiming began holds it over, too */
typedef enum { GYRO_STYLE_TURN, GYRO_STYLE_TILT, GYRO_STYLE__N } gyro_aim_style_t;

#define GYRO_INVERT_X 1
#define GYRO_INVERT_Y 2
#define GYRO_L2_ON    40 /* the L2 travel (0..255) from which L2 mode aims */

typedef struct {
    float yaw, pitch; /* rad/s, smoothed */
    float ax,
        ay; /* tilt: degrees turned since aiming began, past the dead zone, in the stick's axes (x right, y down) */
    bool was_on;
} gyro_aim_t;

/* the full-travel rate of a speed, in degrees per second, and the full-travel tilt, in degrees */
float gyro_aim_full_dps(gyro_aim_speed_t speed);
float gyro_aim_full_tilt(gyro_aim_speed_t speed);

/* adds the turn rate (rad/s: gyro_x pitch, gyro_y yaw) to rx and ry and clamps them; returns true while it aims.
 * Off, without motion data, or in L2 mode without L2, it changes nothing and forgets the smoothing. */
bool gyro_aim_apply(gyro_aim_t *st, gyro_aim_mode_t mode, gyro_aim_speed_t speed, gyro_aim_style_t style, int invert,
                    bool motion, float gyro_x, float gyro_y, uint8_t l2, float dt, int16_t *rx, int16_t *ry);

#endif
