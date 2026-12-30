/* Hotaru owns the UI, media queues and NDL output. Core owns all console I/O.
 * Its callbacks only touch the locked queues and the feeder threads. */
#include "session.h"
#ifdef HOTARU_HAVE_CORE
#include "core_bridge.h"
#include <opus/opus.h>
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <curl/curl.h>

#include "../input/haptic.h"
#include "../input/input.h"
#include "../log.h"
#include "../media/feeder.h"
#include "../media/ndl.h"
#include "../media/pacer.h"

#define EV_QUEUE    32
#define VIDEO_SLOTS 48 /* 0.8 s of 60 fps video: the smoothing delay waits here */
#define AUDIO_SLOTS 64 /* 0.64 s of 10 ms Opus packets */
#define STATS_MS    10000
#define LIVE_MS     1000 /* the live rate the stream menu shows: a window this long, */
#define LIVE_SMOOTH 0.35 /* smoothed into the value it displayed before (session_stats) */

static SDL_mutex *g_lock;
static bool g_lib_init;

static bool g_discovery, g_qr;
static CoreQrStatus g_status;
static bool g_session_active;

static config_host_t g_host;
static session_pad_t g_last_pad; /* last pad state, for tests/diagnostics */
static session_event_t g_sessq[EV_QUEUE];
static unsigned g_sess_head, g_sess_tail;

static bool g_regist_active;
static unsigned g_reg_gen;    /* bumped per operation; stale queued results are dropped */
static unsigned g_regist_gen; /* generation of the running pairing */
static bool g_psn_fetching;
static unsigned g_fetch_gen; /* generation of the in-flight device fetch */
static session_reg_event_t g_regq[EV_QUEUE];
static unsigned g_reg_head, g_reg_tail;

static void lock_init(void) {
    if (!g_lock) g_lock = SDL_CreateMutex();
}

static void lib_init(void) {
    lock_init();
    if (g_lib_init) return;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    char path[640];
    snprintf(path, sizeof(path), "%s", config_path());
    char *file = strrchr(path, '/');
    if (file) {
        snprintf(file + 1, sizeof(path) - (size_t)(file + 1 - path), "remote-play");
        core_set_data_dir(path);
    }
    g_lib_init = true;
}

/* ---------- event queue ---------- */

static void sess_push_locked(const session_event_t *ev) {
    if (ev->type == SESSION_EV_RUMBLE || ev->type == SESSION_EV_TRIGGERS || ev->type == SESSION_EV_TRIGGER_POWER) {
        /* coalesce: only the latest level or effect matters, and a stall must not fill the queue with old
         * ones (a full queue drops the newest, which can be the one that turns the motors or the triggers off) */
        for (unsigned i = g_sess_tail; i != g_sess_head; i--) {
            unsigned slot = (i - 1) % EV_QUEUE;
            if (g_sessq[slot].type == ev->type) {
                g_sessq[slot] = *ev;
                return;
            }
        }
    }
    if (g_sess_tail - g_sess_head < EV_QUEUE) g_sessq[g_sess_tail++ % EV_QUEUE] = *ev;
    else if (ev->type == SESSION_EV_QUIT) g_sessq[(g_sess_tail - 1) % EV_QUEUE] = *ev; /* full: a quit wins */
}

/* a session that is over leaves no rumble level or trigger effect queued to turn the motors or the
 * resistance back on after the app has freed them (conn_close) */
static void sess_drop_feedback_locked(void) {
    unsigned w = g_sess_head;
    for (unsigned i = g_sess_head; i != g_sess_tail; i++) {
        session_event_t ev = g_sessq[i % EV_QUEUE];
        if (ev.type != SESSION_EV_RUMBLE && ev.type != SESSION_EV_TRIGGERS && ev.type != SESSION_EV_TRIGGER_POWER)
            g_sessq[w++ % EV_QUEUE] = ev;
    }
    g_sess_tail = w;
}

/* ---------- rumble from a PS5's haptics (input/haptic.h) ----------
 * The session says it has a DualSense, so a PS5 sends its haptics stream, which plays as rumble. When
 * the stream stops the motors stop: session_poll() sends a release after HAPTIC_IDLE_MS without a frame.
 * Core calls haptics_frame() on its receive thread; g_lock guards the state it shares with
 * session_poll(), and its queue push happens in the same critical section, so a release cannot overtake
 * a level that was just queued. */
#define HAPTIC_IDLE_MS 150
static haptic_acc_t g_haptic; /* guarded by g_lock */
static bool g_haptic_logged;  /* receive thread, before its first frame */
static bool g_haptic_live;    /* guarded by g_lock: at least one frame since the last release */
static bool g_haptic_on;      /* guarded by g_lock: a level above 0 is playing */
static uint32_t g_haptic_at;  /* guarded by g_lock: SDL_GetTicks() of the last frame */

/* forget the stream: its partial batch too, so the next burst does not average it in */
static void haptics_clear(void) {
    if (g_lock) SDL_LockMutex(g_lock);
    haptic_reset(&g_haptic);
    g_haptic_live = false;
    g_haptic_on = false;
    g_haptic_at = 0;
    sess_drop_feedback_locked();
    if (g_lock) SDL_UnlockMutex(g_lock);
}

static void haptics_frame(const uint8_t *buf, size_t size) {
    if (!g_haptic_logged) {
        g_haptic_logged = true;
        log_msg("session: haptics from the console (%zu bytes a frame), played as rumble", size);
    }
    uint8_t level;
    if (g_lock) SDL_LockMutex(g_lock);
    g_haptic_live = true;
    g_haptic_at = SDL_GetTicks();
    if (haptic_feed(&g_haptic, buf, size, &level)) {
        g_haptic_on = level > 0;
        session_event_t ev = { .type = SESSION_EV_RUMBLE, .rumble_left = level, .rumble_right = level };
        sess_push_locked(&ev);
    }
    if (g_lock) SDL_UnlockMutex(g_lock);
}

static void reg_push(const session_reg_event_t *ev) {
    if (g_lock) SDL_LockMutex(g_lock);
    if (g_reg_tail - g_reg_head < EV_QUEUE) g_regq[g_reg_tail++ % EV_QUEUE] = *ev;
    else if (ev->type != REG_EV_PROGRESS) g_regq[(g_reg_tail - 1) % EV_QUEUE] = *ev; /* full: a result wins */
    if (g_lock) SDL_UnlockMutex(g_lock);
}

/* ---------- stream stats (counted on Core's threads, logged by session_poll) ---------- */

static struct {
    bool connected; /* counting starts at SESSION_EV_CONNECTED */
    uint32_t since_ms;
    unsigned frames, frames_lost, recovered;
    uint64_t bytes;
    uint32_t last_frame_ms;    /* arrival of the previous frame */
    unsigned gap_max_ms;       /* the longest wait between two frames arriving */
    unsigned push_max_ms;      /* the longest NDL_DirectVideoPlay call */
    int vbuf_max, abuf_max_ms; /* NDL's render queue (frames) and unplayed audio, -1 unknown */
    unsigned pace_restarts;    /* smoothing: stalls longer than the delay (pacer_t.restarts) */
    /* session_stats(): monotonic totals and the live window over them, for the stream menu */
    uint64_t total_frames, total_bytes;
    uint32_t live_ms; /* when the live window started, 0 = not yet */
    uint64_t live_bytes, live_frames;
    bool live_valid; /* at least one window has closed */
    double live_mbps, live_fps;
} g_stats;

/* ---------- media: off Core's receive thread (media/feeder.h) ---------- */

/* Only the audio feeder touches the decoder during playback. */
static feeder_t *g_video_feed, *g_audio_feed;
static OpusDecoder *g_opus;

/* Smooth playback (stream.smooth_ms, read live): the video feeder holds every frame until its
 * slot on an even cadence (media/pacer.h), and the audio feeder keeps the same delay queued so
 * picture and sound stay together and a stall drains the queue instead of NDL running dry. */
static pacer_t g_vpace; /* video feeder thread only */
static double g_frame_ms = 1000.0 / 60;
static SDL_atomic_t g_av_delay_ms; /* the video delay the pacer adds right now, for the audio side */
static bool g_audio_refill = true; /* audio feeder thread: build the queue up before playing */

/* video feeder thread: the still-encoded NAL units go to the TV's hardware decoder */
static void video_feed_cb(int tag, uint8_t *data, size_t len, uint32_t pushed_ms, void *user) {
    (void)tag;
    (void)user;
    int smooth = config_get()->stream.smooth_ms;
    if (smooth > 0) {
        double due = pacer_schedule(&g_vpace, pushed_ms, g_frame_ms, smooth);
        SDL_AtomicSet(&g_av_delay_ms, (int)g_vpace.delay_ms);
        int32_t wait = (int32_t)(due - (double)SDL_GetTicks());
        if (wait > 0) SDL_Delay((Uint32)wait);
    } else if (g_vpace.next_ms > 0) {
        pacer_reset(&g_vpace);
        SDL_AtomicSet(&g_av_delay_ms, 0);
    }
    uint32_t t0 = SDL_GetTicks();
    ndl_push_video(data, len, 0);
    unsigned took = SDL_GetTicks() - t0;
    int queued = ndl_video_buffered();
    if (g_lock) SDL_LockMutex(g_lock);
    if (took > g_stats.push_max_ms) g_stats.push_max_ms = took;
    if (queued > g_stats.vbuf_max) g_stats.vbuf_max = queued;
    g_stats.pace_restarts = g_vpace.restarts;
    if (g_lock) SDL_UnlockMutex(g_lock);
}

/* audio feeder thread, smoothing on: keep the packets the video delay asks for queued (NDL
 * itself holds NDL_AUDIO_HELD_MS and blocks the feeder when full, which paces it). After NDL ran
 * dry, wait for the queue to refill first; drop a packet when far more than that piled up.
 * false = skip this packet */
#define NDL_AUDIO_HELD_MS   80
#define AUDIO_PACKET_MS     10
#define AUDIO_REFILL_MAX_MS 400
static bool audio_pace(void) {
    int delay = SDL_AtomicGet(&g_av_delay_ms) - NDL_AUDIO_HELD_MS;
    unsigned want = delay > 0 ? (unsigned)(delay / AUDIO_PACKET_MS) : 0;
    if (config_get()->stream.smooth_ms <= 0 || !want) {
        g_audio_refill = true;
        return true;
    }
    int held = ndl_audio_buffered_ms();
    if (held >= 0 && held < AUDIO_PACKET_MS) g_audio_refill = true; /* NDL ran dry: a stall emptied the queue */
    if (g_audio_refill) {
        for (int waited = 0; feeder_depth(g_audio_feed) < want && waited < AUDIO_REFILL_MAX_MS; waited += 2)
            SDL_Delay(2);
        g_audio_refill = false;
        return true;
    }
    return feeder_depth(g_audio_feed) <= want + 6; /* 60 ms over: catch up by one packet */
}

/* audio feeder thread: Opus -> PCM (opus_frame_cb), in packet order */
static void audio_feed_cb(int tag, uint8_t *data, size_t len, uint32_t pushed_ms, void *user) {
    (void)pushed_ms;
    (void)user;

    (void)tag;
    if (!audio_pace() || len > INT32_MAX) return;
    /* Opus allows at most 120 ms at 48 kHz. Keep the buffer off the thread stack. */
    static opus_int16 pcm[5760 * 2];
    int frames = opus_decode(g_opus, data, (opus_int32)len, pcm, 5760, 0);
    if (frames <= 0) return;
    ndl_push_audio((const uint8_t *)pcm, (size_t)frames * 2 * sizeof(*pcm), 0);
    int ms = ndl_audio_buffered_ms();
    SDL_LockMutex(g_lock);
    if (ms > g_stats.abuf_max_ms) g_stats.abuf_max_ms = ms;
    SDL_UnlockMutex(g_lock);
}

static void media_begin(const stream_settings_t *stream) {
    ndl_open(stream); /* best effort: real on the TV, a stub otherwise */

    g_opus = opus_decoder_create(48000, 2, NULL);
    pacer_reset(&g_vpace);
    g_frame_ms = 1000.0 / (stream->fps > 0 ? stream->fps : 60);
    SDL_AtomicSet(&g_av_delay_ms, 0);
    g_audio_refill = true;
    g_video_feed = feeder_start("chiaki-video", VIDEO_SLOTS, video_feed_cb, NULL);
    g_audio_feed = feeder_start("chiaki-audio", AUDIO_SLOTS, audio_feed_cb, NULL);
    if (g_lock) SDL_LockMutex(g_lock);
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.vbuf_max = g_stats.abuf_max_ms = -1;
    if (g_lock) SDL_UnlockMutex(g_lock);
}

/* Stop producers before joining either feeder. */
static void media_end(void) {
    feeder_stop(g_video_feed);
    feeder_stop(g_audio_feed);
    g_video_feed = g_audio_feed = NULL;
    ndl_close();

    if (g_opus) opus_decoder_destroy(g_opus);
    g_opus = NULL;
    if (g_lock) SDL_LockMutex(g_lock);
    g_stats.connected = false;
    if (g_lock) SDL_UnlockMutex(g_lock);
}

static bool video_sample(const uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered) {
    uint32_t now = SDL_GetTicks();
    if (g_lock) SDL_LockMutex(g_lock);
    if (g_stats.last_frame_ms && now - g_stats.last_frame_ms > g_stats.gap_max_ms)
        g_stats.gap_max_ms = now - g_stats.last_frame_ms;
    g_stats.last_frame_ms = now;
    g_stats.frames++;
    g_stats.bytes += buf_size;
    g_stats.total_frames++;
    g_stats.total_bytes += buf_size;
    if (frames_lost > 0) g_stats.frames_lost += (unsigned)frames_lost;
    if (frame_recovered) g_stats.recovered++;
    if (g_lock) SDL_UnlockMutex(g_lock);
    return feeder_push(g_video_feed, 0, buf, buf_size);
}

bool session_available(void) { return true; }

bool session_media_h264_only(void) { return ndl_h264_only(); }

/* The TV's media library is only known at runtime (the app no longer links it): a webOS 5 set
 * answers with the v2 API and a webOS 4 one with the v1 API, which media/ndl.c picks apart by
 * symbol. Only a set that answers to neither is refused: the v2 calls this app makes do not exist
 * there, and the v1 ones do not either. A build without NDL at all (the simulator with real
 * Core, or a TV build whose headers were missing) has no answer to give and streams without a
 * picture, as it did before. */
const char *session_media_reason(void) {
#ifdef HOTARU_HAVE_NDL
    if (ndl_available()) return "";
    static bool logged;
    if (!logged) {
        logged = true;
        log_msg("media: no NDL at all (%s): neither the v2 nor the v1 API", ndl_unavailable_detail());
    }
    return SESSION_MEDIA_WHY;
#else
    return "";
#endif
}

static void core_event(const session_event_t *event) {
    SDL_LockMutex(g_lock);
    if (event->type == SESSION_EV_CONNECTED) g_stats.connected = true;
    sess_push_locked(event);
    SDL_UnlockMutex(g_lock);
}

static bool audio_ready;

static void stream_progress(int progress, void *token) {
    (void)token;
    session_event_t ev = { .type = SESSION_EV_PROGRESS, .progress = progress };
    core_event(&ev);
}

static void stream_event(Result result, int detail, void *token) {
    (void)token;
    session_event_t ev = { 0 };
    if (result == LIVE) {
        ev.type = SESSION_EV_CONNECTED;
        ev.progress = 100;
    } else if (result == LOGIN_PIN || result == BAD_LOGIN_PIN) {
        ev.type = SESSION_EV_LOGIN_PIN;
    } else {
        ev.type = SESSION_EV_QUIT;
        ev.unreachable = result == RP_TIMEOUT || result == RP_REFUSED;
        const char *why = "The session ended";
        switch (result) {
            case RP_IN_USE: why = "Remote Play is in use"; break;
            case RP_VERSION: why = "The console needs a different Remote Play version"; break;
            case RP_TIMEOUT: why = "The console did not answer"; break;
            case RP_REFUSED: why = "The console refused the connection"; break;
            case REQUEST_FAILED: why = "Could not start Remote Play"; break;
            case VIDEO_FAIL: why = "The media stream failed"; break;
            default: break;
        }
        snprintf(ev.reason, sizeof(ev.reason), "%s", why);
        log_msg("Core session ended (%d, %d)", (int)result, detail);
    }
    core_event(&ev);
}

static bool stream_video(const uint8_t *data, size_t size, int32_t lost, bool repaired, uint16_t frame, void *token) {
    (void)frame;
    (void)token;
    return video_sample(data, size, lost, repaired);
}

static void stream_format(CoreAudioFormat format, void *token) {
    (void)token;
    audio_ready =
        !format.raw_pcm && format.channels == 2 && format.rate == 48000 && format.frames && format.frames <= 5760;
}

static bool stream_audio(const uint8_t *data, size_t size, void *token) {
    (void)token;
    return audio_ready && feeder_push(g_audio_feed, 0, data, size);
}

static void stream_haptics(const uint8_t *data, size_t size, void *token) {
    (void)token;
    haptics_frame(data, size);
}

static void stream_rumble(uint8_t left, uint8_t right, void *token) {
    (void)token;
    session_event_t ev = { .type = SESSION_EV_RUMBLE, .rumble_left = left, .rumble_right = right };
    core_event(&ev);
}

static void stream_triggers(const TriggerEffects *effects, void *token) {
    (void)token;
    session_event_t ev = { .type = SESSION_EV_TRIGGERS };
    memcpy(ev.trigger_left, effects->left, sizeof(ev.trigger_left));
    memcpy(ev.trigger_right, effects->right, sizeof(ev.trigger_right));
    core_event(&ev);
}

static void stream_power(unsigned level, void *token) {
    (void)token;
    static const int power[] = { TRIG_POWER_OFF, TRIG_POWER_STRONG, TRIG_POWER_MEDIUM, TRIG_POWER_WEAK };
    if (level >= sizeof(power) / sizeof(*power)) return;
    session_event_t ev = { .type = SESSION_EV_TRIGGER_POWER, .trigger_power = power[level] };
    core_event(&ev);
}

static Pair pairing(const config_host_t *h) {
    Pair p = { 0 };
    snprintf(p.ip, sizeof(p.ip), "%s", h->addr);
    memcpy(p.mac, h->server_mac, sizeof(p.mac));
    memcpy(p.account, h->psn_account_id, sizeof(p.account));
    memcpy(p.registration, h->rp_regist_key, sizeof(p.registration));
    memcpy(p.key, h->rp_key, sizeof(p.key));
    memcpy(p.uid, h->psn_uid, sizeof(p.uid));
    return p;
}

/* With all producers joined, discard the previous session's events, including its local leave. */
static void core_clear_events(void) {
    SDL_LockMutex(g_lock);
    g_sess_head = g_sess_tail;
    SDL_UnlockMutex(g_lock);
}

bool session_start(const config_host_t *host, const stream_settings_t *stream) {
    lib_init();
    if (!g_lock || g_session_active || !host || !stream) return false;
    bool wan = host->via_psn && !host->addr[0];
    if (g_regist_active || (wan && !core_linked(host->psn_account_id))) return false;
    static const CoreCallbacks sink = { .event = stream_event,
                                        .progress = stream_progress,
                                        .video = stream_video,
                                        .format = stream_format,
                                        .audio = stream_audio,
                                        .haptics = stream_haptics,
                                        .rumble = stream_rumble,
                                        .triggers = stream_triggers,
                                        .trigger_power = stream_power };
    Pair p = pairing(host);
    core_set_ps4(!host->is_ps5);
    audio_ready = false;
    stream_settings_t effective = *stream;
    if (!host->is_ps5 || ndl_h264_only()) effective.codec = CODEC_H264;
    else if (stream->hdr) effective.codec = CODEC_H265_HDR;
    effective.hdr = effective.codec == CODEC_H265_HDR;
    g_haptic_logged = false;
    haptics_clear();
    media_begin(&effective);
    if (!g_opus || !g_audio_feed || !g_video_feed ||
        (wan ? core_start_wan : core_start)(&p, effective.height, effective.fps, effective.bitrate_kbps,
                                            effective.codec, &sink, NULL) != WAIT) {
        core_clear_events();
        media_end();
        log_event(LOG_ERR, "NET", "Core could not start the session");
        return false;
    }
    g_host = *host;
    g_session_active = true;
    log_msg("session: started with chiaki-ng Core (%s)", wan ? "PSN" : "LAN");
    return true;
}

void session_stop(void) {
    if (!g_session_active) return;
    core_stop();
    core_clear_events();
    media_end();
    g_session_active = false;
    haptics_clear();
}

static void stats_tick(void) {
    if (!g_session_active || !g_lock) return;
    uint32_t now = SDL_GetTicks();
    SDL_LockMutex(g_lock);
    if (!g_stats.connected || !g_stats.since_ms) {
        bool start = g_stats.connected;
        if (start) g_stats.since_ms = now ? now : 1;
        SDL_UnlockMutex(g_lock);
        return;
    }
    /* the live rate session_stats() hands the menu: a LIVE_MS window over the totals, smoothed */
    if (!g_stats.live_ms) {
        g_stats.live_ms = now ? now : 1;
        g_stats.live_bytes = g_stats.total_bytes;
        g_stats.live_frames = g_stats.total_frames;
    } else if (now - g_stats.live_ms >= LIVE_MS) {
        double secs = (double)(now - g_stats.live_ms) / 1000.0;
        double mbps = (double)(g_stats.total_bytes - g_stats.live_bytes) * 8.0 / secs / 1e6;
        double fps = (double)(g_stats.total_frames - g_stats.live_frames) / secs;
        if (g_stats.live_valid) {
            g_stats.live_mbps += (mbps - g_stats.live_mbps) * LIVE_SMOOTH;
            g_stats.live_fps += (fps - g_stats.live_fps) * LIVE_SMOOTH;
        } else {
            g_stats.live_mbps = mbps;
            g_stats.live_fps = fps;
            g_stats.live_valid = true;
        }
        g_stats.live_ms = now;
        g_stats.live_bytes = g_stats.total_bytes;
        g_stats.live_frames = g_stats.total_frames;
    }

    uint32_t dt = now - g_stats.since_ms;
    if (dt < STATS_MS) {
        SDL_UnlockMutex(g_lock);
        return;
    }
    unsigned frames = g_stats.frames, lost = g_stats.frames_lost, rec = g_stats.recovered;
    uint64_t bytes = g_stats.bytes;
    unsigned gap = g_stats.gap_max_ms, push = g_stats.push_max_ms;
    int vbuf = g_stats.vbuf_max, abuf = g_stats.abuf_max_ms;
    unsigned restarts = g_stats.pace_restarts;
    g_stats.frames = g_stats.frames_lost = g_stats.recovered = 0;
    g_stats.bytes = 0;
    g_stats.gap_max_ms = g_stats.push_max_ms = 0;
    g_stats.vbuf_max = g_stats.abuf_max_ms = -1;
    g_stats.since_ms = now;
    SDL_UnlockMutex(g_lock);

    feeder_stats_t vs, as;
    feeder_stats(g_video_feed, &vs, true);
    feeder_stats(g_audio_feed, &as, true);
    double secs = dt / 1000.0;

    log_msg("stats: %.1f s, %.1f fps, %.1f Mbps, %u frame(s) lost, %u recovered", secs, frames / secs,
            (double)bytes * 8.0 / secs / 1e6, lost, rec);
    log_msg("stats: frame gap max %u ms, NDL video push max %u ms, NDL render queue max %d, NDL audio max %d ms, "
            "queue max video %u/%u audio %u/%u, queue drops %u/%u",
            gap, push, vbuf, abuf, vs.depth_max, feeder_slots(g_video_feed), as.depth_max, feeder_slots(g_audio_feed),
            vs.dropped, as.dropped);
    int smooth = config_get()->stream.smooth_ms;
    if (smooth > 0)
        log_msg("stats: smoothing up to %d ms, adding %d ms now, %u restart(s) so far (a stall longer than the delay)",
                smooth, SDL_AtomicGet(&g_av_delay_ms), restarts);
}

bool session_poll(session_event_t *out) {
    lock_init();
    stats_tick();
    bool got = false;
    if (g_lock) SDL_LockMutex(g_lock);
    if (g_sess_head != g_sess_tail) {
        *out = g_sessq[g_sess_head++ % EV_QUEUE];
        got = true;
    } else if (g_session_active && g_haptic_live && (Sint32)(SDL_GetTicks() - g_haptic_at) > HAPTIC_IDLE_MS) {
        /* the stream stopped: drop any partial batch, and release the motors if they still run */
        haptic_reset(&g_haptic);
        g_haptic_live = false;
        got = g_haptic_on;
        g_haptic_on = false;
        if (got) *out = (session_event_t){ .type = SESSION_EV_RUMBLE };
    }
    if (g_lock) SDL_UnlockMutex(g_lock);
    return got;
}

const config_host_t *session_active_host(void) { return g_session_active ? &g_host : NULL; }

void session_set_pad(const session_pad_t *pad) {
    if (!pad) return;
    g_last_pad = *pad;
    if (g_session_active) core_input(pad);
}

const session_pad_t *session_last_pad(void) { return &g_last_pad; }

bool session_stats(session_stats_t *out) {
    if (!out) return false;
    *out = (session_stats_t){ 0 };
    if (!g_session_active || !g_lock) return false;
    SDL_LockMutex(g_lock);
    bool valid = g_stats.live_valid;
    out->mbps = g_stats.live_mbps;
    out->fps = g_stats.live_fps;
    SDL_UnlockMutex(g_lock);
    return valid;
}

void session_set_login_pin(const char *pin) {
    if (g_session_active) core_pin(pin);
}
bool session_wakeup(const config_host_t *host) {
    if (!host || g_regist_active || g_session_active) return false;
    lib_init();
    core_set_ps4(!host->is_ps5);
    Pair p = pairing(host);
    return core_wake(&p);
}
bool session_sleep(void) { return g_session_active && core_rest(); }

static session_found_t g_found[SESSION_FOUND_MAX];
static int g_found_n;
static unsigned g_found_gen;

static void discovery_view(const session_found_t *found, int count) {
    SDL_LockMutex(g_lock);
    memcpy(g_found, found, (size_t)count * sizeof(*found));
    g_found_n = count;
    g_found_gen++;
    SDL_UnlockMutex(g_lock);
}

bool session_discovery_start(void) {
    lib_init();
    if (g_lock && !g_discovery) g_discovery = core_discover(discovery_view);
    return g_discovery;
}

void session_discovery_stop(void) {
    if (!g_discovery) return;
    core_discovery_stop();
    g_discovery = false;
    SDL_LockMutex(g_lock);
    g_found_n = 0;
    g_found_gen++;
    SDL_UnlockMutex(g_lock);
    log_msg("chiaki: discovery stopped");
}

int session_discovery_list(session_found_t *out, int max, unsigned *gen) {
    lock_init();
    SDL_LockMutex(g_lock);
    int n = g_found_n < max ? g_found_n : max;
    if (n > 0) memcpy(out, g_found, sizeof(out[0]) * (size_t)n);
    if (gen) *gen = g_found_gen;
    SDL_UnlockMutex(g_lock);
    return n;
}

/* ---------- registration ---------- */

bool session_reg_available(void) { return true; }
bool session_reg_running(void) { return g_regist_active || g_qr || g_psn_fetching; }
static bool pair_ps5;

static void paired(const Pair *p, void *token) {
    (void)token;
    session_reg_event_t ev = { .type = p ? REG_EV_SUCCESS : REG_EV_FAILED, .op = g_regist_gen, .from_regist = true };
    if (p) {
        ev.host.is_ps5 = pair_ps5;
        snprintf(ev.host.addr, sizeof(ev.host.addr), "%s", p->ip);
        snprintf(ev.host.nickname, sizeof(ev.host.nickname), "%s-%02X%02X", pair_ps5 ? "PS5" : "PS4", p->mac[4],
                 p->mac[5]);
        memcpy(ev.host.server_mac, p->mac, sizeof(p->mac));
        memcpy(ev.host.rp_regist_key, p->registration, sizeof(p->registration));
        memcpy(ev.host.rp_key, p->key, sizeof(p->key));
        memcpy(ev.host.psn_account_id, p->account, sizeof(p->account));
    } else snprintf(ev.reason, sizeof(ev.reason), "Check the address, account and 8-digit PIN");
    reg_push(&ev);
}

bool session_reg_begin_pin(const char *addr, const char *pin, bool ps5, const uint8_t account_id[8]) {
    lib_init();
    if (!g_lock || session_reg_running() || g_session_active || !addr || !*addr || !pin || strlen(pin) != 8 ||
        strspn(pin, "0123456789") != 8 || !account_id)
        return false;
    static const CoreCallbacks callbacks = { .paired = paired };
    Pair p = { 0 };
    snprintf(p.ip, sizeof(p.ip), "%s", addr);
    memcpy(p.account, account_id, sizeof(p.account));
    pair_ps5 = ps5;
    core_set_ps4(!ps5);
    g_regist_gen = ++g_reg_gen;
    g_regist_active = core_pair_start(&p, (uint32_t)strtoul(pin, NULL, 10), &callbacks, NULL);
    return g_regist_active;
}

bool session_psn_linked(const uint8_t account[8]) {
    lib_init();
    return core_linked(account);
}
bool session_psn_forget(const uint8_t account[8]) {
    lib_init();
    return core_forget(account);
}

bool session_reg_begin_qr(void) {
    lib_init();
    if (!g_lock || session_reg_running()) return false;
    g_status = (CoreQrStatus){ 0 };
    ++g_reg_gen;
    g_qr = core_psn_qr_start();
    return g_qr;
}

const char *session_reg_psn_url(void) { return g_qr ? g_status.url : ""; }
const char *session_reg_psn_user_code(void) { return g_qr ? g_status.user_code : ""; }

static bool poll_qr(session_reg_event_t *out) {
    CoreQrStatus status = { 0 };
    CoreQrStep step = core_psn_qr_poll(&status);
    if (step == g_status.step && !strcmp(status.url, g_status.url) && !strcmp(status.user_code, g_status.user_code))
        return false;
    g_status = status;
    *out = (session_reg_event_t){ .op = g_reg_gen, .type = REG_EV_PROGRESS };
    if (step == CORE_QR_SIGNED_IN || step == CORE_QR_FAILED) {
        core_psn_qr_cancel();
        g_qr = false;
        if (step == CORE_QR_SIGNED_IN) {
            out->type = REG_EV_PSN_LINKED;
            out->psn.linked = true;
            memcpy(out->psn.account_id, status.account, sizeof(status.account));
            snprintf(out->psn.online_id, sizeof(out->psn.online_id), "%.31s", status.online_id);
        } else {
            out->type = REG_EV_FAILED;
            snprintf(out->reason, sizeof(out->reason), "Sign-in failed or expired. Press OK to try again.");
        }
    } else out->progress = step == CORE_QR_AWAITING ? 25 : step == CORE_QR_SIGNING_IN ? 80 : 5;
    return true;
}

typedef struct {
    unsigned op;
    uint8_t account[8];
} psn_dev_job;
static SDL_Thread *device_worker;
static int psn_devices_thread(void *data) {
    psn_dev_job *job = data;
    session_reg_event_t ev = { .type = REG_EV_PSN_DEVICES, .op = job->op };
    memcpy(ev.account_id, job->account, sizeof(ev.account_id));
    if (!core_devices(job->account, &ev)) {
        ev.type = REG_EV_FAILED;
        snprintf(ev.reason, sizeof(ev.reason), "Could not list your consoles. Sign in again.");
    }
    free(job);
    reg_push(&ev);
    return 0;
}

bool session_psn_fetch_devices(const uint8_t account_id[8]) {
    lib_init();
    if (!g_lock || !account_id || session_reg_running() || !core_linked(account_id) || !core_devices_begin())
        return false;
    psn_dev_job *job = malloc(sizeof(*job));
    if (!job) return false;
    job->op = ++g_reg_gen;
    memcpy(job->account, account_id, sizeof(job->account));
    device_worker = SDL_CreateThread(psn_devices_thread, "psn-devices", job);
    if (!device_worker) {
        free(job);
        return false;
    }
    g_psn_fetching = true;
    g_fetch_gen = g_reg_gen;
    return true;
}

static void finish_fetch(void) {
    if (device_worker) {
        core_devices_cancel();
        SDL_WaitThread(device_worker, NULL);
    }
    device_worker = NULL;
    g_psn_fetching = false;
}

void session_reg_stop(void) {
    g_reg_gen++;
    if (g_qr) core_psn_qr_cancel();
    g_qr = false;
    if (g_regist_active) core_stop();
    g_regist_active = false;
    finish_fetch();
}

bool session_reg_poll(session_reg_event_t *out) {
    if (g_qr) return poll_qr(out);
    if (!g_lock) return false;
    bool got = false;
    SDL_LockMutex(g_lock);
    while (g_reg_head != g_reg_tail) {
        session_reg_event_t ev = g_regq[g_reg_head++ % EV_QUEUE];
        if (ev.op != g_reg_gen) continue;
        *out = ev;
        got = true;
        break;
    }
    SDL_UnlockMutex(g_lock);
    if (!got) return false;
    if (out->from_regist && g_regist_active) {
        core_stop();
        g_regist_active = false;
    }
    if (out->op == g_fetch_gen) finish_fetch();
    return true;
}

#endif
