// SPDX-License-Identifier: GPL-3.0-or-later
#include "grid0_net.h"
#include "horizon_boot.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace pc_aot;

namespace {
void set_env_var(const char *key, const char *val) {
#ifdef _WIN32
    _putenv_s(key, val ? val : "");
#else
    if (val) setenv(key, val, 1);
    else unsetenv(key);
#endif
}

template<class T>
void write_guest_val(HorizonBoot &h, uint64_t addr, const T &val) {
    auto dst = h.arena.writable(addr, sizeof(T));
    assert(dst.size() == sizeof(T));
    std::memcpy(dst.data(), &val, sizeof(T));
}

template<class T>
T read_guest_val(HorizonBoot &h, uint64_t addr) {
    T out{};
    const auto src = h.arena.readable_prefix(addr, sizeof(T));
    assert(src.size() == sizeof(T));
    std::memcpy(&out, src.data(), sizeof(T));
    return out;
}
} // namespace

int main() {
    GuestArena arena(1ull << 28);
    arena.commit(0x10000, 0x20000, GuestArena::State::Normal);
    HorizonBoot h{arena};
    Ctx ctx{};
    ctx.rt = &h;

    // 1. GRID0+ account stdin parsing & account overrides (Splatoon 3 12.0.1 and 11.3.0)
    assert(is_grid0_compatible_build("90550d9101b015325e1a1c2d4195adb462422d52000000000000000000000000"));
    assert(is_grid0_compatible_build("28c4287aee36f7499da60f3e68b54c70da382d75000000000000000000000000"));
    assert(!is_grid0_compatible_build("deadbeef"));

    const int64_t future_exp = static_cast<int64_t>(std::time(nullptr)) + 3600;
    std::istringstream good_stream("123456789abcdef0\r\n" + std::to_string(future_exp) + "\r\nheader.payload.sig_123\r\n");
    assert(init_grid0_account_from_stream(h, good_stream, true));
    assert(h.grid0_account.ready());
    assert(h.grid0_account.id == 0x123456789abcdef0ull);
    assert(grid0_online(h));

    // Open preselected user and query NSA ID & token cache.
    const uint64_t handle_addr = 0x10100;
    const uint64_t out_addr = 0x10200;
    const uint64_t tok_buf_addr = 0x10300;
    ctx.x[0] = handle_addr;
    account_override("_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE")(&ctx);
    assert(ctx.x[0] == 0);

    ctx.x[0] = out_addr;
    ctx.x[1] = handle_addr;
    account_override("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint8_t>(h, out_addr) == 1);

    ctx.x[0] = out_addr;
    ctx.x[1] = handle_addr;
    account_override("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint64_t>(h, out_addr) == 0x123456789abcdef0ull);

    ctx.x[0] = out_addr;
    ctx.x[1] = tok_buf_addr;
    ctx.x[2] = 128;
    ctx.x[3] = handle_addr;
    account_override("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint64_t>(h, out_addr) == std::strlen("header.payload.sig_123"));
    const auto tok_bytes = arena.readable_prefix(tok_buf_addr, 32);
    assert(std::strcmp(reinterpret_cast<const char *>(tok_bytes.data()), "header.payload.sig_123") == 0);

    // 2. GRID0+ friends snapshot + avatar lookup
    const auto tmp = std::filesystem::temp_directory_path() / "inkypaint-aot-grid0-test";
    std::filesystem::create_directories(tmp / "images");
    struct FriendBin {
        uint64_t id, title;
        uint32_t state;
        uint8_t favorite;
        char nick[33];
        uint8_t field[0xc0];
        uint8_t reserved[2];
    };
    static_assert(sizeof(FriendBin) == 248);
    FriendBin fb{};
    fb.id = 0x0011223344556677ull;
    fb.title = 0x0100C2500FC20000ull;
    fb.state = 2;
    fb.favorite = 1;
    std::strcpy(fb.nick, "Callie");
    const auto fpath = tmp / "friends.bin";
    {
        std::ofstream ofs(fpath, std::ios::binary);
        ofs.write(reinterpret_cast<const char *>(&fb), sizeof(fb));
    }
    const auto img_path = tmp / "images" / "0011223344556677.jpg";
    {
        std::ofstream ofs(img_path, std::ios::binary);
        ofs.write("\xff\xd8\xff\xd9", 4);
    }
    const std::string fpath_str = fpath.string();
    const std::string img_dir_str = (tmp / "images").string();
    set_env_var("DM_GRID0_FRIENDS", fpath_str.c_str());
    set_env_var("DM_GRID0_IMAGES", img_dir_str.c_str());

    ctx.x[0] = out_addr;
    ctx.x[1] = 0x10400;
    ctx.x[2] = 0;
    ctx.x[3] = 8;
    HorizonServices::override_for("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<int32_t>(h, out_addr) == 1);
    assert(read_guest_val<uint64_t>(h, 0x10400) == 0x0011223344556677ull);

    ctx.x[0] = 0x11000;
    ctx.x[1] = 0x10400;
    ctx.x[2] = 1;
    HorizonServices::override_for("_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendEPKNS_7account23NetworkServiceAccountIdEi")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint64_t>(h, 0x11000) == 0x0011223344556677ull);
    assert(read_guest_val<uint8_t>(h, 0x1105c) == 1); // same game playing
    assert(read_guest_val<uint8_t>(h, 0x11128) == 1); // valid

    ctx.x[0] = 0x11000;
    ctx.x[1] = out_addr;
    ctx.x[2] = 0x11800;
    ctx.x[3] = 64;
    HorizonServices::override_for("_ZNK2nn7friends6Friend15GetProfileImageEPmPvm")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint64_t>(h, out_addr) == 4);

    // 3. DNS GRID0+ routing rules
    assert(grid0_is_console_hostname("aauth-lp1.ndas.srv.nintendo.net"));
    assert(grid0_is_console_hostname("nncs2-lp1.n.n.srv.nintendo.net"));
    assert(!grid0_is_console_hostname("example.com"));
    // LinkSol's own hosts: the configured server and its domain (plaza drawings go to linksol.doughston.dev).
    set_env_var("DM_GRID0_SERVER", nullptr);
    assert(grid0_is_server_domain("login.doughston.dev"));
    assert(grid0_is_server_domain("linksol.doughston.dev"));
    assert(grid0_is_server_domain("LinkSol.Doughston.dev."));
    assert(!grid0_is_server_domain("doughston.dev.example.com"));
    assert(!grid0_is_server_domain("example.com"));
    set_env_var("DM_GRID0_SERVER", "example.com:8443");
    assert(grid0_is_server_domain("example.com"));
    assert(!grid0_is_server_domain("other.com"));
    assert(!grid0_is_server_domain("x.com"));
    // The public server's old address (saved launcher settings) stands for its name.
    set_env_var("DM_GRID0_SERVER", "89.168.58.206");
    assert(grid0_is_server_domain("89.168.58.206"));
    assert(grid0_is_server_domain("linksol.doughston.dev"));
    assert(!grid0_is_server_domain("example.com"));
    // Any other address allows only itself.
    set_env_var("DM_GRID0_SERVER", "10.1.2.3");
    assert(grid0_is_server_domain("10.1.2.3"));
    assert(!grid0_is_server_domain("linksol.doughston.dev"));
    set_env_var("DM_GRID0_SERVER", nullptr);
    std::string target, svc = "443";
    set_env_var("DM_GRID0_SERVER", "");
    assert(grid0_route_target("aauth-lp1.ndas.srv.nintendo.net", target, svc));
    assert(target == "login.doughston.dev" && svc == "443");
    assert(grid0_route_target("nncs2-lp1.n.n.srv.nintendo.net", target, svc));
    assert(target == "145.241.167.178");

    // 4. OpenSSL TLS context (SwitchNet CA + OS root store) & BuiltInManager guest layout
    const auto tls_stats = grid0_tls_self_check();
    assert(tls_stats.ctx_ready);
    assert(tls_stats.switchnet_ca_loaded);
    assert(tls_stats.os_root_certs_loaded > 0);
    std::cout << "OpenSSL TLS context ready (SwitchNet CA + " << tls_stats.os_root_certs_loaded << " OS root CAs)\n";

    write_guest_val<uint32_t>(h, 0x12000, 0xffffffffu);
    ctx.x[0] = out_addr;
    ctx.x[1] = 0x12000;
    ctx.x[2] = 1;
    HorizonServices::override_for("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj")(&ctx);
    assert(ctx.x[0] == 0);
    const uint32_t bi_size = read_guest_val<uint32_t>(h, out_addr);
    assert(bi_size > 48);

    const uint64_t bi_out_ptr = 0x12010;
    const uint64_t bi_buf = 0x12100;
    ctx.x[0] = bi_out_ptr;
    ctx.x[1] = bi_buf;
    ctx.x[2] = bi_size;
    ctx.x[3] = 0x12000;
    ctx.x[4] = 1;
    HorizonServices::override_for("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint64_t>(h, bi_out_ptr) == bi_buf);
    assert(read_guest_val<int32_t>(h, bi_buf) == 0x7e000000);
    assert(read_guest_val<uint64_t>(h, bi_buf + 0x10) == bi_buf + 0x30); // guest pointer to DER

    // 5. Host IPv4 UDP loopback through nn::socket
    ctx.x[0] = 2; // AF_INET
    ctx.x[1] = 2; // SOCK_DGRAM
    ctx.x[2] = 17; // IPPROTO_UDP
    HorizonServices::override_for("nnsocketSocket")(&ctx);
    const int s1 = static_cast<int>(ctx.x[0]);
    assert(s1 >= 0);

    uint8_t sa[16] = {16, 2, 0, 0, 127, 0, 0, 1};
    write_guest_val(h, 0x13000, sa);
    ctx.x[0] = static_cast<uint64_t>(s1);
    ctx.x[1] = 0x13000;
    ctx.x[2] = 16;
    HorizonServices::override_for("nnsocketBind")(&ctx);
    assert(ctx.x[0] == 0);

    write_guest_val<uint32_t>(h, 0x13020, 16);
    ctx.x[0] = static_cast<uint64_t>(s1);
    ctx.x[1] = 0x13010;
    ctx.x[2] = 0x13020;
    HorizonServices::override_for("nnsocketGetSockName")(&ctx);
    assert(ctx.x[0] == 0);
    const auto bound_sa = arena.readable_prefix(0x13010, 16);
    assert(bound_sa[0] == 16 && bound_sa[1] == 2 && (bound_sa[2] || bound_sa[3]));

    const char msg[] = "grid0-ping";
    auto msg_dst = arena.writable(0x13100, sizeof(msg));
    std::memcpy(msg_dst.data(), msg, sizeof(msg));
    ctx.x[0] = static_cast<uint64_t>(s1);
    ctx.x[1] = 0x13100;
    ctx.x[2] = sizeof(msg);
    ctx.x[3] = 0;
    ctx.x[4] = 0x13010;
    ctx.x[5] = 16;
    HorizonServices::override_for("nnsocketSendTo")(&ctx);
    assert(ctx.x[0] == sizeof(msg));

    struct PollFd { int32_t fd; int16_t events; int16_t revents; };
    constexpr int16_t kPollIn = 1;
    PollFd watched[17];
    for (auto &entry : watched) entry = {s1, kPollIn, 0};
    for (uint64_t count : {1, 17}) {
        write_guest_val(h, 0x13700, watched);
        ctx.x[0] = 0x13700;
        ctx.x[1] = count;
        ctx.x[2] = 200;
        HorizonServices::override_for("nnsocketPoll")(&ctx);
        assert(ctx.x[0] == count);
        for (size_t i = 0; i < count; ++i)
            assert(read_guest_val<PollFd>(h, 0x13700 + i * sizeof(PollFd)).revents == kPollIn);
    }

    ctx.x[0] = static_cast<uint64_t>(s1);
    ctx.x[1] = 0x13200;
    ctx.x[2] = 64;
    ctx.x[3] = 0;
    ctx.x[4] = 0x13030;
    ctx.x[5] = 0x13020;
    HorizonServices::override_for("nnsocketRecvFrom")(&ctx);
    assert(ctx.x[0] == sizeof(msg));
    const auto recv_bytes = arena.readable_prefix(0x13200, sizeof(msg));
    assert(std::memcmp(recv_bytes.data(), msg, sizeof(msg)) == 0);

    ctx.x[0] = static_cast<uint64_t>(s1);
    HorizonServices::override_for("nnsocketClose")(&ctx);
    assert(ctx.x[0] == 0);

    // 6. Host TCP socket options (Horizon/BSD option translation: SO_REUSEADDR, SO_KEEPALIVE,
    //    SO_NOSIGPIPE, SO_SNDBUF, SO_RCVBUF, SO_LINGER, SO_TYPE, SO_PROTOCOL, SO_ERROR, TCP_NODELAY, IP_TTL)
    ctx.x[0] = 2; // AF_INET
    ctx.x[1] = 1 | 0x20000000; // SOCK_STREAM | SOCK_NONBLOCK
    ctx.x[2] = 6; // IPPROTO_TCP
    HorizonServices::override_for("nnsocketSocket")(&ctx);
    const int tcp_s = static_cast<int>(ctx.x[0]);
    assert(tcp_s >= 0);

    auto set_i32_opt = [&](int level, int opt, int32_t val) {
        write_guest_val<int32_t>(h, 0x13400, val);
        ctx.x[0] = static_cast<uint64_t>(tcp_s);
        ctx.x[1] = static_cast<uint64_t>(level);
        ctx.x[2] = static_cast<uint64_t>(opt);
        ctx.x[3] = 0x13400;
        ctx.x[4] = 4;
        HorizonServices::override_for("nnsocketSetSockOpt")(&ctx);
        assert(ctx.x[0] == 0);
    };
    auto get_i32_opt = [&](int level, int opt) -> int32_t {
        write_guest_val<int32_t>(h, 0x13410, -1);
        write_guest_val<uint32_t>(h, 0x13418, 4);
        ctx.x[0] = static_cast<uint64_t>(tcp_s);
        ctx.x[1] = static_cast<uint64_t>(level);
        ctx.x[2] = static_cast<uint64_t>(opt);
        ctx.x[3] = 0x13410;
        ctx.x[4] = 0x13418;
        HorizonServices::override_for("nnsocketGetSockOpt")(&ctx);
        assert(ctx.x[0] == 0);
        assert(read_guest_val<uint32_t>(h, 0x13418) == 4);
        return read_guest_val<int32_t>(h, 0x13410);
    };

    set_i32_opt(0xffff, 0x0004, 1);      // SO_REUSEADDR
    assert(get_i32_opt(0xffff, 0x0004) != 0);
    set_i32_opt(0xffff, 0x0008, 1);      // SO_KEEPALIVE
    assert(get_i32_opt(0xffff, 0x0008) != 0);
    set_i32_opt(0xffff, 0x0800, 1);      // SO_NOSIGPIPE (Horizon alias)
    set_i32_opt(0xffff, 0x1022, 1);      // SO_NOSIGPIPE (BSD)
    assert(get_i32_opt(0xffff, 0x1022) != 0);
    set_i32_opt(0xffff, 0x1001, 65536);  // SO_SNDBUF
    assert(get_i32_opt(0xffff, 0x1001) > 0);
    set_i32_opt(0xffff, 0x1002, 65536);  // SO_RCVBUF
    assert(get_i32_opt(0xffff, 0x1002) > 0);
    assert(get_i32_opt(0xffff, 0x1007) == 0); // SO_ERROR (critical for non-blocking TCP connect!)
    assert(get_i32_opt(0xffff, 0x1008) == 1); // SO_TYPE == SOCK_STREAM
    assert(get_i32_opt(0xffff, 0x1016) == 6); // SO_PROTOCOL == IPPROTO_TCP
    set_i32_opt(6, 1, 1);                     // IPPROTO_TCP / TCP_NODELAY
    assert(get_i32_opt(6, 1) != 0);
    set_i32_opt(0, 4, 64);                    // IPPROTO_IP / IP_TTL
    assert(get_i32_opt(0, 4) == 64);

    // SO_LINGER (8-byte Horizon/BSD {int32_t, int32_t})
    const int32_t linger_in[2] = {0, 0};
    write_guest_val(h, 0x13420, linger_in);
    ctx.x[0] = static_cast<uint64_t>(tcp_s);
    ctx.x[1] = 0xffff;
    ctx.x[2] = 0x0080;
    ctx.x[3] = 0x13420;
    ctx.x[4] = 8;
    HorizonServices::override_for("nnsocketSetSockOpt")(&ctx);
    assert(ctx.x[0] == 0);
    write_guest_val<uint32_t>(h, 0x13438, 8);
    ctx.x[0] = static_cast<uint64_t>(tcp_s);
    ctx.x[1] = 0xffff;
    ctx.x[2] = 0x0080;
    ctx.x[3] = 0x13430;
    ctx.x[4] = 0x13438;
    HorizonServices::override_for("nnsocketGetSockOpt")(&ctx);
    assert(ctx.x[0] == 0);
    assert(read_guest_val<uint32_t>(h, 0x13438) == 8);

    ctx.x[0] = static_cast<uint64_t>(tcp_s);
    HorizonServices::override_for("nnsocketClose")(&ctx);
    assert(ctx.x[0] == 0);

    // 7. VPN NPLN SNI omission rule (grid0_unnamed): true for *.npln.* on default GRID0+ server, false for non-NPLN.
    assert(grid0_unnamed(h, "a69b3a7f-001.p.npln.n.srv.nintendo.net"));
    assert(!grid0_unnamed(h, "e0d67c509fb203858ebcb2fe3f88c2aa.baas.nintendo.com"));
    assert(!grid0_unnamed(h, "nncs2.srv.nintendo.net"));

    // 8. Shoal nn::ldn local wireless state machine (Initialize -> OpenAccessPoint -> CreateNetwork ->
    //    SetAdvertiseData -> GetNetworkInfo -> GetIpv4Address -> DestroyNetwork -> CloseAccessPoint -> Finalize).
    auto call_ldn = [&](std::string_view sym) -> uint64_t {
        auto fn = HorizonServices::override_for(sym);
        assert(fn != nullptr);
        fn(&ctx);
        return ctx.x[0];
    };
    assert(call_ldn("_ZN2nn3ldn10InitializeEv") == 0);
    assert(call_ldn("_ZN2nn3ldn8GetStateEv") == 1); // Initialized
    assert(call_ldn("_ZN2nn3ldn15OpenAccessPointEv") == 0);
    assert(call_ldn("_ZN2nn3ldn8GetStateEv") == 2); // AccessPointOpened

    // Zero-init NetworkConfig (0x20), SecurityConfig (0x44), UserConfig (0x30) at 0x14000..0x14200
    {
        auto blk = arena.writable(0x14000, 0x300);
        std::fill(blk.begin(), blk.end(), uint8_t{0});
        write_guest_val<uint64_t>(h, 0x14000, 0x0100C2500FC20000ull); // local_communication_id
        blk[0x12] = 8; // node_count_max
        std::memcpy(blk.data() + 0x100, "SquidKid", 9); // UserConfig.user_name
    }
    ctx.x[0] = 0x14000;
    ctx.x[1] = 0x14040;
    ctx.x[2] = 0x14100;
    assert(call_ldn("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE") == 0);
    assert(call_ldn("_ZN2nn3ldn8GetStateEv") == 3); // AccessPointCreated

    const char adv[] = "shoal-adv";
    auto adv_dst = arena.writable(0x14300, sizeof(adv));
    std::memcpy(adv_dst.data(), adv, sizeof(adv));
    ctx.x[0] = 0x14300;
    ctx.x[1] = sizeof(adv);
    assert(call_ldn("_ZN2nn3ldn16SetAdvertiseDataEPKvm") == 0);

    ctx.x[0] = 0x14400; // 0x480 bytes NetworkInfo
    assert(call_ldn("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE") == 0);
    assert(read_guest_val<uint64_t>(h, 0x14400) == 0x0100C2500FC20000ull);
    assert(read_guest_val<uint16_t>(h, 0x14400 + 0x26A) == sizeof(adv)); // advertise_data_size

    ctx.x[0] = 0x14900;
    ctx.x[1] = 0x14904;
    assert(call_ldn("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE") == 0);
    assert(read_guest_val<uint32_t>(h, 0x14900) != 0);

    assert(call_ldn("_ZN2nn3ldn14DestroyNetworkEv") == 0);
    assert(call_ldn("_ZN2nn3ldn16CloseAccessPointEv") == 0);
    assert(call_ldn("_ZN2nn3ldn8FinalizeEv") == 0);
    assert(call_ldn("_ZN2nn3ldn8GetStateEv") == 0);

    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::cout << "aot-grid0 passed\n";
    return 0;
}
