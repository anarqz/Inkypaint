// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_memory.h"
#include "account_users.h"

#include <array>
#include <cstdlib>

namespace pc_aot {
namespace {
using Uid = std::array<uint64_t, 2>;
struct UserHandle {
    Uid uid;
    uint64_t token;
};

constexpr Uid LocalUser{DM_UID0, DM_UID1};
constexpr uint32_t AccountFailure = 0x2a2;
constexpr uint32_t AccountCanceled = 0x27c;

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
    std::array<char, 33> name{};
    std::strncpy(name.data(), value ? value : "Player", name.size() - 1);
    write_guest(ctx, ctx->x[0], name);
    ctx->x[0] = 0;
}

void select_user(Ctx *ctx) {
    // The PC diagnostic runner has one user and no interactive selector.
    // Honor the settings for a preselected user and return cancellation for
    // requests that require interaction or network qualification.
    const auto settings = read_guest<std::array<uint8_t, 0x85>>(ctx, ctx->x[1]);
    for (size_t i = 0; i < DM_USERS; ++i) {
        if (dm_uid_user(settings.data() + sizeof(Uid) * i) == 0) {
            ctx->x[0] = AccountCanceled;
            return;
        }
    }
    if (!settings[0x80] || settings[0x81] || settings[0x83]) {
        ctx->x[0] = AccountCanceled;
        return;
    }
    get_last_user(ctx);
}

void check_network_account(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], uint8_t{0});
    ctx->x[0] = 0;
}

// Offline local user: no Nintendo/network service account exists.
void account_unavailable(Ctx *ctx) { ctx->x[0] = AccountFailure; }
void account_noop(Ctx *) {}
} // namespace

GuestFn account_override(std::string_view name) {
    if (name == "_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE" ||
        name == "_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE" ||
        name == "_ZN2nn7account29LoadCachedNintendoAccountInfoEPNS0_25CachedNintendoAccountInfoERKNS0_10UserHandleEPvm" ||
        name == "_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE" ||
        name == "_ZN2nn7account16LoadProfileImageEPmPvmRKNS0_3UidE")
        return account_unavailable;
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
    return nullptr;
}
} // namespace pc_aot
