/* Persistent file-backed stores for chiaki-ng-core inside the TV app's
 * private data directory. Every write uses tmp -> fsync -> renameat -> fsync(dir)
 * with O_NOFOLLOW, owner-only permissions (0700 dir, 0600 files), and strict
 * refusal to overwrite corrupt or foreign files. */
#pragma once
#include <libchiaking/detail/consoles/console_store.hpp>
#include <libchiaking/detail/users/credential_store.hpp>
#include <libchiaking/platform/storage/default.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace hotaru::stores {

using namespace libchiaking;
using namespace libchiaking::consoles;
using namespace libchiaking::users;

inline constexpr std::size_t max_store_bytes = 256u * 1024u;
inline constexpr std::size_t max_entries = 64u;
inline constexpr std::size_t account_bytes = 8u;

inline void wipe(void *ptr, std::size_t n) noexcept {
    volatile unsigned char *p = static_cast<volatile unsigned char *>(ptr);
    while (n--) *p++ = 0;
}

class SafeBytes {
  public:
    std::vector<std::byte> data;
    ~SafeBytes() {
        if (!data.empty()) wipe(data.data(), data.size());
    }
    SafeBytes() = default;
    SafeBytes(const SafeBytes &) = delete;
    SafeBytes &operator=(const SafeBytes &) = delete;
    SafeBytes(SafeBytes &&o) noexcept : data(std::move(o.data)) {}
    SafeBytes &operator=(SafeBytes &&o) noexcept {
        if (this != &o) {
            if (!data.empty()) wipe(data.data(), data.size());
            data = std::move(o.data);
        }
        return *this;
    }
};

class Writer {
  public:
    SafeBytes buf;
    void u8(uint8_t v) { buf.data.push_back(std::byte{ v }); }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<uint8_t>(v >> (8 * i)));
    }
    void i64(int64_t v) {
        uint64_t u = static_cast<uint64_t>(v);
        for (int i = 0; i < 8; ++i) u8(static_cast<uint8_t>(u >> (8 * i)));
    }
    void raw(std::span<const std::byte> s) { buf.data.insert(buf.data.end(), s.begin(), s.end()); }
    void str(std::string_view s) {
        u32(static_cast<uint32_t>(s.size()));
        for (char c : s) u8(static_cast<uint8_t>(c));
    }
    void time(std::chrono::system_clock::time_point tp) {
        auto us = std::chrono::duration_cast<std::chrono::microseconds>(tp.time_since_epoch()).count();
        i64(static_cast<int64_t>(us));
    }
    void opt_time(const std::optional<std::chrono::system_clock::time_point> &tp) {
        u8(tp ? 1 : 0);
        if (tp) time(*tp);
    }
};

class Reader {
  public:
    std::span<const std::byte> rem;
    explicit Reader(std::span<const std::byte> data) : rem(data) {}
    bool take(std::size_t n, std::span<const std::byte> &out) {
        if (n > rem.size()) return false;
        out = rem.subspan(0, n);
        rem = rem.subspan(n);
        return true;
    }
    template <std::size_t N> bool take_array(std::array<std::byte, N> &out) {
        std::span<const std::byte> s;
        if (!take(N, s)) return false;
        std::memcpy(out.data(), s.data(), N);
        return true;
    }
    bool u8(uint8_t &out) {
        std::span<const std::byte> s;
        if (!take(1, s)) return false;
        out = std::to_integer<uint8_t>(s[0]);
        return true;
    }
    bool u32(uint32_t &out) {
        std::span<const std::byte> s;
        if (!take(4, s)) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) out |= static_cast<uint32_t>(std::to_integer<uint8_t>(s[i])) << (8 * i);
        return true;
    }
    bool i64(int64_t &out) {
        std::span<const std::byte> s;
        if (!take(8, s)) return false;
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i) u |= static_cast<uint64_t>(std::to_integer<uint8_t>(s[i])) << (8 * i);
        out = static_cast<int64_t>(u);
        return true;
    }
    bool str(std::string &out, std::size_t limit) {
        uint32_t len = 0;
        if (!u32(len) || len > limit) return false;
        std::span<const std::byte> s;
        if (!take(len, s)) return false;
        out.assign(reinterpret_cast<const char *>(s.data()), s.size());
        return true;
    }
    bool time(std::chrono::system_clock::time_point &out) {
        int64_t us = 0;
        if (!i64(us)) return false;
        out = std::chrono::system_clock::time_point{ std::chrono::microseconds{ us } };
        return true;
    }
    bool opt_time(std::optional<std::chrono::system_clock::time_point> &out) {
        uint8_t present = 0;
        if (!u8(present) || present > 1) return false;
        if (!present) {
            out.reset();
            return true;
        }
        std::chrono::system_clock::time_point tp;
        if (!time(tp)) return false;
        out = tp;
        return true;
    }
};

inline int open_private_dir(const std::string &path, bool create) {
    if (path.empty() || path.front() != '/' || path.size() >= PATH_MAX) return -1;
    if (path.find("/../") != std::string::npos || path.ends_with("/..") || path.find("/./") != std::string::npos ||
        path.ends_with("/."))
        return -1;
    const int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
    int d = ::open(path.c_str(), flags);
    if (d < 0 && errno == ENOENT && create && (!::mkdir(path.c_str(), 0700) || errno == EEXIST))
        d = ::open(path.c_str(), flags);
    if (d < 0) return -1;
    struct stat s{};
    if (::fstat(d, &s) != 0 || s.st_uid != ::geteuid() || (s.st_mode & 0777) != 0700) {
        ::close(d);
        return -1;
    }
    return d;
}

inline int open_core_subdir(const std::string &data_dir, bool create) {
    int parent = open_private_dir(data_dir, create);
    if (parent < 0) return -1;
    const int flags = O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW | O_RDONLY;
    int sub = ::openat(parent, "core", flags);
    if (sub < 0 && errno == ENOENT && create && (!::mkdirat(parent, "core", 0700) || errno == EEXIST))
        sub = ::openat(parent, "core", flags);
    ::close(parent);
    if (sub < 0) return -1;
    struct stat s{};
    if (::fstat(sub, &s) != 0 || s.st_uid != ::geteuid() || (s.st_mode & 0777) != 0700) {
        ::close(sub);
        return -1;
    }
    return sub;
}

enum class ReadStatus { ok, missing, error };

inline ReadStatus safe_read_file(const std::string &data_dir, const char *name, SafeBytes &out) {
    out.data.clear();
    int d = open_core_subdir(data_dir, false);
    if (d < 0) return errno == ENOENT ? ReadStatus::missing : ReadStatus::error;
    int fd = ::openat(d, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int open_err = errno;
    ::close(d);
    if (fd < 0) return open_err == ENOENT ? ReadStatus::missing : ReadStatus::error;
    struct stat s{};
    bool ok = ::fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_uid == ::geteuid() && (s.st_mode & 0777) == 0600 &&
              s.st_nlink == 1 && s.st_size >= 0 && static_cast<std::size_t>(s.st_size) <= max_store_bytes;
    if (ok) {
        out.data.resize(static_cast<std::size_t>(s.st_size));
        std::size_t done = 0;
        while (done < out.data.size()) {
            ssize_t n = ::read(fd, out.data.data() + done, out.data.size() - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ok = false;
                break;
            }
            done += static_cast<std::size_t>(n);
        }
    }
    ::close(fd);
    if (!ok) {
        if (!out.data.empty()) wipe(out.data.data(), out.data.size());
        out.data.clear();
        return ReadStatus::error;
    }
    return ReadStatus::ok;
}

inline bool atomic_write_file(const std::string &data_dir, const char *name, std::span<const std::byte> bytes) {
    if (bytes.size() > max_store_bytes) return false;
    int d = open_core_subdir(data_dir, true);
    if (d < 0) return false;
    static std::atomic<uint32_t> seq{ 0 };
    char tmp[64];
    std::snprintf(tmp, sizeof tmp, ".tmp-%ld-%u", static_cast<long>(::getpid()), seq.fetch_add(1) + 1u);
    int fd = ::openat(d, tmp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        ::close(d);
        return false;
    }
    std::size_t done = 0;
    bool ok = true;
    while (ok && done < bytes.size()) {
        ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false;
        else done += static_cast<std::size_t>(n);
    }
    if (ok) ok = ::fsync(fd) == 0;
    if (ok) ok = ::close(fd) == 0;
    else ::close(fd);
    if (ok) ok = ::renameat(d, tmp, d, name) == 0;
    if (!ok) ::unlinkat(d, tmp, 0);
    else static_cast<void>(::fsync(d));
    ::close(d);
    return ok;
}

class FileConsoleStore final : public ConsoleStore {
  public:
    explicit FileConsoleStore(std::string data_dir) : dir_(std::move(data_dir)) {}

    auto load_saved_consoles() -> Expected<Saved, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        return load_locked();
    }
    auto save(const SavedConsole &console) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &list = loaded->consoles;
        auto it = std::find_if(list.begin(), list.end(),
                               [&](const SavedConsole &c) { return c.hardware_id == console.hardware_id; });
        if (it != list.end()) *it = console;
        else {
            if (list.size() >= max_entries) return unexpected(Error::unavailable);
            list.push_back(console);
        }
        return save_locked(*loaded);
    }
    auto save(const SavedPairing &pairing) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &list = loaded->pairings;
        auto it = std::find_if(list.begin(), list.end(), [&](const SavedPairing &p) {
            return p.account == pairing.account && p.console == pairing.console;
        });
        if (it != list.end()) *it = pairing.clone();
        else {
            if (list.size() >= max_entries) return unexpected(Error::unavailable);
            list.push_back(pairing.clone());
        }
        return save_locked(*loaded);
    }
    auto remove_pairing(AccountId account, HardwareId console) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &list = loaded->pairings;
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [&](const SavedPairing &p) { return p.account == account && p.console == console; }),
                   list.end());
        return save_locked(*loaded);
    }
    auto remove_console(HardwareId console) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &cl = loaded->consoles;
        cl.erase(std::remove_if(cl.begin(), cl.end(), [&](const SavedConsole &c) { return c.hardware_id == console; }),
                 cl.end());
        auto &pl = loaded->pairings;
        pl.erase(std::remove_if(pl.begin(), pl.end(), [&](const SavedPairing &p) { return p.console == console; }),
                 pl.end());
        return save_locked(*loaded);
    }

  private:
    static constexpr const char *kFile = "consoles.bin";
    static constexpr std::array<std::byte, 4> kMagic{ std::byte{ 'H' }, std::byte{ 'C' }, std::byte{ '0' },
                                                      std::byte{ '1' } };
    std::string dir_;
    std::mutex mutex_;

    auto load_locked() -> Expected<Saved, Error> {
        SafeBytes bytes;
        auto status = safe_read_file(dir_, kFile, bytes);
        if (status == ReadStatus::missing) return Saved{};
        if (status != ReadStatus::ok) return unexpected(Error::unavailable);
        Reader r(bytes.data);
        std::span<const std::byte> magic;
        if (!r.take(4, magic) || std::memcmp(magic.data(), kMagic.data(), 4) != 0)
            return unexpected(Error::unavailable);
        Saved out;
        uint32_t console_count = 0, pairing_count = 0;
        if (!r.u32(console_count) || console_count > max_entries) return unexpected(Error::unavailable);
        for (uint32_t i = 0; i < console_count; ++i) {
            std::array<std::byte, HardwareId::size> hw{};
            uint8_t fam = 0, src = 0, has_addr = 0;
            std::string name_text, addr_text;
            if (!r.take_array(hw) || !r.u8(fam) || !r.u8(src) || !r.str(name_text, ConsoleName::limit) ||
                !r.u8(has_addr) || has_addr > 1)
                return unexpected(Error::unavailable);
            if (has_addr && !r.str(addr_text, Host::limit)) return unexpected(Error::unavailable);
            auto id = HardwareId::from_bytes(hw);
            if (!id) return unexpected(Error::unavailable);
            Firmware fw = Firmware::newest(Generation::ps5);
            switch (fam) {
                case 0: fw = *Firmware::from(RegistrationTarget::ps4_8); break;
                case 1: fw = *Firmware::from(RegistrationTarget::ps4_9); break;
                case 2: fw = *Firmware::from(RegistrationTarget::ps4_10); break;
                case 3: fw = *Firmware::from(RegistrationTarget::ps5_1); break;
                default: return unexpected(Error::unavailable);
            }
            auto name = src == static_cast<uint8_t>(ConsoleName::Source::generation)
                            ? std::optional<ConsoleName>(ConsoleName::of(fw.generation()))
                            : ConsoleName::create(std::move(name_text), static_cast<ConsoleName::Source>(src));
            if (!name) return unexpected(Error::unavailable);
            std::optional<Host> host;
            if (has_addr) {
                auto h = Host::create(addr_text, fw.generation());
                if (!h) return unexpected(Error::unavailable);
                host = std::move(*h);
            }
            out.consoles.push_back(SavedConsole{ *id, fw, std::move(*name), std::move(host) });
        }
        if (!r.u32(pairing_count) || pairing_count > max_entries) return unexpected(Error::unavailable);
        for (uint32_t i = 0; i < pairing_count; ++i) {
            std::array<std::byte, account_bytes> acc_arr{};
            std::array<std::byte, HardwareId::size> hw{};
            std::array<std::byte, PairingKeys::registration_key_size> reg{};
            std::array<std::byte, PairingKeys::remote_play_key_size> key{};
            uint32_t key_type = 0;
            uint8_t has_uid = 0;
            if (!r.take_array(acc_arr) || !r.take_array(hw) || !r.take_array(reg) || !r.take_array(key) ||
                !r.u32(key_type) || !r.u8(has_uid) || has_uid > 1)
                return unexpected(Error::unavailable);
            std::optional<DeviceUid> uid;
            if (has_uid) {
                std::array<std::byte, DeviceUid::size> arr{};
                if (!r.take_array(arr)) return unexpected(Error::unavailable);
                uid = DeviceUid::from_bytes(arr);
                if (!uid) return unexpected(Error::unavailable);
            }
            auto id = HardwareId::from_bytes(hw);
            auto keys = PairingKeys::create(reg, key, key_type);
            wipe(reg.data(), reg.size());
            wipe(key.data(), key.size());
            if (!id || !keys) return unexpected(Error::unavailable);
            out.pairings.push_back(SavedPairing{ AccountId::from_bytes(acc_arr), *id, std::move(*keys), uid });
        }
        if (!r.rem.empty()) return unexpected(Error::unavailable);
        return out;
    }

    auto save_locked(const Saved &s) -> Expected<void, Error> {
        Writer w;
        w.raw(kMagic);
        w.u32(static_cast<uint32_t>(s.consoles.size()));
        for (const auto &c : s.consoles) {
            w.raw(c.hardware_id.bytes());
            uint8_t fam = 3;
            switch (c.firmware.family()) {
                case Firmware::Family::ps4_8: fam = 0; break;
                case Firmware::Family::ps4_9: fam = 1; break;
                case Firmware::Family::ps4_10: fam = 2; break;
                case Firmware::Family::ps5_1: fam = 3; break;
            }
            w.u8(fam);
            w.u8(static_cast<uint8_t>(c.name.source()));
            w.str(c.name.text());
            w.u8(c.last_address ? 1 : 0);
            if (c.last_address) w.str(c.last_address->text());
        }
        w.u32(static_cast<uint32_t>(s.pairings.size()));
        for (const auto &p : s.pairings) {
            w.raw(p.account.bytes());
            w.raw(p.console.bytes());
            w.raw(p.keys.registration_key());
            w.raw(p.keys.remote_play_key());
            w.u32(p.keys.key_type());
            w.u8(p.device_uid ? 1 : 0);
            if (p.device_uid) w.raw(p.device_uid->bytes());
        }
        if (!atomic_write_file(dir_, kFile, w.buf.data)) return unexpected(Error::unavailable);
        return {};
    }
};

class FileCredentialStore final : public CredentialStore {
  public:
    explicit FileCredentialStore(std::string data_dir) : dir_(std::move(data_dir)) {}

    auto load_saved_users() -> Expected<std::vector<SavedSignIn>, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        return std::move(loaded->signed_in);
    }
    auto load_home_users() -> Expected<std::vector<SavedHomeUser>, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        return std::move(loaded->home);
    }
    auto save(const SavedSignIn &user) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &list = loaded->signed_in;
        auto it =
            std::find_if(list.begin(), list.end(), [&](const SavedSignIn &u) { return u.account == user.account; });
        if (it != list.end()) *it = user.clone();
        else {
            if (list.size() >= max_entries) return unexpected(Error::unavailable);
            list.push_back(user.clone());
        }
        return save_locked(*loaded);
    }
    auto save(const SavedHomeUser &user) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        auto &list = loaded->home;
        auto it =
            std::find_if(list.begin(), list.end(), [&](const SavedHomeUser &u) { return u.account == user.account; });
        if (it != list.end()) *it = user;
        else {
            if (list.size() >= max_entries) return unexpected(Error::unavailable);
            list.push_back(user);
        }
        return save_locked(*loaded);
    }
    auto remove(AccountId account) -> Expected<void, Error> override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        loaded->signed_in.erase(std::remove_if(loaded->signed_in.begin(), loaded->signed_in.end(),
                                               [&](const SavedSignIn &u) { return u.account == account; }),
                                loaded->signed_in.end());
        loaded->home.erase(std::remove_if(loaded->home.begin(), loaded->home.end(),
                                          [&](const SavedHomeUser &u) { return u.account == account; }),
                           loaded->home.end());
        return save_locked(*loaded);
    }
    auto sign_out_all() -> Expected<void, Error> {
        std::lock_guard<std::mutex> lock(mutex_);
        auto loaded = load_locked();
        if (!loaded) return unexpected(loaded.error());
        if (loaded->signed_in.empty()) return {};
        loaded->signed_in.clear();
        return save_locked(*loaded);
    }

  private:
    struct All {
        std::vector<SavedHomeUser> home;
        std::vector<SavedSignIn> signed_in;
    };
    static constexpr const char *kFile = "users.bin";
    static constexpr std::array<std::byte, 4> kMagic{ std::byte{ 'H' }, std::byte{ 'U' }, std::byte{ '0' },
                                                      std::byte{ '1' } };
    std::string dir_;
    std::mutex mutex_;

    auto load_locked() -> Expected<All, Error> {
        SafeBytes bytes;
        auto status = safe_read_file(dir_, kFile, bytes);
        if (status == ReadStatus::missing) return All{};
        if (status != ReadStatus::ok) return unexpected(Error::unavailable);
        Reader r(bytes.data);
        std::span<const std::byte> magic;
        if (!r.take(4, magic) || std::memcmp(magic.data(), kMagic.data(), 4) != 0)
            return unexpected(Error::unavailable);
        All out;
        uint32_t home_count = 0, sign_in_count = 0;
        if (!r.u32(home_count) || home_count > max_entries) return unexpected(Error::unavailable);
        for (uint32_t i = 0; i < home_count; ++i) {
            std::array<std::byte, account_bytes> acc_arr{};
            std::string name;
            if (!r.take_array(acc_arr) || !r.str(name, 255)) return unexpected(Error::unavailable);
            out.home.push_back(SavedHomeUser{ AccountId::from_bytes(acc_arr), std::move(name) });
        }
        if (!r.u32(sign_in_count) || sign_in_count > max_entries) return unexpected(Error::unavailable);
        for (uint32_t i = 0; i < sign_in_count; ++i) {
            std::array<std::byte, account_bytes> acc_arr{};
            std::string online_id, npsso_s;
            if (!r.take_array(acc_arr) || !r.str(online_id, 64) || !r.str(npsso_s, NpssoKind::maximum_bytes) ||
                npsso_s.empty())
                return unexpected(Error::unavailable);
            Npsso npsso(npsso_s);
            wipe(npsso_s.data(), npsso_s.size());
            SavedSignIn row{ AccountId::from_bytes(acc_arr), std::move(online_id), std::move(npsso) };
            uint8_t flag = 0;
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string tok;
                SavedSignIn::Time exp;
                std::optional<SavedSignIn::Time> obt;
                if (!r.str(tok, token_maximum_bytes) || !r.time(exp) || !r.opt_time(obt))
                    return unexpected(Error::unavailable);
                AppToken c(tok);
                wipe(tok.data(), tok.size());
                row.store.emplace(std::move(c), exp, obt);
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string tok;
                std::optional<SavedSignIn::Time> obt, exp;
                if (!r.str(tok, token_maximum_bytes) || !r.opt_time(obt) || !r.opt_time(exp))
                    return unexpected(Error::unavailable);
                AppRefreshToken c(tok);
                wipe(tok.data(), tok.size());
                row.store_refresh.emplace(std::move(c), obt, exp);
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string tok;
                SavedSignIn::Time exp;
                std::optional<SavedSignIn::Time> obt;
                if (!r.str(tok, token_maximum_bytes) || !r.time(exp) || !r.opt_time(obt))
                    return unexpected(Error::unavailable);
                BearerToken c(tok);
                wipe(tok.data(), tok.size());
                row.remote_play.emplace(std::move(c), exp, obt);
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string tok;
                std::optional<SavedSignIn::Time> obt, exp;
                if (!r.str(tok, token_maximum_bytes) || !r.opt_time(obt) || !r.opt_time(exp))
                    return unexpected(Error::unavailable);
                RemotePlayRefreshToken c(tok);
                wipe(tok.data(), tok.size());
                row.remote_play_refresh.emplace(std::move(c), obt, exp);
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                Region reg;
                if (!r.str(reg.country, 16) || !r.str(reg.language, 16)) return unexpected(Error::unavailable);
                row.region = std::move(reg);
            }
            AccountContext::Stated stated;
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string v;
                if (!r.str(v, 16)) return unexpected(Error::unavailable);
                stated.legal_country = v;
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string v;
                if (!r.str(v, 32)) return unexpected(Error::unavailable);
                stated.locale = v;
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                int64_t v = 0;
                if (!r.i64(v)) return unexpected(Error::unavailable);
                stated.age = v;
            }
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                uint8_t v = 0;
                if (!r.u8(v) || v > 1) return unexpected(Error::unavailable);
                stated.is_child = v != 0;
            }
            if (!r.opt_time(stated.issued_at)) return unexpected(Error::unavailable);
            row.context = AccountContext::stating(stated);
            if (!r.u8(flag) || flag > 1) return unexpected(Error::unavailable);
            if (flag) {
                std::string d;
                if (!r.str(d, 128)) return unexpected(Error::unavailable);
                auto parsed = DeviceId::parse(d);
                if (!parsed) return unexpected(Error::unavailable);
                row.device = std::move(*parsed);
            }
            if (!r.opt_time(row.npsso_obtained_at) || !r.opt_time(row.npsso_expires_at))
                return unexpected(Error::unavailable);
            out.signed_in.push_back(std::move(row));
        }
        if (!r.rem.empty()) return unexpected(Error::unavailable);
        return out;
    }

    auto save_locked(const All &a) -> Expected<void, Error> {
        Writer w;
        w.raw(kMagic);
        w.u32(static_cast<uint32_t>(a.home.size()));
        for (const auto &h : a.home) {
            w.raw(h.account.bytes());
            w.str(h.name);
        }
        w.u32(static_cast<uint32_t>(a.signed_in.size()));
        for (const auto &u : a.signed_in) {
            w.raw(u.account.bytes());
            w.str(u.online_id);
            w.str(u.npsso.view());
            w.u8(u.store ? 1 : 0);
            if (u.store) {
                w.str(u.store->token.view());
                w.time(u.store->expires_at);
                w.opt_time(u.store->obtained_at);
            }
            w.u8(u.store_refresh ? 1 : 0);
            if (u.store_refresh) {
                w.str(u.store_refresh->token.view());
                w.opt_time(u.store_refresh->obtained_at);
                w.opt_time(u.store_refresh->expires_at);
            }
            w.u8(u.remote_play ? 1 : 0);
            if (u.remote_play) {
                w.str(u.remote_play->token.view());
                w.time(u.remote_play->expires_at);
                w.opt_time(u.remote_play->obtained_at);
            }
            w.u8(u.remote_play_refresh ? 1 : 0);
            if (u.remote_play_refresh) {
                w.str(u.remote_play_refresh->token.view());
                w.opt_time(u.remote_play_refresh->obtained_at);
                w.opt_time(u.remote_play_refresh->expires_at);
            }
            w.u8(u.region ? 1 : 0);
            if (u.region) {
                w.str(u.region->country);
                w.str(u.region->language);
            }
            w.u8(u.context.legal_country() ? 1 : 0);
            if (u.context.legal_country()) w.str(*u.context.legal_country());
            w.u8(u.context.locale() ? 1 : 0);
            if (u.context.locale()) w.str(*u.context.locale());
            w.u8(u.context.age() ? 1 : 0);
            if (u.context.age()) w.i64(*u.context.age());
            w.u8(u.context.is_child() ? 1 : 0);
            if (u.context.is_child()) w.u8(*u.context.is_child() ? 1 : 0);
            w.opt_time(u.context.issued_at());
            w.u8(u.device ? 1 : 0);
            if (u.device) w.str(u.device->view());
            w.opt_time(u.npsso_obtained_at);
            w.opt_time(u.npsso_expires_at);
        }
        if (!atomic_write_file(dir_, kFile, w.buf.data)) return unexpected(Error::unavailable);
        return {};
    }
};

} // namespace hotaru::stores
