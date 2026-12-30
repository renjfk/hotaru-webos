/* media/pulse.c - the k3lp/k5lp v1 audio workaround: PCM through PulseAudio, not LG's crashing NDL audio. */
#include "pulse.h"

#ifdef HOTARU_HAVE_NDL

#include <dlfcn.h>
#include <stdint.h>

#include "../log.h"

#define PULSE_LIBRARY         "libpulse-simple.so.0"
#define PULSE_SAMPLE_S16LE    3
#define PULSE_STREAM_PLAYBACK 1
#define PULSE_LATENCY_MS      60

/* pulse/simple.h's public ABI, declared here to keep the build dependency at zero. */
typedef struct {
    int format;
    uint32_t rate;
    uint8_t channels;
} pulse_sample_spec_t;

typedef struct { uint32_t maxlength, tlength, prebuf, minreq, fragsize; } pulse_buffer_attr_t;

static struct {
    void *lib, *stream;
    void *(*simple_new)(const char *server, const char *name, int direction, const char *dev, const char *stream_name,
                        const pulse_sample_spec_t *spec, const void *channel_map, const pulse_buffer_attr_t *attr,
                        int *error);
    int (*simple_write)(void *stream, const void *data, size_t bytes, int *error);
    void (*simple_free)(void *stream);
    bool write_error_logged;
} g;

static bool load(void) {
    if (!g.lib) {
        g.lib = dlopen(PULSE_LIBRARY, RTLD_NOW | RTLD_LOCAL);
        if (!g.lib) {
            log_msg("pulse: %s did not open: %s", PULSE_LIBRARY, dlerror());
            return false;
        }
    }
#define RESOLVE(field, name)                                                                                           \
    do {                                                                                                               \
        if (!g.field) *(void **)(&g.field) = dlsym(g.lib, name);                                                       \
        if (!g.field) {                                                                                                \
            log_msg("pulse: %s has no %s", PULSE_LIBRARY, name);                                                       \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)
    RESOLVE(simple_new, "pa_simple_new");
    RESOLVE(simple_write, "pa_simple_write");
    RESOLVE(simple_free, "pa_simple_free");
#undef RESOLVE
    return true;
}

bool pulse_open(int channels, int hz) {
    if (g.stream) return true;
    if (!load()) return false;
    pulse_sample_spec_t spec = { .format = PULSE_SAMPLE_S16LE, .rate = (uint32_t)hz, .channels = (uint8_t)channels };
    uint32_t bytes_per_ms = (uint32_t)hz * (uint32_t)channels * sizeof(int16_t) / 1000u;
    pulse_buffer_attr_t attr = { .maxlength = UINT32_MAX,
                                 .tlength = bytes_per_ms * PULSE_LATENCY_MS,
                                 .prebuf = UINT32_MAX,
                                 .minreq = UINT32_MAX,
                                 .fragsize = UINT32_MAX };
    int error = 0;
    g.stream =
        g.simple_new(NULL, "com.renjfk.hotaru", PULSE_STREAM_PLAYBACK, NULL, "Remote Play", &spec, NULL, &attr, &error);
    g.write_error_logged = false;
    if (!g.stream) {
        log_msg("pulse: pa_simple_new failed (%d)", error);
        return false;
    }
    log_msg("pulse: playback open, S16LE %d Hz %d channel(s), %d ms target", hz, channels, PULSE_LATENCY_MS);
    return true;
}

void pulse_close(void) {
    if (g.stream) g.simple_free(g.stream);
    g.stream = NULL;
}

bool pulse_write(const void *pcm, size_t len) {
    if (!g.stream) return true; /* the open error already said there is no sound; keep the picture running */
    int error = 0;
    if (g.simple_write(g.stream, pcm, len, &error) == 0) return true;
    if (!g.write_error_logged) {
        g.write_error_logged = true;
        log_event(LOG_ERR, "PULSE", "pa_simple_write failed (%d)", error);
    }
    return false;
}

#else /* !HOTARU_HAVE_NDL: host tests and the simulator */

bool pulse_open(int channels, int hz) {
    (void)channels;
    (void)hz;
    return false;
}
void pulse_close(void) {}
bool pulse_write(const void *pcm, size_t len) {
    (void)pcm;
    (void)len;
    return false;
}

#endif /* HOTARU_HAVE_NDL */
