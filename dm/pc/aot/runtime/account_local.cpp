// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_memory.h"
#include "account_users.h"
#include "plugin_host.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <limits>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pc_aot {

bool HorizonBoot::Grid0Account::ready() const {
    if (plugins::online()) {
        const auto player = plugins::online_player();
        return player && player->online;
    }
    return online && id != 0 && !token.empty() && static_cast<int64_t>(std::time(nullptr)) < expiry;
}

uint64_t HorizonBoot::Grid0Account::current_id() const {
    if (!plugins::online()) return id;
    const auto player = plugins::online_player();
    return player ? player->account : 0;
}

std::string HorizonBoot::Grid0Account::current_token() const {
    return plugins::online() ? plugins::online_token() : token;
}

std::string splatoon3_version(std::string_view main_build_id) {
    struct Build { std::string_view id, version; };
    constexpr std::array<Build, 2> kBuilds = {{
        {"90550d9101b015325e1a1c2d4195adb462422d52", "12.0.1"}, // v2883584
        {"28c4287aee36f7499da60f3e68b54c70da382d75", "11.3.0"}, // v2752512
    }};
    for (const auto &build : kBuilds) {
        if (main_build_id.size() < build.id.size()) continue;
        const auto head = main_build_id.substr(0, build.id.size());
        const auto tail = main_build_id.substr(build.id.size());
        if (std::ranges::equal(head, build.id, {}, [](char c) {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }) && tail.find_first_not_of('0') == tail.npos)
            return std::string(build.version);
    }
    return {};
}

bool is_grid0_compatible_build(std::string_view main_build_id) {
    if (const char *any = std::getenv("DM_GRID0_ALLOW_ANY_BUILD"); any && std::strcmp(any, "1") == 0)
        return true;
    return !splatoon3_version(main_build_id).empty();
}

namespace {
using Uid = std::array<uint64_t, 2>;
struct UserHandle {
    Uid uid;
    uint64_t token;
};

constexpr Uid LocalUser{DM_UID0, DM_UID1};
constexpr uint32_t AccountFailure = 0x2a2;
constexpr uint32_t AccountCanceled = 0x27c;

// Plain 256x256 baseline JPEG (670 bytes) matching dm/host/hle_account.c.
constexpr unsigned char kProfileJpeg[] = {
    0xff,0xd8,0xff,0xe0,0x00,0x10,0x4a,0x46,0x49,0x46,0x00,0x01,0x01,0x00,0x00,0x01,0x00,0x01,0x00,0x00,0xff,0xdb,0x00,0x43,0x00,0x08,0x06,0x06,0x07,0x06,0x05,0x08,0x07,0x07,0x07,0x09,0x09,0x08,0x0a,0x0c,
    0x14,0x0d,0x0c,0x0b,0x0b,0x0c,0x19,0x12,0x13,0x0f,0x14,0x1d,0x1a,0x1f,0x1e,0x1d,0x1a,0x1c,0x1c,0x20,0x24,0x2e,0x27,0x20,0x22,0x2c,0x23,0x1c,0x1c,0x28,0x37,0x29,0x2c,0x30,0x31,0x34,0x34,0x34,0x1f,0x27,
    0x39,0x3d,0x38,0x32,0x3c,0x2e,0x33,0x34,0x32,0xff,0xdb,0x00,0x43,0x01,0x09,0x09,0x09,0x0c,0x0b,0x0c,0x18,0x0d,0x0d,0x18,0x32,0x21,0x1c,0x21,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,
    0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0x32,0xff,0xc0,
    0x00,0x11,0x08,0x01,0x00,0x01,0x00,0x03,0x01,0x22,0x00,0x02,0x11,0x01,0x03,0x11,0x01,0xff,0xc4,0x00,0x15,0x00,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,
    0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xc4,0x00,0x15,0x01,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x05,0xff,0xc4,0x00,0x14,0x11,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,0x00,0x0c,0x03,0x01,0x00,0x02,0x11,0x03,0x11,0x00,0x3f,
    0x00,0x8e,0x02,0xe2,0x50,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x3f,0xff,0xd9,
};
static_assert(sizeof(kProfileJpeg) == 670);

bool read_trimmed_line(std::istream &input, std::string &out, size_t max_len) {
    if (!std::getline(input, out)) return false;
    if (!out.empty() && out.back() == '\r') out.pop_back();
    return !out.empty() && out.size() <= max_len;
}

bool valid_hex(std::string_view s) {
    return !s.empty() && s.size() <= 16 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool valid_dec(std::string_view s) {
    return !s.empty() && s.size() <= 19 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool valid_token(std::string_view s) {
    return !s.empty() && s.size() < 8192 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
           });
}

void initialize(Ctx *) {
    // The local PC session starts with nxnative's first user registered.
}

void open_user(Ctx *ctx, const Uid &uid, bool returns_bool) {
    auto &state = horizon(ctx);
    bool opened = false;
    if (uid == LocalUser && !state.arena.writable(ctx->x[0], sizeof(UserHandle)).empty()) {
        std::lock_guard lock(state.mutex);
        const auto token = ++state.next_account_token;
        state.open_account_sessions.insert(token);
        write_guest(ctx, ctx->x[0], UserHandle{uid, token});
        opened = true;
    }
    ctx->x[0] = returns_bool ? uint32_t(opened) : opened ? 0 : AccountFailure;
}

void open_preselected(Ctx *ctx) { open_user(ctx, LocalUser, false); }
void try_open_preselected(Ctx *ctx) { open_user(ctx, LocalUser, true); }
void open_selected(Ctx *ctx) { open_user(ctx, read_guest<Uid>(ctx, ctx->x[1]), false); }

void close_user(Ctx *ctx) {
    if (!ctx->x[0]) return;
    const auto handle = read_guest<UserHandle>(ctx, ctx->x[0]);
    if (handle.uid != LocalUser) return;
    auto &state = horizon(ctx);
    std::lock_guard lock(state.mutex);
    state.open_account_sessions.erase(handle.token);
}

void get_user_id(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], read_guest<Uid>(ctx, ctx->x[1]));
    ctx->x[0] = 0;
}

void get_last_user(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], LocalUser);
    ctx->x[0] = 0;
}

void get_user_count(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], int32_t{1});
    ctx->x[0] = 0;
}

void get_user_existence(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], uint8_t(read_guest<Uid>(ctx, ctx->x[1]) == LocalUser));
    ctx->x[0] = 0;
}

void list_users(Ctx *ctx, bool available) {
    const bool output = available && ctx->x[1] && static_cast<int32_t>(ctx->x[2]) > 0;
    if (output) write_guest(ctx, ctx->x[1], LocalUser);
    write_guest(ctx, ctx->x[0], int32_t(output));
    ctx->x[0] = 0;
}

void list_all(Ctx *ctx) { list_users(ctx, true); }

void list_open(Ctx *ctx) {
    auto &state = horizon(ctx);
    std::lock_guard lock(state.mutex);
    list_users(ctx, !state.open_account_sessions.empty());
}

void pop_open(Ctx *ctx) { write_guest(ctx, ctx->x[0], int32_t{0}); }

void get_nickname(Ctx *ctx) {
    if (read_guest<Uid>(ctx, ctx->x[1]) != LocalUser) {
        ctx->x[0] = AccountFailure;
        return;
    }
    const auto *value = std::getenv("DM_NICK");
    const auto player = plugins::online_player();
    if (player && player->name[0]) value = player->name;
    std::array<char, 33> name{};
    std::strncpy(name.data(), value ? value : "Player", name.size() - 1);
    write_guest(ctx, ctx->x[0], name);
    ctx->x[0] = 0;
}

void select_user(Ctx *ctx) {
    auto &state = horizon(ctx);
    const auto settings = read_guest<std::array<uint8_t, 0x85>>(ctx, ctx->x[1]);
    for (size_t i = 0; i < DM_USERS; ++i) {
        if (dm_uid_user(settings.data() + sizeof(Uid) * i) == 0) {
            ctx->x[0] = AccountCanceled;
            return;
        }
    }
    const bool network_required = settings[0x81] != 0;
    const bool unqualified_ok = settings[0x84] != 0;
    if (network_required && !state.grid0_account.ready() && !unqualified_ok) {
        ctx->x[0] = AccountCanceled;
        return;
    }
    if (!settings[0x80] || settings[0x83]) {
        ctx->x[0] = AccountCanceled;
        return;
    }
    get_last_user(ctx);
}

void check_network_account(Ctx *ctx) {
    const bool ready = grid0_user_handle_ready(horizon(ctx), ctx->x[1]);
    write_guest(ctx, ctx->x[0], uint8_t(ready ? 1 : 0));
    ctx->x[0] = 0;
}

void ensure_network_account(Ctx *ctx) {
    ctx->x[0] = grid0_user_handle_ready(horizon(ctx), ctx->x[0]) ? 0u : AccountCanceled;
}

void get_network_account_id(Ctx *ctx) {
    auto &state = horizon(ctx);
    if (!ctx->x[0] || !grid0_user_handle_ready(state, ctx->x[1])) {
        ctx->x[0] = AccountFailure;
        return;
    }
    write_guest(ctx, ctx->x[0], state.grid0_account.current_id());
    ctx->x[0] = 0;
}

void load_id_token_cache(Ctx *ctx) {
    auto &state = horizon(ctx);
    const uint64_t out_len_addr = ctx->x[0];
    const uint64_t buf_addr = ctx->x[1];
    const uint64_t buf_sz = ctx->x[2];
    const uint64_t handle_addr = ctx->x[3];
    if (out_len_addr) write_guest(ctx, out_len_addr, uint64_t{0});
    if (!out_len_addr || !buf_addr || !grid0_user_handle_ready(state, handle_addr)) {
        ctx->x[0] = AccountFailure;
        return;
    }
    const auto tok = state.grid0_account.current_token();
    if (tok.empty() || buf_sz < tok.size()) {
        ctx->x[0] = AccountFailure;
        return;
    }
    auto dst = state.arena.writable(buf_addr, static_cast<size_t>(buf_sz));
    if (dst.size() < tok.size()) {
        ctx->x[0] = AccountFailure;
        return;
    }
    std::memcpy(dst.data(), tok.data(), tok.size());
    if (dst.size() > tok.size()) dst[tok.size()] = 0;
    write_guest(ctx, out_len_addr, static_cast<uint64_t>(tok.size()));
    ctx->x[0] = 0;
}

void load_profile_image(Ctx *ctx) {
    auto &state = horizon(ctx);
    const uint64_t out_len_addr = ctx->x[0];
    const uint64_t buf_addr = ctx->x[1];
    const uint64_t buf_sz = ctx->x[2];
    const uint64_t len = sizeof(kProfileJpeg);
    if (buf_addr && buf_sz) {
        const size_t n = static_cast<size_t>(std::min(buf_sz, len));
        auto dst = state.arena.writable(buf_addr, n);
        if (dst.size() == n) std::memcpy(dst.data(), kProfileJpeg, n);
    }
    if (out_len_addr) write_guest(ctx, out_len_addr, len);
    ctx->x[0] = 0;
}


// nn::account::LoadCachedNintendoAccountInfo(CachedNintendoAccountInfo*, const UserHandle&, void*, size_t).
// The SDK has IManagerForApplication fill the object over IPC; its getters (subsdk0 of Splatoon 3
// 12.0.1) read a NUL-padded birthday char[16] at 0, gender char[8] at 16, country char[4] at 32 and
// region char[4] at 36. Splatoon 3 loads it before posting a plaza drawing and treats a failure as a
// communication error, so with a LinkSol account the call succeeds: an adult birthday in the
// Nintendo Account format (for the age check), the rest empty, and the work buffer zeroed, as
// Ryujinx answers. Offline it still fails.
void load_cached_na_info(Ctx *ctx) {
    auto &state = horizon(ctx);
    const uint64_t info_addr = ctx->x[0];
    const uint64_t handle_addr = ctx->x[1];
    const uint64_t buf_addr = ctx->x[2];
    const uint64_t buf_sz = ctx->x[3];
    if (!info_addr || !grid0_user_handle_ready(state, handle_addr)) {
        ctx->x[0] = AccountFailure;
        return;
    }
    auto info = state.arena.writable(info_addr, 40);
    if (info.size() != 40) {
        ctx->x[0] = AccountFailure;
        return;
    }
    std::fill(info.begin(), info.end(), uint8_t{0});
    static constexpr char kBirthday[] = "1990-01-01";
    std::memcpy(info.data(), kBirthday, sizeof kBirthday - 1);
    if (buf_addr && buf_sz) {
        auto work = state.arena.writable(buf_addr, static_cast<size_t>(std::min<uint64_t>(buf_sz, 1u << 20)));
        std::fill(work.begin(), work.end(), uint8_t{0});
    }
    ctx->x[0] = 0;
}
void account_noop(Ctx *) {}
} // namespace

bool init_grid0_account_from_stream(HorizonBoot &horizon, std::istream &input, bool compatible_build) {
    horizon.grid0_account = {};
    if (!compatible_build) return false;
    std::string id_text, expiry_text, token;
    if (!read_trimmed_line(input, id_text, 16) ||
        !read_trimmed_line(input, expiry_text, 19) ||
        !read_trimmed_line(input, token, 8191)) {
        return false;
    }
    if (!valid_hex(id_text) || !valid_dec(expiry_text) || !valid_token(token)) return false;

    uint64_t id = 0;
    uint64_t expiry = 0;
    const auto id_res = std::from_chars(id_text.data(), id_text.data() + id_text.size(), id, 16);
    const auto exp_res = std::from_chars(expiry_text.data(), expiry_text.data() + expiry_text.size(), expiry, 10);
    if (id_res.ec != std::errc{} || exp_res.ec != std::errc{} || id == 0 ||
        expiry > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        static_cast<int64_t>(expiry) <= static_cast<int64_t>(std::time(nullptr))) {
        return false;
    }
    horizon.grid0_account.id = id;
    horizon.grid0_account.expiry = static_cast<int64_t>(expiry);
    horizon.grid0_account.token = std::move(token);
    horizon.grid0_account.online = true;
    std::fprintf(stderr, "PC GRID0+ account ready (id=%016llx)\n",
                 static_cast<unsigned long long>(horizon.grid0_account.id));
    return true;
}

bool init_grid0_account_from_stdin(HorizonBoot &horizon, std::string_view main_build_id) {
    if (plugins::online()) {
        std::fprintf(stderr, "PC online play comes from a plugin\n");
        return false;
    }
    const char *flag = std::getenv("INKYPAINT_GRID0_STDIN");
    if (!flag || std::strcmp(flag, "1") != 0) return false;
#ifdef _WIN32
    _putenv_s("INKYPAINT_GRID0_STDIN", "");
    const HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    if (h_in == INVALID_HANDLE_VALUE || h_in == nullptr || GetFileType(h_in) != FILE_TYPE_PIPE) {
        std::fprintf(stderr, "PC GRID0+ stdin credential ignored (stdin is not a pipe)\n");
        return false;
    }
#else
    unsetenv("INKYPAINT_GRID0_STDIN");
    struct stat st{};
    if (fstat(STDIN_FILENO, &st) != 0 || !S_ISFIFO(st.st_mode)) {
        std::fprintf(stderr, "PC GRID0+ stdin credential ignored (stdin is not a pipe)\n");
        return false;
    }
#endif
    const bool ok = init_grid0_account_from_stream(horizon, std::cin, is_grid0_compatible_build(main_build_id));
    if (!ok) {
        std::fprintf(stderr, "PC GRID0+ stdin credential rejected (build=%.*s)\n",
                     static_cast<int>(main_build_id.size()), main_build_id.data());
    }
    return ok;
}

bool grid0_user_handle_ready(const HorizonBoot &horizon, uint64_t handle_guest_addr) {
    if (!handle_guest_addr || !horizon.grid0_account.ready()) return false;
    const auto bytes = horizon.arena.readable_prefix(handle_guest_addr, sizeof(UserHandle));
    if (bytes.size() < sizeof(Uid)) return false;
    return dm_uid_user(bytes.data()) == 0;
}

GuestFn account_override(std::string_view name) {
    if (name == "_ZN2nn7account29LoadCachedNintendoAccountInfoEPNS0_25CachedNintendoAccountInfoERKNS0_10UserHandleEPvm")
        return load_cached_na_info;
    if (name == "_ZN2nn7account13PushOpenUsersEv") return account_noop;
    if (name == "_ZN2nn7account10InitializeEv") return initialize;
    if (name == "_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE") return open_preselected;
    if (name == "_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE") return try_open_preselected;
    if (name == "_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE") return open_selected;
    if (name == "_ZN2nn7account9CloseUserERKNS0_10UserHandleE") return close_user;
    if (name == "_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE") return get_user_id;
    if (name == "_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE") return get_last_user;
    if (name == "_ZN2nn7account12GetUserCountEPi") return get_user_count;
    if (name == "_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE") return get_user_existence;
    if (name == "_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi" ||
        name == "_ZN2nn7account18ListQualifiedUsersEPiPNS0_3UidEi") return list_all;
    if (name == "_ZN2nn7account13ListOpenUsersEPiPNS0_3UidEi") return list_open;
    if (name == "_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi") return pop_open;
    if (name == "_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE") return get_nickname;
    if (name == "_ZN2nn7account16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE") return select_user;
    if (name == "_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE") return check_network_account;
    if (name == "_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE") return ensure_network_account;
    if (name == "_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE") return get_network_account_id;
    if (name == "_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE") return load_id_token_cache;
    if (name == "_ZN2nn7account16LoadProfileImageEPmPvmRKNS0_3UidE") return load_profile_image;
    return nullptr;
}
} // namespace pc_aot
