// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace pc_aot {

struct HorizonBoot;

struct HostSocket {
#ifdef _WIN32
    SOCKET fd = INVALID_SOCKET;
#else
    int fd = -1;
#endif
    std::atomic_bool nonblock{false};
    std::atomic_bool closed{false};
    int sock_type = 1; // SOCK_STREAM=1, SOCK_DGRAM=2

    HostSocket() = default;
    HostSocket(const HostSocket &) = delete;
    HostSocket &operator=(const HostSocket &) = delete;
    ~HostSocket();

    bool valid() const;
    void shutdown_and_close();
    bool set_nonblock(bool enable);
};

// Returns true when GRID0+ online account is active.
bool grid0_online(const HorizonBoot &horizon);
// Returns true when host IPv4 networking is enabled (GRID0+ online or DM_GRID0_GUEST_NETWORK=1).
bool grid0_host_net_enabled(const HorizonBoot &horizon);
// Returns true if host belongs to a console Nintendo domain routed to GRID0+.
bool grid0_is_console_hostname(std::string_view host);
// A host in the LinkSol server's own domain: the configured server
// (DM_GRID0_SERVER, default login.doughston.dev) or another name under its
// parent domain, such as linksol.doughston.dev, where the game uploads plaza
// drawings. The server's data names these hosts, so they are allowed in
// online mode like the server itself, without a list of names.
bool grid0_is_server_domain(std::string_view host);
// Logs, once per host, a connection the online gate refused (DNS or TLS).
void grid0_log_refused_host(const char *where, std::string_view host);
// DM_PC_NET_TRACE=1: log DNS lookups, connects and TLS connection steps.
bool grid0_net_trace();
// Returns true when a TLS ClientHello to host on GRID0+ should omit SNI (NPLN on the public server),
// so VPNs with domain sniffing / destination override keep routing to GRID0+.
bool grid0_unnamed(const HorizonBoot &horizon, std::string_view host);
// Resolves the target server (and optional port override) for a console hostname.
bool grid0_route_target(std::string_view host, std::string &target_host, std::string &service);
// Starts an asynchronous one-shot VPN/ISP diagnostic check once GRID0+ is active.
void grid0_start_network_check(const HorizonBoot &horizon);
// Queries the active IPv4 address and subnet mask (honoring DM_LAN_INTERFACE if set).
bool grid0_query_lan_ipv4(uint32_t &ip_network_order, uint32_t &mask_network_order);

// Socket handle helpers shared between grid0_net.cpp and grid0_tls.cpp.
std::shared_ptr<HostSocket> grid0_dup_tls_socket(HorizonBoot &horizon, int guest_fd, uint64_t &generation_out);
void grid0_close_tls_socket(HorizonBoot &horizon, int guest_fd, uint64_t generation);

// Direct helper to test OpenSSL SSL_CTX creation (SwitchNet CA + OS root store).
struct Grid0TlsStats {
    bool ctx_ready = false;
    bool switchnet_ca_loaded = false;
    int os_root_certs_loaded = 0;
};
Grid0TlsStats grid0_tls_self_check();

// Return override for nn::nifm / nn::socket / nnsocket* symbols.
GuestFn grid0_net_override(std::string_view name);
// Return override for nn::ssl / nnssl* symbols.
GuestFn grid0_tls_override(std::string_view name);

} // namespace pc_aot
