/* tests/core/bridge_test.cpp - drive the real adapter with Core's in-process console. */
#include "../../src/chiaki/core_bridge.cpp"
#include <libchiaking/testing/play/scripted_link.hpp>

#include <cassert>
#include <thread>
#include <unistd.h>
namespace ck = libchiaking;
namespace pad = ck::controllers;

using namespace std::chrono_literals;

static void until(auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

static Pair host() {
    Pair result{};
    std::snprintf(result.ip, sizeof(result.ip), "192.0.2.1");
    result.mac[0] = 2;
    result.registration[0] = '1';
    result.key[0] = 2;
    result.account[0] = 42;
    return result;
}

static std::atomic<int> g_connected{}, g_pin{}, g_quit{}, g_rumble{}, g_audio{}, g_haptics{}, g_format{};
static std::vector<uint8_t> g_video; /* read after stop joins the worker */

static void event_received(Result result, int, void *) {
    switch (result) {
        case LIVE: ++g_connected; break;
        case LOGIN_PIN: ++g_pin; break;
        default: ++g_quit; break;
    }
}

static void rumble(uint8_t l, uint8_t r, void *) {
    assert(l == 11 && r == 33);
    ++g_rumble;
}

static bool video(const uint8_t *bytes, size_t size, int32_t lost, bool recovered, uint16_t, void *) {
    assert(size == 1);
    g_video.push_back(*bytes);
    if (*bytes == 3) assert(lost == 5 && recovered);
    return g_video.size() != 1; /* the first profile header finds a full queue */
}

static void format(CoreAudioFormat fmt, void *) {
    assert(fmt.channels == 2 && !fmt.raw_pcm && fmt.rate == 48000 && fmt.frames == 480);
    ++g_format;
}

static bool audio(const uint8_t *bytes, size_t size, void *) {
    assert(size == 1 && *bytes == 7);
    ++g_audio;
    return true;
}

static void haptics(const uint8_t *bytes, size_t size, void *) {
    assert(size == 4 && *bytes == 17);
    ++g_haptics;
}

static std::atomic<int> powers{}, effects{};
static const CoreCallbacks g_sink = [] {
    CoreCallbacks cb{};
    cb.event = event_received;
    cb.video = video;
    cb.format = format;
    cb.audio = audio;
    cb.haptics = haptics;
    cb.rumble = rumble;
    cb.trigger_power = [](unsigned level, void *) {
        assert(level == static_cast<unsigned>(pad::FeedbackIntensity::medium));
        ++powers;
    };
    cb.triggers = [](const ::TriggerEffects *value, void *) {
        assert(value->left[0] == 2 && value->right[10] == 42);
        ++effects;
    };
    return cb;
}();

static void check_restore() {
    auto entry = host();
    // Two accounts on the same console must keep their own registration keys across restart.
    for (unsigned i : { 42u, 43u }) {
        Context context;
        assert(context.open());
        entry.account[0] = i;
        entry.key[1] = i;
        assert(context.player(entry));
        auto console = context.restore(entry, Generation::ps4);
        assert(console && console->generation() == Generation::ps4);
    }
    Context reopened;
    assert(reopened.open());
    auto saved = reopened.consoles->load_saved_consoles();
    assert(saved && saved->consoles.size() == 1 && saved->pairings.size() == 2);
    for (const auto &pair : saved->pairings) {
        assert(std::to_integer<unsigned>(pair.keys.remote_play_key()[1]) == pair.account.value());
    }
    assert(!core_linked(entry.account));
    assert(core_start_wan(&entry, 720, 60, 10000, 0, &g_sink, nullptr) == REQUEST_FAILED);
    assert(core_forget(entry.account));
}

static void check_controller(play::testing::ScriptedLink &link) {
    link.ask_for_login_pin(false);
    until([] { return g_pin == 1; });
    core_pin("123");
    core_pin("0123");
    until([&] { return link.login_pin().view() == "0123"; });
    assert(link.count("login_pin") == 1);
    session_pad_t input{};
    input.buttons = SESSION_PAD_BTN_CIRCLE | SESSION_PAD_BTN_PS | (1u << 28);
    input.l2 = 21;
    input.r2 = 191;
    input.left_x = -32768;
    input.right_y = 32767;
    input.touch_down = true;
    input.touch_x = 119;
    input.touch_y = 27;
    input.motion = true;
    input.gyro_z = 0.5f;
    input.accel_y = 1;
    core_input(&input);
    input = {};
    core_input(&input);
    const auto first = pad::SeatNumber::first();
    until([&] { return link.controller_samples(first).size() >= 2; });
    const auto samples = link.controller_samples(first);
    const auto &down = samples.front();
    assert(down.buttons ==
           (std::to_underlying(pad::ControllerButton::moon) | std::to_underlying(pad::ControllerButton::ps)));
    assert(down.left_x == -32768 && down.right_y == 32767 && down.l2 == 21 && down.r2 == 191);
    assert(down.touches[0].id == 0 && down.touches[0].x == 119 && down.touches[0].y == 27);
    assert(down.gyro_z == 0.5f && down.accel_y == 1);
    assert(samples.back().touches[0].id == -1 && samples.back().gyro_z == 0 && !samples.back().buttons);
}

static void check_stream(play::testing::ScriptedLink &link) {
    media::StreamDescription description;
    description.profiles.push_back({ 1280, 720, { std::byte{ 1 } } });
    description.profiles.push_back({ 1920, 1080, { std::byte{ 9 } } });
    description.audio = { 2, 16, 48000, 480 };
    link.describe(description);
    link.show(media::VideoFrame({ .bytes = { std::byte{ 2 } }, .frame_index = 1 }));
    until([&] { return link.count("video_loss") && link.keyframe_requests(); });
    const auto requests = link.keyframe_requests();
    link.show(
        media::VideoFrame({ .bytes = { std::byte{ 3 } }, .frame_index = 2, .frames_lost = 5, .recovered = true }));
    link.block_picture(true);
    link.show(media::VideoFrame({ .bytes = { std::byte{ 4 } }, .frame_index = 3 }));
    link.block_picture(false);
    until([&] { return link.keyframe_requests() > requests; });
    link.show(media::VideoFrame(
        { .bytes = { std::byte{ 9 } }, .frame_index = 4, .adaptive_stream_index = 1, .profile_header = true }));
    link.show(media::VideoFrame({ .bytes = { std::byte{ 5 } }, .frame_index = 5, .adaptive_stream_index = 1 }));
    link.sound(media::AudioUnit{ .bytes = { std::byte{ 8 } }, .voice = true });
    link.sound(media::AudioUnit{ .bytes = { std::byte{ 8 } }, .controller_speaker = 0 });
    link.sound(media::AudioUnit{ .bytes = { std::byte{ 7 } } });
    link.feed_back({ *pad::SeatNumber::create(1), pad::Rumble{ 99, 99 } });
    link.feed_back({ pad::SeatNumber::first(), pad::Rumble{ 11, 33 } });
    link.feed_back({ pad::SeatNumber::first(), pad::TriggerIntensity{ pad::FeedbackIntensity::medium } });
    pad::TriggerEffects effect{};
    effect.left.mode = 2;
    effect.right.parameters[9] = 42;
    link.feed_back({ pad::SeatNumber::first(), effect });
    const std::byte pcm[4]{ std::byte{ 17 } };
    link.feed_back({ pad::SeatNumber::first(), pad::HapticAudio{ pcm } });
    until([] { return g_haptics == 1 && g_rumble == 1 && g_audio == 1 && effects == 1 && powers == 1; });
}

static void start_scripted(play::testing::ScriptedLink &link) {
    auto attempt = std::make_unique<Attempt>(g_sink, nullptr);
    assert(attempt->context.open());
    auto player = attempt->context.player(host());
    assert(player && player->account_id() == AccountId{ 42 });
    auto started =
        attempt->context.core->play().start_scripted(player, play::Where::home, link, {}, *attempt, *attempt);
    assert(started);
    attempt->session = *started;
    active = std::move(attempt);
}

/* Match Core's queue slots. Defining aligned new is insufficient if the
 * target's std::allocator still silently uses ordinary malloc. */
static void check_queue_alignment() {
    struct alignas(64) Slot { std::byte bytes[64]; };
    std::allocator<Slot> allocator;
    constexpr size_t count = 8193;
    auto *slots = allocator.allocate(count);
    assert(reinterpret_cast<uintptr_t>(slots) % alignof(Slot) == 0);
    allocator.deallocate(slots, count);
}

int main() {
    check_queue_alignment();
    char dir[] = "/tmp/hotaru-test-XXXXXX";
    assert(mkdtemp(dir));
    core_set_data_dir(dir);
    check_restore();
    core_set_data_dir(nullptr);
    const std::string store = std::string(dir) + "/core";
    assert(unlink((store + "/users.bin").c_str()) == 0);
    assert(unlink((store + "/consoles.bin").c_str()) == 0);
    assert(rmdir(store.c_str()) == 0);
    assert(rmdir(dir) == 0);
    ck::platform::DefaultPlatform platform;
    play::testing::ScriptedLink link{ platform.threading(), platform.clock() };
    start_scripted(link);
    link.connect();
    until([] { return g_connected == 1; });
    check_controller(link);
    check_stream(link);
    assert(core_rest());
    core_stop();
    assert(g_quit == 1 && link.count("rest") == 1);
    assert(g_format == 1);
    assert((g_video == std::vector<uint8_t>{ 1, 1, 3, 9, 5 }));
    /* A cancelled attempt can finish before the first connected event. No callbacks cross into a later session. */
    play::testing::ScriptedLink cancelled{ platform.threading(), platform.clock() };
    start_scripted(cancelled);
    core_stop();
    assert(g_quit == 2 && g_connected == 1 && cancelled.count("rest") == 0);
    std::puts("Core LAN bridge passed");
}
