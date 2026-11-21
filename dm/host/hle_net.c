// BSD descriptors serve process-local UDP/EventFd and, in the Grid0+ network test mode, host IPv4 sockets.
#include "hle.h"
#include "hle_net.h"
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#if TARGET_OS_OSX
#include <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <unistd.h>
#endif

static int grid0_online;

static int *(*guest_errno_location)(void);

void dm_net_set_grid0_online(int enabled, int *(*errno_location)(void)) {
    grid0_online = enabled;
    guest_errno_location = enabled ? errno_location : NULL;
}
int dm_net_grid0_online(void) { return grid0_online; }

#if TARGET_OS_OSX
static int sk_host_enabled(void) {
    const char *mode = getenv("DM_GRID0_GUEST_NETWORK");
    return grid0_online || (mode && !strcmp(mode, "1"));
}

static uint32_t nifm_interface_ip(const char *preferred, uint32_t *netmask) {
    struct ifaddrs *interfaces;
    if (!sk_host_enabled() || getifaddrs(&interfaces)) return 0;
    uint32_t ip = 0;
    for (const struct ifaddrs *it = interfaces; it; it = it->ifa_next) {
        if (it->ifa_addr && it->ifa_addr->sa_family == AF_INET &&
            (it->ifa_flags & (IFF_UP | IFF_RUNNING | IFF_LOOPBACK)) == (IFF_UP | IFF_RUNNING)) {
            if (preferred && strcmp(preferred, it->ifa_name)) continue;
            ip = ((const struct sockaddr_in *)it->ifa_addr)->sin_addr.s_addr;
            if (ip) {
                if (netmask && it->ifa_netmask)
                    *netmask = ((const struct sockaddr_in *)it->ifa_netmask)->sin_addr.s_addr;
                break;
            }
        }
    }
    freeifaddrs(interfaces);
    return ip;
}
static uint32_t nifm_host_ip(void) { return nifm_interface_ip(NULL, NULL); }

static uint32_t nifm_ipv4_value(CFTypeRef value) {
    char text[INET_ADDRSTRLEN];
    struct in_addr address;
    return value && CFGetTypeID(value) == CFStringGetTypeID() &&
           CFStringGetCString(value, text, sizeof text, kCFStringEncodingASCII) &&
           inet_pton(AF_INET, text, &address) == 1 ? address.s_addr : 0;
}
#else
static uint32_t nifm_host_ip(void) { return 0; }
#endif

HLE_FORCE("_ZN2nn6socket10InitializeERKNS0_6ConfigE", "connects to the bsd socket service; offline, creates no session (cut)", Result, h_socket_Initialize, const void *cfg) { (void)cfg; return RES_OK; }
// SDK 21 (Star Fox) inlines nn::socket::Initialize(const Config &) into the game, and the service connection is this call
HLE_FORCE("_ZN2nn6socket8internal10InitializeEi", "connects to the bsd socket service; offline, creates no session (cut)", Result, h_socket_InitializeInternal, int n) { (void)n; return RES_OK; }
HLE_FORCE("_ZN2nn4nifm10InitializeEv", "connects to the nifm network management service; offline (cut)", Result, h_nifm_Initialize, void) { return RES_OK; }
// The request is asynchronous on Horizon: SubmitNetworkRequest only hands it to the nifm service, and IsNetworkRequestOnHold stays true until the service has evaluated it, so a query
// right after the submission finds it on hold. Pikmin 4 (Unreal Engine 4.26, main+0x203f3b0) relies on that: it starts its BCAT thread, whose Run (main+0x203f510) sets its status
// to 2, submits, waits while on hold and sets 6 (done, offline), and only then stores status 1 itself; answered at once, a thread that ran first finished before that store, the 1 stayed,
// and the boot state machine (main+0x1f2f764, state 7) waited for the status forever at the black loading screen (about 1 boot in 6, 3 in 4 with four at once). Pikmin 4 sleeps 10 ms
// between its queries, so a request that is on hold at the first query is all it needs.
// Each query is an IPC to the nifm service on Horizon, which evaluates the request as it serves them (offline, a rejection), so the request is on hold for the first query after
// the submission and settled at the next. The hold used to be 50 ms of host time: Hades' NetworkPollThread (main+0x27aaa0) polls with SleepThread(0) and cancels after 2,000
// queries, 2,000 IPCs on the Switch but 0.1 ms here, so it cancelled and submitted again forever (1.17 billion queries a minute, a host core). Its stamp, now_ns() | 1, also read
// as settled at once whenever the next query came within the same 42 ns clock tick (30% of Hades' submissions)
static _Atomic int g_nifm_hold;   // queries the pending request still answers "on hold" (0 = none, or settled)
HLE_FORCE("_ZN2nn4nifm20SubmitNetworkRequestEv", "offline: the request is on hold for the first query, then settles as unavailable", void, h_nifm_Submit, void) { atomic_store(&g_nifm_hold, 1); }
HLE_FORCE("_ZN2nn4nifm20CancelNetworkRequestEv", "offline: drops the pending request", void, h_nifm_Cancel, void) { atomic_store(&g_nifm_hold, 0); }
HLE_FORCE("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", "offline: on hold for the first query after the submission", int, h_nifm_OnHold, void) {
    int h = atomic_load(&g_nifm_hold);
    while (h > 0 && !atomic_compare_exchange_weak(&g_nifm_hold, &h, h - 1)) {}
    return h > 0;
}
HLE_FORCE("_ZN2nn4nifm18IsNetworkAvailableEv", "network interface available in the opt-in host transport mode", int, h_nifm_Available, void) { return nifm_host_ip() != 0; }
// Returns bool (`and w0, w0, #1`, Metroid Dread's sdk+0x336210): whether the system's network screen resolved the error
HLE_FORCE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", "offline: not resolved, shows no system network screen", unsigned, h_nifm_HandleErr, void) { return 0; }
HLE_FORCE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", "primary IPv4 address in the opt-in host transport mode", Result, h_nifm_GetIp, uint32_t *a) {
    if (!a) return RES_FAIL;
    *a = nifm_host_ip();
    return *a ? RES_OK : RES_FAIL;
}
HLE_FORCE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", "primary IPv4 address in the opt-in host transport mode", Result, h_nifm_GetIpPosix, uint32_t *a) {
    return h_nifm_GetIp(a);
}

static Result nifm_ip_config(uint32_t *ip, uint32_t *mask, uint32_t *gateway, uint32_t *dns1, uint32_t *dns2) {
    uint32_t values[5] = {0};
#if TARGET_OS_OSX
    if (grid0_online) {
        CFDictionaryRef ipv4 = SCDynamicStoreCopyValue(NULL, CFSTR("State:/Network/Global/IPv4"));
        char preferred[IFNAMSIZ];
        const char *interface = NULL;
        if (ipv4) {
            CFStringRef primary = CFDictionaryGetValue(ipv4, kSCDynamicStorePropNetPrimaryInterface);
            if (primary && CFStringGetCString(primary, preferred, sizeof preferred, kCFStringEncodingASCII)) interface = preferred;
            values[2] = nifm_ipv4_value(CFDictionaryGetValue(ipv4, kSCPropNetIPv4Router));
            CFRelease(ipv4);
        }
        values[0] = nifm_interface_ip(interface, &values[1]);
        CFDictionaryRef dns = SCDynamicStoreCopyValue(NULL, CFSTR("State:/Network/Global/DNS"));
        if (dns) {
            CFArrayRef servers = CFDictionaryGetValue(dns, kSCPropNetDNSServerAddresses);
            int found = 0;
            for (CFIndex i = 0; servers && i < CFArrayGetCount(servers) && found < 2; ++i) {
                uint32_t server = nifm_ipv4_value(CFArrayGetValueAtIndex(servers, i));
                if (server) values[3 + found++] = server;
            }
            CFRelease(dns);
        }
    }
#endif
    uint32_t *outputs[5] = {ip, mask, gateway, dns1, dns2};
    for (int i = 0; i < 5; ++i) if (outputs[i]) *outputs[i] = values[0] ? values[i] : 0;
    return values[0] ? RES_OK : RES_FAIL;
}

HLE_FORCE("_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", "reports the host IPv4 configuration in Grid0+ mode", Result, h_nifm_IpCfg,
          uint32_t *ip, uint32_t *mask, uint32_t *gateway, uint32_t *dns1, uint32_t *dns2) {
    return nifm_ip_config(ip, mask, gateway, dns1, dns2);
}
HLE_FORCE("_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", "reports the host IPv4 configuration in Grid0+ mode", Result, h_nifm_IpCfgCpp,
          uint32_t *ip, uint32_t *mask, uint32_t *gateway, uint32_t *dns1, uint32_t *dns2) {
    return nifm_ip_config(ip, mask, gateway, dns1, dns2);
}
HLE_FORCE("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", "no proxy in Grid0+ mode", Result, h_nifm_GetProxy, void *p) {
    if (!grid0_online || !p) return RES_FAIL;
    memset(p, 0, 0xaa); // SDK 20 copies exactly 0xaa bytes out of the network profile.
    return RES_OK;
}
HLE_FORCE("nnsslInitialize", "connects to the ssl service; the network library's global init needs it to succeed, offline creates no session (cut)", Result, h_ssl_Initialize, void) { return RES_OK; }
HLE_FORCE("nnsslFinalize", "pairs with nnsslInitialize (cut)", Result, h_ssl_Finalize, void) { return RES_OK; }

// ---------- BSD service: local UDP/EventFd work offline; remote networking stays unavailable ----------
// Local transports are used even by offline games: RakNet sends a startup datagram to itself in Divinity: Original Sin 2. No host socket is opened. Descriptors belong to
// this service, not Darwin's fd table, and stay small enough for games' fd_set arrays. Address/flag/error constants below are the Horizon/FreeBSD ABI (libnx's BSD service passes
// these structures/flags unchanged; FreeBSD11 sys/socket.h and netinet/in.h). IPv4 payloads retain packet boundaries; the per-endpoint queue holds at most256 packets/1MiB.
#define SK_ENETDOWN 50
static __thread int t_skerr = SK_ENETDOWN;
// Horizon uses Linux's errno values even though its socket ABI is BSD.
static int sk_guest_error(int native) {
#if TARGET_OS_OSX
    switch (native) {
    case 0: return 0;
#if ENOTSUP != EOPNOTSUPP
    case ENOTSUP: return 95;
#endif
#define DM_NET_ERRNO(name, code) case E##name: return code;
#include "socket_errno.inc"
    default: return 5; // EIO
    }
#else
    return native;
#endif
}

// The C socket callers can read errno directly from the SDK's libc.
static void sk_set_errno(int native) {
    t_skerr = native;
    if (guest_errno_location) *guest_errno_location() = sk_guest_error(native);
}
static int sk_error(int error) { sk_set_errno(error); return -1; }
static int sk_fail(void) { return sk_error(SK_ENETDOWN); }
int dm_sk_errno(void) { return guest_errno_location ? *guest_errno_location() : t_skerr; }
#define SKF(m, cname, ...) HLE_FORCE(m, "guest BSD descriptor service", int, cname, __VA_ARGS__)
void dm_guest_sleep_ns(int64_t ns);
void dm_guest_cond_wait_ns(pthread_cond_t *c, pthread_mutex_t *m, int64_t ns);
static int sk_idle(int64_t ms) { dm_guest_sleep_ns((ms < 0 ? 100 : ms) * 1000000); return 0; }
typedef struct { int32_t fd; int16_t events, revents; } sk_pollfd;
enum { EFD_MAX = 64, SK_POLLIN = 1, SK_POLLOUT = 4, SK_POLLRDNORM = 0x40, SK_POLLWRNORM = 4, SK_POLLNVAL = 0x20,
       SK_EBADF = 9, SK_EAGAIN = 35, SK_EINVAL = 22, SK_EMSGSIZE = 40, SK_EOPNOTSUPP = 45, SK_EADDRINUSE = 48, SK_ENOTCONN = 57,
       SK_NONBLOCK = 0x800, SK_NONBLOCK_BSD = 4, SK_MSG_PEEK = 2, SK_MSG_DONTWAIT = 0x80, SK_UDP = 2, SK_EFD = 1, SK_HOST = 3,
       SK_UDP_MAX = 65507, SK_QUEUE_MAX = 1024 * 1024, SK_PACKET_MAX = 256, SK_DEFAULT_BUF = 256 * 1024 };
typedef struct sk_packet { struct sk_packet *next; uint32_t addr; uint16_t port; size_t size; uint8_t data[]; } sk_packet;
static struct {
    uint64_t count, generation; int used, flags, fdflags, host_fd;
    uint32_t addr, peer_addr; uint16_t port, peer_port;
    int connected, shut_read, shut_write, reuse, broadcast, rcvbuf, sndbuf;
    int64_t recv_timeout, send_timeout; sk_packet *head, *tail; size_t queued; unsigned packets;
} g_efd[EFD_MAX];
static uint64_t g_sk_generation;
static uint16_t g_sk_ephemeral = 49152;
static pthread_mutex_t g_efd_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_efd_c = PTHREAD_COND_INITIALIZER;
static int sk_used(int fd) { return fd >= 0 && fd < EFD_MAX && g_efd[fd].used; }   // with g_efd_m held
static int efd_used(int fd) { return sk_used(fd) && g_efd[fd].used == SK_EFD; }
static int sk_new_locked(int kind) {
    for (int i = 0; i < EFD_MAX; i++) if (!g_efd[i].used) {
        memset(&g_efd[i], 0, sizeof g_efd[i]); g_efd[i].used = kind; g_efd[i].generation = ++g_sk_generation;
        g_efd[i].rcvbuf = g_efd[i].sndbuf = SK_DEFAULT_BUF; return i;
    }
    return sk_error(24);   // EMFILE
}
static int sk_udp_locked(int fd) { return sk_used(fd) && g_efd[fd].used == SK_UDP; }
static int efd_create(uint64_t v, int flags) {
    dm_host_mutex_lock(&g_efd_m); int fd = sk_new_locked(SK_EFD);
    if (fd >= 0) { g_efd[fd].count = v; g_efd[fd].flags = flags; }
    pthread_mutex_unlock(&g_efd_m); return fd;
}
#if TARGET_OS_OSX
// Dup under the descriptor lock so a concurrent close/reuse cannot direct an operation at a different socket.
enum { SK_NOT_HOST = -2 };
static int sk_host_dup_with_generation(int fd, uint64_t *generation) {
    int socket_fd = SK_NOT_HOST;
    dm_host_mutex_lock(&g_efd_m);
    if (sk_used(fd) && g_efd[fd].used == SK_HOST) {
        socket_fd = fcntl(g_efd[fd].host_fd, F_DUPFD_CLOEXEC, 0);
        if (socket_fd < 0) sk_set_errno(errno);
        else if (generation) *generation = g_efd[fd].generation;
    }
    pthread_mutex_unlock(&g_efd_m);
    return socket_fd;
}

static int sk_host_dup(int fd) { return sk_host_dup_with_generation(fd, NULL); }

int dm_sk_dup_tls(int fd, uint64_t *generation) {
    int native = sk_host_dup_with_generation(fd, generation);
    if (native < 0) return -1;
    int type;
    socklen_t size = sizeof type;
    if (getsockopt(native, SOL_SOCKET, SO_TYPE, &type, &size) || type != SOCK_STREAM) {
        close(native);
        return -1;
    }
    return native;
}

// A TLS connection owns the original descriptor unless the caller opted out.
// A close from another thread may have already recycled its guest number.
void dm_sk_close_tls(int fd, uint64_t generation) {
    int native = -1;
    dm_host_mutex_lock(&g_efd_m);
    if (sk_used(fd) && g_efd[fd].used == SK_HOST && g_efd[fd].generation == generation) {
        native = g_efd[fd].host_fd;
        g_efd[fd].used = 0;
        pthread_cond_broadcast(&g_efd_c);
    }
    pthread_mutex_unlock(&g_efd_m);
    if (native >= 0) { shutdown(native, SHUT_RDWR); close(native); }
}

static long sk_host_done(int socket_fd, long result) {
    int saved = errno;
    close(socket_fd);
    if (result < 0) sk_set_errno(saved);
    return result;
}

static void sk_log_nat(const char *action, const struct sockaddr_in *address, ssize_t result) {
    if (!grid0_online || address->sin_family != AF_INET) return;
    unsigned port = ntohs(address->sin_port);
    if (port != 10025 && port != 10125) return;
    int error = errno;
    static _Atomic unsigned messages;
    if (atomic_load(&messages) < 32 && atomic_fetch_add(&messages, 1) < 32)
        LOG("Grid0+ NAT %s port %u: %zd bytes, errno %d", action, port, result, result < 0 ? sk_guest_error(error) : 0);
    errno = error;
}

static int sk_host_socket(int type, int protocol, int guest_flags) {
    int fd = socket(AF_INET, type, protocol);
    if (fd < 0) return sk_error(errno);
    int one = 1;
    if ((guest_flags & 0x20000000) && fcntl(fd, F_SETFL, O_NONBLOCK) < 0) return (int)sk_host_done(fd, -1);
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0)
        return (int)sk_host_done(fd, -1);
    dm_host_mutex_lock(&g_efd_m);
    int guest = sk_new_locked(SK_HOST);
    if (guest >= 0) g_efd[guest].host_fd = fd;
    pthread_mutex_unlock(&g_efd_m);
    if (guest < 0) close(fd);
    return guest;
}

static int sk_host_address(const void *a, unsigned size, struct sockaddr_in *address, int allow_unspec) {
    if (!a || size < sizeof *address) return sk_error(SK_EINVAL);
    memcpy(address, a, sizeof *address);
    if ((address->sin_len && address->sin_len != sizeof *address) ||
        (address->sin_family != AF_INET && !(allow_unspec && address->sin_family == AF_UNSPEC)))
        return sk_error(SK_EINVAL);
    address->sin_len = sizeof *address;
    return 0;
}

static int sk_host_flags(int guest) {
    // The service accepts the guest flags explicitly and suppresses SIGPIPE through SO_NOSIGPIPE.
    return (guest & SK_MSG_DONTWAIT ? MSG_DONTWAIT : 0) | (guest & SK_MSG_PEEK ? MSG_PEEK : 0) |
           (guest & 4 ? MSG_DONTROUTE : 0);
}
#endif

int dm_sk_socket(int family, int type, int protocol) {
#if TARGET_OS_OSX
    int base_type = type & ~0x30000000;
    if (family == 2 && (base_type == 1 || base_type == 2) && sk_host_enabled()) return sk_host_socket(base_type, protocol, type);
#endif
    if (family != 2 || type != 2 || (protocol && protocol != 17)) return sk_fail();
    dm_host_mutex_lock(&g_efd_m); int fd = sk_new_locked(SK_UDP); pthread_mutex_unlock(&g_efd_m); return fd;
}
int dm_sk_close(int fd) {
    dm_host_mutex_lock(&g_efd_m);
    if (!sk_used(fd)) { pthread_mutex_unlock(&g_efd_m); return sk_fail(); }
#if TARGET_OS_OSX
    if (g_efd[fd].used == SK_HOST) {
        int socket_fd = g_efd[fd].host_fd;
        g_efd[fd].used = 0;
        pthread_cond_broadcast(&g_efd_c);
        pthread_mutex_unlock(&g_efd_m);
        shutdown(socket_fd, SHUT_RDWR);
        return close(socket_fd) < 0 ? sk_error(errno) : 0;
    }
#endif
    sk_packet *p = g_efd[fd].head;
    while (p) { sk_packet *next = p->next; free(p); p = next; }
    g_efd[fd].head = g_efd[fd].tail = NULL; g_efd[fd].used = 0; pthread_cond_broadcast(&g_efd_c);
    pthread_mutex_unlock(&g_efd_m); return 0;
}
static int efd_read(int fd, uint64_t *out) {
    dm_host_mutex_lock(&g_efd_m); int r = -1;
    uint64_t gen = efd_used(fd) ? g_efd[fd].generation : 0;
    for (;;) {
        if (!efd_used(fd) || g_efd[fd].generation != gen) { sk_set_errno(SK_EBADF); break; }
        uint64_t *c = &g_efd[fd].count; int f = g_efd[fd].flags;
        if (*c) { if (f & 1) { *out = 1; *c -= 1; } else { *out = *c; *c = 0; } r = 0; break; }
        if (f & 6) { sk_set_errno(SK_EAGAIN); break; }
        dm_guest_cond_wait_ns(&g_efd_c, &g_efd_m, dm_detclock_enabled() ? 1000000 : 100000000);
    }
    pthread_mutex_unlock(&g_efd_m); return r;
}
static int efd_write(int fd, uint64_t v) {
    dm_host_mutex_lock(&g_efd_m); int ok = efd_used(fd);
    if (ok) { g_efd[fd].count += v; pthread_cond_broadcast(&g_efd_c); }
    pthread_mutex_unlock(&g_efd_m); return ok ? 0 : sk_error(SK_EBADF);
}
// sockaddr_in is {u8 length, u8 family, u16 port, u32 address, padding}, port/address in network byte order. sin_len may be zero in hand-written game code.
static int sk_addr_read(const void *a, unsigned n, uint32_t *addr, uint16_t *port) {
    if (!a || n < 16) return sk_error(SK_EINVAL);
    const uint8_t *b = a;
    if (b[1] != 2 || (b[0] && b[0] != 16)) return sk_error(SK_EINVAL);
    *port = (uint16_t)((unsigned)b[2] << 8 | b[3]);
    *addr = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    if (*addr && (*addr >> 24) != 127) return sk_fail();
    return 0;
}
static int sk_addr_write(void *a, unsigned *n, uint32_t addr, uint16_t port) {
    if (!a) return 0;
    if (!n) return sk_error(SK_EINVAL);
    uint8_t b[16] = {16, 2, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr};
    memcpy(a, b, *n < sizeof b ? *n : sizeof b); *n = sizeof b; return 0;
}
static int sk_port_free(int fd, uint32_t addr, uint16_t port) {
    for (int i = 0; i < EFD_MAX; i++) if (i != fd && sk_udp_locked(i) && g_efd[i].port == port && (!addr || !g_efd[i].addr || addr == g_efd[i].addr)) {
        int both = g_efd[i].reuse & g_efd[fd].reuse;
        if (!(both & 0x200) && !((both & 4) && addr != g_efd[i].addr)) return 0;
    }
    return 1;
}
static int sk_bind_locked(int fd, uint32_t addr, uint16_t port) {
    if (g_efd[fd].port) return sk_error(SK_EINVAL);
    if (!port) {
        for (unsigned i = 0; i < 16384; i++) {
            uint16_t candidate = g_sk_ephemeral; g_sk_ephemeral = candidate == 65535 ? 49152 : (uint16_t)(candidate + 1);
            if (sk_port_free(fd, addr, candidate)) { port = candidate; break; }
        }
        if (!port) return sk_error(SK_EADDRINUSE);
    } else if (!sk_port_free(fd, addr, port)) return sk_error(SK_EADDRINUSE);
    g_efd[fd].addr = addr; g_efd[fd].port = port; return 0;
}
int dm_sk_bind(int fd, const void *a, unsigned n) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        struct sockaddr_in address;
        if (sk_host_address(a, n, &address, 0)) { close(socket_fd); return -1; }
        return (int)sk_host_done(socket_fd, bind(socket_fd, (struct sockaddr *)&address, sizeof address));
    }
#endif
    uint32_t addr; uint16_t port; if (sk_addr_read(a, n, &addr, &port)) return -1;
    dm_host_mutex_lock(&g_efd_m); int r = sk_udp_locked(fd) ? sk_bind_locked(fd, addr, port) : sk_error(SK_EBADF); pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_connect(int fd, const void *a, unsigned n) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        struct sockaddr_in address;
        if (sk_host_address(a, n, &address, 1)) { close(socket_fd); return -1; }
        dm_host_work++;
        int result = connect(socket_fd, (struct sockaddr *)&address, sizeof address);
        dm_host_work--;
        return (int)sk_host_done(socket_fd, result);
    }
#endif
    uint32_t addr = 0; uint16_t port = 0; int disconnect = a && n >= 2 && ((const uint8_t *)a)[1] == 0;
    if (!disconnect && sk_addr_read(a, n, &addr, &port)) return -1;
    if (!disconnect && !port) return sk_error(SK_EINVAL);
    dm_host_mutex_lock(&g_efd_m); int r = 0;
    if (!sk_udp_locked(fd)) r = sk_error(SK_EBADF);
    else if (!g_efd[fd].port && sk_bind_locked(fd, 0, 0)) r = -1;
    else { g_efd[fd].connected = !disconnect; g_efd[fd].peer_addr = addr ? addr : 0x7f000001; g_efd[fd].peer_port = port; }
    pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_name(int fd, void *a, unsigned *n, int peer) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        if (!a || !n) { close(socket_fd); return sk_error(SK_EINVAL); }
        socklen_t length = *n;
        int result = peer ? getpeername(socket_fd, a, &length) : getsockname(socket_fd, a, &length);
        if (!result) *n = length;
        return (int)sk_host_done(socket_fd, result);
    }
#endif
    if (!a || !n) return sk_error(SK_EINVAL);
    dm_host_mutex_lock(&g_efd_m); int r;
    if (!sk_udp_locked(fd)) r = sk_error(SK_EBADF);
    else if (peer && !g_efd[fd].connected) r = sk_error(SK_ENOTCONN);
    else r = sk_addr_write(a, n, peer ? g_efd[fd].peer_addr : g_efd[fd].addr, peer ? g_efd[fd].peer_port : g_efd[fd].port);
    pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_shutdown(int fd, int how) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        return (int)sk_host_done(socket_fd, shutdown(socket_fd, how));
    }
#endif
    dm_host_mutex_lock(&g_efd_m); int r = 0;
    if (!sk_udp_locked(fd)) r = sk_error(SK_EBADF);
    else if (how < 0 || how > 2) r = sk_error(SK_EINVAL);
    else if (!g_efd[fd].connected) r = sk_error(SK_ENOTCONN);
    else { if (how != 1) g_efd[fd].shut_read = 1; if (how != 0) g_efd[fd].shut_write = 1; pthread_cond_broadcast(&g_efd_c); }
    pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_fcntl(int fd, int cmd, int value) {
    dm_host_mutex_lock(&g_efd_m); int r = 0;
    if (!sk_used(fd)) r = sk_error(SK_EBADF);
    else if (cmd == 1) r = g_efd[fd].fdflags;
    else if (cmd == 2) g_efd[fd].fdflags = value & 1;
#if TARGET_OS_OSX
    else if (g_efd[fd].used == SK_HOST) {
        int host = g_efd[fd].host_fd;
        if (cmd == 3) { int flags = fcntl(host, F_GETFL); r = flags < 0 ? sk_error(errno) : (flags & O_NONBLOCK ? SK_NONBLOCK : 0); }
        else if (cmd == 4) { int flags = fcntl(host, F_GETFL); r = flags < 0 || fcntl(host, F_SETFL, (flags & ~O_NONBLOCK) | (value & (SK_NONBLOCK | SK_NONBLOCK_BSD) ? O_NONBLOCK : 0)) < 0 ? sk_error(errno) : 0; }
        else r = sk_error(SK_EINVAL);
    }
#endif
    else if (cmd == 3) r = g_efd[fd].used == SK_EFD ? (g_efd[fd].flags & 6 ? SK_NONBLOCK : 0) : g_efd[fd].flags;
    else if (cmd == 4) { if (g_efd[fd].used == SK_EFD) g_efd[fd].flags = (g_efd[fd].flags & ~6) | (value & SK_NONBLOCK ? 2 : 0); else g_efd[fd].flags = value & SK_NONBLOCK; }
    else r = sk_error(SK_EINVAL);
    pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_setopt(int fd, int level, int option, const void *value, unsigned size) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        if (!value) { close(socket_fd); return sk_error(SK_EINVAL); }
        if (level == 0xffff && option == 0x1016 && size >= sizeof(int)) {
            close(socket_fd); return sk_error(ENOPROTOOPT);
        }
        if (level == 0xffff && (option == 0x1005 || option == 0x1006)) {
            struct timeval native;
            int64_t guest[2];
            if (size < sizeof guest) { close(socket_fd); return sk_error(SK_EINVAL); }
            memcpy(guest, value, sizeof guest);
            if (guest[0] < 0 || guest[1] < 0 || guest[1] >= 1000000) { close(socket_fd); return sk_error(SK_EINVAL); }
            native = (struct timeval){.tv_sec = guest[0], .tv_usec = (int)guest[1]};
            return (int)sk_host_done(socket_fd, setsockopt(socket_fd, SOL_SOCKET, option, &native, sizeof native));
        }
        return (int)sk_host_done(socket_fd, setsockopt(socket_fd, level, option, value, size));
    }
#endif
    if (!value) return sk_error(SK_EINVAL);
    dm_host_mutex_lock(&g_efd_m); int r = 0;
    if (!sk_udp_locked(fd)) r = sk_error(SK_EBADF);
    else if (level == 0xffff && (option == 0x1006 || option == 0x1005) && size >= 16) {
        int64_t tv[2]; memcpy(tv, value, sizeof tv);
        if (tv[0] < 0 || tv[0] > INT64_MAX / 1000000000 - 1 || tv[1] < 0 || tv[1] >= 1000000) r = sk_error(SK_EINVAL);
        else if (option == 0x1006) g_efd[fd].recv_timeout = tv[0] * 1000000000 + tv[1] * 1000;
        else g_efd[fd].send_timeout = tv[0] * 1000000000 + tv[1] * 1000;
    } else if (level == 0xffff && size >= sizeof(int)) {
        int v; memcpy(&v, value, sizeof v);
        if (option == 4 || option == 0x200) { g_efd[fd].reuse &= ~option; if (v) g_efd[fd].reuse |= option; }
        else if (option == 0x20) g_efd[fd].broadcast = !!v;
        else if (option == 0x1001 || option == 0x1002) {
            if (v <= 0) r = sk_error(SK_EINVAL);
            else { if (v > SK_QUEUE_MAX) v = SK_QUEUE_MAX; if (option == 0x1001) g_efd[fd].sndbuf = v; else g_efd[fd].rcvbuf = v; }
        } else r = sk_error(42);   // ENOPROTOOPT
    } else r = sk_error(42);
    pthread_mutex_unlock(&g_efd_m); return r;
}
int dm_sk_getopt(int fd, int level, int option, void *value, unsigned *size) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        if (!value || !size) { close(socket_fd); return sk_error(SK_EINVAL); }
        if (level == 0xffff && option == 0x1016 && *size >= sizeof(int)) {
            int type; socklen_t length = sizeof type;
            int result = getsockopt(socket_fd, SOL_SOCKET, SO_TYPE, &type, &length);
            if (!result) { int protocol = type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP; memcpy(value, &protocol, sizeof protocol); *size = sizeof protocol; }
            return (int)sk_host_done(socket_fd, result);
        }
        if (level == 0xffff && (option == 0x1005 || option == 0x1006)) {
            struct timeval native;
            int64_t guest[2];
            if (*size < sizeof guest) { close(socket_fd); return sk_error(SK_EINVAL); }
            socklen_t length = sizeof native;
            int result = getsockopt(socket_fd, SOL_SOCKET, option, &native, &length);
            if (!result) { guest[0] = native.tv_sec; guest[1] = native.tv_usec; memcpy(value, guest, sizeof guest); *size = sizeof guest; }
            return (int)sk_host_done(socket_fd, result);
        }
        socklen_t length = *size;
        int result = getsockopt(socket_fd, level, option, value, &length);
        if (!result) {
            if (grid0_online && level == SOL_SOCKET && option == SO_ERROR && length == sizeof(int)) {
                int pending;
                memcpy(&pending, value, sizeof pending);
                pending = sk_guest_error(pending);
                memcpy(value, &pending, sizeof pending);
            }
            *size = length;
        }
        return (int)sk_host_done(socket_fd, result);
    }
#endif
    if (!value || !size) return sk_error(SK_EINVAL);
    dm_host_mutex_lock(&g_efd_m); int r = 0, v = 0;
    if (!sk_udp_locked(fd)) r = sk_error(SK_EBADF);
    else if (level != 0xffff) r = sk_error(42);
    else if ((option == 0x1006 || option == 0x1005) && *size >= 16) {
        int64_t ns = option == 0x1006 ? g_efd[fd].recv_timeout : g_efd[fd].send_timeout;
        int64_t tv[2] = {ns / 1000000000, ns % 1000000000 / 1000}; memcpy(value, tv, sizeof tv); *size = sizeof tv;
    } else if (*size < sizeof v) r = sk_error(SK_EINVAL);
    else {
        if (option == 0x1008) v = 2; else if (option == 0x1007) v = 0; else if (option == 0x1016) v = 17;
        else if (option == 4 || option == 0x200) v = !!(g_efd[fd].reuse & option);
        else if (option == 0x20) v = g_efd[fd].broadcast;
        else if (option == 0x1001) v = g_efd[fd].sndbuf; else if (option == 0x1002) v = g_efd[fd].rcvbuf;
        else r = sk_error(42);
        if (!r) { memcpy(value, &v, sizeof v); *size = sizeof v; }
    }
    pthread_mutex_unlock(&g_efd_m); return r;
}
long dm_sk_sendto(int fd, const void *data, unsigned long n, int flags, const void *a, unsigned al) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        struct sockaddr_in address;
        if ((!data && n) || (a && sk_host_address(a, al, &address, 0))) { close(socket_fd); return sk_error(SK_EINVAL); }
        if (flags & ~(SK_MSG_DONTWAIT | 4 | 0x20000)) { close(socket_fd); return sk_error(SK_EOPNOTSUPP); }
        dm_host_work++;
        ssize_t result = a ? sendto(socket_fd, data, n, sk_host_flags(flags), (struct sockaddr *)&address, sizeof address) : send(socket_fd, data, n, sk_host_flags(flags));
        dm_host_work--;
        if (a) sk_log_nat("send", &address, result);
        return sk_host_done(socket_fd, result);
    }
#endif
    if ((!data && n) || n > SK_UDP_MAX) return sk_error(n > SK_UDP_MAX ? SK_EMSGSIZE : SK_EINVAL);
    if (flags & ~(SK_MSG_DONTWAIT | 4 | 0x20000)) return sk_error(SK_EOPNOTSUPP);
    uint32_t addr = 0; uint16_t port = 0; if (a && sk_addr_read(a, al, &addr, &port)) return -1;
    dm_host_mutex_lock(&g_efd_m); long r = -1;
    if (!sk_udp_locked(fd)) { sk_set_errno(SK_EBADF); goto done; }
    if (g_efd[fd].shut_write) { sk_set_errno(32); goto done; }
    if (!a) { if (!g_efd[fd].connected) { sk_set_errno(39); goto done; } addr = g_efd[fd].peer_addr; port = g_efd[fd].peer_port; }
    if (!port) { sk_set_errno(SK_EINVAL); goto done; }
    if (!addr) addr = 0x7f000001;
    if (!g_efd[fd].port && sk_bind_locked(fd, 0, 0)) goto done;
    uint32_t src = g_efd[fd].addr ? g_efd[fd].addr : 0x7f000001;
    int target = -1, specificity = -1;
    for (int i = 0; i < EFD_MAX; i++) if (sk_udp_locked(i) && !g_efd[i].shut_read && g_efd[i].port == port && (!g_efd[i].addr || g_efd[i].addr == addr)) {
        if (g_efd[i].connected && (g_efd[i].peer_addr != src || g_efd[i].peer_port != g_efd[fd].port)) continue;
        int score = (g_efd[i].addr != 0) + 2 * g_efd[i].connected;
        if (score > specificity) { target = i; specificity = score; }
    }
    if (target >= 0) { int i = target;
        // UDP drops a datagram when the receive queue is full; the sender still succeeds, as it has no delivery acknowledgement.
        if (g_efd[i].packets < SK_PACKET_MAX && n <= (size_t)g_efd[i].rcvbuf && g_efd[i].queued <= (size_t)g_efd[i].rcvbuf - n) {
            sk_packet *p = malloc(sizeof *p + n);
            if (!p) { sk_set_errno(55); goto done; }   // ENOBUFS
            p->next = NULL; p->addr = src; p->port = g_efd[fd].port; p->size = n; if (n) memcpy(p->data, data, n);
            if (g_efd[i].tail) g_efd[i].tail->next = p; else g_efd[i].head = p;
            g_efd[i].tail = p; g_efd[i].queued += n; g_efd[i].packets++; pthread_cond_broadcast(&g_efd_c);
        }
    }
    r = (long)n;
done:
    pthread_mutex_unlock(&g_efd_m); return r;
}
long dm_sk_read(int fd, void *data, unsigned long size) {
    dm_host_mutex_lock(&g_efd_m); int event = efd_used(fd); pthread_mutex_unlock(&g_efd_m);
    if (!event) return dm_sk_recvfrom(fd, data, size, 0, NULL, NULL);
    if (!data || size < sizeof(uint64_t)) return sk_error(SK_EINVAL);
    uint64_t v; if (efd_read(fd, &v)) return -1; memcpy(data, &v, sizeof v); return sizeof v;
}
long dm_sk_write(int fd, const void *data, unsigned long size) {
    dm_host_mutex_lock(&g_efd_m); int event = efd_used(fd); pthread_mutex_unlock(&g_efd_m);
    if (!event) return dm_sk_sendto(fd, data, size, 0, NULL, 0);
    if (!data || size < sizeof(uint64_t)) return sk_error(SK_EINVAL);
    uint64_t v; memcpy(&v, data, sizeof v); return efd_write(fd, v) ? -1 : (long)sizeof v;
}
long dm_sk_recvfrom(int fd, void *data, unsigned long n, int flags, void *a, unsigned *al) {
#if TARGET_OS_OSX
    int socket_fd = sk_host_dup(fd);
    if (socket_fd != SK_NOT_HOST) {
        if (socket_fd < 0) return -1;
        if ((!data && n) || (a && !al)) { close(socket_fd); return sk_error(SK_EINVAL); }
        if (flags & ~(SK_MSG_DONTWAIT | SK_MSG_PEEK)) { close(socket_fd); return sk_error(SK_EOPNOTSUPP); }
        socklen_t length = a ? *al : 0;
        dm_host_work++;
        ssize_t result = a ? recvfrom(socket_fd, data, n, sk_host_flags(flags), a, &length) : recv(socket_fd, data, n, sk_host_flags(flags));
        dm_host_work--;
        if (result >= 0 && a) {
            if (grid0_online && *al >= sizeof(struct sockaddr_in) && length >= sizeof(struct sockaddr_in)) {
                struct sockaddr_in source;
                memcpy(&source, a, sizeof source);
                sk_log_nat("receive", &source, result);
            }
            *al = length;
        }
        return sk_host_done(socket_fd, result);
    }
#endif
    if ((!data && n) || (a && !al)) return sk_error(SK_EINVAL);
    if (flags & ~(SK_MSG_DONTWAIT | SK_MSG_PEEK)) return sk_error(SK_EOPNOTSUPP);
    dm_host_mutex_lock(&g_efd_m); long r = -1;
    if (!sk_udp_locked(fd)) { sk_set_errno(SK_EBADF); goto done; }
    uint64_t gen = g_efd[fd].generation, start = guest_ns();
    for (;;) {
        if (!sk_udp_locked(fd) || g_efd[fd].generation != gen) { sk_set_errno(SK_EBADF); break; }
        sk_packet *p = g_efd[fd].head;
        if (p) {
            size_t copied = n < p->size ? n : p->size; if (copied) memcpy(data, p->data, copied); sk_addr_write(a, al, p->addr, p->port); r = (long)copied;
            if (!(flags & SK_MSG_PEEK)) { g_efd[fd].head = p->next; if (!p->next) g_efd[fd].tail = NULL; g_efd[fd].queued -= p->size; g_efd[fd].packets--; free(p); }
            break;
        }
        if (g_efd[fd].shut_read) { r = 0; break; }
        if (flags & SK_MSG_DONTWAIT || g_efd[fd].flags & SK_NONBLOCK) { sk_set_errno(SK_EAGAIN); break; }
        int64_t left = g_efd[fd].recv_timeout ? g_efd[fd].recv_timeout - (int64_t)(guest_ns() - start) : 100000000;
        if (left <= 0) { sk_set_errno(SK_EAGAIN); break; }
        if (dm_detclock_enabled() && left > 1000000) left = 1000000;
        dm_guest_cond_wait_ns(&g_efd_c, &g_efd_m, left);
    }
done:
    pthread_mutex_unlock(&g_efd_m); return r;
}

// Horizon and Darwin use the same 64-bit msghdr/iovec layout. Ancillary
// messages need separate translation and aren't used by Grid0+'s TCP clients.
static long sk_message(int fd, const struct msghdr *input, struct msghdr *output, int flags) {
#if TARGET_OS_OSX
    int sending = output == NULL;
    int allowed = sending ? SK_MSG_DONTWAIT | 4 | 0x20000 : SK_MSG_DONTWAIT | SK_MSG_PEEK | 0x40;
    if (!input || (input->msg_iovlen && !input->msg_iov)) return sk_error(SK_EINVAL);
    if (input->msg_controllen || (flags & ~allowed)) return sk_error(EOPNOTSUPP);
    int native = sk_host_dup(fd);
    if (native == SK_NOT_HOST) return sk_fail();
    if (native < 0) return -1;
    struct msghdr message = *input;
    struct sockaddr_in address;
    if (sending && message.msg_name) {
        if (sk_host_address(message.msg_name, message.msg_namelen, &address, 0)) {
            close(native);
            return -1;
        }
        message.msg_name = &address;
        message.msg_namelen = sizeof address;
    }
    int native_flags = sk_host_flags(flags) | (!sending && (flags & 0x40) ? MSG_WAITALL : 0);
    dm_host_work++;
    ssize_t result = sending ? sendmsg(native, &message, native_flags) : recvmsg(native, &message, native_flags);
    dm_host_work--;
    if (result >= 0 && output) {
        output->msg_namelen = message.msg_namelen;
        output->msg_controllen = message.msg_controllen;
        output->msg_flags = message.msg_flags & (MSG_EOR | MSG_TRUNC | MSG_CTRUNC);
    }
    return sk_host_done(native, result);
#else
    (void)fd; (void)input; (void)output; (void)flags;
    return sk_fail();
#endif
}
// Closed/reused descriptors from this wait report POLLNVAL. Descriptors the host never made retain the prior offline behavior: nothing ready at the timeout.
static int efd_ready(sk_pollfd *p, uint64_t n, uint64_t open, const uint64_t generation[EFD_MAX]) {
    int ready = 0;
    for (uint64_t i = 0; i < n; i++) {
        p[i].revents = 0; int fd = p[i].fd;
        if (fd < 0 || fd >= EFD_MAX || !(open >> fd & 1)) continue;
        if (!sk_used(fd) || g_efd[fd].generation != generation[fd]) { p[i].revents = SK_POLLNVAL; ready++; continue; }
#if TARGET_OS_OSX
        if (g_efd[fd].used == SK_HOST) {
            struct pollfd native = {.fd = g_efd[fd].host_fd, .events = p[i].events};
            if (poll(&native, 1, 0) > 0) { p[i].revents = native.revents; ready++; }
            continue;
        }
#endif
        if (g_efd[fd].used == SK_EFD ? g_efd[fd].count != 0 : (g_efd[fd].head != NULL || g_efd[fd].shut_read)) p[i].revents |= p[i].events & (SK_POLLIN | SK_POLLRDNORM);
        if (g_efd[fd].used == SK_EFD || !g_efd[fd].shut_write) p[i].revents |= p[i].events & (SK_POLLOUT | SK_POLLWRNORM);
        if (p[i].revents) ready++;
    }
    return ready;
}
int dm_sk_poll(void *fds, uint64_t n, int ms) {
    sk_pollfd *p = fds; uint64_t open = 0, generation[EFD_MAX] = {0};
    if (!p && n) return sk_error(SK_EINVAL);
    dm_host_mutex_lock(&g_efd_m);
    int64_t max_wait = dm_detclock_enabled() ? 1000000 : INT64_MAX;
    for (uint64_t i = 0; i < n; i++) if (p[i].fd >= 0 && sk_used(p[i].fd)) {
        open |= 1ull << p[i].fd;
        generation[p[i].fd] = g_efd[p[i].fd].generation;
        if (g_efd[p[i].fd].used == SK_HOST && max_wait > 5000000) max_wait = 5000000;
    }
    for (uint64_t i = 0; i < n; i++) p[i].revents = 0;
    if (!open) { pthread_mutex_unlock(&g_efd_m); return sk_idle(ms); }
    // Periodically return from an endless wait, as before, so guest garbage collection/shutdown can observe a thread outside the host hook.
    int64_t limit = (ms < 0 ? 100 : (int64_t)ms) * 1000000; uint64_t start = guest_ns(); int ready;
    while (!(ready = efd_ready(p, n, open, generation))) {
        int64_t left = limit - (int64_t)(guest_ns() - start); if (left <= 0) break;
        dm_guest_cond_wait_ns(&g_efd_c, &g_efd_m, left > max_wait ? max_wait : left);
    }
    pthread_mutex_unlock(&g_efd_m); return ready;
}
// fd_set is1024 bits; timeval is {i64 seconds, i64 microseconds}. Only this service's small descriptors can become ready.
int dm_sk_select(int nfds, uint64_t *r, uint64_t *w, uint64_t *e, const int64_t *tv) {
    uint64_t *sets[3] = {r, w, e}; static const int16_t ask[3] = {SK_POLLIN, SK_POLLOUT, 0}; sk_pollfd p[EFD_MAX]; int np = 0;
    if (nfds < 0 || (tv && (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000))) return sk_error(SK_EINVAL);
    if (nfds > 1024) nfds = 1024;
    for (int fd = 0; fd < nfds && fd < EFD_MAX; fd++) { int in = 0; int16_t ev = 0;
        for (int k = 0; k < 3; k++) if (sets[k] && sets[k][fd >> 6] >> (fd & 63) & 1) { in = 1; ev |= ask[k]; }
        if (in) p[np++] = (sk_pollfd){fd, ev, 0};
    }
    int64_t ms = tv ? (tv[0] > 0x7fffffff / 1000 ? 0x7fffffff : tv[0] * 1000 + tv[1] / 1000) : -1;
    if (ms > 0x7fffffff) ms = 0x7fffffff;
    dm_sk_poll(p, (uint64_t)np, (int)ms);
    for (int k = 0; k < 3; k++) if (sets[k]) for (int fd = 0; fd < nfds; fd++) sets[k][fd >> 6] &= ~(1ull << (fd & 63));
    int n = 0;
    for (int i = 0; i < np; i++) {
        if (p[i].revents & SK_POLLNVAL) return sk_error(SK_EBADF);
        if (p[i].revents & (SK_POLLIN | SK_POLLRDNORM) && r) { r[p[i].fd >> 6] |= 1ull << (p[i].fd & 63); n++; }
        if (p[i].revents & SK_POLLOUT && w) { w[p[i].fd >> 6] |= 1ull << (p[i].fd & 63); n++; }
    }
    return n;
}
SKF("_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", h_sk_Socket, int a, int b, int c) { return dm_sk_socket(a, b, c); }
SKF("_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", h_sk_Bind, int s, const void *a, unsigned n) { return dm_sk_bind(s, a, n); }
SKF("_ZN2nn6socket7ConnectEiPKNS0_8SockAddrEj", h_sk_Connect, int s, const void *a, unsigned n) { return dm_sk_connect(s, a, n); }
SKF("_ZN2nn6socket6ListenEii", h_sk_Listen, int s, int n) { (void)s; (void)n; return sk_fail(); }
SKF("_ZN2nn6socket6AcceptEiPNS0_8SockAddrEPj", h_sk_Accept, int s, void *a, unsigned *n) { (void)s; (void)a; (void)n; return sk_fail(); }
SKF("_ZN2nn6socket5CloseEi", h_sk_Close, int s) { return dm_sk_close(s); }
SKF("_ZN2nn6socket11GetPeerNameEiPNS0_8SockAddrEPj", h_sk_GetPeerName, int s, void *a, unsigned *n) { return dm_sk_name(s, a, n, 1); }
SKF("_ZN2nn6socket11GetSockNameEiPNS0_8SockAddrEPj", h_sk_GetSockName, int s, void *a, unsigned *n) { return dm_sk_name(s, a, n, 0); }
SKF("_ZN2nn6socket10GetSockOptEiNS0_5LevelENS0_6OptionEPvPj", h_sk_GetSockOpt, int s, int l, int o, void *v, unsigned *n) { return dm_sk_getopt(s, l, o, v, n); }
SKF("_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", h_sk_SetSockOpt, int s, int l, int o, const void *v, unsigned n) { return dm_sk_setopt(s, l, o, v, n); }
SKF("_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz", h_sk_Fcntl, int s, int c, int v) { return dm_sk_fcntl(s, c, v); }
// SDK 21 overloads Star Fox imports: plain sockaddr, the ShutdownMethod enum, Read / Write and a name lookup without options; SetAllocator keeps nothing, as no session is created
SKF("_ZN2nn6socket11GetPeerNameEiP8sockaddrPj", h_sk_GetPeerName21, int s, void *a, unsigned *n) { return dm_sk_name(s, a, n, 1); }
SKF("_ZN2nn6socket8ShutdownEiNS0_14ShutdownMethodE", h_sk_Shutdown21, int s, int how) { return dm_sk_shutdown(s, how); }
HLE_FORCE("_ZN2nn6socket4ReadEiPvm", "local UDP/EventFd (offline BSD service)", long, h_sk_Read, int s, void *b, unsigned long n) { return dm_sk_read(s, b, n); }
HLE_FORCE("_ZN2nn6socket5WriteEiPKvm", "local UDP/EventFd (offline BSD service)", long, h_sk_Write, int s, const void *b, unsigned long n) { return dm_sk_write(s, b, n); }
// The original launcher supports a host with no port or with an explicit IPv4 TLS port.
#define GRID0_DEFAULT "login.doughston.dev"
#if TARGET_OS_OSX
static int dns_suffix(const char *name, size_t size, const char *suffix) {
    size_t n = strlen(suffix);
    return size >= n && !strncasecmp(name + size - n, suffix, n) && (size == n || name[size - n - 1] == '.');
}
#endif

int dm_net_grid0_hostname(const char *host) {
#if TARGET_OS_OSX
    static const char *const domains[] = {
        "nintendo.com",        "nintendo.net",          "nintendo.jp",       "nintendo.co.jp", "nintendo.co.uk",
        "nintendo-europe.com", "nintendowifi.net",      "nintendo.es",       "nintendo.co.kr", "nintendo.tw",
        "nintendo.com.hk",     "nintendo.com.au",       "nintendo.co.nz",    "nintendo.at",    "nintendo.be",
        "nintendods.cz",       "nintendo.dk",           "nintendo.de",       "nintendo.fi",    "nintendo.fr",
        "nintendo.gr",         "nintendo.hu",           "nintendo.it",       "nintendo.nl",    "nintendo.no",
        "nintendo.pt",         "nintendo.ru",           "nintendo.co.za",    "nintendo.se",    "nintendo.ch",
        "nintendoswitch.com",  "nintendoswitch.com.cn", "nintendoswitch.cn",
    };
    if (!host || !*host) return 0;
    size_t n = strlen(host);
    if (host[n - 1] == '.') n--;
    for (size_t i = 0; i < sizeof domains / sizeof *domains; i++) if (dns_suffix(host, n, domains[i])) return 1;
#else
    (void)host;
#endif
    return 0;
}

#if TARGET_OS_OSX
static const char *dns_grid0_target(const char *host, const char **service, char address[256]) {
    const char *configured = getenv("DM_GRID0_SERVER");
    if (!configured || !*configured) configured = GRID0_DEFAULT;
    const char *colon = strchr(configured, ':');
    size_t n = colon ? (size_t)(colon - configured) : strlen(configured);
    if (!n || n >= 256) return NULL;
    memcpy(address, configured, n);
    address[n] = 0;
    if (strspn(address, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != n) return NULL;
    if (!strcmp(address, "89.168.58.206") && !colon) strcpy(address, GRID0_DEFAULT);
    if (!strncasecmp(host, "nncs2", 5) && !strcasecmp(address, GRID0_DEFAULT) && !colon)
        return "145.241.167.178";
    if (colon && *service && (!strcmp(*service, "443") || !strcmp(*service, "https"))) {
        const char *port = colon + 1;
        if (!*port || strspn(port, "0123456789") != strlen(port) || strtol(port, NULL, 10) > 65535 || strtol(port, NULL, 10) <= 0)
            return NULL;
        *service = port;
    }
    return address;
}
#endif

int dm_sk_getaddrinfo(const char *host, const char *service, const void *hint, void **result) {
    if (!result) return 4; // EAI_FAIL
    *result = NULL;
#if TARGET_OS_OSX
    if (!sk_host_enabled()) return 4;
    struct addrinfo native = {.ai_family = AF_INET}, *list = NULL;
    if (hint) {
        int32_t flags[4];
        memcpy(flags, hint, sizeof flags);
        if (flags[1] != AF_UNSPEC && flags[1] != AF_INET) return EAI_FAMILY;
        native.ai_flags = flags[0] & (AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST | AI_NUMERICSERV);
        native.ai_socktype = flags[2];
        native.ai_protocol = flags[3];
    }
    char address[256];
    const char *target = host;
    if (grid0_online && dm_net_grid0_hostname(host)) {
        target = dns_grid0_target(host, &service, address);
        if (!target) return EAI_NONAME;
        native.ai_flags &= ~(AI_CANONNAME | AI_NUMERICHOST);
        static _Atomic unsigned route_log;
        if (atomic_load(&route_log) < 20 && atomic_fetch_add(&route_log, 1) < 20)
            LOG("Grid0+ DNS: %s routed to %s", host, target);
    } else if (grid0_online && host) {
        struct in_addr numeric;
        // Peer IPv4 addresses are allowed. Console service names must use Grid0+ routing.
        if (inet_pton(AF_INET, host, &numeric) != 1) return EAI_NONAME;
    }
    dm_host_work++;
    int status = getaddrinfo(target, service, &native, &list);
    dm_host_work--;
    if (status) return status;
    *result = list;
    return 0;
#else
    (void)host; (void)service; (void)hint;
    return 4;
#endif
}

void dm_sk_freeaddrinfo(void *list) {
#if TARGET_OS_OSX
    if (list) freeaddrinfo(list);
#else
    (void)list;
#endif
}

static void *sk_hostent(const char *host) {
#if TARGET_OS_OSX
    static _Thread_local struct hostent entry;
    static _Thread_local char name[256], *aliases[1], *addresses[2];
    static _Thread_local struct in_addr ip;
    void *list = NULL;
    if (host && strlen(host) < sizeof name && !dm_sk_getaddrinfo(host, NULL, NULL, &list) && list) {
        const struct addrinfo *result = list;
        ip = ((const struct sockaddr_in *)result->ai_addr)->sin_addr;
        dm_sk_freeaddrinfo(list);
        strcpy(name, host);
        addresses[0] = (char *)&ip;
        entry = (struct hostent){name, aliases, AF_INET, sizeof ip, addresses};
        return &entry;
    }
#endif
    (void)host;
    sk_set_errno(SK_ENETDOWN);
    return NULL;
}

HLE_FORCE("_ZN2nn6socket16GetHostEntByNameEPKc", "guest IPv4 host lookup", void *, h_sk_GetHostEnt21, const char *n) { return sk_hostent(n); }
HLE_FORCE("_ZN2nn6socket12SetAllocatorEPNS_14MemoryResourceE", "socket library allocator; no session is created, ignored", void, h_sk_SetAlloc, void *r) { (void)r; }
SKF("_ZN2nn6socket4PollEPNS0_6PollFdEmi", h_sk_Poll, void *f, unsigned long n, int t) { return dm_sk_poll(f, n, t); }
// The C library's poll (SDK 21's nnmusl, Star Fox): it needs the socket state of the initialization cut above and fails with EFAULT without it, which the game's loop takes as fatal, so it goes
// to the host's Poll too
SKF("poll", h_libc_Poll, void *f, unsigned long n, int t) { return dm_sk_poll(f, n, t); }
SKF("_ZN2nn6socket6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE", h_sk_Select, int n, void *r, void *w, void *e, void *t) { return dm_sk_select(n, r, w, e, t); }
HLE_FORCE("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", "a descriptor of the bsd service that works offline: a host counter", int, h_sk_EventFd, unsigned long v, int f) { return efd_create(v, f); }
HLE_FORCE("_ZN2nn6socket11EventFdReadEiPm", "reads the host counter", int, h_sk_EventFdRead, int s, unsigned long *v) { uint64_t c = 0; int r = efd_read(s, &c); if (!r && v) *v = c; return r; }
HLE_FORCE("_ZN2nn6socket12EventFdWriteEim", "adds to the host counter and wakes its pollers", int, h_sk_EventFdWrite, int s, unsigned long v) { return efd_write(s, v); }
SKF("_ZN2nn6socket17ResolverGetOptionEPNS0_14ResolverOptionENS0_17ResolverOptionKeyE", h_sk_ResGet, void *o, int k) { (void)o; (void)k; return sk_fail(); }
SKF("_ZN2nn6socket17ResolverSetOptionERKNS0_14ResolverOptionE", h_sk_ResSet, const void *o) { (void)o; return sk_fail(); }
HLE_FORCE("_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE", "local UDP (offline BSD service)", long, h_sk_Recv, int s, void *b, unsigned long n, int f) { return dm_sk_recvfrom(s, b, n, f, NULL, NULL); }
HLE_FORCE("_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", "local UDP (offline BSD service)", long, h_sk_RecvFrom, int s, void *b, unsigned long n, int f, void *a, unsigned *al) { return dm_sk_recvfrom(s, b, n, f, a, al); }
HLE_FORCE("_ZN2nn6socket4SendEiPKvmNS0_7MsgFlagE", "local UDP (offline BSD service)", long, h_sk_Send, int s, const void *b, unsigned long n, int f) { return dm_sk_sendto(s, b, n, f, NULL, 0); }
// The SDK's C++ AddrInfo has a byte-sized family and stores the address
// before the canonical name. Its POSIX overload uses the opposite order.
typedef struct sk_addrinfo {
    int32_t flags;
    uint8_t family;
    int32_t type, protocol;
    uint32_t length;
    struct sockaddr *address;
    char *canonical_name;
    struct sk_addrinfo *next;
} sk_addrinfo;
_Static_assert(offsetof(sk_addrinfo, address) == 0x18 &&
               offsetof(sk_addrinfo, next) == 0x28 && sizeof(sk_addrinfo) == 0x30,
               "SDK C++ AddrInfo layout");

HLE_FORCE("_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", "releases C++ resolver results", void, h_sk_FreeAddrInfo, sk_addrinfo *info) {
    while (info) {
        sk_addrinfo *next = info->next;
        free(info);
        info = next;
    }
}

HLE_FORCE("_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", "returns IPv4 addresses in the SDK C++ layout", int, h_sk_GetAddrInfo,
          const char *host, const char *service, const sk_addrinfo *hint, sk_addrinfo **result) {
    if (!result) return 4; // EAI_FAIL
    *result = NULL;
#if TARGET_OS_OSX
    struct addrinfo native_hint = {0};
    if (hint) {
        native_hint.ai_flags = hint->flags;
        native_hint.ai_family = hint->family;
        native_hint.ai_socktype = hint->type;
        native_hint.ai_protocol = hint->protocol;
    }
    void *list;
    int status = dm_sk_getaddrinfo(host, service, hint ? &native_hint : NULL, &list);
    if (status) return status;
    sk_addrinfo **link = result;
    for (const struct addrinfo *entry = list; entry; entry = entry->ai_next) {
        if (!entry->ai_addr || entry->ai_family != AF_INET || entry->ai_addrlen != sizeof(struct sockaddr_in)) continue;
        size_t name_size = entry->ai_canonname ? strlen(entry->ai_canonname) + 1 : 0;
        sk_addrinfo *node = malloc(sizeof *node + entry->ai_addrlen + name_size);
        if (!node) {
            h_sk_FreeAddrInfo(*result);
            *result = NULL;
            status = EAI_MEMORY;
            break;
        }
        *node = (sk_addrinfo){
            .flags = entry->ai_flags, .family = AF_INET, .type = entry->ai_socktype,
            .protocol = entry->ai_protocol, .length = entry->ai_addrlen,
            .address = (struct sockaddr *)(node + 1),
        };
        memcpy(node->address, entry->ai_addr, node->length);
        if (name_size) {
            node->canonical_name = (char *)node->address + node->length;
            memcpy(node->canonical_name, entry->ai_canonname, name_size);
        }
        *link = node;
        link = &node->next;
    }
    dm_sk_freeaddrinfo(list);
    return status ? status : *result ? 0 : EAI_NONAME;
#else
    (void)host; (void)service; (void)hint;
    return 4;
#endif
}
HLE_FORCE("_ZN2nn6socket16GetHostEntByNameEPKcPKNS0_14ResolverOptionEm", "guest IPv4 host lookup", void *, h_sk_GetHostEnt, const char *n, const void *o, unsigned long c) { (void)o; (void)c; return sk_hostent(n); }
HLE_FORCE("_ZN2nn6socket12GetLastErrorEv", "socket error code kept by the host", int, h_sk_GetLastError, void) { return dm_sk_errno(); }
// C interface
SKF("nnsocketSocket", h_nsk_Socket, int a, int b, int c) { return dm_sk_socket(a, b, c); }
SKF("nnsocketBind", h_nsk_Bind, int s, const void *a, unsigned n) { return dm_sk_bind(s, a, n); }
SKF("nnsocketConnect", h_nsk_Connect, int s, const void *a, unsigned n) { return dm_sk_connect(s, a, n); }
SKF("nnsocketClose", h_nsk_Close, int s) { return dm_sk_close(s); }
SKF("nnsocketGetPeerName", h_nsk_GetPeerName, int s, void *a, unsigned *n) { return dm_sk_name(s, a, n, 1); }
SKF("nnsocketGetSockName", h_nsk_GetSockName, int s, void *a, unsigned *n) { return dm_sk_name(s, a, n, 0); }
SKF("nnsocketGetSockOpt", h_nsk_GetSockOpt, int s, int l, int o, void *v, unsigned *n) { return dm_sk_getopt(s, l, o, v, n); }
SKF("nnsocketSetSockOpt", h_nsk_SetSockOpt, int s, int l, int o, const void *v, unsigned n) { return dm_sk_setopt(s, l, o, v, n); }
SKF("nnsocketFcntl", h_nsk_Fcntl, int s, int c, int v) { return dm_sk_fcntl(s, c, v); }
SKF("nnsocketPoll", h_nsk_Poll, void *f, unsigned long n, int t) { return dm_sk_poll(f, n, t); }
SKF("nnsocketResolverGetOption", h_nsk_ResGet, void *o, int k) { (void)o; (void)k; return sk_fail(); }
SKF("nnsocketResolverSetOption", h_nsk_ResSet, const void *o) { (void)o; return sk_fail(); }
HLE_FORCE("nnsocketRecv", "local UDP (offline BSD service)", long, h_nsk_Recv, int s, void *b, unsigned long n, int f) { return dm_sk_recvfrom(s, b, n, f, NULL, NULL); }
HLE_FORCE("nnsocketSend", "local UDP (offline BSD service)", long, h_nsk_Send, int s, const void *b, unsigned long n, int f) { return dm_sk_sendto(s, b, n, f, NULL, 0); }
HLE_FORCE("nnsocketSendMsg", "writes a gathered message to a host socket", long, h_nsk_SendMsg, int s, const struct msghdr *message, int flags) {
    return sk_message(s, message, NULL, flags);
}
HLE_FORCE("nnsocketRecvMsg", "reads a message into gathered buffers from a host socket", long, h_nsk_RecvMsg, int s, struct msghdr *message, int flags) {
    if (!message) return sk_error(SK_EINVAL);
    return sk_message(s, message, message, flags);
}
HLE_FORCE("nnsocketSendTo", "local UDP (offline BSD service)", long, h_nsk_SendTo, int s, const void *b, unsigned long n, int f, const void *a, unsigned al) { return dm_sk_sendto(s, b, n, f, a, al); }
HLE_FORCE("nnsocketRecvFrom", "local UDP (offline BSD service)", long, h_nsk_RecvFrom, int s, void *b, unsigned long n, int f, void *a, unsigned *al) { return dm_sk_recvfrom(s, b, n, f, a, al); }
HLE_FORCE("nnsocketRead", "local UDP/EventFd (offline BSD service)", long, h_nsk_Read, int s, void *b, unsigned long n) { return dm_sk_read(s, b, n); }
HLE_FORCE("nnsocketWrite", "local UDP/EventFd (offline BSD service)", long, h_nsk_Write, int s, const void *b, unsigned long n) { return dm_sk_write(s, b, n); }
HLE_FORCE("nnsocketGetHostByNameWithOptions", "guest IPv4 host lookup", void *, h_nsk_GetHost, const char *n, const void *o, unsigned long c) { (void)o; (void)c; return sk_hostent(n); }
HLE_FORCE("nnsocketGetLastErrno", "socket error code kept by the host", int, h_nsk_GetErrno, void) { return dm_sk_errno(); }
HLE_FORCE("nnsocketSetLastErrno", "updates the calling thread's socket error", void, h_nsk_SetErrno, int error) {
    if (guest_errno_location) *guest_errno_location() = error;
    else t_skerr = error;
}

// ---------- ssl: offline, Initialize and a context's Create / Destroy succeed, everything else that contacts the service fails ----------
// A context is a session of the local ssl service, so on Horizon Create works with no network and only a connection needs one; DRAGON QUEST BUILDERS 2 ends its startup when Create fails (main+0x861260).
// Not cut: Context / Connection construction and destruction, Context::GetContextId (only read and write game objects).
#define SSF(m, cname, ...) HLE_FORCE(m, "ssl service (cut): fails", Result, cname, __VA_ARGS__)
HLE_FORCE("_ZN2nn3ssl10InitializeEv", "same as nnsslInitialize: succeeds, creates no session (cut)", Result, h_ssl_InitCpp, void) { return RES_OK; }
HLE_FORCE("_ZN2nn3ssl8FinalizeEv", "pairs with Initialize (cut)", Result, h_ssl_FinCpp, void) { return RES_OK; }
HLE_FORCE("_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", "a session of the local ssl service: succeeds offline, connects to nothing (cut)", Result, h_ssl_CtxCreate, void *self, int v) { (void)self; (void)v; return RES_OK; }
HLE_FORCE("_ZN2nn3ssl7Context7DestroyEv", "pairs with Create (cut)", Result, h_ssl_CtxDestroy, void *self) { (void)self; return RES_OK; }
SSF("_ZN2nn3ssl7Context19RegisterInternalPkiEPmNS1_11InternalPkiE", h_ssl_CtxRegPki, void *self, uint64_t *id, int p) { (void)self; (void)id; (void)p; return RES_FAIL; }
SSF("_ZN2nn3ssl7Context9RemovePkiEm", h_ssl_CtxRemovePki, void *self, uint64_t id) { (void)self; (void)id; return RES_FAIL; }
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", h_ssl_BiBufSize, uint32_t *o, void *ids, unsigned n) { (void)ids; (void)n; if (o) *o = 0; return RES_FAIL; }
SSF("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj", h_ssl_BiCerts, void **o, uint8_t *b, unsigned bs, void *ids, unsigned n) { (void)o; (void)b; (void)bs; (void)ids; (void)n; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection6CreateEPNS0_7ContextE", h_ssl_CnCreate, void *self, void *ctx) { (void)self; (void)ctx; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection7DestroyEv", h_ssl_CnDestroy, void *self) { (void)self; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection11DoHandshakeEv", h_ssl_CnHandshake, void *self) { (void)self; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection11SetHostNameEPKcj", h_ssl_CnHost, void *self, const char *h, unsigned n) { (void)self; (void)h; (void)n; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection9SetIoModeENS1_6IoModeE", h_ssl_CnIoMode, void *self, int m) { (void)self; (void)m; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection19SetSessionCacheModeENS1_16SessionCacheModeE", h_ssl_CnCache, void *self, int m) { (void)self; (void)m; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection19SetSocketDescriptorEi", h_ssl_CnSock, void *self, int s) { (void)self; (void)s; return RES_FAIL; }
#endif
SSF("_ZN2nn3ssl10Connection12GetLastErrorEPNS_6ResultE", h_ssl_CnLastErr, void *self, uint32_t *r) { (void)self; if (r) *r = RES_FAIL; return RES_FAIL; }
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection18GetVerifyCertErrorEPNS_6ResultE", h_ssl_CnVerifyErr, void *self, uint32_t *r) { (void)self; if (r) *r = RES_FAIL; return RES_FAIL; }
#endif
#ifndef DM_GRID0_TLS
SSF("_ZN2nn3ssl10Connection4PeekEPcPij", h_ssl_CnPeek, void *self, char *b, int *o, unsigned n) { (void)self; (void)b; (void)n; if (o) *o = 0; return RES_FAIL; }
#endif
SSF("_ZN2nn3ssl10Connection4PollEPNS1_9PollEventES3_j", h_ssl_CnPoll, void *self, void *o, void *i, unsigned t) { (void)self; (void)o; (void)i; (void)t; return RES_FAIL; }
HLE_FORCE("_ZN2nn3ssl10Connection4ReadEPcj", "ssl service (cut): read returns -1", int, h_ssl_CnRead, void *self, char *b, unsigned n) { (void)self; (void)b; (void)n; return -1; }
HLE_FORCE("_ZN2nn3ssl10Connection5WriteEPKcj", "ssl service (cut): write returns -1", int, h_ssl_CnWrite, void *self, const char *b, unsigned n) { (void)self; (void)b; (void)n; return -1; }
#ifndef DM_GRID0_TLS
// C interface: all return nnResult
#define SSC(m, cname) HLE_FORCE(m, "ssl service (cut): fails", Result, cname, void) { return RES_FAIL; }
SSC("nnsslConnectionCreate", h_nssl_Create) SSC("nnsslConnectionDestroy", h_nssl_Destroy)
SSC("nnsslConnectionDoHandshakeWithCertBuffer", h_nssl_Handshake) SSC("nnsslConnectionGetConnectionId", h_nssl_GetId)
SSC("nnsslConnectionGetNextAlpnProto", h_nssl_GetAlpn) SSC("nnsslConnectionGetVerifyCertError", h_nssl_VerifyErr)
SSC("nnsslConnectionPeek", h_nssl_Peek) SSC("nnsslConnectionPending", h_nssl_Pending) SSC("nnsslConnectionRead", h_nssl_Read)
SSC("nnsslConnectionSetHostName", h_nssl_SetHost) SSC("nnsslConnectionSetIoMode", h_nssl_SetIo)
SSC("nnsslConnectionSetNextAlpnProto", h_nssl_SetAlpn) SSC("nnsslConnectionSetOption", h_nssl_SetOpt)
SSC("nnsslConnectionSetSessionCacheMode", h_nssl_SetCache) SSC("nnsslConnectionSetSocketDescriptor", h_nssl_SetSock)
SSC("nnsslConnectionSetVerifyOption", h_nssl_SetVerify) SSC("nnsslConnectionWrite", h_nssl_Write)
SSC("nnsslContextDestroy", h_nssl_CtxDestroy) SSC("nnsslContextGetContextId", h_nssl_CtxGetId)
#endif
