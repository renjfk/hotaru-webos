/* Hotaru session and registration API.
 *
 * The TV uses chiaki-ng Core. Its worker threads publish events for the UI thread.
 * Local registration returns keys for config_host_add(). PSN uses phone approval,
 * then lists the account's consoles. Core persists credentials in its private store.
 * The desktop fixture in session.c needs neither Core nor a real console.
 *
 * STUB: while session_reg_available() is false the operations are simulated
 * from session_reg_poll() (no threads): progress over ~2 s, then a success
 * with an obviously fake console ("Simulated PS5", MAC 02:00:..), so the
 * simulator and the host tests can walk the whole flow. The simulation fails
 * on PIN 00000000 and on the code "fail" to exercise the error path, and a
 * session with an address ending in ".99" emits a login-PIN request mid-handshake;
 * one ending in ".98" is never reached on the local network (an unreachable quit).
 */
#ifndef HOTARU_SESSION_H
#define HOTARU_SESSION_H

#include <stdbool.h>
#include <stdint.h>

#include "../config/config.h"

/* an OAuth authorization code (or the redirect URL around it) is long: chiaki-ng keeps no limit either */
#define SESSION_PSN_CODE_MAX 1024

typedef enum {
    SESSION_EV_PROGRESS,      /* connecting, progress 0..100 */
    SESSION_EV_CONNECTED,     /* stream is up */
    SESSION_EV_LOGIN_PIN,     /* ask the user, then session_set_login_pin() */
    SESSION_EV_RUMBLE,        /* forward to the pad (evdev FF_RUMBLE works on this TV) */
    SESSION_EV_TRIGGERS,      /* a DualSense L2/R2 effect (mode + 10 params each) */
    SESSION_EV_TRIGGER_POWER, /* the console's trigger effect intensity */
    SESSION_EV_QUIT,          /* session over, see reason */
} session_event_type_t;

typedef struct {
    session_event_type_t type;
    int progress;
    uint8_t rumble_left, rumble_right;
    uint8_t trigger_left[11], trigger_right[11]; /* SESSION_EV_TRIGGERS: [0] the mode, [1..10] its params */
    int trigger_power;                           /* SESSION_EV_TRIGGER_POWER: a trig_power_t (input.h) */
    char reason[128];
    bool unreachable; /* QUIT of a local-network session that did not start a session on this network
                       * (no answer, or the console answered and refused): it may be elsewhere, so
                       * PSN is worth a try */
} session_event_t;

/* session_pad_t.buttons bits: the canonical PS button layout, the same values as
 * input/input.h PAD_BTN_*; the real backend maps these to ChiakiControllerButton. */
#define SESSION_PAD_BTN_CROSS      (1u << 0)
#define SESSION_PAD_BTN_CIRCLE     (1u << 1)
#define SESSION_PAD_BTN_SQUARE     (1u << 2)
#define SESSION_PAD_BTN_TRIANGLE   (1u << 3)
#define SESSION_PAD_BTN_DPAD_LEFT  (1u << 4)
#define SESSION_PAD_BTN_DPAD_RIGHT (1u << 5)
#define SESSION_PAD_BTN_DPAD_UP    (1u << 6)
#define SESSION_PAD_BTN_DPAD_DOWN  (1u << 7)
#define SESSION_PAD_BTN_L1         (1u << 8)
#define SESSION_PAD_BTN_R1         (1u << 9)
#define SESSION_PAD_BTN_L3         (1u << 10)
#define SESSION_PAD_BTN_R3         (1u << 11)
#define SESSION_PAD_BTN_OPTIONS    (1u << 12)
#define SESSION_PAD_BTN_SHARE      (1u << 13)
#define SESSION_PAD_BTN_TOUCHPAD   (1u << 14)
#define SESSION_PAD_BTN_PS         (1u << 15)

/* pad state sent to the console; mirrors ChiakiControllerState */
typedef struct {
    uint32_t buttons; /* SESSION_PAD_BTN_* */
    uint8_t l2, r2;   /* 0..255 (ABS_RX/ABS_RY on this TV) */
    int16_t left_x, left_y, right_x, right_y;
    bool touch_down;
    uint16_t touch_x, touch_y; /* DS4 touchpad, ABS_MT_POSITION_X/Y */
    bool motion;               /* the sensors below are live (input_pad_t's) */
    uint32_t motion_seq, motion_ts;
    float gyro_x, gyro_y, gyro_z, accel_x, accel_y, accel_z;
} session_pad_t;

bool session_available(void); /* true when the real Core backend is linked */

/* The reason line a TV with no media API at all gets: ss4s's two NDL generations (v2 for webOS 5+,
 * v1 for webOS 4) are both tried at runtime, so this reaches only a set that answers to neither
 * (see media/ndl.h). The app pairs it with its own line saying what the condition is. */
#define SESSION_MEDIA_WHY "Hotaru needs webOS 4 or newer"

/* "" when this TV can play a stream, else SESSION_MEDIA_WHY. The real backend asks the TV's media
 * library; the simulation answers SESSION_MEDIA_WHY while HOTARU_SIM_NO_MEDIA is set, so the host
 * tests can walk the refusal. */
const char *session_media_reason(void);

/* true on a TV whose media API has no H.265 or HDR (webOS 4: the v1 NDL API): the session then asks the
 * console for H.264 SDR whatever the stream settings say. The simulation answers through
 * HOTARU_SIM_H264_ONLY, so the host tests can walk the setting that follows it. */
bool session_media_h264_only(void);
/* start a session: LAN when the host has an address, else over PSN (an async holepunch
 * connect when via_psn; progress/quit arrive through session_poll) */
bool session_start(const config_host_t *host, const stream_settings_t *stream);
void session_stop(void);
bool session_poll(session_event_t *out);        /* main thread: next queued event, if any */
const config_host_t *session_active_host(void); /* the console of the running session, or NULL when none */

void session_set_pad(const session_pad_t *pad);
void session_set_login_pin(const char *pin);
const session_pad_t *session_last_pad(void); /* the last state handed to the console (tests/diagnostics) */

/* live stream stats for the menu over the game: what the console is actually sending, as the
 * last second (smoothed) saw it. false when there is nothing to average yet, e.g. during the
 * first second after connecting, so the UI can show a placeholder. The real backend counts the
 * video payload Core delivered (FEC parity and retransmits are not in it); the simulation
 * makes the numbers up from the stream settings. */
typedef struct {
    double mbps; /* video payload, Mbit/s */
    double fps;  /* frames per second */
} session_stats_t;
bool session_stats(session_stats_t *out);

/* wake a console in standby (UDP broadcast works on this TV) */
bool session_wakeup(const config_host_t *host);

/* ask the running session's console to go to rest mode. The request
 * goes over the control channel and is fire-and-forget: no acknowledgement comes back. Call it
 * before session_stop(), while the session is still up. */
bool session_sleep(void);

/* ---------- discovery ----------
 * Core publishes network snapshots to a locked queue. The simulation answers for the paired consoles in config (an
 * address ending in ".98" never answers, one ending in ".97" sleeps until woken) plus one unpaired PS5. */

#define SESSION_FOUND_MAX 16

typedef struct {
    char addr[64];    /* where it answered from */
    char host_id[16]; /* its MAC as 12 hex digits (config_host_t.server_mac) */
    char name[64];
    char system_version[16]; /* firmware, e.g. "09400000" for 9.40 */
    char app_name[64];       /* what runs on it while it is awake, "" otherwise */
    bool ps5, ready;         /* ready: awake (200 Ok); else in rest mode (620 Server Standby) */
} session_found_t;

bool session_discovery_start(void);
void session_discovery_stop(void);
/* the consoles answering now, up to max; *gen (optional) changes whenever the list does */
int session_discovery_list(session_found_t *out, int max, unsigned *gen);

/* ---------- registration ---------- */

typedef enum {
    REG_EV_PROGRESS,    /* progress 0..100 of the running operation */
    REG_EV_PSN_LINKED,  /* code exchanged: psn is valid; store it, then session_psn_fetch_devices() */
    REG_EV_PSN_DEVICES, /* devices[]/device_count: the consoles attached to the PSN account */
    REG_EV_SUCCESS,     /* host is valid */
    REG_EV_FAILED,      /* (or the token exchange): see reason */
    REG_EV_CANCELED,    /* after session_reg_stop() */
} session_reg_event_type_t;

#define SESSION_PSN_DEVICES_MAX 8

/* a console attached to a linked PSN account (chiaki_holepunch_list_devices) */
typedef struct {
    char name[32];
    uint8_t uid[32]; /* PSN device uid */
    bool ps5;
} session_psn_device_t;

typedef struct {
    session_reg_event_type_t type;
    unsigned op;      /* operation generation: the real backend drops stale results */
    bool from_regist; /* from the PIN pairing worker, set by the real backend */
    int progress;
    config_host_t host;                                    /* valid on REG_EV_SUCCESS */
    config_psn_t psn;                                      /* valid on REG_EV_PSN_LINKED */
    session_psn_device_t devices[SESSION_PSN_DEVICES_MAX]; /* valid on REG_EV_PSN_DEVICES */
    uint8_t account_id[8];                                 /* the account they belong to, valid on REG_EV_PSN_DEVICES */
    int device_count;
    char reason[128]; /* valid on REG_EV_FAILED */
} session_reg_event_t;

bool session_reg_available(void); /* true when the real Core backend is linked */
bool session_reg_begin_pin(const char *addr, const char *pin, bool ps5, const uint8_t account_id[8]);
#ifdef HOTARU_HAVE_CORE
bool session_reg_begin_qr(void);
const char *session_reg_psn_user_code(void);
bool session_psn_linked(const uint8_t account[8]);
bool session_psn_forget(const uint8_t account[8]);
#else
bool session_reg_begin_psn(const uint8_t account_id[8], bool ps5);
bool session_reg_submit_code(const char *code); /* PSN redirect `code=` value -> tokens + account id */
#endif
/* list the consoles attached to one stored account; false when it is not stored or has no token */
bool session_psn_fetch_devices(const uint8_t account_id[8]);
void session_reg_stop(void);
bool session_reg_running(void);
bool session_reg_poll(session_reg_event_t *out); /* main thread only: next queued event, if any */
const char *session_reg_psn_url(void);           /* approval URL while a QR sign-in is pending */

#endif
