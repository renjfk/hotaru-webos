/* Adapted from the VIDAA port's Core bridge. Local and PSN playback share
 * one session owner. The webOS frontend also accepts a PSN-only device UID. */
#include "core_bridge.h"
#include <array>
#include <stdexcept>
#include <cstdio>
#include "core_stores.hpp"
#include <libchiaking/chiaki_ng.hpp>
#include <libchiaking/platform/default.hpp>
#include <libchiaking/platform/storage/default.hpp>
#include <libchiaking/testing/in_memory_console_store.hpp>
#include <libchiaking/testing/in_memory_credential_store.hpp>
#include <libchiaking/testing/in_memory_record_store.hpp>
#include <libchiaking/detail/controllers/motion.hpp>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#define CORE_EXPORT extern "C" __attribute__((visibility("default")))
namespace {
using namespace libchiaking;
using namespace libchiaking::consoles;
using namespace libchiaking::play;
using namespace libchiaking::media;

/* Cloud datacenters are not used by console Remote Play. */
class NoCloudStore final : public DatacenterStore {
  public:
    auto load(catalog::ServiceGeneration) -> Expected<std::vector<DatacenterMeasurement>, Error> override {
        return std::vector<DatacenterMeasurement>{};
    }
    auto save(catalog::ServiceGeneration, std::span<const DatacenterMeasurement>) -> Expected<void, Error> override {
        return {};
    }
};

std::mutex data_dir_lock;
std::string configured_data_dir;
std::atomic<bool> configured_ps4{ false };

std::string current_data_dir() {
    std::lock_guard<std::mutex> lock(data_dir_lock);
    return configured_data_dir;
}

Generation current_generation() noexcept {
    return configured_ps4.load(std::memory_order_relaxed) ? Generation::ps4 : Generation::ps5;
}

class Context {
  public:
    platform::DefaultPlatform platform;
    std::string data_dir;
    std::unique_ptr<users::CredentialStore> credentials;
    std::unique_ptr<consoles::ConsoleStore> consoles;
    std::unique_ptr<platform::RecordStore> records;
    NoCloudStore datacenters;
    std::optional<ChiakiNg> core;

    explicit Context(std::string dir = current_data_dir(), bool pairing = false) : data_dir(std::move(dir)) {
        /* add_home_user saves immediately. A candidate account becomes a local
         * user only after the console has accepted the PIN. */
        if (pairing || data_dir.empty())
            credentials = std::make_unique<libchiaking::testing::InMemoryCredentialStore>(platform.threading());
        else credentials = std::make_unique<hotaru::stores::FileCredentialStore>(data_dir);
        if (!data_dir.empty()) {
            consoles = std::make_unique<hotaru::stores::FileConsoleStore>(data_dir);
            records = std::make_unique<platform::DefaultStorageProvider>(data_dir + "/core");
        } else {
            consoles = std::make_unique<libchiaking::testing::InMemoryConsoleStore>(platform.threading());
            records = std::make_unique<libchiaking::testing::InMemoryRecordStore>(platform.threading());
        }
    }

    bool open() {
        auto *factory = &platform.factory();
        auto bound = ChiakiNg::open(*factory, { *credentials, *consoles, datacenters, nullptr, *records });
        if (!bound) return false;
        core.emplace(std::move(*bound));
        return true;
    }
    std::shared_ptr<users::PsUser> player(const Pair &p) {
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        /* Pairing has a temporary credential store. A later LAN start should
         * keep the saved display name rather than replacing it with a default. */
        auto home = credentials->load_home_users();
        if (home)
            for (const auto &saved : *home) {
                if (saved.account != account) continue;
                auto result = core->users().add_home_user(account, saved.name);
                return result ? *result : nullptr;
            }
        auto result = core->users().add_home_user(account, "Local player");
        return result ? *result : nullptr;
    }
    std::shared_ptr<Console> restore(const Pair &p, Generation gen = current_generation()) {
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(p.mac)));
        auto host = Host::create(p.ip, gen);
        if (!id || !host) return {};
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        auto saved = consoles->load_saved_consoles();
        if (!saved) return {};
        Firmware fw = Firmware::newest(gen);
        ConsoleName name = ConsoleName::of(gen);
        bool console_present = false;
        bool addr_changed = true;
        for (const auto &c : saved->consoles) {
            if (c.hardware_id == *id) {
                fw = c.firmware;
                name = c.name;
                console_present = true;
                addr_changed = !c.last_address || c.last_address->text() != host->text();
                break;
            }
        }
        uint32_t key_type = 0;
        std::optional<DeviceUid> uid;
        bool pairing_present = false;
        bool keys_changed = true;
        for (const auto &sp : saved->pairings) {
            if (sp.account == account && sp.console == *id) {
                key_type = sp.keys.key_type();
                uid = sp.device_uid;
                pairing_present = true;
                keys_changed =
                    std::memcmp(sp.keys.registration_key().data(), p.registration, sizeof p.registration) != 0 ||
                    std::memcmp(sp.keys.remote_play_key().data(), p.key, sizeof p.key) != 0;
                break;
            }
        }
        if (!console_present || addr_changed) {
            if (!consoles->save(SavedConsole{ *id, fw, std::move(name), *host })) return {};
        }
        if (!pairing_present || keys_changed) {
            auto keys = PairingKeys::create(std::as_bytes(std::span(p.registration)), std::as_bytes(std::span(p.key)),
                                            key_type);
            if (!keys || !consoles->save(SavedPairing{ account, *id, std::move(*keys), uid })) return {};
        }
        if (!core->consoles().remember_saved()) return {};
        return core->consoles().find(*id);
    }
};

class Attempt final : public MediaSink, public SessionEvents {
  public:
    Context context;
    CoreCallbacks cb{};
    void *token{};
    std::mutex session_lock;
    std::shared_ptr<Session> session;
    std::shared_ptr<Session> session_handle() {
        std::lock_guard<std::mutex> lock(session_lock);
        return session;
    }
    platform::StopSource cancel;
    std::thread pairing;
    std::atomic<bool> connecting{ true }, rest_requested{ false };
    bool headless_rest{};
    std::atomic<uint32_t> speaker_callback_units{ 0 };
    struct SeatSlot {
        std::atomic<bool> reset_motion{ false }, tilt{ true }, deadband{ true };
        controllers::MotionTracker motion;
        controllers::ControllerInput input;
        bool had_motion{}, had_touch{};
        std::uint32_t motion_seq{};
        /* The console's own strength settings. Factors match chiaki-ng-core's
         * ControllerMap::scaled (off 0, strong 1, medium 0.5, weak 0.33). */
        controllers::FeedbackIntensity haptic_level{ controllers::FeedbackIntensity::strong };
        controllers::FeedbackIntensity trigger_level{ controllers::FeedbackIntensity::strong };
    };
    SeatSlot seats[controllers::SeatNumber::count];
    bool raw_audio{};
    static int gain_q8(controllers::FeedbackIntensity level) noexcept {
        switch (level) {
            case controllers::FeedbackIntensity::off: return 0;
            case controllers::FeedbackIntensity::medium: return 128;
            case controllers::FeedbackIntensity::weak: return 84;
            case controllers::FeedbackIntensity::strong: break;
        }
        return 256;
    }

    Attempt(const CoreCallbacks &callbacks, void *user, bool registering = false)
        : context(current_data_dir(), registering), cb(callbacks), token(user) {}
    ~Attempt() override {
        if (pairing.joinable()) {
            cancel.request_stop();
            pairing.join();
        }
    }

    void on_connect_progress(const ConnectProgress &progress) override {
        if (!cb.progress) return;
        int percent = 10;
        switch (progress.step) {
            case ConnectStep::requesting_session: percent = 25; break;
            case ConnectStep::opening_control: percent = 50; break;
            case ConnectStep::measuring_connection: percent = 70; break;
            case ConnectStep::starting_stream: percent = 90; break;
            default: break;
        }
        cb.progress(percent, token);
    }
    void on_state(SessionState state) override {
        connecting = state == SessionState::connecting;
        if (state == SessionState::playing && cb.event) cb.event(LIVE, 0, token);
    }
    void on_ended(const Outcome &outcome) override {
        Result result = DISCONNECTED;
        int detail = 0;
        if (outcome.rest() == RestOutcome::sent) {
            result = STANDBY;
        } else if (outcome.media_fault()) {
            result = VIDEO_FAIL;
        } else if (headless_rest || rest_requested.load()) {
            result = REQUEST_FAILED;
        }
        if (auto reason = outcome.cause()) {
            detail = static_cast<int>(*reason) + 1;
            switch (*reason) {
                case EndReason::Cause::session_request_in_use: result = RP_IN_USE; break;
                case EndReason::Cause::session_request_connection_refused:
                case EndReason::Cause::control_connection_refused:
                case EndReason::Cause::control_refused: result = RP_REFUSED; break;
                case EndReason::Cause::session_request_version_mismatch: result = RP_VERSION; break;
                case EndReason::Cause::session_request_timeout:
                case EndReason::Cause::control_timeout: result = RP_TIMEOUT; break;
                case EndReason::Cause::session_request_refused:
                case EndReason::Cause::pairing_rejected: result = REQUEST_FAILED; break;
                default: break;
            }
        }
        if (cb.event) cb.event(result, detail, token);
    }
    void on_login_pin_needed(bool rejected) override {
        if (cb.event) cb.event(rejected ? BAD_LOGIN_PIN : LOGIN_PIN, 0, token);
    }
    std::atomic<bool> hidden{};
    void on_picture_blocked(bool blocked) override {
        if (hidden.exchange(blocked) && !blocked)
            if (auto s = session_handle()) static_cast<void>(s->request_keyframe());
    }
    void audio_format(const AudioFormat &format, bool raw) {
        raw_audio = raw;
        if (cb.format) cb.format({ format.channels, format.rate, format.frame_size, raw }, token);
    }
    void on_stream_description(const StreamDescription &description) override {
        if (!headless_rest) audio_format(description.audio, false);
    }
    auto on_video(const VideoUnit &unit) -> VideoResult override {
        if (headless_rest) return { VideoVerdict::accepted, 0 };
        if (!cb.video) return { VideoVerdict::dropped, 0 };
        const auto &frame = unit.frame();
        auto header = unit.profile_header();
        if (!frame.profile_header() && !header.empty() &&
            !cb.video(reinterpret_cast<const uint8_t *>(header.data()), header.size(), 0, false, frame.frame_index(),
                      token))
            return { VideoVerdict::dropped, 0 };
        if (!frame.profile_header() && hidden) return {};
        if (!frame.profile_header() && frame.suppress_presentation()) return { VideoVerdict::dropped, 0 };
        auto bytes = frame.bytes();
        return { cb.video(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(), frame.frames_lost(),
                          frame.recovered(), frame.frame_index(), token)
                     ? VideoVerdict::accepted
                     : VideoVerdict::dropped,
                 0 };
    }
    void on_video_gap() override {
        if (!headless_rest && cb.gap) cb.gap(token);
    }
    auto on_audio(const AudioUnit &unit) -> AudioResult override {
        if (unit.controller_speaker) {
            speaker_callback_units.fetch_add(1, std::memory_order_relaxed);
            return {};
        }
        if (headless_rest || unit.voice) return {};
        if (unit.kind == AudioUnit::Kind::format || unit.raw_pcm != raw_audio) audio_format(unit.format, unit.raw_pcm);
        if (unit.kind == AudioUnit::Kind::format) return {};
        if (!cb.audio || !cb.audio(reinterpret_cast<const uint8_t *>(unit.bytes.data()), unit.bytes.size(), token))
            return { AudioVerdict::failed, 0 };
        return {};
    }
    void on_seat_joined(controllers::SeatNumber seat, controllers::SeatLight light) override {
        if (cb.seat_lightbar) cb.seat_lightbar(seat.index(), light.red, light.green, light.blue, token);
        if (cb.seat_event) cb.seat_event(seat.index(), true, 0, token);
    }
    void on_seat_refused(const SeatRefusal &refusal) override {
        if (auto seat = refusal.seat(); seat && cb.seat_event)
            cb.seat_event(seat->index(), false, static_cast<int>(refusal.kind()) + 1, token);
    }
    void on_seat_passcode_needed(controllers::SeatNumber seat, bool rejected) override {
        if (cb.seat_event) cb.seat_event(seat.index(), false, rejected ? -2 : -1, token);
    }
    void on_seat_left(controllers::SeatNumber seat) override {
        if (cb.seat_event) cb.seat_event(seat.index(), false, 0, token);
    }
    void on_feedback(const controllers::ControllerFeedback &feedback) override {
        const unsigned idx = feedback.seat.index();
        if (headless_rest || idx >= controllers::SeatNumber::count) return;
        SeatSlot &slot = seats[idx];
        if (const auto *hi = std::get_if<controllers::HapticIntensity>(&feedback.fact)) {
            slot.haptic_level = hi->level;
            if (slot.haptic_level == controllers::FeedbackIntensity::off) {
                if (cb.seat_rumble) cb.seat_rumble(idx, 0, 0, token);
                else if (idx == 0 && cb.rumble) cb.rumble(0, 0, token);
            }
        }
        if (const auto *ti = std::get_if<controllers::TriggerIntensity>(&feedback.fact)) {
            slot.trigger_level = ti->level;
            if (idx == 0 && cb.trigger_power) cb.trigger_power(static_cast<unsigned>(ti->level), token);
            if (slot.trigger_level == controllers::FeedbackIntensity::off) {
                ::TriggerEffects off{};
                off.left[0] = off.right[0] = 5;
                if (cb.seat_triggers) cb.seat_triggers(idx, &off, token);
                else if (idx == 0 && cb.triggers) cb.triggers(&off, token);
            }
        }
        const int gain = gain_q8(slot.haptic_level);
        if (const auto *h = std::get_if<controllers::HapticAudio>(&feedback.fact);
            h && gain && (cb.seat_haptics || (idx == 0 && cb.haptics))) {
            auto pcm = h->pcm;
            const uint8_t *data = reinterpret_cast<const uint8_t *>(pcm.data());
            uint8_t scaled[controllers::HapticAudio::max_bytes];
            if (gain != 256 && pcm.size() <= controllers::HapticAudio::max_bytes && pcm.size() % 2 == 0) {
                for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
                    auto v = static_cast<int16_t>(static_cast<uint16_t>(std::to_integer<uint8_t>(pcm[i])) |
                                                  static_cast<uint16_t>(std::to_integer<uint8_t>(pcm[i + 1])) << 8);
                    auto s = static_cast<uint16_t>(static_cast<int16_t>(v * gain / 256));
                    scaled[i] = static_cast<uint8_t>(s);
                    scaled[i + 1] = static_cast<uint8_t>(s >> 8);
                }
                data = scaled;
            }
            if (cb.seat_haptics) cb.seat_haptics(idx, data, pcm.size(), token);
            else if (idx == 0 && cb.haptics) cb.haptics(data, pcm.size(), token);
        }
        if (const auto *r = std::get_if<controllers::Rumble>(&feedback.fact); r) {
            const auto l = static_cast<uint8_t>(r->left * gain / 256);
            const auto rr = static_cast<uint8_t>(r->right * gain / 256);
            if (cb.seat_rumble) cb.seat_rumble(idx, l, rr, token);
            else if (idx == 0 && cb.rumble) cb.rumble(l, rr, token);
        }
        if (const auto *t = std::get_if<controllers::TriggerEffects>(&feedback.fact);
            t && slot.trigger_level != controllers::FeedbackIntensity::off) {
            auto packed = t->packed();
            ::TriggerEffects out{};
            std::memcpy(out.left, packed.data(), 11);
            std::memcpy(out.right, packed.data() + 11, 11);
            if (cb.seat_triggers) cb.seat_triggers(idx, &out, token);
            else if (idx == 0 && cb.triggers) cb.triggers(&out, token);
        }
        if (const auto *lb = std::get_if<controllers::Lightbar>(&feedback.fact); lb) {
            if (cb.seat_lightbar) cb.seat_lightbar(idx, lb->colour.red, lb->colour.green, lb->colour.blue, token);
            else if (idx == 0 && cb.lightbar) cb.lightbar(lb->colour.red, lb->colour.green, lb->colour.blue, token);
        }
        if (const auto *sc = std::get_if<controllers::SeatConfirmed>(&feedback.fact); sc) {
            if (cb.seat_lightbar) cb.seat_lightbar(idx, sc->colour.red, sc->colour.green, sc->colour.blue, token);
            else if (idx == 0 && cb.lightbar) cb.lightbar(sc->colour.red, sc->colour.green, sc->colour.blue, token);
        }
        if (const auto *pl = std::get_if<controllers::PlayerLeds>(&feedback.fact); pl) {
            if (cb.seat_player_leds) cb.seat_player_leds(idx, pl->player, token);
            else if (idx == 0 && cb.player_leds) cb.player_leds(pl->player, token);
        }
        if (std::holds_alternative<controllers::MotionReset>(feedback.fact)) slot.reset_motion = true;
        if (const auto *m = std::get_if<controllers::MotionSettings>(&feedback.fact)) {
            slot.tilt = m->tilt_correction != 0;
            slot.deadband = m->angular_velocity_deadband != 0;
        }
    }
    void pad(unsigned idx, const session_pad_t &p) {
        if (idx >= controllers::SeatNumber::count) return;
        auto seat = controllers::SeatNumber::create(idx);
        auto s = session_handle();
        if (!seat || !s) return;
        SeatSlot &slot = seats[idx];
        auto &state = slot.input.state();
        state.buttons = p.buttons & controllers::ControllerState::button_mask;
        state.left_x = p.left_x;
        state.left_y = p.left_y;
        state.right_x = p.right_x;
        state.right_y = p.right_y;
        state.l2 = p.l2;
        state.r2 = p.r2;
        if (p.touch_down && !slot.had_touch) state.touches[0].id = 0;
        if (!p.touch_down) state.touches[0].id = -1;
        state.touches[0].x = p.touch_x;
        state.touches[0].y = p.touch_y;
        slot.had_touch = p.touch_down;
        if (p.motion) {
            if (!slot.had_motion || slot.reset_motion.exchange(false)) slot.motion = controllers::MotionTracker{};
            slot.motion.set_tilt_correction(slot.tilt);
            slot.motion.set_angular_velocity_deadband(slot.deadband);
            if (!slot.had_motion || slot.motion_seq != p.motion_seq) {
                const auto stamp = std::chrono::microseconds(p.motion_ts);
                slot.motion.accelerometer({ p.accel_x, p.accel_y, p.accel_z }, stamp);
                slot.motion.gyroscope({ p.gyro_x, p.gyro_y, p.gyro_z }, stamp);
                slot.motion_seq = p.motion_seq;
            }
            slot.motion.apply(state);
        } else {
            controllers::ControllerState idle;
            state.gyro_x = idle.gyro_x;
            state.gyro_y = idle.gyro_y;
            state.gyro_z = idle.gyro_z;
            state.accel_x = idle.accel_x;
            state.accel_y = idle.accel_y;
            state.accel_z = idle.accel_z;
            state.orient_x = idle.orient_x;
            state.orient_y = idle.orient_y;
            state.orient_z = idle.orient_z;
            state.orient_w = idle.orient_w;
        }
        slot.had_motion = p.motion;
        static_cast<void>(s->controllers().send(*seat, state));
    }
};

/* UI serializes starts and cleanup joins before another start is allowed. */
std::unique_ptr<Attempt> active;
} // namespace

CORE_EXPORT void core_set_data_dir(const char *dir) {
    try {
        std::lock_guard<std::mutex> lock(data_dir_lock);
        configured_data_dir = dir && *dir ? dir : "";
    } catch (...) {}
}

CORE_EXPORT void core_set_ps4(bool ps4) { configured_ps4.store(ps4, std::memory_order_relaxed); }

namespace {
struct QrJob {
    Context context;
    platform::StopSource cancel;
    std::mutex lock;
    CoreQrStatus status{};
    std::thread worker;
    ~QrJob() {
        cancel.request_stop();
        if (worker.joinable()) worker.join();
    }
};
std::unique_ptr<QrJob> qr_job;

std::string random_uuid(platform::SecureRandomProvider &rng) {
    std::array<std::byte, 16> raw{};
    if (!rng.fill_bytes(raw)) return {};
    raw[6] = (raw[6] & std::byte{ 0x0f }) | std::byte{ 0x40 };
    raw[8] = (raw[8] & std::byte{ 0x3f }) | std::byte{ 0x80 };
    char out[40];
    std::snprintf(
        out, sizeof out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        std::to_integer<unsigned>(raw[0]), std::to_integer<unsigned>(raw[1]), std::to_integer<unsigned>(raw[2]),
        std::to_integer<unsigned>(raw[3]), std::to_integer<unsigned>(raw[4]), std::to_integer<unsigned>(raw[5]),
        std::to_integer<unsigned>(raw[6]), std::to_integer<unsigned>(raw[7]), std::to_integer<unsigned>(raw[8]),
        std::to_integer<unsigned>(raw[9]), std::to_integer<unsigned>(raw[10]), std::to_integer<unsigned>(raw[11]),
        std::to_integer<unsigned>(raw[12]), std::to_integer<unsigned>(raw[13]), std::to_integer<unsigned>(raw[14]),
        std::to_integer<unsigned>(raw[15]));
    return out;
}
} // namespace

CORE_EXPORT bool core_psn_qr_start(void) {
    core_psn_qr_cancel();
    try {
        auto job = std::make_unique<QrJob>();
        if (!job->context.open()) return false;
        job->status.step = CORE_QR_PREPARING;
        auto *j = job.get();
        j->worker = std::thread([j]() {
            try {
                static_cast<void>(j->context.core->users().welcome_back());
                static_cast<void>(j->context.core->consoles().remember_saved());
                platform::SystemSecureRandom rng;
                auto dev = users::DeviceId::generate(rng);
                if (!dev) {
                    std::lock_guard<std::mutex> g(j->lock);
                    j->status.step = CORE_QR_FAILED;
                    return;
                }
                auto uuid = random_uuid(rng);
                if (uuid.empty()) throw std::runtime_error("No secure random source");
                auto opts = users::QrSignInOptions{}.device_name("Hotaru");
                auto res = j->context.core->users().sign_in_with_qr(
                    *dev, uuid, j->cancel.token(),
                    [j](const users::QrSignInState &st) {
                        std::lock_guard<std::mutex> g(j->lock);
                        switch (st.step()) {
                            case users::QrSignInStep::preparing: j->status.step = CORE_QR_PREPARING; break;
                            case users::QrSignInStep::awaiting_approval:
                                j->status.step = CORE_QR_AWAITING;
                                std::snprintf(j->status.url, sizeof j->status.url, "%.*s",
                                              static_cast<int>(st.approval_url().size()), st.approval_url().data());
                                std::snprintf(j->status.user_code, sizeof j->status.user_code, "%.*s",
                                              static_cast<int>(st.user_code().size()), st.user_code().data());
                                break;
                            case users::QrSignInStep::signing_in: j->status.step = CORE_QR_SIGNING_IN; break;
                            default: break;
                        }
                    },
                    opts);
                if (res && *res) {
                    std::lock_guard<std::mutex> g(j->lock);
                    std::memcpy(j->status.account, (*res)->account_id().bytes().data(), sizeof j->status.account);
                    std::snprintf(j->status.online_id, sizeof j->status.online_id, "%s", (*res)->online_id().c_str());
                    j->status.step = CORE_QR_SIGNED_IN;
                    return;
                }
            } catch (...) {}
            std::lock_guard<std::mutex> g(j->lock);
            if (j->status.step != CORE_QR_SIGNED_IN) j->status.step = CORE_QR_FAILED;
        });
        qr_job = std::move(job);
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT CoreQrStep core_psn_qr_poll(CoreQrStatus *out) {
    if (!qr_job) {
        if (out) std::memset(out, 0, sizeof *out);
        return CORE_QR_IDLE;
    }
    std::lock_guard<std::mutex> g(qr_job->lock);
    if (out) *out = qr_job->status;
    return qr_job->status.step;
}

CORE_EXPORT void core_psn_qr_cancel(void) { qr_job.reset(); }

CORE_EXPORT bool core_pair_start(const Pair *pair, uint32_t pin, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb) return false;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token, true);
        if (!attempt->context.open()) return false;
        auto *a = attempt.get();
        Pair target = *pair;
        a->pairing = std::thread([a, target, pin]() mutable {
            bool ok = false;
            try {
                auto player = a->context.player(target);
                auto gen = current_generation();
                auto host = Host::create(target.ip, gen);
                auto code = PairingPin::create(pin);
                if (player && host && code) {
                    auto result = a->context.core->consoles().pair_at_home(*player, *host, gen, std::move(*code),
                                                                           a->cancel.token());
                    if (result) {
                        auto id = (*result)->hardware_id();
                        auto acc = AccountId::from_bytes(std::as_bytes(std::span(target.account)));
                        auto loaded = a->context.consoles->load_saved_consoles();
                        if (loaded) {
                            for (const auto &sp : loaded->pairings) {
                                if (sp.account == acc && sp.console == id) {
                                    std::memcpy(target.mac, id.bytes().data(), sizeof target.mac);
                                    std::memcpy(target.registration, sp.keys.registration_key().data(),
                                                sizeof target.registration);
                                    std::memcpy(target.key, sp.keys.remote_play_key().data(), sizeof target.key);
                                    ok = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            } catch (...) { ok = false; }
            if (a->cb.paired) a->cb.paired(ok ? &target : nullptr, a->token);
            std::memset(&target, 0, sizeof target);
        });
        active = std::move(attempt);
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT bool core_wake(const Pair *pair) {
    if (active || !pair) return false;
    try {
        Context context;
        if (!context.open()) return false;
        auto player = context.player(*pair);
        auto console = context.restore(*pair);
        return player && console && static_cast<bool>(console->wake(*player));
    } catch (...) { return false; }
}

CORE_EXPORT Result core_start(const Pair *pair, unsigned height, unsigned fps, unsigned kbps, unsigned codec,
                              const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb || codec > 2) return IO_ERROR;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        if (!attempt->context.open()) return IO_ERROR;
        auto player = attempt->context.player(*pair);
        auto console = attempt->context.restore(*pair);
        if (!player || !console) return REQUEST_FAILED;
        auto picture = PictureRequest::create(height, fps, kbps, static_cast<VideoCodec>(codec));
        if (!picture) return IO_ERROR;
        Preferences preferences;
        preferences.picture = *picture;
        preferences.sound = SoundRequest::create(2)->with_audio_profiles(false);
        preferences.output = *OutputRequest::create(1920, false);
        preferences.reconnect_after_drop = true;
        auto started = attempt->context.core->play().start_on_console(player, console, preferences, *attempt, *attempt);
        if (!started) return started.error().kind() == StartRefusal::Kind::busy ? RP_IN_USE : REQUEST_FAILED;
        attempt->session = *started;
        active = std::move(attempt);
        return WAIT;
    } catch (...) { return IO_ERROR; }
}

CORE_EXPORT Result core_start_wan(const Pair *pair, unsigned height, unsigned fps, unsigned kbps, unsigned codec,
                                  const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb || codec > 2) return IO_ERROR;
    std::string dir = current_data_dir();
    if (dir.empty()) return REQUEST_FAILED;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        if (!attempt->context.open()) return IO_ERROR;
        if (!attempt->context.core->users().welcome_back() || !attempt->context.core->consoles().remember_saved())
            return REQUEST_FAILED;
        auto account = AccountId::from_bytes(std::as_bytes(std::span(pair->account)));
        auto player = attempt->context.core->users().find(account);
        if (!player || !player->is_signed_in()) return REQUEST_FAILED;
        auto uid = current_generation() == Generation::ps4 ? std::optional{ DeviceUid::main_ps4() }
                                                           : DeviceUid::from_bytes(std::as_bytes(std::span(pair->uid)));
        if (!uid) return REQUEST_FAILED;
        auto which = AccountConsole::create(*uid, current_generation() == Generation::ps4 ? "PS4" : "PS5",
                                            current_generation(), true);
        if (!which) return REQUEST_FAILED;
        auto picture = PictureRequest::create(height, fps, kbps, static_cast<VideoCodec>(codec));
        if (!picture) return IO_ERROR;
        Preferences preferences;
        preferences.picture = *picture;
        preferences.sound = SoundRequest::create(2)->with_audio_profiles(false);
        preferences.output = *OutputRequest::create(1920, false);
        preferences.reconnect_after_drop = true;
        auto *a = attempt.get();
        a->pairing = std::thread([a, player = std::move(player), which = *which, preferences]() mutable {
            Result failure = REQUEST_FAILED;
            try {
                /* Hotaru also has PSN-only tiles, identified by account and device UID. */
                std::shared_ptr<Console> console;
                auto saved = a->context.consoles->load_saved_consoles();
                if (saved)
                    for (const auto &pairing : saved->pairings) {
                        if (pairing.account == player->account_id() && pairing.device_uid == which.device_uid()) {
                            console = a->context.core->consoles().find(pairing.console);
                            break;
                        }
                    }
                if (!console) {
                    auto paired =
                        a->context.core->consoles().pair_over_the_internet(*player, which, nullptr, a->cancel.token());
                    if (paired) console = *paired;
                }
                if (!console || a->cancel.token().stop_requested()) {
                    a->connecting = false;
                    if (a->cb.event && !a->cancel.token().stop_requested()) a->cb.event(failure, 0, a->token);
                    return;
                }
                auto started = a->context.core->play().start_over_internet(std::move(player), std::move(console),
                                                                           preferences, *a, *a, a->cancel.token());
                if (started) {
                    std::lock_guard<std::mutex> lock(a->session_lock);
                    a->session = *started;
                    return;
                }
                switch (started.error().kind()) {
                    case StartRefusal::Kind::busy: failure = RP_IN_USE; break;
                    case StartRefusal::Kind::remote_play_disabled: failure = RP_REFUSED; break;
                    case StartRefusal::Kind::console_unreachable: failure = RP_TIMEOUT; break;
                    default: failure = REQUEST_FAILED; break;
                }
            } catch (...) { failure = IO_ERROR; }
            a->connecting = false;
            if (a->cb.event && !a->cancel.token().stop_requested()) a->cb.event(failure, 0, a->token);
        });
        active = std::move(attempt);
        return WAIT;
    } catch (...) { return IO_ERROR; }
}

CORE_EXPORT void core_input(const session_pad_t *pad) { core_input_seat(0, pad); }
CORE_EXPORT void core_input_seat(unsigned seat, const session_pad_t *pad) {
    if (active && pad) try {
            active->pad(seat, *pad);
        } catch (...) {}
}
CORE_EXPORT void core_pin(const char *pin) {
    if (!active || !pin) return;
    if (auto s = active->session_handle()) try {
            if (auto code = AccessCode::parse(pin)) static_cast<void>(s->login_pin().submit(std::move(*code)));
        } catch (...) {}
}
CORE_EXPORT bool core_rest(void) {
    try {
        if (!active) return false;
        auto s = active->session_handle();
        if (!s) return false;
        if (!active->rest_requested) active->rest_requested = s->leave(Leave::rest_console);
        return active->rest_requested;
    } catch (...) { return false; }
}
CORE_EXPORT void core_stop(void) {
    if (!active) return;
    active->cancel.request_stop();
    if (active->pairing.joinable()) active->pairing.join();
    if (active->session) {
        try {
            if (!active->rest_requested) static_cast<void>(active->session->leave());
            active->session->wait_until_ended();
        } catch (...) { active->session->leave_for_host_sleep(false); }
        active->session.reset();
    }
    active.reset();
}

CORE_EXPORT bool core_linked(const uint8_t account[8]) {
    try {
        hotaru::stores::FileCredentialStore store(current_data_dir());
        const auto id = AccountId::from_bytes(std::as_bytes(std::span<const uint8_t, 8>(account, 8)));
        auto saved = store.load_saved_users();
        if (saved)
            for (const auto &user : *saved)
                if (user.account == id) return true;
    } catch (...) {}
    return false;
}

CORE_EXPORT bool core_forget(const uint8_t account[8]) {
    try {
        hotaru::stores::FileCredentialStore store(current_data_dir());
        const auto id = AccountId::from_bytes(std::as_bytes(std::span<const uint8_t, 8>(account, 8)));
        return bool(store.remove(id));
    } catch (...) { return false; }
}

// Only one device query may be in flight. Its owner joins before starting the next one.
namespace {
std::optional<platform::StopSource> list_stop;
}
CORE_EXPORT bool core_devices_begin(void) {
    try {
        list_stop.emplace();
        return true;
    } catch (...) { return false; }
}
CORE_EXPORT void core_devices_cancel(void) {
    if (list_stop) list_stop->request_stop();
}
CORE_EXPORT bool core_devices(const uint8_t account[8], session_reg_event_t *event) {
    try {
        Context context;
        if (!context.open() || !context.core->users().welcome_back()) return false;
        const auto id = AccountId::from_bytes(std::as_bytes(std::span<const uint8_t, 8>(account, 8)));
        auto user = context.core->users().find(id);
        if (!user || !user->is_signed_in()) return false;
        if (!list_stop) return false;
        bool answered = false;
        for (auto gen : { Generation::ps5, Generation::ps4 }) {
            auto result = context.core->consoles().consoles_on_account(*user, gen, list_stop->token());
            if (!result) continue;
            answered = true;
            for (const auto &item : *result) {
                if (!item.remote_play_enabled() || event->device_count >= SESSION_PSN_DEVICES_MAX) continue;
                auto &row = event->devices[event->device_count++];
                std::snprintf(row.name, sizeof(row.name), "%s", item.name().c_str());
                std::memcpy(row.uid, item.device_uid().bytes().data(), sizeof(row.uid));
                row.ps5 = gen == Generation::ps5;
            }
        }
        auto saved = context.credentials->load_saved_users();
        if (saved)
            for (const auto &item : *saved) {
                if (item.account == id && item.remote_play) {
                    auto token = item.remote_play->token.view();
                    if (token.size() < sizeof(event->psn.access_token))
                        std::memcpy(event->psn.access_token, token.data(), token.size());
                }
            }
        return answered;
    } catch (...) { return false; }
}

namespace {
struct Discovery final : NetworkWatcher {
    Context context{ "", true };
    platform::StopSource stop;
    void (*view)(const session_found_t *, int);
    std::thread worker;

    ~Discovery() override {
        stop.request_stop();
        if (worker.joinable()) worker.join();
    }
    void on_view(const NetworkView &current) override {
        session_found_t rows[SESSION_FOUND_MAX]{};
        int count = 0;
        for (const auto &console : current.nearby) {
            if (count == SESSION_FOUND_MAX) break;
            if (!console) continue;
            auto address = console->last_address();
            if (!address) continue;
            auto &row = rows[count++];
            std::snprintf(row.addr, sizeof(row.addr), "%s", address->text().c_str());
            std::snprintf(row.name, sizeof(row.name), "%s", console->name().c_str());
            auto id = console->hardware_id();
            for (size_t i = 0; i < id.bytes().size(); ++i)
                std::snprintf(row.host_id + i * 2, 3, "%02x", std::to_integer<unsigned>(id.bytes()[i]));
            row.ready = console->presence() == Presence::ready;
            row.ps5 = console->generation() == Generation::ps5;
            if (auto title = console->running_title())
                std::snprintf(row.app_name, sizeof(row.app_name), "%s", title->name.c_str());
        }
        view(rows, count);
    }
};
std::unique_ptr<Discovery> search;
} // namespace

CORE_EXPORT bool core_discover(void (*view)(const session_found_t *, int)) {
    if (search) return true;
    try {
        auto job = std::make_unique<Discovery>();
        if (!job->context.open()) return false;
        job->view = view;
        job->worker = std::thread([j = job.get()] {
            try {
                static_cast<void>(j->context.core->consoles().find_on_my_network({}, *j, j->stop.token()));
            } catch (...) {}
        });
        search = std::move(job);
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT void core_discovery_stop(void) { search.reset(); }
