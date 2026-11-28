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

    // 1. GRID0+ account stdin parsing & account overrides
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

    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::cout << "aot-grid0 passed\n";
    return 0;
}
