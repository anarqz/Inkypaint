// SPDX-License-Identifier: GPL-3.0-or-later
#include "ldn_service.h"
#include "grid0_net.h"
#include "horizon_boot.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <unordered_map>

namespace pc_aot {

namespace {

constexpr uint32_t ResOk = 0;
// nn::ldn result module 203: (module) | (description << 9)
constexpr uint32_t ldn_res(uint32_t desc) { return 203u | (desc << 9u); }
constexpr uint32_t LdnResInvalidState = ldn_res(32);
constexpr uint32_t LdnResInvalidArgument = ldn_res(96);
constexpr uint32_t LdnResNoIpAddress = ldn_res(64);
constexpr uint32_t LdnResConnectFailed = ldn_res(65);

enum LdnState : uint32_t {
    LdnNone = 0,
    LdnInitialized = 1,
    LdnAccessPointOpened = 2,
    LdnAccessPointCreated = 3,
    LdnStationOpened = 4,
    LdnStationConnected = 5,
    LdnError = 6,
};

struct LdnNodeInfo {
    uint8_t ipv4[4];
    uint8_t mac[6];
    int8_t node_id;
    uint8_t is_connected;
    uint8_t user_name[33];
    uint8_t reserved1;
    int16_t version;
    uint8_t reserved2[16];
};
static_assert(sizeof(LdnNodeInfo) == 0x40);

struct LdnNetworkInfo {
    uint64_t local_communication_id;
    uint8_t intent_reserved1[2];
    uint16_t scene_id;
    uint8_t intent_reserved2[4];
    uint64_t session_id[2];
    uint8_t bssid[6];
    uint8_t ssid_length;
    uint8_t ssid[33];
    int16_t channel;
    int8_t link_level;
    uint8_t network_type;
    uint8_t common_reserved[4];
    uint8_t security_parameter[16];
    uint16_t security_mode;
    uint8_t accept_policy;
    uint8_t has_action_frame;
    uint8_t ldn_reserved1[2];
    uint8_t node_count_max;
    uint8_t node_count;
    LdnNodeInfo nodes[8];
    uint8_t ldn_reserved2[2];
    uint16_t advertise_data_size;
    uint8_t advertise_data[384];
    uint8_t ldn_reserved3[0x8c];
    uint64_t random_authentication_id;
};
static_assert(sizeof(LdnNetworkInfo) == 0x480);

struct LdnNetworkConfig {
    uint64_t local_communication_id;
    uint8_t intent_reserved1[2];
    uint16_t scene_id;
    uint8_t intent_reserved2[4];
    int16_t channel;
    uint8_t node_count_max;
    uint8_t reserved1;
    int16_t version;
    uint8_t reserved2[10];
};
static_assert(sizeof(LdnNetworkConfig) == 0x20);

struct LdnSecurityConfig {
    uint16_t mode;
    uint16_t passphrase_size;
    uint8_t passphrase[64];
};
static_assert(sizeof(LdnSecurityConfig) == 0x44);

struct LdnSecurityParameter {
    uint8_t data[16];
    uint64_t session_id[2];
};
static_assert(sizeof(LdnSecurityParameter) == 0x20);

struct LdnUserConfig {
    uint8_t user_name[33];
    uint8_t reserved[15];
};
static_assert(sizeof(LdnUserConfig) == 0x30);

struct LdnSession {
    std::mutex mutex;
    uint32_t state = LdnNone;
    int32_t disconnect_reason = 0;
    uint32_t ip_net = 0;   // network byte order
    uint32_t mask_net = 0; // network byte order
    uint32_t state_event_handle = 0;
    uint8_t accept_policy = 0;
    LdnNetworkInfo network{};
    LdnNetworkConfig config{};
    uint16_t pending_advertise_size = 0;
    uint8_t pending_advertise[384]{};
};

LdnSession &ldn_session(HorizonBoot &h) {
    static std::mutex map_mu;
    static std::unordered_map<const HorizonBoot *, std::unique_ptr<LdnSession>> sessions;
    std::lock_guard lock(map_mu);
    auto &ptr = sessions[&h];
    if (!ptr) ptr = std::make_unique<LdnSession>();
    return *ptr;
}

HorizonBoot &boot(Ctx *ctx) { return *static_cast<HorizonBoot *>(ctx->rt); }

template <class T>
bool read_mem(const HorizonBoot &h, uint64_t addr, T &out) {
    if (!addr) return false;
    const auto b = h.arena.readable_prefix(addr, sizeof(T));
    if (b.size() < sizeof(T)) return false;
    std::memcpy(&out, b.data(), sizeof(T));
    return true;
}

template <class T>
bool write_mem(HorizonBoot &h, uint64_t addr, const T &val) {
    if (!addr) return false;
    auto dst = h.arena.writable(addr, sizeof(T));
    if (dst.size() < sizeof(T)) return false;
    std::memcpy(dst.data(), &val, sizeof(T));
    return true;
}

uint32_t net_to_host_be32(uint32_t net) {
    const auto *b = reinterpret_cast<const uint8_t *>(&net);
    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | uint32_t(b[3]);
}

void write_host_ipv4_bytes(uint32_t net, uint8_t out[4]) {
    // Horizon nn::ldn stores IPv4 in little-endian host order (out[0] = last octet).
    const auto *b = reinterpret_cast<const uint8_t *>(&net);
    out[0] = b[3];
    out[1] = b[2];
    out[2] = b[1];
    out[3] = b[0];
}

void make_fake_mac(uint32_t net, uint8_t mac[6]) {
    const auto *b = reinterpret_cast<const uint8_t *>(&net);
    mac[0] = 0x02;
    mac[1] = 0x00;
    mac[2] = b[0];
    mac[3] = b[1];
    mac[4] = b[2];
    mac[5] = b[3];
}

void set_ldn_state_locked(HorizonBoot &h, LdnSession &s, uint32_t next_state) {
    if (s.state == next_state) return;
    s.state = next_state;
    if (s.state_event_handle) h.signal_event(s.state_event_handle);
}

void fill_random_bytes(uint8_t *dst, size_t n) {
    std::random_device rd;
    for (size_t i = 0; i < n; ++i) dst[i] = static_cast<uint8_t>(rd());
}

void ldn_initialize(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state == LdnNone) {
        uint32_t ip = 0, mask = 0;
        if (!grid0_query_lan_ipv4(ip, mask) || !ip) {
            // Fallback to loopback 127.0.0.1 / 255.0.0.0 so The Shoal still enters offline.
            const uint8_t lo_ip[4] = {127, 0, 0, 1};
            const uint8_t lo_mask[4] = {255, 0, 0, 0};
            std::memcpy(&ip, lo_ip, 4);
            std::memcpy(&mask, lo_mask, 4);
        }
        s.ip_net = ip;
        s.mask_net = mask;
        s.disconnect_reason = 0;
        s.state = LdnInitialized;
        const auto *b = reinterpret_cast<const uint8_t *>(&s.ip_net);
        std::fprintf(stderr, "PC LDN: initialized (Shoal local wireless stub, ip=%u.%u.%u.%u)\n",
                     b[0], b[1], b[2], b[3]);
    }
    ctx->x[0] = ResOk;
}

void ldn_finalize(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    s.state = LdnNone;
    s.network = {};
    s.config = {};
    s.pending_advertise_size = 0;
    ctx->x[0] = ResOk;
}

void ldn_get_state(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    ctx->x[0] = s.state;
}

void ldn_attach_state_change_event(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    const uint64_t ev_addr = ctx->x[0];
    if (!ev_addr || !h.attach_readable_event) {
        ctx->x[0] = ResOk;
        return;
    }
    uint32_t handle = 0;
    {
        std::lock_guard lock(s.mutex);
        if (!s.state_event_handle) s.state_event_handle = h.create_event(false, false);
        handle = s.state_event_handle;
    }
    if (handle) {
        Ctx sub{};
        sub.rt = ctx->rt;
        sub.sp = ctx->sp;
        sub.tpidrro_el0 = ctx->tpidrro_el0;
        sub.x[0] = ev_addr;
        sub.x[1] = handle;
        sub.x[2] = 0; // service owns the handle across attach calls
        sub.x[3] = 0; // manual clear
        call_indirect(&sub, h.attach_readable_event);
    }
    ctx->x[0] = ResOk;
}

void ldn_open_station(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnInitialized) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.disconnect_reason = 0;
    set_ldn_state_locked(h, s, LdnStationOpened);
    ctx->x[0] = ResOk;
}

void ldn_close_station(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnStationOpened && s.state != LdnStationConnected) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.network = {};
    set_ldn_state_locked(h, s, LdnInitialized);
    ctx->x[0] = ResOk;
}

void ldn_open_access_point(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnInitialized) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.disconnect_reason = 0;
    set_ldn_state_locked(h, s, LdnAccessPointOpened);
    ctx->x[0] = ResOk;
}

void ldn_close_access_point(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointOpened && s.state != LdnAccessPointCreated) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.network = {};
    s.config = {};
    set_ldn_state_locked(h, s, LdnInitialized);
    ctx->x[0] = ResOk;
}

void ldn_create_network_common(Ctx *ctx, bool is_private) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    LdnNetworkConfig cfg{};
    LdnSecurityConfig sec{};
    LdnSecurityParameter sec_param{};
    LdnUserConfig user{};
    if (!read_mem(h, ctx->x[0], cfg) || !read_mem(h, ctx->x[1], sec)) {
        ctx->x[0] = LdnResInvalidArgument;
        return;
    }
    if (is_private) {
        if (!read_mem(h, ctx->x[2], sec_param) || !read_mem(h, ctx->x[3], user)) {
            ctx->x[0] = LdnResInvalidArgument;
            return;
        }
    } else {
        if (!read_mem(h, ctx->x[2], user)) {
            ctx->x[0] = LdnResInvalidArgument;
            return;
        }
        fill_random_bytes(sec_param.data, sizeof(sec_param.data));
        fill_random_bytes(reinterpret_cast<uint8_t *>(sec_param.session_id), sizeof(sec_param.session_id));
    }

    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointOpened) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    LdnNetworkInfo info{};
    info.local_communication_id = cfg.local_communication_id;
    info.scene_id = cfg.scene_id;
    info.session_id[0] = sec_param.session_id[0];
    info.session_id[1] = sec_param.session_id[1];
    make_fake_mac(s.ip_net, info.bssid);
    std::snprintf(reinterpret_cast<char *>(info.ssid), sizeof(info.ssid), "inkypaint-ldn");
    info.ssid_length = static_cast<uint8_t>(std::strlen(reinterpret_cast<const char *>(info.ssid)));
    info.channel = cfg.channel ? cfg.channel : 6;
    info.link_level = 3;
    info.network_type = 2; // Ldn
    std::memcpy(info.security_parameter, sec_param.data, sizeof(info.security_parameter));
    info.security_mode = sec.mode;
    info.accept_policy = s.accept_policy;
    info.node_count_max = std::clamp<uint8_t>(cfg.node_count_max ? cfg.node_count_max : 8, 1, 8);
    info.node_count = 1;

    auto &host_node = info.nodes[0];
    write_host_ipv4_bytes(s.ip_net, host_node.ipv4);
    std::memcpy(host_node.mac, info.bssid, 6);
    host_node.node_id = 0;
    host_node.is_connected = 1;
    std::memcpy(host_node.user_name, user.user_name, sizeof(host_node.user_name));
    host_node.user_name[32] = 0;
    host_node.version = cfg.version;

    if (s.pending_advertise_size) {
        info.advertise_data_size = s.pending_advertise_size;
        std::memcpy(info.advertise_data, s.pending_advertise, s.pending_advertise_size);
    }
    fill_random_bytes(reinterpret_cast<uint8_t *>(&info.random_authentication_id), sizeof(info.random_authentication_id));

    s.config = cfg;
    s.network = info;
    set_ldn_state_locked(h, s, LdnAccessPointCreated);
    ctx->x[0] = ResOk;
}

void ldn_create_network(Ctx *ctx) { ldn_create_network_common(ctx, false); }
void ldn_create_network_private(Ctx *ctx) { ldn_create_network_common(ctx, true); }

void ldn_destroy_network(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointCreated) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.network = {};
    s.config = {};
    set_ldn_state_locked(h, s, LdnAccessPointOpened);
    ctx->x[0] = ResOk;
}

void ldn_scan(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    if (ctx->x[1]) write_mem(h, ctx->x[1], int32_t{0});
    std::lock_guard lock(s.mutex);
    if (s.state != LdnStationOpened && s.state != LdnAccessPointOpened && s.state != LdnInitialized) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    ctx->x[0] = ResOk;
}

void ldn_connect(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnStationOpened) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    ctx->x[0] = LdnResConnectFailed;
}

void ldn_disconnect(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnStationConnected) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.disconnect_reason = 1;
    s.network = {};
    set_ldn_state_locked(h, s, LdnStationOpened);
    ctx->x[0] = ResOk;
}

void ldn_get_network_info(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointCreated && s.state != LdnStationConnected) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    ctx->x[0] = write_mem(h, ctx->x[0], s.network) ? ResOk : LdnResInvalidArgument;
}

void ldn_get_ipv4_address(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state == LdnNone || !s.ip_net) {
        if (ctx->x[0]) write_mem(h, ctx->x[0], uint32_t{0});
        if (ctx->x[1]) write_mem(h, ctx->x[1], uint32_t{0});
        ctx->x[0] = LdnResNoIpAddress;
        return;
    }
    // nn::ldn::Ipv4Address and SubnetMask are host-order u32 (big-endian octets packed into u32).
    const uint32_t ip_host = net_to_host_be32(s.ip_net);
    const uint32_t mask_host = net_to_host_be32(s.mask_net);
    if (ctx->x[0]) write_mem(h, ctx->x[0], ip_host);
    if (ctx->x[1]) write_mem(h, ctx->x[1], mask_host);
    ctx->x[0] = ResOk;
}

void ldn_get_security_parameter(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointCreated && s.state != LdnStationConnected) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    LdnSecurityParameter p{};
    std::memcpy(p.data, s.network.security_parameter, sizeof(p.data));
    p.session_id[0] = s.network.session_id[0];
    p.session_id[1] = s.network.session_id[1];
    ctx->x[0] = write_mem(h, ctx->x[0], p) ? ResOk : LdnResInvalidArgument;
}

void ldn_get_network_config(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointCreated && s.state != LdnStationConnected) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    ctx->x[0] = write_mem(h, ctx->x[0], s.config) ? ResOk : LdnResInvalidArgument;
}

void ldn_set_advertise_data(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    const uint64_t data_addr = ctx->x[0];
    const uint64_t size = ctx->x[1];
    if (size > sizeof(s.pending_advertise)) {
        ctx->x[0] = LdnResInvalidArgument;
        return;
    }
    std::array<uint8_t, 384> tmp{};
    if (size > 0) {
        const auto bytes = h.arena.readable_prefix(data_addr, static_cast<size_t>(size));
        if (bytes.size() < size) {
            ctx->x[0] = LdnResInvalidArgument;
            return;
        }
        std::memcpy(tmp.data(), bytes.data(), static_cast<size_t>(size));
    }
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointOpened && s.state != LdnAccessPointCreated) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.pending_advertise_size = static_cast<uint16_t>(size);
    if (size) std::memcpy(s.pending_advertise, tmp.data(), static_cast<size_t>(size));
    if (s.state == LdnAccessPointCreated) {
        s.network.advertise_data_size = static_cast<uint16_t>(size);
        std::memset(s.network.advertise_data, 0, sizeof(s.network.advertise_data));
        if (size) std::memcpy(s.network.advertise_data, tmp.data(), static_cast<size_t>(size));
    }
    ctx->x[0] = ResOk;
}

void ldn_get_disconnect_reason(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    ctx->x[0] = static_cast<uint64_t>(static_cast<uint32_t>(s.disconnect_reason));
}

void ldn_set_accept_policy(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    if (s.state != LdnAccessPointOpened && s.state != LdnAccessPointCreated) {
        ctx->x[0] = LdnResInvalidState;
        return;
    }
    s.accept_policy = static_cast<uint8_t>(ctx->x[0] & 0xffu);
    if (s.state == LdnAccessPointCreated) s.network.accept_policy = s.accept_policy;
    ctx->x[0] = ResOk;
}

void ldn_accept_filter_ok(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &s = ldn_session(h);
    std::lock_guard lock(s.mutex);
    ctx->x[0] = (s.state == LdnAccessPointOpened || s.state == LdnAccessPointCreated) ? ResOk : LdnResInvalidState;
}

struct LdnOverrideEntry {
    std::string_view name;
    GuestFn fn;
};

constexpr LdnOverrideEntry kLdnOverrides[] = {
    {"_ZN2nn3ldn10InitializeEv", ldn_initialize},
    {"_ZN2nn3ldn8FinalizeEv", ldn_finalize},
    {"_ZN2nn3ldn8GetStateEv", ldn_get_state},
    {"_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", ldn_attach_state_change_event},
    {"_ZN2nn3ldn11OpenStationEv", ldn_open_station},
    {"_ZN2nn3ldn12CloseStationEv", ldn_close_station},
    {"_ZN2nn3ldn15OpenAccessPointEv", ldn_open_access_point},
    {"_ZN2nn3ldn16CloseAccessPointEv", ldn_close_access_point},
    {"_ZN2nn3ldn10DisconnectEv", ldn_disconnect},
    {"_ZN2nn3ldn14DestroyNetworkEv", ldn_destroy_network},
    {"_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ldn_scan},
    {"_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ldn_scan},
    {"_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", ldn_create_network},
    {"_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", ldn_create_network_private},
    {"_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", ldn_connect},
    {"_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", ldn_connect},
    {"_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", ldn_get_network_info},
    {"_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", ldn_get_ipv4_address},
    {"_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", ldn_get_security_parameter},
    {"_ZN2nn3ldn16SetAdvertiseDataEPKvm", ldn_set_advertise_data},
    {"_ZN2nn3ldn19GetDisconnectReasonEv", ldn_get_disconnect_reason},
    {"_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", ldn_accept_filter_ok},
    {"_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", ldn_set_accept_policy},
    {"_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", ldn_accept_filter_ok},
    {"_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", ldn_get_network_config},
};

} // namespace

GuestFn ldn_service_override(std::string_view name) {
    for (const auto &e : kLdnOverrides) {
        if (e.name == name) return e.fn;
    }
    return nullptr;
}

} // namespace pc_aot
