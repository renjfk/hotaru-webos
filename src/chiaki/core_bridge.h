/* C boundary shared by the TV runtime and the newer C++23 protocol library. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
#include "session.h"
#include <stddef.h>

typedef struct {
    char ip[64];
    uint8_t uid[32];
    uint8_t account[8], registration[16], key[16], mac[6];
} Pair;

typedef enum {
    WAIT,
    READY,
    STANDBY,
    IO_ERROR,
    PAIRED,
    DENIED,
    LIVE,
    DISCONNECTED,
    LOGIN_PIN,
    VIDEO_FAIL,
    BAD_LOGIN_PIN,
    REQUEST_FAILED,
    RP_IN_USE,
    RP_REFUSED,
    RP_VERSION,
    RP_TIMEOUT,
    OUTPUT_BUSY
} Result;

typedef struct { uint8_t left[11], right[11]; } TriggerEffects;

typedef struct {
    uint32_t channels, rate, frames;
    bool raw_pcm;
} CoreAudioFormat;

typedef struct {
    void (*paired)(const Pair *, void *);
    void (*event)(Result, int, void *);
    bool (*video)(const uint8_t *, size_t, int32_t, bool, uint16_t frame, void *);
    void (*gap)(void *);
    void (*format)(CoreAudioFormat, void *);
    bool (*audio)(const uint8_t *, size_t, void *);
    void (*haptics)(const uint8_t *, size_t, void *);
    void (*rumble)(uint8_t, uint8_t, void *);
    void (*trigger_power)(unsigned, void *);
    void (*triggers)(const TriggerEffects *, void *);
    void (*lightbar)(uint8_t, uint8_t, uint8_t, void *);
    void (*player_leds)(uint8_t, void *);
    void (*progress)(int, void *);
    void (*seat_event)(unsigned seat, bool joined, int refusal, void *);
    void (*seat_haptics)(unsigned seat, const uint8_t *, size_t, void *);
    void (*seat_rumble)(unsigned seat, uint8_t, uint8_t, void *);
    void (*seat_triggers)(unsigned seat, const TriggerEffects *, void *);
    void (*seat_lightbar)(unsigned seat, uint8_t, uint8_t, uint8_t, void *);
    void (*seat_player_leds)(unsigned seat, uint8_t, void *);
} CoreCallbacks;

typedef enum {
    CORE_QR_IDLE = 0,
    CORE_QR_PREPARING = 1,
    CORE_QR_AWAITING = 2,
    CORE_QR_SIGNING_IN = 3,
    CORE_QR_SIGNED_IN = 4,
    CORE_QR_FAILED = 5
} CoreQrStep;

typedef struct {
    CoreQrStep step;
    char url[768];
    char user_code[16];
    uint8_t account[8];
    char online_id[64];
} CoreQrStatus;

void core_set_data_dir(const char *dir);
void core_set_ps4(bool ps4);
bool core_linked(const uint8_t account[8]);
bool core_forget(const uint8_t account[8]);
bool core_devices_begin(void);
void core_devices_cancel(void);
bool core_devices(const uint8_t account[8], session_reg_event_t *event);
bool core_discover(void (*view)(const session_found_t *, int));
void core_discovery_stop(void);
bool core_psn_qr_start(void);
CoreQrStep core_psn_qr_poll(CoreQrStatus *out);
void core_psn_qr_cancel(void);
bool core_pair_start(const Pair *, uint32_t, const CoreCallbacks *, void *);
bool core_wake(const Pair *);
Result core_start(const Pair *, unsigned height, unsigned fps, unsigned kbps, unsigned codec, const CoreCallbacks *,
                  void *);
Result core_start_wan(const Pair *, unsigned height, unsigned fps, unsigned kbps, unsigned codec, const CoreCallbacks *,
                      void *);
void core_input_seat(unsigned seat, const session_pad_t *);
void core_input(const session_pad_t *);
void core_pin(const char *);
bool core_rest(void);
void core_stop(void);
#ifdef __cplusplus
}
#endif
