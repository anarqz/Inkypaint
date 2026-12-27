// SPDX-License-Identifier: GPL-3.0-or-later
#include "grid0_net.h"
#include "horizon_boot.h"
#include "plugin_host.h"

#ifdef _WIN32
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include "grid0_ca.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <span>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pc_aot {

namespace {

constexpr uint32_t ResOk = 0;
constexpr uint32_t ResFail = 0x2a8;
constexpr char kGrid0DefaultServer[] = "login.doughston.dev";
constexpr char kGrid0Nncs2Host[] = "145.241.167.178";
// The public server's address before it had a name. Saved launcher settings still carry it.
constexpr char kGrid0LegacyAddress[] = "89.168.58.206";

// Horizon BSD uses Linux errno numbers for socket errors.
enum : int32_t {
    SkEintr = 4,
    SkEio = 5,
    SkEbadf = 9,
    SkEagain = 11,
    SkEnomem = 12,
    SkEacces = 13,
    SkEfault = 14,
    SkEinval = 22,
    SkEmfile = 24,
    SkEpipe = 32,
    SkEnotsock = 88,
    SkEdestaddrreq = 89,
    SkEmsgsize = 90,
    SkEprototype = 91,
    SkEnoprotoopt = 92,
    SkEprotonosupport = 93,
    SkEsocktnosupport = 94,
    SkEopnotsupp = 95,
    SkEpfnosupport = 96,
    SkEafnosupport = 97,
    SkEaddrinuse = 98,
    SkEaddrnotavail = 99,
    SkEnetdown = 100,
    SkEnetunreach = 101,
    SkEnetreset = 102,
    SkEconnaborted = 103,
    SkEconnreset = 104,
    SkEnobufs = 105,
    SkEisconn = 106,
    SkEnotconn = 107,
    SkEshutdown = 108,
    SkEtimedout = 110,
    SkEconnrefused = 111,
    SkEhostdown = 112,
    SkEhostunreach = 113,
    SkEalready = 114,
    SkEinprogress = 115,
};

enum : int32_t {
    SkEaiFail = 4,
    SkEaiFamily = 5,
    SkEaiMemory = 6,
    SkEaiNoname = 8,
};

enum : int32_t {
    SkPollIn = 0x0001,
    SkPollPri = 0x0002,
    SkPollOut = 0x0004,
    SkPollErr = 0x0008,
    SkPollHup = 0x0010,
    SkPollNval = 0x0020,
    SkPollRdNorm = 0x0040,
    SkPollWrNorm = 0x0004,
};

enum : int32_t {
    SkNonblock = 0x800,
    SkNonblockBsd = 4,
    SkMsgPeek = 2,
    SkMsgDontroute = 4,
    SkMsgWaitall = 0x40,
    SkMsgDontwait = 0x80,
    SkMsgNosignal = 0x20000,
};

constexpr size_t kMaxFds = 128;
constexpr size_t kUdpMaxPayload = 65507;
constexpr size_t kQueueMaxBytes = 1024 * 1024;
constexpr size_t kQueueMaxPackets = 256;
constexpr int32_t kDefaultBuf = 256 * 1024;

#ifdef _WIN32
void ensure_winsock() {
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}

int32_t wsa_to_guest_errno(int err, bool is_connect = false) {
    switch (err) {
    case 0: return 0;
    case WSAEINTR: return SkEintr;
    case WSAEBADF: return SkEbadf;
    case WSAEACCES: return SkEacces;
    case WSAEFAULT: return SkEfault;
    case WSAEINVAL: return SkEinval;
    case WSAEMFILE: return SkEmfile;
    case WSAEWOULDBLOCK: return is_connect ? SkEinprogress : SkEagain;
    case WSAEINPROGRESS: return SkEinprogress;
    case WSAEALREADY: return SkEalready;
    case WSAENOTSOCK: return SkEnotsock;
    case WSAEDESTADDRREQ: return SkEdestaddrreq;
    case WSAEMSGSIZE: return SkEmsgsize;
    case WSAEPROTOTYPE: return SkEprototype;
    case WSAENOPROTOOPT: return SkEnoprotoopt;
    case WSAEPROTONOSUPPORT: return SkEprotonosupport;
    case WSAESOCKTNOSUPPORT: return SkEsocktnosupport;
    case WSAEOPNOTSUPP: return SkEopnotsupp;
    case WSAEPFNOSUPPORT: return SkEpfnosupport;
    case WSAEAFNOSUPPORT: return SkEafnosupport;
    case WSAEADDRINUSE: return SkEaddrinuse;
    case WSAEADDRNOTAVAIL: return SkEaddrnotavail;
    case WSAENETDOWN: return SkEnetdown;
    case WSAENETUNREACH: return SkEnetunreach;
    case WSAENETRESET: return SkEnetreset;
    case WSAECONNABORTED: return SkEconnaborted;
    case WSAECONNRESET: return SkEconnreset;
    case WSAENOBUFS: return SkEnobufs;
    case WSAEISCONN: return SkEisconn;
    case WSAENOTCONN: return SkEnotconn;
    case WSAESHUTDOWN: return SkEshutdown;
    case WSAETIMEDOUT: return SkEtimedout;
    case WSAECONNREFUSED: return SkEconnrefused;
    case WSAEHOSTDOWN: return SkEhostdown;
    case WSAEHOSTUNREACH: return SkEhostunreach;
    default: return SkEio;
    }
}

int32_t last_host_errno(bool is_connect = false) {
    return wsa_to_guest_errno(WSAGetLastError(), is_connect);
}
#else
void ensure_winsock() {
    static std::once_flag once;
    std::call_once(once, [] { std::signal(SIGPIPE, SIG_IGN); });
}

int32_t posix_to_guest_errno(int err) {
    switch (err) {
    case 0: return 0;
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK: return SkEagain;
#endif
#if ENOTSUP != EOPNOTSUPP
    case ENOTSUP: return SkEopnotsupp;
#endif
#define DM_NET_ERRNO(name, code) case E##name: return code;
#include "socket_errno.inc"
    default: return SkEio;
    }
}

int32_t last_host_errno(bool = false) {
    return posix_to_guest_errno(errno);
}
#endif

thread_local int32_t t_sk_errno = SkEnetdown;

inline HorizonBoot &boot(Ctx *ctx) { return *static_cast<HorizonBoot *>(ctx->rt); }

template<class T>
bool read_mem(const HorizonBoot &h, uint64_t addr, T &out) {
    const auto bytes = h.arena.readable_prefix(addr, sizeof(T));
    if (bytes.size() != sizeof(T)) return false;
    std::memcpy(&out, bytes.data(), sizeof(T));
    return true;
}

template<class T>
bool write_mem(HorizonBoot &h, uint64_t addr, const T &v) {
    auto dst = h.arena.writable(addr, sizeof(T));
    if (dst.size() != sizeof(T)) return false;
    std::memcpy(dst.data(), &v, sizeof(T));
    return true;
}

std::string read_cstr(const HorizonBoot &h, uint64_t addr, size_t max_len = 512) {
    if (!addr) return {};
    const auto bytes = h.arena.readable_prefix(addr, max_len);
    size_t n = 0;
    while (n < bytes.size() && bytes[n] != 0) ++n;
    return std::string(reinterpret_cast<const char *>(bytes.data()), n);
}

void set_guest_errno(Ctx *ctx, int32_t guest_err) {
    t_sk_errno = guest_err;
    auto &h = boot(ctx);
    const uint64_t fn = h.services.guest_errno_location;
    if (fn && ctx->sp) {
        Ctx sub{};
        sub.rt = ctx->rt;
        sub.sp = ctx->sp;
        sub.tpidrro_el0 = ctx->tpidrro_el0;
        call_indirect(&sub, fn);
        if (sub.x[0]) write_mem(h, sub.x[0], guest_err);
    }
}

int32_t get_guest_errno(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t fn = h.services.guest_errno_location;
    if (fn && ctx->sp) {
        Ctx sub{};
        sub.rt = ctx->rt;
        sub.sp = ctx->sp;
        sub.tpidrro_el0 = ctx->tpidrro_el0;
        call_indirect(&sub, fn);
        int32_t val = t_sk_errno;
        if (sub.x[0] && read_mem(h, sub.x[0], val)) return val;
    }
    return t_sk_errno;
}

int64_t fail_errno(Ctx *ctx, int32_t err) {
    set_guest_errno(ctx, err);
    return -1;
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

bool has_dns_suffix(std::string_view host, std::string_view suffix) {
    if (host.size() < suffix.size()) return false;
    if (!iequals(host.substr(host.size() - suffix.size()), suffix)) return false;
    return host.size() == suffix.size() || host[host.size() - suffix.size() - 1] == '.';
}

// Per-HorizonBoot socket table + guest allocator for getaddrinfo/gethostbyname.
struct LocalPacket {
    uint32_t addr = 0;
    uint16_t port = 0;
    std::vector<uint8_t> data;
};

struct FdSlot {
    enum class Kind { Free, EventFd, LocalUdp, Host };
    Kind kind = Kind::Free;
    uint64_t generation = 0;
    uint64_t count = 0;
    int32_t flags = 0;
    int32_t fdflags = 0;
    std::shared_ptr<HostSocket> host;

    // Local UDP state
    uint32_t addr = 0, peer_addr = 0;
    uint16_t port = 0, peer_port = 0;
    bool connected = false;
    bool shut_read = false;
    bool shut_write = false;
    int32_t reuse = 0;
    bool broadcast = false;
    int32_t rcvbuf = kDefaultBuf;
    int32_t sndbuf = kDefaultBuf;
    int64_t recv_timeout_ns = 0;
    int64_t send_timeout_ns = 0;
    std::deque<LocalPacket> queue;
    size_t queued_bytes = 0;
};

struct NetState {
    std::mutex mutex;
    std::condition_variable cv;
    FdSlot fds[kMaxFds]{};
    uint64_t next_gen = 1;
    uint16_t next_ephemeral = 49152;

    // Reusable guest-arena blocks for getaddrinfo / gethostbyname so we never exhaust the 64 MiB service arena.
    struct FreeBlock { uint64_t addr; uint64_t size; };
    std::vector<FreeBlock> free_blocks;
    std::unordered_map<uint64_t, uint64_t> live_blocks;
    uint64_t hostent_buf = 0;
};

NetState &net_state(HorizonBoot &h) {
    static std::mutex map_mu;
    static std::unordered_map<const HorizonBoot *, std::unique_ptr<NetState>> states;
    std::lock_guard lock(map_mu);
    auto &ptr = states[&h];
    if (!ptr) ptr = std::make_unique<NetState>();
    return *ptr;
}

uint64_t alloc_net_guest(HorizonBoot &h, NetState &ns, uint64_t size) {
    const uint64_t aligned = (size + 63ull) & ~63ull;
    std::lock_guard lock(ns.mutex);
    for (auto it = ns.free_blocks.begin(); it != ns.free_blocks.end(); ++it) {
        if (it->size >= aligned && it->size <= aligned * 4) {
            const uint64_t addr = it->addr;
            const uint64_t sz = it->size;
            ns.free_blocks.erase(it);
            ns.live_blocks[addr] = sz;
            auto dst = h.arena.writable(addr, static_cast<size_t>(size));
            if (!dst.empty()) std::fill(dst.begin(), dst.end(), uint8_t{0});
            return addr;
        }
    }
    uint64_t addr = 0;
    {
        std::lock_guard svc_lock(h.services.mutex);
        addr = h.services.alloc_guest(h, aligned, 16);
    }
    ns.live_blocks[addr] = aligned;
    return addr;
}

void free_net_guest(NetState &ns, uint64_t addr) {
    if (!addr) return;
    std::lock_guard lock(ns.mutex);
    const auto it = ns.live_blocks.find(addr);
    if (it == ns.live_blocks.end()) return;
    ns.free_blocks.push_back({it->first, it->second});
    ns.live_blocks.erase(it);
}

// ============================================================================
// Host IPv4 config (NIFM)
// ============================================================================
struct HostIpConfig {
    uint32_t ip = 0;
    uint32_t mask = 0;
    uint32_t gateway = 0;
    uint32_t dns1 = 0;
    uint32_t dns2 = 0;
};

std::string configured_lan_interface() {
    const char *v = std::getenv("DM_LAN_INTERFACE");
    if (!v || !*v) v = std::getenv("INKYPAINT_LAN_INTERFACE");
    if (!v || !*v) return {};
    std::string s(v);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s == "auto" || s == "Auto") return {};
    return s;
}

bool is_virtual_lan_name(std::string_view name) {
    auto low = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    std::string s;
    s.reserve(name.size());
    for (char c : name) s.push_back(low(c));
    return s.find("zerotier") != std::string::npos || s.find("hamachi") != std::string::npos ||
           s.find("radmin") != std::string::npos || s.starts_with("zt") ||
           s.starts_with("feth") || s.starts_with("ham");
}

bool matches_lan_filter(std::string_view filter, std::string_view name, std::string_view desc, uint32_t ip_net) {
    if (filter.empty() || filter == "all") return false;
    if (filter == "virtual") return is_virtual_lan_name(name) || (!desc.empty() && is_virtual_lan_name(desc));
    auto eq_ci = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        return true;
    };
    if (eq_ci(filter, name) || (!desc.empty() && eq_ci(filter, desc))) return true;
    char ip_buf[32]{};
    const uint8_t *b = reinterpret_cast<const uint8_t *>(&ip_net);
    std::snprintf(ip_buf, sizeof(ip_buf), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return filter == ip_buf;
}

HostIpConfig query_host_ip_config_raw(bool allow_lan_filter) {
    HostIpConfig cfg{};
    ensure_winsock();
    const std::string lan_filter = allow_lan_filter ? configured_lan_interface() : std::string{};
#ifdef _WIN32
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    DWORD ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr,
                                     reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr,
                                   reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &buf_len);
    }
    if (ret != NO_ERROR) return cfg;

    auto extract = [](const IP_ADAPTER_ADDRESSES *a) -> HostIpConfig {
        HostIpConfig c{};
        for (const auto *u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                const auto *sin = reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr);
                if (sin->sin_addr.s_addr != 0) {
                    c.ip = sin->sin_addr.s_addr;
                    const uint8_t plen = u->OnLinkPrefixLength;
                    const uint32_t host_mask = (plen == 0) ? 0u : (plen >= 32 ? 0xffffffffu : (~0u << (32 - plen)));
                    c.mask = htonl(host_mask);
                    break;
                }
            }
        }
        for (const auto *g = a->FirstGatewayAddress; g; g = g->Next) {
            if (g->Address.lpSockaddr && g->Address.lpSockaddr->sa_family == AF_INET) {
                const auto *sin = reinterpret_cast<const sockaddr_in *>(g->Address.lpSockaddr);
                if (sin->sin_addr.s_addr != 0) { c.gateway = sin->sin_addr.s_addr; break; }
            }
        }
        int dns_n = 0;
        for (const auto *d = a->FirstDnsServerAddress; d && dns_n < 2; d = d->Next) {
            if (d->Address.lpSockaddr && d->Address.lpSockaddr->sa_family == AF_INET) {
                const auto *sin = reinterpret_cast<const sockaddr_in *>(d->Address.lpSockaddr);
                if (sin->sin_addr.s_addr != 0) {
                    if (dns_n == 0) c.dns1 = sin->sin_addr.s_addr;
                    else c.dns2 = sin->sin_addr.s_addr;
                    ++dns_n;
                }
            }
        }
        return c;
    };

    HostIpConfig preferred{};
    HostIpConfig fallback{};
    for (const auto *a = reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        HostIpConfig cand = extract(a);
        if (!cand.ip) continue;
        if (!lan_filter.empty()) {
            char friendly[256]{}, desc[256]{};
            if (a->FriendlyName)
                WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, friendly, sizeof(friendly), nullptr, nullptr);
            if (a->Description)
                WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, desc, sizeof(desc), nullptr, nullptr);
            const std::string_view aname = a->AdapterName ? std::string_view(a->AdapterName) : std::string_view{};
            if (matches_lan_filter(lan_filter, friendly, desc, cand.ip) ||
                matches_lan_filter(lan_filter, aname, {}, cand.ip)) {
                return cand;
            }
        }
        if (cand.gateway && !preferred.ip) preferred = cand;
        if (!fallback.ip) fallback = cand;
    }
    return preferred.ip ? preferred : fallback;
#else
    std::string default_iface;
    {
        std::ifstream route("/proc/net/route");
        std::string line;
        std::getline(route, line); // header
        while (std::getline(route, line)) {
            std::istringstream ss(line);
            std::string iface, dest_hex, gw_hex, flags_hex;
            if (!(ss >> iface >> dest_hex >> gw_hex >> flags_hex)) continue;
            const unsigned long dest = std::strtoul(dest_hex.c_str(), nullptr, 16);
            const unsigned long flags = std::strtoul(flags_hex.c_str(), nullptr, 16);
            if (dest == 0 && (flags & 1ul)) {
                default_iface = iface;
                cfg.gateway = static_cast<uint32_t>(std::strtoul(gw_hex.c_str(), nullptr, 16));
                break;
            }
        }
    }
    {
        std::ifstream resolv("/etc/resolv.conf");
        std::string line;
        int dns_n = 0;
        while (dns_n < 2 && std::getline(resolv, line)) {
            std::istringstream ss(line);
            std::string key, addr;
            if (!(ss >> key >> addr) || key != "nameserver") continue;
            in_addr in{};
            if (inet_pton(AF_INET, addr.c_str(), &in) == 1 && in.s_addr != 0) {
                if (dns_n == 0) cfg.dns1 = in.s_addr;
                else cfg.dns2 = in.s_addr;
                ++dns_n;
            }
        }
    }
    struct ifaddrs *ifas = nullptr;
    if (getifaddrs(&ifas) != 0 || !ifas) return cfg;
    HostIpConfig fallback = cfg;
    for (const auto *it = ifas; it; it = it->ifa_next) {
        if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
        if ((it->ifa_flags & (IFF_UP | IFF_RUNNING | IFF_LOOPBACK)) != (IFF_UP | IFF_RUNNING)) continue;
        const auto *sin = reinterpret_cast<const sockaddr_in *>(it->ifa_addr);
        if (sin->sin_addr.s_addr == 0) continue;
        const uint32_t ip = sin->sin_addr.s_addr;
        const uint32_t mask = (it->ifa_netmask && it->ifa_netmask->sa_family == AF_INET)
            ? reinterpret_cast<const sockaddr_in *>(it->ifa_netmask)->sin_addr.s_addr
            : 0u;
        if (!lan_filter.empty() && it->ifa_name && matches_lan_filter(lan_filter, it->ifa_name, {}, ip)) {
            cfg.ip = ip;
            cfg.mask = mask;
            freeifaddrs(ifas);
            return cfg;
        }
        if (!default_iface.empty() && it->ifa_name && default_iface == it->ifa_name) {
            cfg.ip = ip;
            cfg.mask = mask;
        }
        if (!fallback.ip) {
            fallback.ip = ip;
            fallback.mask = mask;
        }
    }
    freeifaddrs(ifas);
    return cfg.ip ? cfg : fallback;
#endif
}

HostIpConfig query_host_ip_config(const HorizonBoot &h) {
    if (!grid0_host_net_enabled(h)) return HostIpConfig{};
    return query_host_ip_config_raw(true);
}

// ============================================================================
// Horizon sockaddr_in <-> Host sockaddr_in translation
// ============================================================================
bool guest_to_host_sockaddr(const HorizonBoot &h, uint64_t addr, uint32_t len, sockaddr_in &out, bool allow_unspec) {
    if (!addr || len < 16) return false;
    const auto b = h.arena.readable_prefix(addr, 16);
    if (b.size() < 16) return false;
    if (b[0] != 0 && b[0] != 16) return false;
    const uint8_t fam = b[1];
    if (fam != AF_INET && !(allow_unspec && fam == AF_UNSPEC)) return false;
    std::memset(&out, 0, sizeof(out));
    out.sin_family = fam;
    std::memcpy(&out.sin_port, b.data() + 2, 2);
    std::memcpy(&out.sin_addr, b.data() + 4, 4);
    return true;
}

bool host_to_guest_sockaddr(HorizonBoot &h, uint64_t addr, uint64_t len_addr, const sockaddr_in &in) {
    if (!addr) return true;
    uint32_t cap = 0;
    if (!len_addr || !read_mem(h, len_addr, cap)) return false;
    uint8_t b[16]{};
    b[0] = 16;
    b[1] = static_cast<uint8_t>(in.sin_family);
    std::memcpy(b + 2, &in.sin_port, 2);
    std::memcpy(b + 4, &in.sin_addr, 4);
    const size_t copy_n = std::min<size_t>(cap, sizeof(b));
    if (copy_n) {
        auto dst = h.arena.writable(addr, copy_n);
        if (dst.size() != copy_n) return false;
        std::memcpy(dst.data(), b, copy_n);
    }
    write_mem(h, len_addr, uint32_t{16});
    return true;
}

bool read_local_sockaddr(const HorizonBoot &h, uint64_t addr, uint32_t len, uint32_t &ip_host, uint16_t &port_host, int32_t &err) {
    if (!addr || len < 16) { err = SkEinval; return false; }
    const auto b = h.arena.readable_prefix(addr, 16);
    if (b.size() < 16 || b[1] != 2 || (b[0] && b[0] != 16)) { err = SkEinval; return false; }
    port_host = static_cast<uint16_t>((uint32_t(b[2]) << 8) | b[3]);
    ip_host = (uint32_t(b[4]) << 24) | (uint32_t(b[5]) << 16) | (uint32_t(b[6]) << 8) | b[7];
    if (ip_host && (ip_host >> 24) != 127) { err = SkEnetdown; return false; }
    return true;
}

void write_local_sockaddr(HorizonBoot &h, uint64_t addr, uint64_t len_addr, uint32_t ip_host, uint16_t port_host) {
    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port_host);
    sin.sin_addr.s_addr = htonl(ip_host);
    host_to_guest_sockaddr(h, addr, len_addr, sin);
}

int alloc_fd_locked(NetState &ns, FdSlot::Kind kind) {
    for (int i = 0; i < static_cast<int>(kMaxFds); ++i) {
        if (ns.fds[i].kind == FdSlot::Kind::Free) {
            ns.fds[i] = FdSlot{};
            ns.fds[i].kind = kind;
            ns.fds[i].generation = ns.next_gen++;
            return i;
        }
    }
    return -1;
}

bool valid_fd_locked(const NetState &ns, int fd) {
    return fd >= 0 && fd < static_cast<int>(kMaxFds) && ns.fds[fd].kind != FdSlot::Kind::Free;
}

std::shared_ptr<HostSocket> get_host_socket(NetState &ns, int fd, bool &is_host_out, uint64_t *gen_out = nullptr) {
    std::lock_guard lock(ns.mutex);
    if (valid_fd_locked(ns, fd) && ns.fds[fd].kind == FdSlot::Kind::Host && ns.fds[fd].host && ns.fds[fd].host->valid()) {
        is_host_out = true;
        if (gen_out) *gen_out = ns.fds[fd].generation;
        return ns.fds[fd].host;
    }
    is_host_out = false;
    return nullptr;
}

bool local_port_free_locked(const NetState &ns, int self, uint32_t addr, uint16_t port) {
    for (int i = 0; i < static_cast<int>(kMaxFds); ++i) {
        if (i == self || ns.fds[i].kind != FdSlot::Kind::LocalUdp) continue;
        if (ns.fds[i].port == port && (!addr || !ns.fds[i].addr || addr == ns.fds[i].addr)) {
            const int32_t both = ns.fds[i].reuse & ns.fds[self].reuse;
            if (!(both & 0x200) && !((both & 4) && addr != ns.fds[i].addr)) return false;
        }
    }
    return true;
}

int32_t local_bind_locked(NetState &ns, int fd, uint32_t addr, uint16_t port) {
    if (ns.fds[fd].port) return SkEinval;
    if (!port) {
        for (int tries = 0; tries < 16384; ++tries) {
            const uint16_t cand = ns.next_ephemeral;
            ns.next_ephemeral = (cand == 65535) ? 49152 : static_cast<uint16_t>(cand + 1);
            if (local_port_free_locked(ns, fd, addr, cand)) { port = cand; break; }
        }
        if (!port) return SkEaddrinuse;
    } else if (!local_port_free_locked(ns, fd, addr, port)) {
        return SkEaddrinuse;
    }
    ns.fds[fd].addr = addr;
    ns.fds[fd].port = port;
    return 0;
}

void log_nat_packet(const HorizonBoot &h, const char *action, const sockaddr_in &sin, int64_t result, int32_t err) {
    if (!grid0_online(h) || sin.sin_family != AF_INET) return;
    const unsigned port = ntohs(sin.sin_port);
    if (port != 10025 && port != 10125) return;
    static std::atomic_uint messages{0};
    if (messages.load(std::memory_order_relaxed) < 32 && messages.fetch_add(1, std::memory_order_relaxed) < 32) {
        std::fprintf(stderr, "PC GRID0+ NAT %s port %u: %lld bytes, errno %d\n",
                     action, port, static_cast<long long>(result), result < 0 ? err : 0);
    }
}

#ifdef _WIN32
short guest_poll_to_wsa(int16_t ev) {
    short out = 0;
    if (ev & (SkPollIn | SkPollRdNorm)) out |= POLLRDNORM;
    if (ev & SkPollPri) out |= POLLRDBAND;
    if (ev & (SkPollOut | SkPollWrNorm)) out |= POLLWRNORM;
    return out;
}

int16_t wsa_poll_to_guest(short rev, int16_t asked) {
    int16_t out = 0;
    if (rev & (POLLRDNORM | POLLIN)) {
        if (asked & SkPollIn) out |= SkPollIn;
        if (asked & SkPollRdNorm) out |= SkPollRdNorm;
        if (!(out & (SkPollIn | SkPollRdNorm))) out |= SkPollIn;
    }
    if (rev & POLLRDBAND) out |= SkPollPri;
    if (rev & (POLLWRNORM | POLLOUT)) out |= SkPollOut;
    if (rev & POLLERR) out |= SkPollErr;
    if (rev & POLLHUP) out |= SkPollHup;
    if (rev & POLLNVAL) out |= SkPollNval;
    return out;
}
#else
short guest_poll_to_posix(int16_t ev) {
    short out = 0;
    if (ev & SkPollIn) out |= POLLIN;
    if (ev & SkPollRdNorm) out |= POLLRDNORM;
    if (ev & SkPollPri) out |= POLLPRI;
    if (ev & (SkPollOut | SkPollWrNorm)) out |= POLLOUT;
    return out;
}

int16_t posix_poll_to_guest(short rev, int16_t asked) {
    int16_t out = 0;
    if (rev & (POLLIN | POLLRDNORM)) {
        if (asked & SkPollIn) out |= SkPollIn;
        if (asked & SkPollRdNorm) out |= SkPollRdNorm;
        if (!(out & (SkPollIn | SkPollRdNorm))) out |= SkPollIn;
    }
    if (rev & POLLPRI) out |= SkPollPri;
    if (rev & POLLOUT) out |= SkPollOut;
    if (rev & POLLERR) out |= SkPollErr;
    if (rev & POLLHUP) out |= SkPollHup;
    if (rev & POLLNVAL) out |= SkPollNval;
    return out;
}
#endif

// Horizon BSD (nn::socket) uses FreeBSD/Darwin socket option numbers, which differ completely
// from Linux SOL_SOCKET / IPPROTO_IP / IPPROTO_TCP values (e.g. BSD SO_ERROR=0x1007 vs Linux 4,
// BSD SO_KEEPALIVE=0x0008 vs Linux SO_RCVBUF=8). Always translate explicitly.
bool translate_guest_sockopt(int level, int opt, int &host_level, int &host_opt) {
    if (level == 0xffff) {
        host_level = SOL_SOCKET;
        switch (opt) {
        case 0x0001: host_opt = SO_DEBUG; return true;
        case 0x0002: host_opt = SO_ACCEPTCONN; return true;
        case 0x0004: host_opt = SO_REUSEADDR; return true;
        case 0x0008: host_opt = SO_KEEPALIVE; return true;
        case 0x0010: host_opt = SO_DONTROUTE; return true;
        case 0x0020: host_opt = SO_BROADCAST; return true;
        case 0x0080: host_opt = SO_LINGER; return true;
        case 0x0100: host_opt = SO_OOBINLINE; return true;
        case 0x0200:
#if defined(_WIN32) || !defined(SO_REUSEPORT)
            host_opt = SO_REUSEADDR;
#else
            host_opt = SO_REUSEPORT;
#endif
            return true;
        case 0x1001: host_opt = SO_SNDBUF; return true;
        case 0x1002: host_opt = SO_RCVBUF; return true;
        case 0x1003: host_opt = SO_SNDLOWAT; return true;
        case 0x1004: host_opt = SO_RCVLOWAT; return true;
        case 0x1005: host_opt = SO_SNDTIMEO; return true;
        case 0x1006: host_opt = SO_RCVTIMEO; return true;
        case 0x1007: host_opt = SO_ERROR; return true;
        case 0x1008: host_opt = SO_TYPE; return true;
        default: return false;
        }
    }
    if (level == 0) {
        host_level = IPPROTO_IP;
        switch (opt) {
        case 1: host_opt = IP_OPTIONS; return true;
        case 2: host_opt = IP_HDRINCL; return true;
        case 3: host_opt = IP_TOS; return true;
        case 4: host_opt = IP_TTL; return true;
        case 9: host_opt = IP_MULTICAST_IF; return true;
        case 10: host_opt = IP_MULTICAST_TTL; return true;
        case 11: host_opt = IP_MULTICAST_LOOP; return true;
        case 12: host_opt = IP_ADD_MEMBERSHIP; return true;
        case 13: host_opt = IP_DROP_MEMBERSHIP; return true;
#ifdef IP_PKTINFO
        case 26: host_opt = IP_PKTINFO; return true;
#endif
        default: return false;
        }
    }
    if (level == 6) {
        host_level = IPPROTO_TCP;
        switch (opt) {
        case 1: host_opt = TCP_NODELAY; return true;
#ifdef TCP_MAXSEG
        case 2: host_opt = TCP_MAXSEG; return true;
#endif
#if defined(TCP_KEEPIDLE)
        case 0x10:
        case 0x100: host_opt = TCP_KEEPIDLE; return true;
#elif defined(TCP_KEEPALIVE)
        case 0x10:
        case 0x100: host_opt = TCP_KEEPALIVE; return true;
#endif
#ifdef TCP_KEEPINTVL
        case 0x200: host_opt = TCP_KEEPINTVL; return true;
#endif
#ifdef TCP_KEEPCNT
        case 0x400: host_opt = TCP_KEEPCNT; return true;
#endif
        default: return false;
        }
    }
    return false;
}

// ============================================================================
// NIFM overrides
// ============================================================================
void nifm_submit(Ctx *ctx) { boot(ctx).services.nifm_hold.store(1, std::memory_order_relaxed); }
void nifm_cancel(Ctx *ctx) { boot(ctx).services.nifm_hold.store(0, std::memory_order_relaxed); }
void nifm_on_hold(Ctx *ctx) {
    auto &hold = boot(ctx).services.nifm_hold;
    int h = hold.load(std::memory_order_relaxed);
    while (h > 0 && !hold.compare_exchange_weak(h, h - 1, std::memory_order_relaxed)) {}
    ctx->x[0] = h > 0 ? 1u : 0u;
}
void nifm_available(Ctx *ctx) {
    auto &h = boot(ctx);
    const bool available = query_host_ip_config(h).ip != 0;
    static std::atomic_flag logged;
    if (grid0_online(h) && !logged.test_and_set(std::memory_order_relaxed))
        std::fprintf(stderr, "PC GRID0+ guest network %s\n", available ? "available" : "has no IPv4 adapter");
    ctx->x[0] = available ? 1u : 0u;
}
void nifm_get_ip(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!ctx->x[0]) { ctx->x[0] = ResFail; return; }
    const uint32_t ip = query_host_ip_config(h).ip;
    write_mem(h, ctx->x[0], ip);
    ctx->x[0] = ip ? ResOk : ResFail;
}
void nifm_get_ip_config(Ctx *ctx) {
    auto &h = boot(ctx);
    const HostIpConfig cfg = query_host_ip_config(h);
    const uint32_t vals[5] = {cfg.ip, cfg.mask, cfg.gateway, cfg.dns1, cfg.dns2};
    for (int i = 0; i < 5; ++i) {
        if (ctx->x[i]) write_mem(h, ctx->x[i], cfg.ip ? vals[i] : 0u);
    }
    ctx->x[0] = cfg.ip ? ResOk : ResFail;
}
void nifm_get_proxy(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!grid0_host_net_enabled(h) || !ctx->x[0]) { ctx->x[0] = ResFail; return; }
    auto dst = h.arena.writable(ctx->x[0], 0xaa);
    if (dst.size() != 0xaa) { ctx->x[0] = ResFail; return; }
    std::fill(dst.begin(), dst.end(), uint8_t{0});
    ctx->x[0] = ResOk;
}

// ============================================================================
// Socket overrides
// ============================================================================
void sk_get_errno_fn(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(static_cast<uint32_t>(get_guest_errno(ctx))); }
void sk_set_errno_fn(Ctx *ctx) { set_guest_errno(ctx, static_cast<int32_t>(ctx->x[0])); }
void sk_ret_ok(Ctx *ctx) { ctx->x[0] = ResOk; }
void sk_ret_void(Ctx *) {}
void sk_fail_enetdown(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnetdown)); }

void sk_socket_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int family = static_cast<int>(ctx->x[0]);
    const int type = static_cast<int>(ctx->x[1]);
    const int protocol = static_cast<int>(ctx->x[2]);
    const int base_type = type & ~0x30000000;

    if (family == 2 && (base_type == 1 || base_type == 2) && grid0_host_net_enabled(h)) {
        ensure_winsock();
        const int host_type = (base_type == 1) ? SOCK_STREAM : SOCK_DGRAM;
        auto hs = std::make_shared<HostSocket>();
        hs->sock_type = base_type;
#ifdef _WIN32
        hs->fd = ::socket(AF_INET, host_type, protocol);
        if (hs->fd == INVALID_SOCKET) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
#else
        hs->fd = ::socket(AF_INET, host_type, protocol);
        if (hs->fd < 0) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        fcntl(hs->fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(hs->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#endif
        if ((type & 0x20000000) && !hs->set_nonblock(true)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        std::lock_guard lock(ns.mutex);
        const int gfd = alloc_fd_locked(ns, FdSlot::Kind::Host);
        if (gfd < 0) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEmfile));
            return;
        }
        ns.fds[gfd].host = std::move(hs);
        ctx->x[0] = static_cast<uint64_t>(gfd);
        return;
    }

    if (family != 2 || type != 2 || (protocol && protocol != 17)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnetdown));
        return;
    }
    std::lock_guard lock(ns.mutex);
    const int gfd = alloc_fd_locked(ns, FdSlot::Kind::LocalUdp);
    if (gfd < 0) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEmfile));
        return;
    }
    ctx->x[0] = static_cast<uint64_t>(gfd);
}

void sk_close_fn(Ctx *ctx) {
    auto &ns = net_state(boot(ctx));
    const int fd = static_cast<int>(ctx->x[0]);
    std::shared_ptr<HostSocket> to_close;
    {
        std::lock_guard lock(ns.mutex);
        if (!valid_fd_locked(ns, fd)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
            return;
        }
        if (ns.fds[fd].kind == FdSlot::Kind::Host) to_close = std::move(ns.fds[fd].host);
        ns.fds[fd] = FdSlot{};
        ns.cv.notify_all();
    }
    if (to_close) to_close->shutdown_and_close();
    ctx->x[0] = 0;
}

void sk_eventfd_fn(Ctx *ctx) {
    auto &ns = net_state(boot(ctx));
    std::lock_guard lock(ns.mutex);
    const int fd = alloc_fd_locked(ns, FdSlot::Kind::EventFd);
    if (fd < 0) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEmfile));
        return;
    }
    ns.fds[fd].count = ctx->x[0];
    ns.fds[fd].flags = static_cast<int32_t>(ctx->x[1]);
    ctx->x[0] = static_cast<uint64_t>(fd);
}

int efd_read_impl(Ctx *ctx, int fd, uint64_t &out_val) {
    auto &ns = net_state(boot(ctx));
    std::unique_lock lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::EventFd) {
        set_guest_errno(ctx, SkEbadf);
        return -1;
    }
    const uint64_t gen = ns.fds[fd].generation;
    for (;;) {
        if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::EventFd || ns.fds[fd].generation != gen) {
            set_guest_errno(ctx, SkEbadf);
            return -1;
        }
        auto &slot = ns.fds[fd];
        if (slot.count > 0) {
            if (slot.flags & 1) { out_val = 1; slot.count -= 1; }
            else { out_val = slot.count; slot.count = 0; }
            return 0;
        }
        if (slot.flags & 6) {
            set_guest_errno(ctx, SkEagain);
            return -1;
        }
        ns.cv.wait_for(lock, std::chrono::milliseconds(50));
    }
}

int efd_write_impl(Ctx *ctx, int fd, uint64_t v) {
    auto &ns = net_state(boot(ctx));
    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::EventFd) {
        set_guest_errno(ctx, SkEbadf);
        return -1;
    }
    ns.fds[fd].count += v;
    ns.cv.notify_all();
    return 0;
}

void sk_eventfd_read_fn(Ctx *ctx) {
    uint64_t v = 0;
    const int r = efd_read_impl(ctx, static_cast<int>(ctx->x[0]), v);
    if (r == 0 && ctx->x[1]) write_mem(boot(ctx), ctx->x[1], v);
    ctx->x[0] = static_cast<uint64_t>(static_cast<int64_t>(r));
}

void sk_eventfd_write_fn(Ctx *ctx) {
    const int r = efd_write_impl(ctx, static_cast<int>(ctx->x[0]), ctx->x[1]);
    ctx->x[0] = static_cast<uint64_t>(static_cast<int64_t>(r));
}

void sk_bind_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t addr = ctx->x[1];
    const uint32_t len = static_cast<uint32_t>(ctx->x[2]);

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        sockaddr_in sin{};
        if (!guest_to_host_sockaddr(h, addr, len, sin, false)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
        const int r = ::bind(hs->fd, reinterpret_cast<const sockaddr *>(&sin), sizeof(sin));
        if (r != 0) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        ctx->x[0] = 0;
        return;
    }

    uint32_t ip = 0; uint16_t port = 0; int32_t err = 0;
    if (!read_local_sockaddr(h, addr, len, ip, port, err)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, err));
        return;
    }
    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    const int32_t berr = local_bind_locked(ns, fd, ip, port);
    ctx->x[0] = berr ? static_cast<uint64_t>(fail_errno(ctx, berr)) : 0;
}

void sk_connect_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t addr = ctx->x[1];
    const uint32_t len = static_cast<uint32_t>(ctx->x[2]);

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        sockaddr_in sin{};
        if (!guest_to_host_sockaddr(h, addr, len, sin, true)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
        const int r = ::connect(hs->fd, reinterpret_cast<const sockaddr *>(&sin), sizeof(sin));
        // Before anything else: on Windows a successful socket call, inet_ntoa in the trace too, clears the error, and
        // the game then took a connect in progress for a failure.
        const int32_t e = r == 0 ? 0 : last_host_errno(true);
        if (grid0_net_trace())
            std::fprintf(stderr, "[net] connect fd=%d %s:%u -> %d\n", fd, inet_ntoa(sin.sin_addr), ntohs(sin.sin_port), int(e));
        if (r != 0) {
            if (e != SkEinprogress && e != SkEagain && e != SkEalready && e != SkEisconn) {
                char addr_text[32];
                std::snprintf(addr_text, sizeof addr_text, "%s:%u", inet_ntoa(sin.sin_addr), ntohs(sin.sin_port));
                grid0_log_refused_host("connect failed (errno) to", addr_text);
            }
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, e));
            return;
        }
        ctx->x[0] = 0;
        return;
    }

    bool disconnect = false;
    if (addr && len >= 2) {
        const auto b = h.arena.readable_prefix(addr, 2);
        if (b.size() >= 2 && b[1] == 0) disconnect = true;
    }
    uint32_t ip = 0; uint16_t port = 0; int32_t err = 0;
    if (!disconnect) {
        if (!read_local_sockaddr(h, addr, len, ip, port, err)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, err));
            return;
        }
        if (!port) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
    }
    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    if (!ns.fds[fd].port) {
        const int32_t berr = local_bind_locked(ns, fd, 0, 0);
        if (berr) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, berr)); return; }
    }
    ns.fds[fd].connected = !disconnect;
    ns.fds[fd].peer_addr = ip ? ip : 0x7f000001u;
    ns.fds[fd].peer_port = port;
    ctx->x[0] = 0;
}

template<bool IsPeer>
void sk_name_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t addr = ctx->x[1];
    const uint64_t len_addr = ctx->x[2];
    if (!addr || !len_addr) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        sockaddr_in sin{};
        socklen_t slen = sizeof(sin);
        const int r = IsPeer ? ::getpeername(hs->fd, reinterpret_cast<sockaddr *>(&sin), &slen)
                             : ::getsockname(hs->fd, reinterpret_cast<sockaddr *>(&sin), &slen);
        if (r != 0) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        if (!host_to_guest_sockaddr(h, addr, len_addr, sin)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
        ctx->x[0] = 0;
        return;
    }

    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    if (IsPeer && !ns.fds[fd].connected) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnotconn));
        return;
    }
    write_local_sockaddr(h, addr, len_addr,
                         IsPeer ? ns.fds[fd].peer_addr : ns.fds[fd].addr,
                         IsPeer ? ns.fds[fd].peer_port : ns.fds[fd].port);
    ctx->x[0] = 0;
}

void sk_shutdown_fn(Ctx *ctx) {
    auto &ns = net_state(boot(ctx));
    const int fd = static_cast<int>(ctx->x[0]);
    const int how = static_cast<int>(ctx->x[1]);
    if (how < 0 || how > 2) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
#ifdef _WIN32
        const int whow = how == 0 ? SD_RECEIVE : how == 1 ? SD_SEND : SD_BOTH;
#else
        const int whow = how == 0 ? SHUT_RD : how == 1 ? SHUT_WR : SHUT_RDWR;
#endif
        const int r = ::shutdown(hs->fd, whow);
        ctx->x[0] = r != 0 ? static_cast<uint64_t>(fail_errno(ctx, last_host_errno())) : 0;
        return;
    }

    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    if (!ns.fds[fd].connected) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnotconn)); return; }
    if (how != 1) ns.fds[fd].shut_read = true;
    if (how != 0) ns.fds[fd].shut_write = true;
    ns.cv.notify_all();
    ctx->x[0] = 0;
}

void sk_fcntl_fn(Ctx *ctx) {
    auto &ns = net_state(boot(ctx));
    const int fd = static_cast<int>(ctx->x[0]);
    const int cmd = static_cast<int>(ctx->x[1]);
    const int val = static_cast<int>(ctx->x[2]);
    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd)) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf)); return; }
    auto &slot = ns.fds[fd];
    if (cmd == 1) { ctx->x[0] = static_cast<uint64_t>(slot.fdflags); return; }
    if (cmd == 2) { slot.fdflags = val & 1; ctx->x[0] = 0; return; }
    if (slot.kind == FdSlot::Kind::Host && slot.host) {
        if (cmd == 3) {
            ctx->x[0] = slot.host->nonblock.load(std::memory_order_relaxed) ? SkNonblock : 0;
            return;
        }
        if (cmd == 4) {
            const bool nb = (val & (SkNonblock | SkNonblockBsd)) != 0;
            ctx->x[0] = slot.host->set_nonblock(nb) ? 0 : static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }
    if (cmd == 3) {
        ctx->x[0] = slot.kind == FdSlot::Kind::EventFd ? ((slot.flags & 6) ? SkNonblock : 0) : slot.flags;
        return;
    }
    if (cmd == 4) {
        if (slot.kind == FdSlot::Kind::EventFd)
            slot.flags = (slot.flags & ~6) | ((val & (SkNonblock | SkNonblockBsd)) ? 2 : 0);
        else
            slot.flags = (val & (SkNonblock | SkNonblockBsd)) ? SkNonblock : 0;
        ctx->x[0] = 0;
        return;
    }
    ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
}

void sk_setopt_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const int level = static_cast<int>(ctx->x[1]);
    const int opt = static_cast<int>(ctx->x[2]);
    const uint64_t val_addr = ctx->x[3];
    const uint32_t size = static_cast<uint32_t>(ctx->x[4]);
    if (!val_addr) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        const auto bytes = h.arena.readable_prefix(val_addr, size);
        if (bytes.size() < size) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEfault)); return; }
        if (level == 0xffff && opt == 0x1016) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt));
            return;
        }
        if (level == 0xffff && (opt == 0x1005 || opt == 0x1006)) {
            if (size < 16) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
            int64_t tv[2]{};
            std::memcpy(tv, bytes.data(), 16);
            if (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000) {
                ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
                return;
            }
#ifdef _WIN32
            const int wopt = (opt == 0x1005) ? SO_SNDTIMEO : SO_RCVTIMEO;
            const uint64_t ms64 = static_cast<uint64_t>(tv[0]) * 1000ull + static_cast<uint64_t>(tv[1]) / 1000ull;
            const DWORD ms = static_cast<DWORD>(std::min<uint64_t>(ms64, 0x7fffffffu));
            const int r = ::setsockopt(hs->fd, SOL_SOCKET, wopt, reinterpret_cast<const char *>(&ms), sizeof(ms));
#else
            struct timeval native{tv[0], static_cast<suseconds_t>(tv[1])};
            const int nopt = (opt == 0x1005) ? SO_SNDTIMEO : SO_RCVTIMEO;
            const int r = ::setsockopt(hs->fd, SOL_SOCKET, nopt, &native, sizeof(native));
#endif
            ctx->x[0] = r != 0 ? static_cast<uint64_t>(fail_errno(ctx, last_host_errno())) : 0;
            return;
        }
        if (level == 0xffff && (opt == 0x0800 || opt == 0x1022)) {
            // SO_NOSIGPIPE: no-op on Windows (no SIGPIPE) and Linux (SIGPIPE ignored + MSG_NOSIGNAL).
#if defined(SO_NOSIGPIPE) && !defined(_WIN32)
            const int r = ::setsockopt(hs->fd, SOL_SOCKET, SO_NOSIGPIPE, bytes.data(), size);
            ctx->x[0] = r != 0 ? static_cast<uint64_t>(fail_errno(ctx, last_host_errno())) : 0;
#else
            ctx->x[0] = 0;
#endif
            return;
        }
#ifdef _WIN32
        if (level == 0xffff && opt == 0x0080) {
            // Horizon/BSD struct linger is {int32_t, int32_t} (8 bytes); Winsock2 is {u_short, u_short} (4 bytes).
            if (size < 8) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
            int32_t gl[2]{};
            std::memcpy(gl, bytes.data(), 8);
            struct linger wl{};
            wl.l_onoff = static_cast<u_short>(gl[0] ? 1 : 0);
            wl.l_linger = static_cast<u_short>(std::clamp<int32_t>(gl[1], 0, 65535));
            const int r = ::setsockopt(hs->fd, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char *>(&wl), sizeof(wl));
            ctx->x[0] = r != 0 ? static_cast<uint64_t>(fail_errno(ctx, last_host_errno())) : 0;
            return;
        }
#endif
        int nlevel = 0, nopt = 0;
        if (!translate_guest_sockopt(level, opt, nlevel, nopt)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt));
            return;
        }
#ifdef _WIN32
        const int r = ::setsockopt(hs->fd, nlevel, nopt, reinterpret_cast<const char *>(bytes.data()), static_cast<int>(size));
#else
        const int r = ::setsockopt(hs->fd, nlevel, nopt, bytes.data(), size);
#endif
        ctx->x[0] = r != 0 ? static_cast<uint64_t>(fail_errno(ctx, last_host_errno())) : 0;
        return;
    }

    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    auto &slot = ns.fds[fd];
    if (level == 0xffff && (opt == 0x1005 || opt == 0x1006) && size >= 16) {
        int64_t tv[2]{};
        if (!read_mem(h, val_addr, tv) || tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
        const int64_t ns_val = tv[0] * 1000000000ll + tv[1] * 1000ll;
        if (opt == 0x1006) slot.recv_timeout_ns = ns_val; else slot.send_timeout_ns = ns_val;
        ctx->x[0] = 0;
        return;
    }
    if (level == 0xffff && size >= 4) {
        int32_t v = 0;
        read_mem(h, val_addr, v);
        if (opt == 4 || opt == 0x200) { slot.reuse = v ? (slot.reuse | opt) : (slot.reuse & ~opt); ctx->x[0] = 0; return; }
        if (opt == 0x20) { slot.broadcast = v != 0; ctx->x[0] = 0; return; }
        if (opt == 0x1001 || opt == 0x1002) {
            if (v <= 0) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
            v = std::min<int32_t>(v, static_cast<int32_t>(kQueueMaxBytes));
            if (opt == 0x1001) slot.sndbuf = v; else slot.rcvbuf = v;
            ctx->x[0] = 0;
            return;
        }
    }
    ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt));
}

void sk_getopt_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const int level = static_cast<int>(ctx->x[1]);
    const int opt = static_cast<int>(ctx->x[2]);
    const uint64_t val_addr = ctx->x[3];
    const uint64_t size_addr = ctx->x[4];
    uint32_t size = 0;
    if (!val_addr || !size_addr || !read_mem(h, size_addr, size)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        if (level == 0xffff && opt == 0x1016 && size >= 4) {
            const int32_t proto = (hs->sock_type == 1) ? IPPROTO_TCP : IPPROTO_UDP;
            write_mem(h, val_addr, proto);
            write_mem(h, size_addr, uint32_t{4});
            ctx->x[0] = 0;
            return;
        }
        if (level == 0xffff && (opt == 0x1005 || opt == 0x1006)) {
            if (size < 16) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
#ifdef _WIN32
            const int wopt = (opt == 0x1005) ? SO_SNDTIMEO : SO_RCVTIMEO;
            DWORD ms = 0;
            int wlen = sizeof(ms);
            if (::getsockopt(hs->fd, SOL_SOCKET, wopt, reinterpret_cast<char *>(&ms), &wlen) != 0) {
                ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
                return;
            }
            const int64_t tv[2] = {static_cast<int64_t>(ms / 1000u), static_cast<int64_t>((ms % 1000u) * 1000u)};
#else
            struct timeval native{};
            socklen_t nlen = sizeof(native);
            const int nopt = (opt == 0x1005) ? SO_SNDTIMEO : SO_RCVTIMEO;
            if (::getsockopt(hs->fd, SOL_SOCKET, nopt, &native, &nlen) != 0) {
                ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
                return;
            }
            const int64_t tv[2] = {static_cast<int64_t>(native.tv_sec), static_cast<int64_t>(native.tv_usec)};
#endif
            write_mem(h, val_addr, tv);
            write_mem(h, size_addr, uint32_t{16});
            ctx->x[0] = 0;
            return;
        }
        if (level == 0xffff && (opt == 0x0800 || opt == 0x1022)) {
            if (size < 4) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
#if defined(SO_NOSIGPIPE) && !defined(_WIN32)
            int32_t v = 0;
            socklen_t vlen = sizeof(v);
            if (::getsockopt(hs->fd, SOL_SOCKET, SO_NOSIGPIPE, &v, &vlen) != 0) {
                ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
                return;
            }
            write_mem(h, val_addr, v);
#else
            write_mem(h, val_addr, int32_t{1});
#endif
            write_mem(h, size_addr, uint32_t{4});
            ctx->x[0] = 0;
            return;
        }
#ifdef _WIN32
        if (level == 0xffff && opt == 0x0080) {
            if (size < 8) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
            struct linger wl{};
            int wlen = sizeof(wl);
            if (::getsockopt(hs->fd, SOL_SOCKET, SO_LINGER, reinterpret_cast<char *>(&wl), &wlen) != 0) {
                ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
                return;
            }
            const int32_t gl[2] = {static_cast<int32_t>(wl.l_onoff), static_cast<int32_t>(wl.l_linger)};
            write_mem(h, val_addr, gl);
            write_mem(h, size_addr, uint32_t{8});
            ctx->x[0] = 0;
            return;
        }
#endif
        int nlevel = 0, nopt = 0;
        if (!translate_guest_sockopt(level, opt, nlevel, nopt)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt));
            return;
        }
        std::vector<uint8_t> tmp(size);
        socklen_t slen = size;
#ifdef _WIN32
        const int r = ::getsockopt(hs->fd, nlevel, nopt, reinterpret_cast<char *>(tmp.data()), &slen);
#else
        const int r = ::getsockopt(hs->fd, nlevel, nopt, tmp.data(), &slen);
#endif
        if (r != 0) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, last_host_errno()));
            return;
        }
        if (level == 0xffff && opt == 0x1007 && slen == 4) {
            int32_t pending = 0;
            std::memcpy(&pending, tmp.data(), 4);
#ifdef _WIN32
            pending = wsa_to_guest_errno(pending);
#else
            pending = posix_to_guest_errno(pending);
#endif
            std::memcpy(tmp.data(), &pending, 4);
        }
        if (slen) {
            auto dst = h.arena.writable(val_addr, slen);
            if (dst.size() == slen) std::memcpy(dst.data(), tmp.data(), slen);
        }
        write_mem(h, size_addr, static_cast<uint32_t>(slen));
        ctx->x[0] = 0;
        return;
    }

    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf));
        return;
    }
    auto &slot = ns.fds[fd];
    if (level != 0xffff) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt)); return; }
    if ((opt == 0x1005 || opt == 0x1006) && size >= 16) {
        const int64_t ns_val = (opt == 0x1006) ? slot.recv_timeout_ns : slot.send_timeout_ns;
        const int64_t tv[2] = {ns_val / 1000000000ll, (ns_val % 1000000000ll) / 1000ll};
        write_mem(h, val_addr, tv);
        write_mem(h, size_addr, uint32_t{16});
        ctx->x[0] = 0;
        return;
    }
    if (size < 4) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
    int32_t v = 0;
    if (opt == 0x1008) v = 2;
    else if (opt == 0x1007) v = 0;
    else if (opt == 0x1016) v = 17;
    else if (opt == 4 || opt == 0x200) v = (slot.reuse & opt) != 0 ? 1 : 0;
    else if (opt == 0x20) v = slot.broadcast ? 1 : 0;
    else if (opt == 0x1001) v = slot.sndbuf;
    else if (opt == 0x1002) v = slot.rcvbuf;
    else { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnoprotoopt)); return; }
    write_mem(h, val_addr, v);
    write_mem(h, size_addr, uint32_t{4});
    ctx->x[0] = 0;
}

int64_t sendto_impl(Ctx *ctx, int fd, uint64_t data_addr, uint64_t len, int flags, uint64_t addr, uint32_t alen) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    if (!data_addr && len) return fail_errno(ctx, SkEinval);
    if (flags & ~(SkMsgDontwait | SkMsgDontroute | SkMsgNosignal)) return fail_errno(ctx, SkEopnotsupp);

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        sockaddr_in sin{};
        if (addr && !guest_to_host_sockaddr(h, addr, alen, sin, false)) return fail_errno(ctx, SkEinval);
        const auto bytes = len ? h.arena.readable_prefix(data_addr, static_cast<size_t>(len)) : std::span<const uint8_t>{};
        if (bytes.size() < len) return fail_errno(ctx, SkEfault);
#ifdef _WIN32
        int wflags = (flags & SkMsgDontroute) ? MSG_DONTROUTE : 0;
        const bool temp_nb = (flags & SkMsgDontwait) && !hs->nonblock.load(std::memory_order_relaxed);
        if (temp_nb) hs->set_nonblock(true);
        const int r = addr ? ::sendto(hs->fd, reinterpret_cast<const char *>(bytes.data()), static_cast<int>(len),
                                      wflags, reinterpret_cast<const sockaddr *>(&sin), sizeof(sin))
                           : ::send(hs->fd, reinterpret_cast<const char *>(bytes.data()), static_cast<int>(len), wflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
        if (temp_nb) hs->set_nonblock(false);
#else
        int pflags = ((flags & SkMsgDontwait) ? MSG_DONTWAIT : 0) | ((flags & SkMsgDontroute) ? MSG_DONTROUTE : 0);
#ifdef MSG_NOSIGNAL
        pflags |= MSG_NOSIGNAL;
#endif
        const ssize_t r = addr ? ::sendto(hs->fd, bytes.data(), static_cast<size_t>(len), pflags,
                                          reinterpret_cast<const sockaddr *>(&sin), sizeof(sin))
                               : ::send(hs->fd, bytes.data(), static_cast<size_t>(len), pflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
#endif
        if (addr) log_nat_packet(h, "send", sin, r, err);
        if (r < 0) return fail_errno(ctx, err);
        return r;
    }

    if (len > kUdpMaxPayload) return fail_errno(ctx, SkEmsgsize);
    uint32_t dst_ip = 0; uint16_t dst_port = 0; int32_t aerr = 0;
    if (addr && !read_local_sockaddr(h, addr, alen, dst_ip, dst_port, aerr)) return fail_errno(ctx, aerr);
    const auto bytes = len ? h.arena.readable_prefix(data_addr, static_cast<size_t>(len)) : std::span<const uint8_t>{};
    if (bytes.size() < len) return fail_errno(ctx, SkEfault);

    std::lock_guard lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) return fail_errno(ctx, SkEbadf);
    if (ns.fds[fd].shut_write) return fail_errno(ctx, SkEpipe);
    if (!addr) {
        if (!ns.fds[fd].connected) return fail_errno(ctx, SkEdestaddrreq);
        dst_ip = ns.fds[fd].peer_addr;
        dst_port = ns.fds[fd].peer_port;
    }
    if (!dst_port) return fail_errno(ctx, SkEinval);
    if (!dst_ip) dst_ip = 0x7f000001u;
    if (!ns.fds[fd].port) {
        const int32_t berr = local_bind_locked(ns, fd, 0, 0);
        if (berr) return fail_errno(ctx, berr);
    }
    const uint32_t src_ip = ns.fds[fd].addr ? ns.fds[fd].addr : 0x7f000001u;
    const uint16_t src_port = ns.fds[fd].port;
    int target = -1, best_score = -1;
    for (int i = 0; i < static_cast<int>(kMaxFds); ++i) {
        const auto &s = ns.fds[i];
        if (s.kind != FdSlot::Kind::LocalUdp || s.shut_read || s.port != dst_port) continue;
        if (s.addr && s.addr != dst_ip) continue;
        if (s.connected && (s.peer_addr != src_ip || s.peer_port != src_port)) continue;
        const int score = (s.addr != 0 ? 1 : 0) + (s.connected ? 2 : 0);
        if (score > best_score) { target = i; best_score = score; }
    }
    if (target >= 0) {
        auto &dst = ns.fds[target];
        if (dst.queue.size() < kQueueMaxPackets && len <= static_cast<uint64_t>(dst.rcvbuf) &&
            dst.queued_bytes <= static_cast<size_t>(dst.rcvbuf) - static_cast<size_t>(len)) {
            LocalPacket pkt{src_ip, src_port, {bytes.begin(), bytes.end()}};
            dst.queued_bytes += pkt.data.size();
            dst.queue.push_back(std::move(pkt));
            ns.cv.notify_all();
        }
    }
    return static_cast<int64_t>(len);
}

int64_t recvfrom_impl(Ctx *ctx, int fd, uint64_t data_addr, uint64_t len, int flags, uint64_t addr, uint64_t alen_addr) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    if ((!data_addr && len) || (addr && !alen_addr)) return fail_errno(ctx, SkEinval);
    if (flags & ~(SkMsgDontwait | SkMsgPeek | SkMsgWaitall)) return fail_errno(ctx, SkEopnotsupp);

    bool is_host = false;
    if (auto hs = get_host_socket(ns, fd, is_host); is_host) {
        auto dst = len ? h.arena.writable(data_addr, static_cast<size_t>(len)) : std::span<uint8_t>{};
        if (dst.size() < len) return fail_errno(ctx, SkEfault);
        sockaddr_in sin{};
        socklen_t slen = sizeof(sin);
#ifdef _WIN32
        int wflags = ((flags & SkMsgPeek) ? MSG_PEEK : 0) | ((flags & SkMsgWaitall) ? MSG_WAITALL : 0);
        const bool temp_nb = (flags & SkMsgDontwait) && !hs->nonblock.load(std::memory_order_relaxed);
        if (temp_nb) hs->set_nonblock(true);
        const int r = addr ? ::recvfrom(hs->fd, reinterpret_cast<char *>(dst.data()), static_cast<int>(len),
                                        wflags, reinterpret_cast<sockaddr *>(&sin), &slen)
                           : ::recv(hs->fd, reinterpret_cast<char *>(dst.data()), static_cast<int>(len), wflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
        if (temp_nb) hs->set_nonblock(false);
#else
        int pflags = ((flags & SkMsgDontwait) ? MSG_DONTWAIT : 0) | ((flags & SkMsgPeek) ? MSG_PEEK : 0) |
                     ((flags & SkMsgWaitall) ? MSG_WAITALL : 0);
        const ssize_t r = addr ? ::recvfrom(hs->fd, dst.data(), static_cast<size_t>(len), pflags,
                                            reinterpret_cast<sockaddr *>(&sin), &slen)
                               : ::recv(hs->fd, dst.data(), static_cast<size_t>(len), pflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
#endif
        if (r >= 0 && addr) {
            log_nat_packet(h, "receive", sin, r, 0);
            host_to_guest_sockaddr(h, addr, alen_addr, sin);
        }
        if (r < 0) return fail_errno(ctx, err);
        return r;
    }

    auto dst = len ? h.arena.writable(data_addr, static_cast<size_t>(len)) : std::span<uint8_t>{};
    if (dst.size() < len) return fail_errno(ctx, SkEfault);

    std::unique_lock lock(ns.mutex);
    if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp) return fail_errno(ctx, SkEbadf);
    const uint64_t gen = ns.fds[fd].generation;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (!valid_fd_locked(ns, fd) || ns.fds[fd].kind != FdSlot::Kind::LocalUdp || ns.fds[fd].generation != gen)
            return fail_errno(ctx, SkEbadf);
        auto &slot = ns.fds[fd];
        if (!slot.queue.empty()) {
            const auto &pkt = slot.queue.front();
            const size_t copied = std::min<size_t>(static_cast<size_t>(len), pkt.data.size());
            if (copied) std::memcpy(dst.data(), pkt.data.data(), copied);
            if (addr) write_local_sockaddr(h, addr, alen_addr, pkt.addr, pkt.port);
            if (!(flags & SkMsgPeek)) {
                slot.queued_bytes -= pkt.data.size();
                slot.queue.pop_front();
            }
            return static_cast<int64_t>(copied);
        }
        if (slot.shut_read) return 0;
        if ((flags & SkMsgDontwait) || (slot.flags & SkNonblock)) return fail_errno(ctx, SkEagain);
        int64_t wait_ms = 50;
        if (slot.recv_timeout_ns > 0) {
            const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count();
            const int64_t left_ns = slot.recv_timeout_ns - elapsed_ns;
            if (left_ns <= 0) return fail_errno(ctx, SkEagain);
            wait_ms = std::max<int64_t>(1, std::min<int64_t>(50, left_ns / 1000000));
        }
        ns.cv.wait_for(lock, std::chrono::milliseconds(wait_ms));
    }
}

void sk_send_fn(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(sendto_impl(ctx, static_cast<int>(ctx->x[0]), ctx->x[1], ctx->x[2],
                                                  static_cast<int>(ctx->x[3]), 0, 0));
}
void sk_sendto_fn(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(sendto_impl(ctx, static_cast<int>(ctx->x[0]), ctx->x[1], ctx->x[2],
                                                  static_cast<int>(ctx->x[3]), ctx->x[4], static_cast<uint32_t>(ctx->x[5])));
}
void sk_recv_fn(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(recvfrom_impl(ctx, static_cast<int>(ctx->x[0]), ctx->x[1], ctx->x[2],
                                                    static_cast<int>(ctx->x[3]), 0, 0));
}
void sk_recvfrom_fn(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(recvfrom_impl(ctx, static_cast<int>(ctx->x[0]), ctx->x[1], ctx->x[2],
                                                    static_cast<int>(ctx->x[3]), ctx->x[4], ctx->x[5]));
}

void sk_read_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    bool is_efd = false;
    {
        std::lock_guard lock(ns.mutex);
        is_efd = valid_fd_locked(ns, fd) && ns.fds[fd].kind == FdSlot::Kind::EventFd;
    }
    if (!is_efd) {
        ctx->x[0] = static_cast<uint64_t>(recvfrom_impl(ctx, fd, ctx->x[1], ctx->x[2], 0, 0, 0));
        return;
    }
    if (!ctx->x[1] || ctx->x[2] < 8) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
    uint64_t v = 0;
    if (efd_read_impl(ctx, fd, v) != 0) { ctx->x[0] = static_cast<uint64_t>(-1ll); return; }
    write_mem(h, ctx->x[1], v);
    ctx->x[0] = 8;
}

void sk_write_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    bool is_efd = false;
    {
        std::lock_guard lock(ns.mutex);
        is_efd = valid_fd_locked(ns, fd) && ns.fds[fd].kind == FdSlot::Kind::EventFd;
    }
    if (!is_efd) {
        ctx->x[0] = static_cast<uint64_t>(sendto_impl(ctx, fd, ctx->x[1], ctx->x[2], 0, 0, 0));
        return;
    }
    uint64_t v = 0;
    if (!ctx->x[1] || ctx->x[2] < 8 || !read_mem(h, ctx->x[1], v)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }
    ctx->x[0] = efd_write_impl(ctx, fd, v) == 0 ? 8 : static_cast<uint64_t>(-1ll);
}

// Guest 64-bit Horizon msghdr:
// +0x00 msg_name (u64), +0x08 msg_namelen (u32), +0x10 msg_iov (u64), +0x18 msg_iovlen (u32),
// +0x20 msg_control (u64), +0x28 msg_controllen (u32), +0x2c msg_flags (i32)
struct GuestMsghdr {
    uint64_t msg_name;
    uint32_t msg_namelen;
    uint32_t pad0;
    uint64_t msg_iov;
    uint32_t msg_iovlen;
    uint32_t pad1;
    uint64_t msg_control;
    uint32_t msg_controllen;
    int32_t msg_flags;
};
struct GuestIovec {
    uint64_t base;
    uint64_t len;
};

template<bool Sending>
void sk_msg_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t msg_addr = ctx->x[1];
    const int flags = static_cast<int>(ctx->x[2]);
    GuestMsghdr msg{};
    if (!msg_addr || !read_mem(h, msg_addr, msg)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }
    if ((msg.msg_iovlen && !msg.msg_iov) || msg.msg_iovlen > 1024) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }
    const int allowed = Sending ? (SkMsgDontwait | SkMsgDontroute | SkMsgNosignal)
                                : (SkMsgDontwait | SkMsgPeek | SkMsgWaitall);
    if (msg.msg_controllen || (flags & ~allowed)) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEopnotsupp));
        return;
    }
    bool is_host = false;
    auto hs = get_host_socket(ns, fd, is_host);
    if (!is_host || !hs) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEnetdown));
        return;
    }

    std::vector<GuestIovec> iovs(msg.msg_iovlen);
    size_t total = 0;
    for (uint32_t i = 0; i < msg.msg_iovlen; ++i) {
        if (!read_mem(h, msg.msg_iov + uint64_t(i) * sizeof(GuestIovec), iovs[i])) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEfault));
            return;
        }
        total += static_cast<size_t>(iovs[i].len);
    }

    std::vector<uint8_t> linear(total);
    if constexpr (Sending) {
        size_t off = 0;
        for (const auto &v : iovs) {
            if (!v.len) continue;
            const auto src = h.arena.readable_prefix(v.base, static_cast<size_t>(v.len));
            if (src.size() < v.len) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEfault)); return; }
            std::memcpy(linear.data() + off, src.data(), src.size());
            off += src.size();
        }
        sockaddr_in sin{};
        if (msg.msg_name && !guest_to_host_sockaddr(h, msg.msg_name, msg.msg_namelen, sin, false)) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
#ifdef _WIN32
        const int wflags = (flags & SkMsgDontroute) ? MSG_DONTROUTE : 0;
        const bool temp_nb = (flags & SkMsgDontwait) && !hs->nonblock.load(std::memory_order_relaxed);
        if (temp_nb) hs->set_nonblock(true);
        const int r = msg.msg_name
            ? ::sendto(hs->fd, reinterpret_cast<const char *>(linear.data()), static_cast<int>(linear.size()),
                       wflags, reinterpret_cast<const sockaddr *>(&sin), sizeof(sin))
            : ::send(hs->fd, reinterpret_cast<const char *>(linear.data()), static_cast<int>(linear.size()), wflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
        if (temp_nb) hs->set_nonblock(false);
#else
        int pflags = ((flags & SkMsgDontwait) ? MSG_DONTWAIT : 0) | ((flags & SkMsgDontroute) ? MSG_DONTROUTE : 0);
#ifdef MSG_NOSIGNAL
        pflags |= MSG_NOSIGNAL;
#endif
        const ssize_t r = msg.msg_name
            ? ::sendto(hs->fd, linear.data(), linear.size(), pflags, reinterpret_cast<const sockaddr *>(&sin), sizeof(sin))
            : ::send(hs->fd, linear.data(), linear.size(), pflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
#endif
        ctx->x[0] = r < 0 ? static_cast<uint64_t>(fail_errno(ctx, err)) : static_cast<uint64_t>(r);
    } else {
        sockaddr_in sin{};
        socklen_t slen = sizeof(sin);
#ifdef _WIN32
        const int wflags = ((flags & SkMsgPeek) ? MSG_PEEK : 0) | ((flags & SkMsgWaitall) ? MSG_WAITALL : 0);
        const bool temp_nb = (flags & SkMsgDontwait) && !hs->nonblock.load(std::memory_order_relaxed);
        if (temp_nb) hs->set_nonblock(true);
        const int r = msg.msg_name
            ? ::recvfrom(hs->fd, reinterpret_cast<char *>(linear.data()), static_cast<int>(linear.size()),
                         wflags, reinterpret_cast<sockaddr *>(&sin), &slen)
            : ::recv(hs->fd, reinterpret_cast<char *>(linear.data()), static_cast<int>(linear.size()), wflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
        if (temp_nb) hs->set_nonblock(false);
#else
        const int pflags = ((flags & SkMsgDontwait) ? MSG_DONTWAIT : 0) | ((flags & SkMsgPeek) ? MSG_PEEK : 0) |
                           ((flags & SkMsgWaitall) ? MSG_WAITALL : 0);
        const ssize_t r = msg.msg_name
            ? ::recvfrom(hs->fd, linear.data(), linear.size(), pflags, reinterpret_cast<sockaddr *>(&sin), &slen)
            : ::recv(hs->fd, linear.data(), linear.size(), pflags);
        const int32_t err = (r < 0) ? last_host_errno() : 0;
#endif
        if (r < 0) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, err)); return; }
        size_t rem = static_cast<size_t>(r), off = 0;
        for (const auto &v : iovs) {
            if (!rem) break;
            const size_t n = std::min<size_t>(rem, static_cast<size_t>(v.len));
            if (n) {
                auto dst = h.arena.writable(v.base, n);
                if (dst.size() == n) std::memcpy(dst.data(), linear.data() + off, n);
            }
            off += n;
            rem -= n;
        }
        if (msg.msg_name && msg.msg_namelen >= 16) {
            uint8_t b[16]{};
            b[0] = 16; b[1] = static_cast<uint8_t>(sin.sin_family);
            std::memcpy(b + 2, &sin.sin_port, 2);
            std::memcpy(b + 4, &sin.sin_addr, 4);
            auto ndst = h.arena.writable(msg.msg_name, 16);
            if (ndst.size() == 16) std::memcpy(ndst.data(), b, 16);
            msg.msg_namelen = 16;
        }
        msg.msg_controllen = 0;
        msg.msg_flags = 0;
        write_mem(h, msg_addr, msg);
        ctx->x[0] = static_cast<uint64_t>(r);
    }
}

struct GuestPollFd { int32_t fd; int16_t events; int16_t revents; };

constexpr size_t kInlinePollFds = 16;

int poll_impl(Ctx *ctx, std::span<GuestPollFd> pfds, int32_t timeout_ms) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    std::array<uint64_t, kMaxFds> gens{};
    std::array<bool, kMaxFds> was_open{};
    bool any_open = false;
    bool any_host = false;

    {
        std::lock_guard lock(ns.mutex);
        for (auto &p : pfds) {
            p.revents = 0;
            if (p.fd >= 0 && p.fd < static_cast<int>(kMaxFds) && valid_fd_locked(ns, p.fd)) {
                was_open[p.fd] = true;
                gens[p.fd] = ns.fds[p.fd].generation;
                any_open = true;
                if (ns.fds[p.fd].kind == FdSlot::Kind::Host) any_host = true;
            }
        }
    }

    if (!any_open) {
        if (timeout_ms != 0) {
            const int64_t ms = timeout_ms < 0 ? 50 : std::min<int32_t>(timeout_ms, 50);
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
        return 0;
    }

    const int64_t limit_ms = timeout_ms < 0 ? 100 : timeout_ms;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);

    // Match threads commonly poll a small set of peer sockets repeatedly. Use inline
    // storage there and reuse the larger buffers across all readiness checks in this call.
#ifdef _WIN32
    using NativePollFd = WSAPOLLFD;
    const auto to_native_events = guest_poll_to_wsa;
    const auto to_guest_events = wsa_poll_to_guest;
#else
    using NativePollFd = struct pollfd;
    const auto to_native_events = guest_poll_to_posix;
    const auto to_guest_events = posix_poll_to_guest;
#endif
    struct HostCheck {
        size_t guest_index;
        std::shared_ptr<HostSocket> socket;
    };
    std::array<HostCheck, kInlinePollFds> inline_checks;
    std::array<NativePollFd, kInlinePollFds> inline_native;
    std::vector<HostCheck> large_checks;
    std::vector<NativePollFd> large_native;
    auto *checks = inline_checks.data();
    auto *native = inline_native.data();
    if (any_host && pfds.size() > kInlinePollFds) {
        large_checks.resize(pfds.size());
        large_native.resize(pfds.size());
        checks = large_checks.data();
        native = large_native.data();
    }
    for (;;) {
        int ready = 0;
        size_t host_count = 0;
        {
            std::lock_guard lock(ns.mutex);
            for (size_t i = 0; i < pfds.size(); ++i) {
                auto &p = pfds[i];
                p.revents = 0;
                if (p.fd < 0 || p.fd >= static_cast<int>(kMaxFds) || !was_open[p.fd]) continue;
                if (!valid_fd_locked(ns, p.fd) || ns.fds[p.fd].generation != gens[p.fd]) {
                    p.revents = SkPollNval;
                    ++ready;
                    continue;
                }
                const auto &s = ns.fds[p.fd];
                if (s.kind == FdSlot::Kind::Host && s.host && s.host->valid()) {
                    checks[host_count] = {i, s.host};
                    native[host_count++] = {s.host->fd, to_native_events(p.events), 0};
                } else if (s.kind == FdSlot::Kind::EventFd) {
                    if (s.count > 0) p.revents |= static_cast<int16_t>(p.events & (SkPollIn | SkPollRdNorm));
                    p.revents |= static_cast<int16_t>(p.events & (SkPollOut | SkPollWrNorm));
                    if (p.revents) ++ready;
                } else if (s.kind == FdSlot::Kind::LocalUdp) {
                    if (!s.queue.empty() || s.shut_read) p.revents |= static_cast<int16_t>(p.events & (SkPollIn | SkPollRdNorm));
                    if (!s.shut_write) p.revents |= static_cast<int16_t>(p.events & (SkPollOut | SkPollWrNorm));
                    if (p.revents) ++ready;
                }
            }
        }

        if (host_count) {
#ifdef _WIN32
            const int native_ready = ::WSAPoll(native, static_cast<ULONG>(host_count), 0);
#else
            const int native_ready = ::poll(native, host_count, 0);
#endif
            if (native_ready > 0) {
                for (size_t i = 0; i < host_count; ++i) {
                    if (!native[i].revents) continue;
                    auto &guest = pfds[checks[i].guest_index];
                    guest.revents = to_guest_events(native[i].revents, guest.events);
                    if (guest.revents) ++ready;
                }
            }
            for (size_t i = 0; i < host_count; ++i) checks[i].socket.reset();
        }

        if (ready > 0 || timeout_ms == 0) return ready;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return 0;
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int64_t step_ms = std::max<int64_t>(1, std::min<int64_t>(rem_ms, any_host ? 2 : 20));
        std::unique_lock lock(ns.mutex);
        ns.cv.wait_for(lock, std::chrono::milliseconds(step_ms));
    }
}

void sk_poll_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t pfds_addr = ctx->x[0];
    const uint64_t nfds = ctx->x[1];
    const int32_t timeout_ms = static_cast<int32_t>(ctx->x[2]);
    if ((!pfds_addr && nfds) || nfds > 1024) {
        ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
        return;
    }
    std::array<GuestPollFd, kInlinePollFds> inline_fds;
    std::vector<GuestPollFd> large_fds;
    auto *fds = inline_fds.data();
    if (nfds > inline_fds.size()) {
        large_fds.resize(static_cast<size_t>(nfds));
        fds = large_fds.data();
    }
    std::span pfds(fds, static_cast<size_t>(nfds));
    for (size_t i = 0; i < pfds.size(); ++i) {
        if (!read_mem(h, pfds_addr + i * sizeof(GuestPollFd), pfds[i])) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEfault));
            return;
        }
    }
    const int ready = poll_impl(ctx, pfds, timeout_ms);
    for (size_t i = 0; i < pfds.size(); ++i)
        write_mem(h, pfds_addr + i * sizeof(GuestPollFd), pfds[i]);
    ctx->x[0] = static_cast<uint64_t>(ready);
}

void sk_select_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    int nfds = static_cast<int>(ctx->x[0]);
    const uint64_t sets_addr[3] = {ctx->x[1], ctx->x[2], ctx->x[3]};
    const uint64_t tv_addr = ctx->x[4];
    int64_t tv[2]{};
    bool has_tv = false;
    if (tv_addr) {
        if (!read_mem(h, tv_addr, tv) || tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000) {
            ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval));
            return;
        }
        has_tv = true;
    }
    if (nfds < 0) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEinval)); return; }
    nfds = std::min(nfds, 1024);

    std::array<uint64_t, 16> sets[3]{};
    for (int k = 0; k < 3; ++k) {
        if (sets_addr[k]) {
            const size_t words = static_cast<size_t>((nfds + 63) / 64);
            for (size_t w = 0; w < words; ++w) read_mem(h, sets_addr[k] + w * 8, sets[k][w]);
        }
    }

    static constexpr int16_t kAsk[3] = {SkPollIn, SkPollOut, 0};
    std::array<GuestPollFd, kMaxFds> selected_fds;
    size_t selected_count = 0;
    for (int fd = 0; fd < nfds && fd < static_cast<int>(kMaxFds); ++fd) {
        bool in = false;
        int16_t ev = 0;
        for (int k = 0; k < 3; ++k) {
            if (sets_addr[k] && ((sets[k][fd >> 6] >> (fd & 63)) & 1ull)) {
                in = true;
                ev |= kAsk[k];
            }
        }
        if (in) selected_fds[selected_count++] = {fd, ev, 0};
    }
    std::span pfds(selected_fds.data(), selected_count);

    int32_t ms = -1;
    if (has_tv) {
        const int64_t calc = (tv[0] > 0x7fffffff / 1000) ? 0x7fffffff : (tv[0] * 1000 + tv[1] / 1000);
        ms = static_cast<int32_t>(std::min<int64_t>(calc, 0x7fffffff));
    }
    poll_impl(ctx, pfds, ms);

    for (int k = 0; k < 3; ++k) sets[k].fill(0);
    int n = 0;
    for (const auto &p : pfds) {
        if (p.revents & SkPollNval) { ctx->x[0] = static_cast<uint64_t>(fail_errno(ctx, SkEbadf)); return; }
        if ((p.revents & (SkPollIn | SkPollRdNorm | SkPollHup | SkPollErr)) && sets_addr[0]) {
            sets[0][p.fd >> 6] |= 1ull << (p.fd & 63);
            ++n;
        }
        if ((p.revents & (SkPollOut | SkPollErr)) && sets_addr[1]) {
            sets[1][p.fd >> 6] |= 1ull << (p.fd & 63);
            ++n;
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (sets_addr[k]) {
            const size_t words = static_cast<size_t>((nfds + 63) / 64);
            for (size_t w = 0; w < words; ++w) write_mem(h, sets_addr[k] + w * 8, sets[k][w]);
        }
    }
    ctx->x[0] = static_cast<uint64_t>(n);
}

// ============================================================================
// DNS (getaddrinfo / freeaddrinfo / gethostbyname) with GRID0+ routing
// ============================================================================
int resolve_host_ipv4(const HorizonBoot &h, const std::string &host, const std::string &service,
                      int flags, int family, int socktype, int protocol, addrinfo **out_list) {
    *out_list = nullptr;
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] getaddrinfo %s:%s online=%d\n", host.c_str(), service.c_str(), int(grid0_online(h)));
    if (!grid0_host_net_enabled(h)) return SkEaiFail;
    if (family != AF_UNSPEC && family != AF_INET) return SkEaiFamily;
    ensure_winsock();

    // Horizon/BSD AI_* flag values differ from Linux (e.g. BSD AI_NUMERICSERV=0x8 vs Linux 0x400,
    // which collides with BSD AI_ADDRCONFIG=0x400). Translate guest bits explicitly.
    constexpr int GuestAiPassive = 0x1;
    constexpr int GuestAiCanonname = 0x2;
    constexpr int GuestAiNumerichost = 0x4;
    constexpr int GuestAiNumericserv = 0x8;
    int host_flags = 0;
    if (flags & GuestAiPassive) host_flags |= AI_PASSIVE;
    if (flags & GuestAiCanonname) host_flags |= AI_CANONNAME;
    if (flags & GuestAiNumerichost) host_flags |= AI_NUMERICHOST;
    if (flags & GuestAiNumericserv) host_flags |= AI_NUMERICSERV;

    addrinfo hint{};
    hint.ai_family = AF_INET;
    hint.ai_flags = host_flags;
    hint.ai_socktype = socktype;
    hint.ai_protocol = protocol;

    std::string target = host;
    std::string svc = service;
    in_addr plugin_numeric{};
    if (plugins::online() && !host.empty() && inet_pton(AF_INET, host.c_str(), &plugin_numeric) != 1) {
        // A plugin provides online play: it alone says where a name leads.
        uint16_t port = 0, to_port = 0;
        if (service == "https") port = 443;
        else std::from_chars(service.data(), service.data() + service.size(), port);
        if (!plugins::online_route(host, port, target, to_port)) {
            grid0_log_refused_host("DNS: the plugin leads nowhere for", host);
            return SkEaiNoname;
        }
        if (to_port) svc = std::to_string(to_port);
        hint.ai_flags &= ~(AI_CANONNAME | AI_NUMERICHOST);
    } else if (grid0_online(h) && !host.empty() && grid0_is_console_hostname(host)) {
        if (!grid0_route_target(host, target, svc)) return SkEaiNoname;
        hint.ai_flags &= ~(AI_CANONNAME | AI_NUMERICHOST);
        static std::atomic_uint route_log{0};
        if (route_log.load(std::memory_order_relaxed) < 24 && route_log.fetch_add(1, std::memory_order_relaxed) < 24) {
            std::fprintf(stderr, "PC GRID0+ DNS: %s -> %s%s%s\n", host.c_str(), target.c_str(),
                         svc.empty() ? "" : ":", svc.c_str());
        }
    } else if (grid0_online(h) && !host.empty()) {
        in_addr numeric{};
        if (inet_pton(AF_INET, host.c_str(), &numeric) != 1) {
            // Also allow the LinkSol server and the other hosts of its domain
            // (the plaza drawing upload goes to linksol.doughston.dev).
            if (!grid0_is_server_domain(host)) {
                grid0_log_refused_host("DNS", host);
                return SkEaiNoname;
            }
        }
    }

    const int status = ::getaddrinfo(target.empty() ? nullptr : target.c_str(),
                                     svc.empty() ? nullptr : svc.c_str(), &hint, out_list);
    if (status != 0 && !target.empty()) grid0_log_refused_host("DNS lookup failed for", target);
    return status == 0 ? 0 : SkEaiNoname;
}

template<bool CppLayout>
void sk_getaddrinfo_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const uint64_t host_addr = ctx->x[0];
    const uint64_t svc_addr = ctx->x[1];
    const uint64_t hint_addr = ctx->x[2];
    const uint64_t res_addr = ctx->x[3];
    if (!res_addr) { ctx->x[0] = SkEaiFail; return; }
    write_mem(h, res_addr, uint64_t{0});

    const std::string host = read_cstr(h, host_addr, 256);
    const std::string svc = read_cstr(h, svc_addr, 64);

    int h_flags = 0, h_family = AF_UNSPEC, h_type = 0, h_proto = 0;
    if (hint_addr) {
        if constexpr (CppLayout) {
            int32_t f = 0, t = 0, p = 0; uint8_t fam = 0;
            read_mem(h, hint_addr + 0x00, f);
            read_mem(h, hint_addr + 0x04, fam);
            read_mem(h, hint_addr + 0x08, t);
            read_mem(h, hint_addr + 0x0c, p);
            h_flags = f; h_family = fam; h_type = t; h_proto = p;
        } else {
            int32_t w[4]{};
            read_mem(h, hint_addr, w);
            h_flags = w[0]; h_family = w[1]; h_type = w[2]; h_proto = w[3];
        }
    }

    addrinfo *list = nullptr;
    const int status = resolve_host_ipv4(h, host, svc, h_flags, h_family, h_type, h_proto, &list);
    if (status != 0 || !list) {
        if (list) ::freeaddrinfo(list);
        ctx->x[0] = static_cast<uint64_t>(status ? status : SkEaiNoname);
        return;
    }

    uint64_t head = 0, prev = 0;
    for (const addrinfo *it = list; it; it = it->ai_next) {
        if (!it->ai_addr || it->ai_family != AF_INET || it->ai_addrlen < sizeof(sockaddr_in)) continue;
        const auto *sin = reinterpret_cast<const sockaddr_in *>(it->ai_addr);
        const size_t name_sz = it->ai_canonname ? (std::strlen(it->ai_canonname) + 1) : 0;
        const uint64_t node_sz = 0x30 + 16 + name_sz;
        const uint64_t node = alloc_net_guest(h, ns, node_sz);
        const uint64_t sa_addr = node + 0x30;
        const uint64_t cn_addr = name_sz ? (sa_addr + 16) : 0;

        uint8_t sa_bytes[16]{};
        sa_bytes[0] = 16;
        sa_bytes[1] = AF_INET;
        std::memcpy(sa_bytes + 2, &sin->sin_port, 2);
        std::memcpy(sa_bytes + 4, &sin->sin_addr, 4);
        write_mem(h, sa_addr, sa_bytes);
        if (name_sz) {
            auto dst = h.arena.writable(cn_addr, name_sz);
            if (dst.size() == name_sz) std::memcpy(dst.data(), it->ai_canonname, name_sz);
        }

        uint8_t hdr[0x30]{};
        const int32_t ai_flags = it->ai_flags;
        const int32_t ai_type = it->ai_socktype;
        const int32_t ai_proto = it->ai_protocol;
        const uint32_t ai_len = 16;
        std::memcpy(hdr + 0x00, &ai_flags, 4);
        if constexpr (CppLayout) {
            hdr[0x04] = AF_INET;
            std::memcpy(hdr + 0x08, &ai_type, 4);
            std::memcpy(hdr + 0x0c, &ai_proto, 4);
            std::memcpy(hdr + 0x10, &ai_len, 4);
            std::memcpy(hdr + 0x18, &sa_addr, 8);
            std::memcpy(hdr + 0x20, &cn_addr, 8);
        } else {
            const int32_t ai_fam = AF_INET;
            std::memcpy(hdr + 0x04, &ai_fam, 4);
            std::memcpy(hdr + 0x08, &ai_type, 4);
            std::memcpy(hdr + 0x0c, &ai_proto, 4);
            std::memcpy(hdr + 0x10, &ai_len, 4);
            std::memcpy(hdr + 0x18, &cn_addr, 8);
            std::memcpy(hdr + 0x20, &sa_addr, 8);
        }
        write_mem(h, node, hdr);

        if (!head) head = node;
        if (prev) write_mem(h, prev + 0x28, node);
        prev = node;
    }
    ::freeaddrinfo(list);

    if (!head) { ctx->x[0] = SkEaiNoname; return; }
    write_mem(h, res_addr, head);
    ctx->x[0] = 0;
}

void sk_freeaddrinfo_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    uint64_t cur = ctx->x[0];
    while (cur) {
        uint64_t next = 0;
        if (!read_mem(h, cur + 0x28, next)) break;
        free_net_guest(ns, cur);
        cur = next;
    }
}

void sk_gethostbyname_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto &ns = net_state(h);
    const std::string host = read_cstr(h, ctx->x[0], 255);
    if (host.empty()) { set_guest_errno(ctx, SkEnetdown); ctx->x[0] = 0; return; }
    addrinfo *list = nullptr;
    if (resolve_host_ipv4(h, host, {}, 0, AF_INET, 0, 0, &list) != 0 || !list) {
        if (list) ::freeaddrinfo(list);
        set_guest_errno(ctx, SkEnetdown);
        ctx->x[0] = 0;
        return;
    }
    const uint32_t ip = reinterpret_cast<const sockaddr_in *>(list->ai_addr)->sin_addr.s_addr;
    ::freeaddrinfo(list);

    uint64_t base = 0;
    {
        std::lock_guard lock(ns.mutex);
        if (!ns.hostent_buf) {
            std::lock_guard svc_lock(h.services.mutex);
            ns.hostent_buf = h.services.alloc_guest(h, 512, 16);
        }
        base = ns.hostent_buf;
    }
    // Layout in guest buffer:
    // +0x000: struct hostent { u64 h_name; u64 h_aliases; i32 h_addrtype; i32 h_length; u64 h_addr_list; } (0x20)
    // +0x020: u64 aliases[1] = {0}
    // +0x028: u64 addr_list[2] = {base + 0x038, 0}
    // +0x038: u32 ip
    // +0x040: char name[256]
    const uint64_t name_addr = base + 0x040;
    const uint64_t aliases_addr = base + 0x020;
    const uint64_t addr_list_addr = base + 0x028;
    const uint64_t ip_addr = base + 0x038;
    write_mem(h, base + 0x00, name_addr);
    write_mem(h, base + 0x08, aliases_addr);
    write_mem(h, base + 0x10, int32_t{AF_INET});
    write_mem(h, base + 0x14, int32_t{4});
    write_mem(h, base + 0x18, addr_list_addr);
    write_mem(h, aliases_addr, uint64_t{0});
    write_mem(h, addr_list_addr, ip_addr);
    write_mem(h, addr_list_addr + 8, uint64_t{0});
    write_mem(h, ip_addr, ip);
    auto ndst = h.arena.writable(name_addr, 256);
    if (ndst.size() == 256) {
        std::fill(ndst.begin(), ndst.end(), uint8_t{0});
        std::memcpy(ndst.data(), host.data(), std::min<size_t>(host.size(), 255));
    }
    ctx->x[0] = base;
}

void sk_gai_strerror_fn(Ctx *ctx) {
    auto &h = boot(ctx);
    std::lock_guard lock(h.services.mutex);
    if (!h.services.str_gai_unavailable) {
        constexpr char msg[] = "network error";
        const uint64_t a = h.services.alloc_guest(h, sizeof(msg), 8);
        auto dst = h.arena.writable(a, sizeof(msg));
        if (dst.size() == sizeof(msg)) std::memcpy(dst.data(), msg, sizeof(msg));
        h.services.str_gai_unavailable = a;
    }
    ctx->x[0] = h.services.str_gai_unavailable;
}

struct NetOverrideEntry { std::string_view name; GuestFn fn; };
constexpr NetOverrideEntry kNetOverrides[] = {
    // nn::nifm
    {"_ZN2nn4nifm10InitializeEv", sk_ret_ok},
    {"_ZN2nn4nifm19SetLocalNetworkModeEb", sk_ret_void},
    {"_ZN2nn4nifm20SubmitNetworkRequestEv", nifm_submit},
    {"_ZN2nn4nifm20CancelNetworkRequestEv", nifm_cancel},
    {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv", nifm_on_hold},
    {"_ZN2nn4nifm18IsNetworkAvailableEv", nifm_available},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", sk_ret_void},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", sk_ret_ok},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", nifm_get_ip},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", nifm_get_ip},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", nifm_get_ip_config},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", nifm_get_ip_config},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", nifm_get_proxy},

    // nn::socket & nnsocket*
    {"_ZN2nn6socket10InitializeERKNS0_6ConfigE", sk_ret_ok},
    {"_ZN2nn6socket10InitializeEPvmmi", sk_ret_ok},
    {"_ZN2nn6socket8internal10InitializeEi", sk_ret_ok},
    {"_ZN2nn6socket8FinalizeEv", sk_ret_ok},
    {"_ZN2nn6socket12SetAllocatorEPNS_14MemoryResourceE", sk_ret_void},
    {"_ZN2nn6socket12GetLastErrnoEv", sk_get_errno_fn},
    {"_ZN2nn6socket12GetLastErrorEv", sk_get_errno_fn},
    {"_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", sk_eventfd_fn},
    {"_ZN2nn6socket11EventFdReadEiPm", sk_eventfd_read_fn},
    {"_ZN2nn6socket12EventFdWriteEim", sk_eventfd_write_fn},
    {"_ZN2nn6socket5CloseEi", sk_close_fn},
    {"_ZN2nn6socket4PollEP6pollfdmi", sk_poll_fn},
    {"_ZN2nn6socket4PollEPNS0_6PollFdEmi", sk_poll_fn},
    {"poll", sk_poll_fn},
    {"_ZN2nn6socket6SelectEiP6fd_setS2_S2_P7timeval", sk_select_fn},
    {"_ZN2nn6socket6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE", sk_select_fn},
    {"_ZN2nn6socket6SocketEiii", sk_socket_fn},
    {"_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", sk_socket_fn},
    {"_ZN2nn6socket8ShutdownEii", sk_shutdown_fn},
    {"_ZN2nn6socket8ShutdownEiNS0_14ShutdownMethodE", sk_shutdown_fn},
    {"_ZN2nn6socket4BindEiPK8sockaddrj", sk_bind_fn},
    {"_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", sk_bind_fn},
    {"_ZN2nn6socket7ConnectEiPK8sockaddrj", sk_connect_fn},
    {"_ZN2nn6socket7ConnectEiPKNS0_8SockAddrEj", sk_connect_fn},
    {"_ZN2nn6socket6ListenEii", sk_fail_enetdown},
    {"_ZN2nn6socket6AcceptEiP8sockaddrPj", sk_fail_enetdown},
    {"_ZN2nn6socket6AcceptEiPNS0_8SockAddrEPj", sk_fail_enetdown},
    {"_ZN2nn6socket11GetPeerNameEiP8sockaddrPj", sk_name_fn<true>},
    {"_ZN2nn6socket11GetPeerNameEiPNS0_8SockAddrEPj", sk_name_fn<true>},
    {"_ZN2nn6socket11GetSockNameEiP8sockaddrPj", sk_name_fn<false>},
    {"_ZN2nn6socket11GetSockNameEiPNS0_8SockAddrEPj", sk_name_fn<false>},
    {"_ZN2nn6socket10GetSockOptEiiiPvPj", sk_getopt_fn},
    {"_ZN2nn6socket10GetSockOptEiNS0_5LevelENS0_6OptionEPvPj", sk_getopt_fn},
    {"_ZN2nn6socket10SetSockOptEiiiPKvj", sk_setopt_fn},
    {"_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", sk_setopt_fn},
    {"_ZN2nn6socket5FcntlEiiz", sk_fcntl_fn},
    {"_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz", sk_fcntl_fn},
    {"_ZN2nn6socket4ReadEiPvm", sk_read_fn},
    {"_ZN2nn6socket5WriteEiPKvm", sk_write_fn},
    {"_ZN2nn6socket4RecvEiPvmi", sk_recv_fn},
    {"_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE", sk_recv_fn},
    {"_ZN2nn6socket4SendEiPKvmi", sk_send_fn},
    {"_ZN2nn6socket4SendEiPKvmNS0_7MsgFlagE", sk_send_fn},
    {"_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", sk_sendto_fn},
    {"_ZN2nn6socket6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj", sk_sendto_fn},
    {"_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj", sk_recvfrom_fn},
    {"_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", sk_recvfrom_fn},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", sk_getaddrinfo_fn<false>},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", sk_getaddrinfo_fn<true>},
    {"_ZN2nn6socket12FreeAddrInfoEP8addrinfo", sk_freeaddrinfo_fn},
    {"_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", sk_freeaddrinfo_fn},
    {"_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE", sk_gai_strerror_fn},
    {"_ZN2nn6socket16GetHostEntByNameEPKc", sk_gethostbyname_fn},
    {"_ZN2nn6socket16GetHostEntByNameEPKcPKNS0_14ResolverOptionEm", sk_gethostbyname_fn},
    {"_ZN2nn6socket17ResolverGetOptionEPNS0_14ResolverOptionENS0_17ResolverOptionKeyE", sk_fail_enetdown},
    {"_ZN2nn6socket17ResolverSetOptionERKNS0_14ResolverOptionE", sk_fail_enetdown},
    {"nnsocketInitialize", sk_ret_ok},
    {"nnsocketEventFd", sk_eventfd_fn},
    {"nnsocketEventFdRead", sk_eventfd_read_fn},
    {"nnsocketEventFdWrite", sk_eventfd_write_fn},
    {"nnsocketSocket", sk_socket_fn},
    {"nnsocketBind", sk_bind_fn},
    {"nnsocketConnect", sk_connect_fn},
    {"nnsocketAccept", sk_fail_enetdown},
    {"nnsocketListen", sk_fail_enetdown},
    {"nnsocketShutdown", sk_shutdown_fn},
    {"nnsocketClose", sk_close_fn},
    {"nnsocketPoll", sk_poll_fn},
    {"nnsocketSelect", sk_select_fn},
    {"nnsocketGetPeerName", sk_name_fn<true>},
    {"nnsocketGetSockName", sk_name_fn<false>},
    {"nnsocketGetSockOpt", sk_getopt_fn},
    {"nnsocketSetSockOpt", sk_setopt_fn},
    {"nnsocketFcntl", sk_fcntl_fn},
    {"nnsocketRecv", sk_recv_fn},
    {"nnsocketSend", sk_send_fn},
    {"nnsocketRecvMsg", sk_msg_fn<false>},
    {"nnsocketSendMsg", sk_msg_fn<true>},
    {"nnsocketSendTo", sk_sendto_fn},
    {"nnsocketRecvFrom", sk_recvfrom_fn},
    {"nnsocketRead", sk_read_fn},
    {"nnsocketWrite", sk_write_fn},
    {"nnsocketGetAddrInfo", sk_getaddrinfo_fn<false>},
    {"nnsocketGetAddrInfoWithOptions", sk_getaddrinfo_fn<false>},
    {"nnsocketFreeAddrInfo", sk_freeaddrinfo_fn},
    {"nnsocketGAIStrError", sk_gai_strerror_fn},
    {"nnsocketGetHostByName", sk_gethostbyname_fn},
    {"nnsocketGetHostByNameWithOptions", sk_gethostbyname_fn},
    {"nnsocketResolverGetOption", sk_fail_enetdown},
    {"nnsocketResolverSetOption", sk_fail_enetdown},
    {"nnsocketGetLastErrno", sk_get_errno_fn},
    {"nnsocketSetLastErrno", sk_set_errno_fn},
};

} // namespace

HostSocket::~HostSocket() {
    shutdown_and_close();
}

bool HostSocket::valid() const {
#ifdef _WIN32
    return fd != INVALID_SOCKET && !closed.load(std::memory_order_acquire);
#else
    return fd >= 0 && !closed.load(std::memory_order_acquire);
#endif
}

void HostSocket::shutdown_and_close() {
    if (closed.exchange(true, std::memory_order_acq_rel)) return;
#ifdef _WIN32
    if (fd != INVALID_SOCKET) {
        ::shutdown(fd, SD_BOTH);
        ::closesocket(fd);
        fd = INVALID_SOCKET;
    }
#else
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        fd = -1;
    }
#endif
}

bool HostSocket::set_nonblock(bool enable) {
    if (!valid()) return false;
#ifdef _WIN32
    u_long mode = enable ? 1u : 0u;
    if (::ioctlsocket(fd, FIONBIO, &mode) != 0) return false;
#else
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    const int next = enable ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    if (::fcntl(fd, F_SETFL, next) < 0) return false;
#endif
    nonblock.store(enable, std::memory_order_relaxed);
    return true;
}

bool grid0_online(const HorizonBoot &horizon) {
    return horizon.grid0_account.ready();
}

bool grid0_host_net_enabled(const HorizonBoot &horizon) {
    if (grid0_online(horizon)) return true;
    const char *mode = std::getenv("DM_GRID0_GUEST_NETWORK");
    if (mode && std::strcmp(mode, "1") == 0) return true;
    const char *net = std::getenv("DM_NETWORK");
    if (net && std::strcmp(net, "1") == 0) return true;
    const char *lan = std::getenv("DM_LAN_MODE");
    return lan && std::strcmp(lan, "1") == 0;
}

bool grid0_is_console_hostname(std::string_view host) {
    static constexpr std::string_view kDomains[] = {
        "nintendo.com",        "nintendo.net",          "nintendo.jp",       "nintendo.co.jp", "nintendo.co.uk",
        "nintendo-europe.com", "nintendowifi.net",      "nintendo.es",       "nintendo.co.kr", "nintendo.tw",
        "nintendo.com.hk",     "nintendo.com.au",       "nintendo.co.nz",    "nintendo.at",    "nintendo.be",
        "nintendods.cz",       "nintendo.dk",           "nintendo.de",       "nintendo.fi",    "nintendo.fr",
        "nintendo.gr",         "nintendo.hu",           "nintendo.it",       "nintendo.nl",    "nintendo.no",
        "nintendo.pt",         "nintendo.ru",           "nintendo.co.za",    "nintendo.se",    "nintendo.ch",
        "nintendoswitch.com",  "nintendoswitch.com.cn", "nintendoswitch.cn",
    };
    if (host.empty()) return false;
    if (host.back() == '.') host.remove_suffix(1);
    for (const auto d : kDomains) {
        if (has_dns_suffix(host, d)) return true;
    }
    return false;
}

bool grid0_net_trace() {
    static const bool on = [] {
        const char *v = std::getenv("DM_PC_NET_TRACE");
        return v && std::strcmp(v, "1") == 0;
    }();
    return on;
}

void grid0_log_refused_host(const char *where, std::string_view host) {
    static std::mutex mu;
    static std::unordered_set<std::string> seen;
    std::lock_guard lock(mu);
    if (seen.size() >= 64 || !seen.emplace(host).second) return;
    const std::string_view w(where);
    if (w == "DNS" || w == "TLS")
        std::fprintf(stderr, "[RED] PC GRID0+ %s: refused %.*s (not a Nintendo host or the LinkSol server's domain)\n",
                     where, static_cast<int>(host.size()), host.data());
    else
        std::fprintf(stderr, "[RED] PC GRID0+ %s %.*s\n", where, static_cast<int>(host.size()), host.data());
}

bool grid0_is_server_domain(std::string_view host) {
    if (host.empty()) return false;
    if (plugins::online()) {
        std::string to_host;
        uint16_t to_port = 0;
        return plugins::online_route(std::string(host), 443, to_host, to_port);
    }
    if (host.back() == '.') host.remove_suffix(1);
    const char *cfg = std::getenv("DM_GRID0_SERVER");
    std::string_view server = (cfg && *cfg) ? cfg : kGrid0DefaultServer;
    if (const auto colon = server.find(':'); colon != std::string_view::npos) server = server.substr(0, colon);
    if (server.empty()) return false;
    if (iequals(host, server)) return true;
    in_addr numeric{};
    const std::string server_str(server);
    if (inet_pton(AF_INET, server_str.c_str(), &numeric) == 1) {
        // An address has no domain, except the public server's own addresses: a launcher with
        // an old saved setting passes 89.168.58.206, and the plaza drawing upload still goes to
        // linksol.doughston.dev.
        if (server != kGrid0LegacyAddress && server != kGrid0Nncs2Host) return false;
        server = kGrid0DefaultServer;
    }
    // The parent domain needs at least two labels: login.doughston.dev ->
    // doughston.dev, but example.com stays example.com (never "com").
    const size_t dot = server.find('.');
    if (dot == std::string_view::npos) return false;
    const std::string_view parent = server.substr(dot + 1);
    if (parent.find('.') == std::string_view::npos) return false;
    return has_dns_suffix(host, parent);
}

bool grid0_unnamed(const HorizonBoot &horizon, std::string_view host) {
    if (plugins::online() || !grid0_online(horizon)) return false;
    const char *dev = std::getenv("DM_GRID0_DEV");
    if (dev && std::strcmp(dev, "1") == 0) return false;
    const char *configured = std::getenv("DM_GRID0_SERVER");
    std::string_view cfg = (configured && *configured) ? configured : kGrid0DefaultServer;
    const size_t colon = cfg.find(':');
    const std::string_view host_part = (colon == std::string_view::npos) ? cfg : cfg.substr(0, colon);
    const std::string_view port_part = (colon == std::string_view::npos) ? std::string_view("443") : cfg.substr(colon + 1);
    const bool is_default = (iequals(host_part, kGrid0DefaultServer) || host_part == "89.168.58.206") && port_part == "443";
    if (!is_default) return false;
    // Case-insensitive search for ".npln."
    static constexpr std::string_view kNeedle = ".npln.";
    if (host.size() < kNeedle.size()) return false;
    for (size_t i = 0; i + kNeedle.size() <= host.size(); ++i) {
        if (iequals(host.substr(i, kNeedle.size()), kNeedle)) return true;
    }
    return false;
}

bool grid0_route_target(std::string_view host, std::string &target_host, std::string &service) {
    const char *dev = std::getenv("DM_GRID0_DEV");
    const char *configured = std::getenv("DM_GRID0_SERVER");
    std::string_view cfg = (configured && *configured)
        ? std::string_view(configured)
        : ((dev && std::strcmp(dev, "1") == 0) ? std::string_view("127.0.0.1") : std::string_view(kGrid0DefaultServer));
    const size_t colon = cfg.find(':');
    const std::string_view host_part = (colon == std::string_view::npos) ? cfg : cfg.substr(0, colon);
    if (host_part.empty() || host_part.size() >= 256) return false;
    for (char c : host_part) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc) && c != '.' && c != '-') return false;
    }
    target_host.assign(host_part);
    if (colon == std::string_view::npos && target_host == "89.168.58.206") target_host = kGrid0DefaultServer;

    if (host.size() >= 5 && iequals(host.substr(0, 5), "nncs2") &&
        iequals(target_host, kGrid0DefaultServer) && colon == std::string_view::npos) {
        target_host = kGrid0Nncs2Host;
        return true;
    }
    if (colon != std::string_view::npos && (service == "443" || service == "https")) {
        const std::string_view port = cfg.substr(colon + 1);
        if (port.empty() || !std::all_of(port.begin(), port.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
            return false;
        const long pval = std::strtol(std::string(port).c_str(), nullptr, 10);
        if (pval <= 0 || pval > 65535) return false;
        service.assign(port);
    }
    return true;
}

std::shared_ptr<HostSocket> grid0_dup_tls_socket(HorizonBoot &horizon, int guest_fd, uint64_t &generation_out) {
    auto &ns = net_state(horizon);
    bool is_host = false;
    auto hs = get_host_socket(ns, guest_fd, is_host, &generation_out);
    if (!is_host || !hs || hs->sock_type != 1) return nullptr;
    return hs;
}

void grid0_close_tls_socket(HorizonBoot &horizon, int guest_fd, uint64_t generation) {
    auto &ns = net_state(horizon);
    std::shared_ptr<HostSocket> to_close;
    {
        std::lock_guard lock(ns.mutex);
        if (valid_fd_locked(ns, guest_fd) && ns.fds[guest_fd].kind == FdSlot::Kind::Host &&
            ns.fds[guest_fd].generation == generation) {
            to_close = std::move(ns.fds[guest_fd].host);
            ns.fds[guest_fd] = FdSlot{};
            ns.cv.notify_all();
        }
    }
    if (to_close) to_close->shutdown_and_close();
}

bool grid0_query_lan_ipv4(uint32_t &ip_network_order, uint32_t &mask_network_order) {
    const HostIpConfig cfg = query_host_ip_config_raw(true);
    ip_network_order = cfg.ip;
    mask_network_order = cfg.mask ? cfg.mask : htonl(0xffffff00u);
    return cfg.ip != 0;
}

namespace {

bool contains_ci_sv(std::string_view hay, std::string_view needle) {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool is_vpn_iface_name(std::string_view name) {
    static constexpr std::string_view kWords[] = {
        "tun", "utun", "wintun", "wg", "tap", "sing", "xray",
        "v2ray", "clash", "hiddify", "nekoray", "outline", "amnezia",
    };
    for (const auto w : kWords) {
        if (contains_ci_sv(name, w)) return true;
    }
    return false;
}

std::string detect_vpn_interfaces(int &count) {
    count = 0;
    std::string out;
    auto add = [&](std::string_view item) {
        if (item.empty() || out.find(item) != std::string::npos) return;
        if (!out.empty()) out += ", ";
        out += item;
        ++count;
    };
#ifdef _WIN32
    ULONG bytes = 16384;
    std::vector<uint8_t> buf(bytes);
    ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                   nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &bytes);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(bytes);
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &bytes);
    }
    if (r == NO_ERROR) {
        for (const auto *a = reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstUnicastAddress)
                continue;
            char name[128]{}, desc[128]{};
            if (a->FriendlyName)
                WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof(name), nullptr, nullptr);
            if (a->Description)
                WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, desc, sizeof(desc), nullptr, nullptr);
            if (a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_TUNNEL ||
                is_vpn_iface_name(name) || is_vpn_iface_name(desc)) {
                add(std::string(name) + " (" + desc + ")");
            }
        }
    }
#else
    struct ifaddrs *all = nullptr;
    if (getifaddrs(&all) == 0 && all) {
        for (const auto *a = all; a; a = a->ifa_next) {
            if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) ||
                (a->ifa_flags & IFF_LOOPBACK) || !a->ifa_name)
                continue;
            if ((a->ifa_flags & IFF_POINTOPOINT) || is_vpn_iface_name(a->ifa_name))
                add(a->ifa_name);
        }
        freeifaddrs(all);
    }
#endif
    return out;
}

std::string detect_net_tools() {
    static constexpr std::string_view kTools[] = {
        "zapret", "winws", "goodbyedpi", "byedpi", "v2ray", "xray",
        "sing-box", "hiddify", "nekoray", "nekobox", "amnezia", "clash", "mihomo",
    };
    std::string out;
    auto check_name = [&](std::string_view pname) {
        for (const auto t : kTools) {
            if (contains_ci_sv(pname, t)) {
                if (out.find(pname) == std::string::npos) {
                    if (!out.empty()) out += ", ";
                    out += pname;
                }
                break;
            }
        }
    };
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                char buf[260]{};
                WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, buf, sizeof(buf), nullptr, nullptr);
                check_name(buf);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
#else
    if (DIR *d = opendir("/proc")) {
        while (const dirent *e = readdir(d)) {
            if (!std::isdigit(static_cast<unsigned char>(e->d_name[0]))) continue;
            std::ifstream f(std::string("/proc/") + e->d_name + "/comm");
            std::string comm;
            if (std::getline(f, comm) && !comm.empty()) check_name(comm);
        }
        closedir(d);
    }
#endif
    return out;
}

enum class ProbeClass { None, Grid0, Other };
struct TlsProbeResult {
    ProbeClass cls = ProbeClass::None;
    std::string issuer;
    long ms = 0;
};

TlsProbeResult run_tls_probe(const sockaddr_in &target, const char *sni, X509 *ca_cert) {
    TlsProbeResult res{};
    const auto t0 = std::chrono::steady_clock::now();
    auto close_fd = [](auto fd) {
#ifdef _WIN32
        closesocket(fd);
#else
        close(fd);
#endif
    };
#ifdef _WIN32
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return res;
    DWORD tv_ms = 4000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&tv_ms), sizeof(tv_ms));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&tv_ms), sizeof(tv_ms));
#else
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return res;
    timeval tv{4, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
    if (connect(fd, reinterpret_cast<const sockaddr *>(&target), sizeof(target)) == 0) {
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        if (ctx) {
            SSL *ssl = SSL_new(ctx);
            if (ssl) {
                SSL_set_fd(ssl, static_cast<int>(fd));
                if (sni && *sni) SSL_set_tlsext_host_name(ssl, sni);
                SSL_connect(ssl);
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
                X509 *leaf = SSL_get1_peer_certificate(ssl);
#else
                X509 *leaf = SSL_get_peer_certificate(ssl);
#endif
                if (leaf) {
                    char cn[128]{};
                    X509_NAME_get_text_by_NID(X509_get_issuer_name(leaf), NID_commonName, cn, sizeof(cn));
                    res.issuer = cn;
                    bool ours = false;
                    if (ca_cert) {
                        EVP_PKEY *pub = X509_get0_pubkey(ca_cert);
                        ours = pub && X509_verify(leaf, pub) == 1;
                    }
                    res.cls = ours ? ProbeClass::Grid0 : ProbeClass::Other;
                    X509_free(leaf);
                }
                SSL_free(ssl);
            }
            SSL_CTX_free(ctx);
        }
    }
    close_fd(fd);
    ERR_clear_error();
    res.ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count());
    return res;
}

} // namespace

void grid0_start_network_check(const HorizonBoot &horizon) {
    if (plugins::online() || !grid0_online(horizon)) return;
    static std::atomic_flag started = ATOMIC_FLAG_INIT;
    if (started.test_and_set(std::memory_order_relaxed)) return;

    const bool unnamed_enabled = grid0_unnamed(horizon, "a69b3a7f-001.p.npln.n.srv.nintendo.net");
    std::string target_host;
    std::string service = "443";
    if (!grid0_route_target("a69b3a7f-001.p.npln.n.srv.nintendo.net", target_host, service)) return;

    std::thread([target_host, service, unnamed_enabled] {
        ensure_winsock();
        int vpn_cnt = 0;
        const std::string vpn_list = detect_vpn_interfaces(vpn_cnt);
        const std::string tools = detect_net_tools();
        if (!vpn_list.empty())
            std::fprintf(stderr, "GRID0+: network check: VPN interfaces: %s\n", vpn_list.c_str());
        if (!tools.empty())
            std::fprintf(stderr, "GRID0+: network check: network tools detected: %s\n", tools.c_str());
        for (const char *env : {"HTTPS_PROXY", "HTTP_PROXY", "ALL_PROXY", "https_proxy", "http_proxy", "all_proxy"}) {
            if (const char *v = std::getenv(env); v && *v)
                std::fprintf(stderr, "GRID0+: network check: proxy %s=%s\n", env, v);
        }

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *res = nullptr;
        if (getaddrinfo(target_host.c_str(), service.c_str(), &hints, &res) != 0 || !res) {
            std::fprintf(stderr, "GRID0+: network check: could not resolve %s\n", target_host.c_str());
            return;
        }
        sockaddr_in target = *reinterpret_cast<const sockaddr_in *>(res->ai_addr);
        freeaddrinfo(res);

        const uint8_t *ip = reinterpret_cast<const uint8_t *>(&target.sin_addr.s_addr);
        const bool fake_ip = (ip[0] == 198 && (ip[1] == 18 || ip[1] == 19));
        std::fprintf(stderr, "GRID0+: network check: %s -> %u.%u.%u.%u:%u%s\n",
                     target_host.c_str(), ip[0], ip[1], ip[2], ip[3], ntohs(target.sin_port),
                     fake_ip ? " (fake-IP range)" : "");

        const unsigned char *der = grid0_ca_der;
        X509 *ca = d2i_X509(nullptr, &der, static_cast<long>(sizeof(grid0_ca_der)));
        const auto named = run_tls_probe(target, "a69b3a7f-001.p.npln.n.srv.nintendo.net", ca);
        const auto unnamed = run_tls_probe(target, nullptr, ca);
        X509_free(ca);

        auto desc = [](const TlsProbeResult &p) -> std::string {
            if (p.cls == ProbeClass::Grid0) return "reaches GRID0+ (" + std::to_string(p.ms) + " ms)";
            if (p.cls == ProbeClass::Other) return "reaches another server (issuer " + (p.issuer.empty() ? "unknown" : p.issuer) + ")";
            return "no connection";
        };
        std::fprintf(stderr, "GRID0+: network check: TLS with Nintendo SNI: %s; without SNI: %s\n",
                     desc(named).c_str(), desc(unnamed).c_str());

        const char *advice = nullptr;
        if (named.cls == ProbeClass::Grid0 && unnamed.cls == ProbeClass::Grid0) {
            advice = "GRID0+ can be reached. Online play should work";
        } else if (unnamed.cls == ProbeClass::Grid0 && unnamed_enabled) {
            advice = (named.cls == ProbeClass::Other)
                ? "a VPN or proxy sends connections that name Nintendo's servers to Nintendo. Inkypaint leaves the name out of NPLN, so online play should work"
                : "this network blocks connections that name Nintendo's servers. Inkypaint leaves the name out of NPLN, so online play should work";
        } else if (unnamed.cls == ProbeClass::Grid0) {
            advice = (named.cls == ProbeClass::Other)
                ? "a VPN or proxy sends connections that name Nintendo's servers to Nintendo. Turn off VPN domain sniffing, or send the GRID0+ server direct"
                : "this network blocks connections that name Nintendo's servers. A VPN in TUN mode can help";
        } else if (unnamed.cls == ProbeClass::Other) {
            advice = "the GRID0+ address goes to another server. Check DNS and VPN routing rules";
        } else {
            advice = (vpn_cnt > 0)
                ? "the GRID0+ server can't be reached. Run the VPN in TUN mode or route 89.168.58.206 and 145.241.167.178 through the VPN"
                : "the GRID0+ server can't be reached from this network. A firewall or ISP blocks it; a VPN in TUN mode can help";
        }
        std::fprintf(stderr, "GRID0+: network check summary: %s (GRID0+ addresses: 89.168.58.206, 145.241.167.178)\n", advice);
    }).detach();
}

GuestFn grid0_net_override(std::string_view name) {
    for (const auto &entry : kNetOverrides) {
        if (entry.name == name) return entry.fn;
    }
    return nullptr;
}

} // namespace pc_aot
