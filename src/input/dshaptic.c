/* input/dshaptic.c - see dshaptic.h */
#include "dshaptic.h"
#include "dstrigger.h"

#include <SDL.h>
#include <string.h>
#include <unistd.h>

#include "../log.h"

#define DSH_PERIOD_NS    (1000000000LL * DSH_FRAMES / DSH_RATE) /* 10.67 ms */
#define DSH_QUEUE        1024                                   /* stereo frames: 341 ms */
#define DSH_PREFILL      (2 * DSH_FRAMES) /* frames queued before the first report: some room for jitter */
#define DSH_IDLE_REPORTS 15               /* silent reports after the stream stops (160 ms), then the sender rests */

size_t dsh_report(uint8_t *out, uint8_t counter, const int8_t *frames) {
    memset(out, 0, DSH_REPORT_SIZE);
    out[0] = 0x32;
    out[1] = 0x00;        /* tag 0, sequence 0, as SAxense sends it */
    out[2] = 0x80 | 0x11; /* sub-packet 0x11, sized */
    out[3] = 7;
    out[4] = 0xFE; /* bit 0 (the microphone) stays clear */
    out[9] = 0xFF;
    out[10] = counter;
    out[11] = 0x80 | 0x12; /* sub-packet 0x12, sized: the samples */
    out[12] = 2 * DSH_FRAMES;
    memcpy(out + 13, frames, 2 * DSH_FRAMES);
    static const uint8_t seed = 0xA2;
    uint32_t crc = ds_crc32(ds_crc32(0, &seed, 1), out, DSH_REPORT_SIZE - 4);
    out[138] = (uint8_t)crc;
    out[139] = (uint8_t)(crc >> 8);
    out[140] = (uint8_t)(crc >> 16);
    out[141] = (uint8_t)(crc >> 24);
    return DSH_REPORT_SIZE;
}

static SDL_mutex *g_lock;
static SDL_Thread *g_thread;
static SDL_atomic_t g_run;
static int g_fd = -1;
static int8_t g_q[DSH_QUEUE * 2];
static unsigned g_head, g_tail; /* in frames, under g_lock */
static bool g_logged;

void dsh_push(const uint8_t *buf, size_t size) {
    if (!SDL_AtomicGet(&g_run) || !g_lock) return;
    size_t frames = size / 4;
    SDL_LockMutex(g_lock);
    for (size_t i = 0; i < frames; i++) {
        if (g_tail - g_head >= DSH_QUEUE) g_head++; /* full: the oldest frame goes */
        unsigned at = (g_tail++ % DSH_QUEUE) * 2;
        for (int c = 0; c < 2; c++) {
            int16_t s = (int16_t)(buf[4 * i + 2 * c] | buf[4 * i + 2 * c + 1] << 8);
            g_q[at + c] = (int8_t)(s >> 8);
        }
    }
    SDL_UnlockMutex(g_lock);
}

/* sleeps until the counter reaches at (SDL's high-resolution clock: macOS has no clock_nanosleep) */
static void sleep_until(Uint64 at) {
    Uint64 now = SDL_GetPerformanceCounter(), hz = SDL_GetPerformanceFrequency();
    if (now >= at) return;
    Uint32 ms = (Uint32)((at - now) * 1000 / hz);
    if (ms > 1) SDL_Delay(ms - 1); /* the last millisecond waits below, for an even cadence */
    while (SDL_GetPerformanceCounter() < at) SDL_Delay(0);
}

static int sender(void *arg) {
    (void)arg;
    Uint64 hz = SDL_GetPerformanceFrequency();
    Uint64 period = (Uint64)(hz * DSH_PERIOD_NS / 1000000000LL);
    Uint64 next = SDL_GetPerformanceCounter();
    uint8_t counter = 0, report[DSH_REPORT_SIZE];
    int8_t frames[DSH_FRAMES * 2];
    bool playing = false;
    int idle = 0;
    unsigned sent = 0, failed = 0;
    while (SDL_AtomicGet(&g_run)) {
        next += period;
        sleep_until(next);
        SDL_LockMutex(g_lock);
        unsigned have = g_tail - g_head;
        if (!playing && have >= DSH_PREFILL) playing = true;
        bool send = playing;
        if (playing) {
            memset(frames, 0, sizeof(frames));
            unsigned n = have < DSH_FRAMES ? have : DSH_FRAMES; /* short: the rest is silence */
            for (unsigned i = 0; i < n; i++) {
                unsigned at = (g_head++ % DSH_QUEUE) * 2;
                frames[2 * i] = g_q[at];
                frames[2 * i + 1] = g_q[at + 1];
            }
            idle = n ? 0 : idle + 1;
            if (idle >= DSH_IDLE_REPORTS) playing = false; /* the stream stopped: rest until it comes back */
        }
        SDL_UnlockMutex(g_lock);
        if (!send) {
            next = SDL_GetPerformanceCounter(); /* no backlog of periods while resting */
            continue;
        }
        dsh_report(report, counter++, frames);
        if (write(g_fd, report, sizeof(report)) == (ssize_t)sizeof(report)) sent++;
        else failed++;
        if (!g_logged && sent + failed >= 300) {
            g_logged = true;
            log_msg("gamepad: HD haptics: %u of the first %u reports written", sent, sent + failed);
        }
    }
    return 0;
}

bool dsh_start(int hidraw_fd) {
    dsh_stop();
    if (!g_lock) g_lock = SDL_CreateMutex();
    if (!g_lock || hidraw_fd < 0) return false;
    g_fd = hidraw_fd;
    g_head = g_tail = 0;
    g_logged = false;
    SDL_AtomicSet(&g_run, 1);
    g_thread = SDL_CreateThread(sender, "ds-haptics", NULL);
    if (!g_thread) {
        SDL_AtomicSet(&g_run, 0);
        g_fd = -1;
        return false;
    }
    return true;
}

void dsh_stop(void) {
    if (!g_thread) return;
    SDL_AtomicSet(&g_run, 0);
    SDL_WaitThread(g_thread, NULL);
    g_thread = NULL;
    g_fd = -1;
}

bool dsh_active(void) { return SDL_AtomicGet(&g_run) != 0; }
