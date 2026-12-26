/* input/input_internal.h - state and functions shared by the input/ files only. */
#ifndef HOTARU_INPUT_INTERNAL_H
#define HOTARU_INPUT_INTERNAL_H

#include "input.h"

typedef struct {
    lv_group_t *group;
    input_hooks_t hooks;
    bool streaming; /* a session runs: the pad drives the console, not the UI */
} input_ctx_t;

extern input_ctx_t g_in;

/* keypad.c: remote + D-pad key queue -> LVGL keypad indev */
void keypad_init(lv_group_t *group);
void keypad_push(lv_key_t key);
void keypad_push_text(const char *utf8); /* physical keyboard: a UTF-8 string -> keys */
lv_key_t keypad_from_sdl(SDL_Keycode key);

/* scroll.c: the right stick scrolls the focused object, else hooks.scroll_fallback */
void scroll_tick(float sx, float sy, float dt); /* normalised -1..1; 0, 0 stops */
void scroll_reset(void);                        /* pad lost, streaming: drop what is left over */

/* gamepad.c: evdev DualShock 4, DualSense, DualShock 3 and Switch Pro Controller */
bool gamepad_try_acquire(void);
void gamepad_tick(void);
pad_state_t gamepad_state(void);
const char *gamepad_name(void);      /* the evdev device name, for the UI label */
pad_kind_t gamepad_kind(void);       /* the controller kind decided at grab */
bool gamepad_battery(int *pct);      /* the uhid node's power_supply capacity; false when it has none */
bool gamepad_battery_charging(void); /* its power_supply status says Charging or Full */
unsigned gamepad_serial(void);       /* counts the grabs: a new value is another controller (or the same, again) */
bool gamepad_get(input_pad_t *out);  /* state for the session (chord-filtered); false when no pad */
void gamepad_streaming(bool on);     /* streaming starts: hide the buttons held right now until released */
void gamepad_rumble(uint8_t left, uint8_t right); /* FF_RUMBLE (no-op without FF support) */
bool gamepad_can_rumble(void);                    /* the node takes FF_RUMBLE */
bool gamepad_can_touch(void);                     /* the node reports touchpad touches (ABS_MT_*) */
/* a DualSense's L2/R2 effect, a mode and 10 params each, to its hidraw node (no-op without one) */
void gamepad_triggers(const uint8_t left[11], const uint8_t right[11]);
void gamepad_triggers_off(void);                 /* free both triggers if an effect is set */
void gamepad_triggers_power(trig_power_t power); /* the console's trigger effect intensity */
bool gamepad_can_move(void); /* a motion node of its own is open (webOS 11's "<name> Motion Sensors") */

#endif
