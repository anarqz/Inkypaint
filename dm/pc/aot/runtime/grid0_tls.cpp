// SPDX-License-Identifier: GPL-3.0-or-later
// Windows / PC GRID0+ client TLS using OpenSSL 3.
// Trusts the SwitchNet CA (dm/host/grid0_ca.h), optional DM_GRID0_CA_FILE, and the OS root CA store
// (Windows CertOpenSystemStoreW("ROOT") / POSIX default verify paths) so both SwitchNet-signed
// Nintendo service endpoints and public OS-trusted HTTPS endpoints complete TLS handshakes cleanly.
#include "grid0_net.h"
#include "horizon_boot.h"
#include "plugin_host.h"
#include "grid0_ca.h"

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#else
#include <poll.h>
#include <cerrno>
#endif

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace pc_aot {
namespace {

constexpr uint32_t ResOk = 0;
constexpr uint32_t ResFail = 0x2a8;
constexpr uint32_t ssl_result(uint32_t code) { return 123u | (code << 9); }

enum : int {
    TlsBlocking = 1,
    TlsNonBlocking = 2,
    TlsOptKeepSocket = 0,
    TlsOptGetServerCertChain = 1,
    TlsOptSkipDefaultVerify = 2,
    TlsOptEnableAlpn = 3,
};

struct TlsConn {
    SSL *ssl = nullptr;
    std::shared_ptr<HostSocket> socket;
    int guest_fd = -1;
    uint64_t socket_generation = 0;
    bool keep_socket = false;
    int mode = TlsBlocking;
    bool alpn = false;
    bool chain = false;
    bool verified = false;
    uint32_t verify_error = ResOk;
    std::string host;
    // The server certificate buffer, as nn::ssl::Connection keeps it: the one SetServerCertBuffer
    // named (used when DoHandshake gets none), and what the last handshake wrote into it.
    uint64_t cert_buf = 0;
    uint32_t cert_buf_size = 0;
    uint32_t cert_size = 0;
    uint32_t cert_count = 0;

    ~TlsConn() {
        if (ssl) SSL_free(ssl);
    }
};

struct TlsTable {
    std::mutex mutex;
    uint64_t next_id = 1;
    std::unordered_map<uint64_t, std::shared_ptr<TlsConn>> conns;
};

TlsTable &tls_table(HorizonBoot &h) {
    static std::mutex map_mu;
    static std::unordered_map<const HorizonBoot *, std::unique_ptr<TlsTable>> tables;
    std::lock_guard lock(map_mu);
    auto &ptr = tables[&h];
    if (!ptr) ptr = std::make_unique<TlsTable>();
    return *ptr;
}

struct SharedTlsCtx {
    SSL_CTX *ctx = nullptr;
    bool switchnet_loaded = false;
    int os_roots_loaded = 0;
};

SharedTlsCtx &shared_tls_ctx() {
    static SharedTlsCtx state = [] {
        SharedTlsCtx s{};
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return s;

        X509_STORE *store = SSL_CTX_get_cert_store(ctx);

        // 1. Load SwitchNet private CA (from dm/host/grid0_ca.h).
        const unsigned char *der = grid0_ca_der;
        X509 *root = d2i_X509(nullptr, &der, static_cast<long>(sizeof(grid0_ca_der)));
        if (root && X509_STORE_add_cert(store, root) == 1) s.switchnet_loaded = true;
        X509_free(root);
        ERR_clear_error();

        // 2. Optional custom CA bundle/file (DM_GRID0_CA_FILE).
        if (const char *extra = std::getenv("DM_GRID0_CA_FILE"); extra && *extra) {
            if (SSL_CTX_load_verify_locations(ctx, extra, nullptr) != 1) {
                std::fprintf(stderr, "PC GRID0+ TLS: failed to load DM_GRID0_CA_FILE=%s\n", extra);
            }
            ERR_clear_error();
        }

        // 3. Load OS system root certificates so standard HTTPS endpoints also handshake cleanly.
#ifdef _WIN32
        if (HCERTSTORE hStore = CertOpenSystemStoreW(0, L"ROOT")) {
            PCCERT_CONTEXT pCert = nullptr;
            while ((pCert = CertEnumCertificatesInStore(hStore, pCert)) != nullptr) {
                const unsigned char *p = pCert->pbCertEncoded;
                X509 *x = d2i_X509(nullptr, &p, static_cast<long>(pCert->cbCertEncoded));
                if (x) {
                    if (X509_STORE_add_cert(store, x) == 1) ++s.os_roots_loaded;
                    X509_free(x);
                }
                ERR_clear_error();
            }
            CertCloseStore(hStore, 0);
        }
#else
        if (SSL_CTX_set_default_verify_paths(ctx) == 1) {
            s.os_roots_loaded = 1;
        } else {
            ERR_clear_error();
            for (const char *bundle : {
                     "/etc/ssl/certs/ca-certificates.crt",
                     "/etc/pki/tls/certs/ca-bundle.crt",
                     "/etc/ssl/ca-bundle.pem",
                     "/etc/ssl/cert.pem",
                 }) {
                if (SSL_CTX_load_verify_locations(ctx, bundle, nullptr) == 1) {
                    s.os_roots_loaded = 1;
                    break;
                }
                ERR_clear_error();
            }
        }
        ERR_clear_error();
#endif

        if (!s.switchnet_loaded || !SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION)) {
            SSL_CTX_free(ctx);
            return s;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
        SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        s.ctx = ctx;
        std::fprintf(stderr, "PC GRID0+ TLS ready (SwitchNet CA + %d OS root CAs)\n", s.os_roots_loaded);
        return s;
    }();
    return state;
}

// The authority of a plugin's network, which the plugin may learn, or change, after the game has started.
void trust_plugin_authority(SharedTlsCtx &shared) {
    if (!plugins::online()) return;
    static std::mutex mutex;
    static std::vector<uint8_t> trusted;
    std::lock_guard lock(mutex);
    const auto der = plugins::online_authority();
    if (der.empty() || der == trusted) return;
    const unsigned char *p = der.data();
    X509 *root = d2i_X509(nullptr, &p, static_cast<long>(der.size()));
    if (root && X509_STORE_add_cert(SSL_CTX_get_cert_store(shared.ctx), root) == 1) trusted = der;
    else std::fprintf(stderr, "[RED] PC TLS: the plugin's certificate authority could not be read\n");
    X509_free(root);
    ERR_clear_error();
}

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

std::shared_ptr<TlsConn> find_conn(HorizonBoot &h, uint64_t self_addr) {
    if (!self_addr || !grid0_host_net_enabled(h)) return nullptr;
    uint64_t id = 0;
    if (!read_mem(h, self_addr, id) || !id) return nullptr;
    auto &tbl = tls_table(h);
    std::lock_guard lock(tbl.mutex);
    const auto it = tbl.conns.find(id);
    return it != tbl.conns.end() ? it->second : nullptr;
}

void ssl_ret_ok(Ctx *ctx) { ctx->x[0] = ResOk; }
void ssl_ret_fail(Ctx *ctx) { ctx->x[0] = ResFail; }
void ssl_imp_fail(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], uint64_t{0});
    ctx->x[0] = ResFail;
}
void ssl_last_err(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], ResFail);
    ctx->x[0] = ResFail;
}

void tls_ctx_create(Ctx *ctx) {
    const uint64_t self = ctx->x[0];
    ctx->x[0] = (self && grid0_host_net_enabled(boot(ctx))) ? ResOk : ResFail;
    if (grid0_net_trace()) std::fprintf(stderr, "[net] ssl context create %#llx -> %#x\n", (unsigned long long)self, unsigned(ctx->x[0]));
}
void tls_ctx_destroy(Ctx *ctx) {
    ctx->x[0] = (ctx->x[0] && grid0_host_net_enabled(boot(ctx))) ? ResOk : ResFail;
}
void tls_ctx_get_id(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!ctx->x[0] || !ctx->x[1] || !grid0_host_net_enabled(h)) { ctx->x[0] = ResFail; return; }
    write_mem(h, ctx->x[1], ctx->x[0]);
    ctx->x[0] = ResOk;
}

void tls_conn_create(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    const uint64_t ssl_ctx_addr = ctx->x[1];
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] ssl connection create (context %#llx)\n", (unsigned long long)ssl_ctx_addr);
    if (!self_addr || !ssl_ctx_addr || !grid0_host_net_enabled(h)) { ctx->x[0] = ResFail; return; }
    write_mem(h, self_addr, uint64_t{0});
    auto &shared = shared_tls_ctx();
    if (!shared.ctx) { ctx->x[0] = ssl_result(999); return; }
    trust_plugin_authority(shared);

    auto conn = std::make_shared<TlsConn>();
    conn->ssl = SSL_new(shared.ctx);
    if (!conn->ssl) { ctx->x[0] = ssl_result(102); return; }
    SSL_set_connect_state(conn->ssl);

    auto &tbl = tls_table(h);
    uint64_t id = 0;
    {
        std::lock_guard lock(tbl.mutex);
        id = tbl.next_id++;
        tbl.conns.emplace(id, std::move(conn));
    }
    write_mem(h, self_addr, id);
    ctx->x[0] = ResOk;
}

void tls_conn_destroy(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    if (!self_addr || !grid0_host_net_enabled(h)) { ctx->x[0] = ResFail; return; }
    uint64_t id = 0;
    if (!read_mem(h, self_addr, id) || !id) { ctx->x[0] = ResFail; return; }
    std::shared_ptr<TlsConn> conn;
    {
        auto &tbl = tls_table(h);
        std::lock_guard lock(tbl.mutex);
        const auto it = tbl.conns.find(id);
        if (it == tbl.conns.end()) { ctx->x[0] = ResFail; return; }
        conn = std::move(it->second);
        tbl.conns.erase(it);
    }
    write_mem(h, self_addr, uint64_t{0});
    if (conn->socket && !conn->keep_socket && conn->guest_fd >= 0) {
        grid0_close_tls_socket(h, conn->guest_fd, conn->socket_generation);
    }
    ctx->x[0] = ResOk;
}

void tls_conn_get_id(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    if (!conn || !ctx->x[1]) { ctx->x[0] = ResFail; return; }
    write_mem(h, ctx->x[1], ctx->x[0]);
    ctx->x[0] = ResOk;
}

void tls_conn_set_socket(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const int guest_fd = static_cast<int>(ctx->x[1]);
    if (!conn || conn->socket) { ctx->x[0] = ssl_result(106); return; }

    uint64_t gen = 0;
    auto hs = grid0_dup_tls_socket(h, guest_fd, gen);
    if (!hs || !hs->set_nonblock(true)) { ctx->x[0] = ssl_result(106); return; }

    BIO *bio = BIO_new_socket(static_cast<int>(hs->fd), BIO_NOCLOSE);
    if (!bio) { ctx->x[0] = ssl_result(106); return; }
    SSL_set_bio(conn->ssl, bio, bio);
    conn->socket = std::move(hs);
    conn->guest_fd = guest_fd;
    conn->socket_generation = gen;
    ctx->x[0] = ResOk;
}

void tls_conn_set_host(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t host_addr = ctx->x[1];
    uint32_t size = static_cast<uint32_t>(ctx->x[2]);
    if (!conn || !host_addr || !size || size > 256 || !SSL_in_before(conn->ssl)) {
        ctx->x[0] = ssl_result(126);
        return;
    }
    const auto bytes = h.arena.readable_prefix(host_addr, size);
    if (bytes.size() < size) { ctx->x[0] = ssl_result(126); return; }
    if (bytes[size - 1] == 0) --size;
    if (!size || size >= 256 || std::memchr(bytes.data(), 0, size) != nullptr) {
        ctx->x[0] = ssl_result(126);
        return;
    }
    std::string candidate(reinterpret_cast<const char *>(bytes.data()), size);
    if (candidate.back() == '.') candidate.pop_back();
    if (grid0_net_trace()) std::fprintf(stderr, "[net] ssl set host %s\n", candidate.c_str());
    if (candidate.empty()) { ctx->x[0] = ssl_result(126); return; }

    // Allow console Nintendo domains and the LinkSol server's domain (the
    // plaza drawing upload goes to linksol.doughston.dev), or any hostname in
    // host-net test mode.
    if (grid0_online(h) && !grid0_is_console_hostname(candidate) && !grid0_is_server_domain(candidate)) {
        grid0_log_refused_host("TLS", candidate);
        ctx->x[0] = ssl_result(301);
        return;
    }

    SSL_set_hostflags(conn->ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
    if (!SSL_set1_host(conn->ssl, candidate.c_str())) {
        ctx->x[0] = ssl_result(999);
        return;
    }
    if (!grid0_unnamed(h, candidate) && !SSL_set_tlsext_host_name(conn->ssl, candidate.c_str())) {
        ctx->x[0] = ssl_result(999);
        return;
    }
    conn->host = std::move(candidate);
    ctx->x[0] = ResOk;
}

void tls_conn_set_mode(Ctx *ctx) {
    auto conn = find_conn(boot(ctx), ctx->x[0]);
    const int mode = static_cast<int>(ctx->x[1]);
    if (!conn || (mode != TlsBlocking && mode != TlsNonBlocking)) { ctx->x[0] = ssl_result(126); return; }
    conn->mode = mode;
    ctx->x[0] = ResOk;
}

void tls_conn_ok_if_valid(Ctx *ctx) {
    ctx->x[0] = find_conn(boot(ctx), ctx->x[0]) ? ResOk : ResFail;
}

void tls_conn_set_opt(Ctx *ctx) {
    auto conn = find_conn(boot(ctx), ctx->x[0]);
    const int opt = static_cast<int>(ctx->x[1]);
    const bool en = (ctx->x[2] & 0xff) != 0;
    if (grid0_net_trace()) std::fprintf(stderr, "[net] ssl set option %d=%d\n", opt, int(en));
    if (!conn) { ctx->x[0] = ResFail; return; }
    switch (opt) {
    case TlsOptKeepSocket: conn->keep_socket = en; ctx->x[0] = ResOk; return;
    case TlsOptGetServerCertChain: conn->chain = en; ctx->x[0] = ResOk; return;
    case TlsOptSkipDefaultVerify: ctx->x[0] = ResOk; return; // Verification enforced by trust store.
    case TlsOptEnableAlpn: conn->alpn = en; ctx->x[0] = ResOk; return;
    default: ctx->x[0] = ssl_result(126); return;
    }
}

void tls_conn_set_alpn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t buf_addr = ctx->x[1];
    const uint32_t size = static_cast<uint32_t>(ctx->x[2]);
    if (!conn || !buf_addr || size < 2 || size > 65535) { ctx->x[0] = ssl_result(126); return; }
    const auto bytes = h.arena.readable_prefix(buf_addr, size);
    if (bytes.size() < size) { ctx->x[0] = ssl_result(126); return; }
    for (size_t pos = 0; pos < size; pos += 1 + bytes[pos]) {
        if (!bytes[pos] || bytes[pos] >= size - pos) { ctx->x[0] = ssl_result(126); return; }
    }
    ctx->x[0] = SSL_set_alpn_protos(conn->ssl, bytes.data(), size) == 0 ? ResOk : ssl_result(126);
}

void tls_conn_get_alpn(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t mode_addr = ctx->x[1];
    const uint64_t buf_addr = ctx->x[2];
    const uint64_t size_addr = ctx->x[3];
    const uint32_t cap = static_cast<uint32_t>(ctx->x[4]);
    if (!conn || !mode_addr || !size_addr || (cap && !buf_addr)) { ctx->x[0] = ssl_result(126); return; }
    const unsigned char *proto = nullptr;
    unsigned proto_len = 0;
    SSL_get0_alpn_selected(conn->ssl, &proto, &proto_len);
    const int32_t state = proto_len ? 1 : (conn->alpn && conn->verified ? 2 : 0);
    write_mem(h, mode_addr, state);
    write_mem(h, size_addr, static_cast<uint32_t>(proto_len));
    if (cap) {
        auto dst = h.arena.writable(buf_addr, cap);
        if (dst.size() == cap) {
            const uint32_t n = std::min<uint32_t>(proto_len, cap - 1);
            if (n && proto) std::memcpy(dst.data(), proto, n);
            dst[n] = 0;
        }
    }
    ctx->x[0] = ResOk;
}

enum class TlsOp { Handshake, Read, Peek, Write };

uint32_t tls_do_io(TlsConn *conn, TlsOp op, void *data, uint32_t size, size_t &done) {
    done = 0;
    if (!conn || !conn->socket || !conn->socket->valid() || conn->host.empty()) return ssl_result(103);
    if (op != TlsOp::Handshake && !conn->verified) return ssl_result(208);
    if (op != TlsOp::Handshake && size == 0) return ResOk;

    if (op == TlsOp::Handshake && SSL_in_before(conn->ssl)) {
        if (!conn->alpn) {
            SSL_set_alpn_protos(conn->ssl, nullptr, 0);
        } else if (conn->host.find("npln") == std::string::npos &&
                   conn->host.find("gs.nintendo.net") == std::string::npos) {
            SSL_set_alpn_protos(conn->ssl, reinterpret_cast<const unsigned char *>("\x08http/1.1"), 9);
        }
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
        ERR_clear_error();
        int ret = 0;
        switch (op) {
        case TlsOp::Handshake: ret = SSL_do_handshake(conn->ssl); break;
        case TlsOp::Read: ret = SSL_read_ex(conn->ssl, data, size, &done); break;
        case TlsOp::Peek: ret = SSL_peek_ex(conn->ssl, data, size, &done); break;
        case TlsOp::Write: ret = SSL_write_ex(conn->ssl, data, size, &done); break;
        }
        if (ret == 1) {
            if (op == TlsOp::Handshake && !conn->verified) {
                conn->verified = true;
                std::fprintf(stderr, "PC GRID0+ TLS: verified %s\n", conn->host.c_str());
            }
            return ResOk;
        }
        const int err = SSL_get_error(conn->ssl, ret);
        if (err == SSL_ERROR_ZERO_RETURN && op != TlsOp::Handshake) return ResOk;
        if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
            const long verify = SSL_get_verify_result(conn->ssl);
            if (verify != X509_V_OK) {
                conn->verify_error = ssl_result(verify == X509_V_ERR_HOSTNAME_MISMATCH ? 301u : 307u);
                std::fprintf(stderr, "PC GRID0+ TLS: %s verify failed: %s\n",
                             conn->host.c_str(), X509_verify_cert_error_string(verify));
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
                X509 *leaf = SSL_get1_peer_certificate(conn->ssl);
#else
                X509 *leaf = SSL_get_peer_certificate(conn->ssl);
#endif
                if (leaf) {
                    char issuer[128]{};
                    X509_NAME_get_text_by_NID(X509_get_issuer_name(leaf), NID_commonName, issuer, sizeof(issuer));
                    std::string low(issuer);
                    for (char &ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    if (low.find("nintendo") != std::string::npos) {
                        std::fprintf(stderr,
                                     "GRID0+: TLS to %s reached Nintendo's server (issuer %s), not GRID0+. "
                                     "Turn off VPN domain sniffing or route GRID0+ direct.\n",
                                     conn->host.c_str(), issuer);
                    }
                    X509_free(leaf);
                }
                return conn->verify_error;
            }
            const unsigned long ssl_err = ERR_get_error();
            char ebuf[160]{};
            if (ssl_err) ERR_error_string_n(ssl_err, ebuf, sizeof(ebuf));
            std::fprintf(stderr, "PC GRID0+ TLS: %s transport error %d (%s)\n",
                         conn->host.c_str(), err, ebuf[0] ? ebuf : "none");
            return ssl_result(209);
        }
        if (conn->mode == TlsNonBlocking) return ssl_result(204);
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return ssl_result(205);
        const int wait_ms = static_cast<int>(std::max<int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
#ifdef _WIN32
        WSAPOLLFD pfd{};
        pfd.fd = conn->socket->fd;
        pfd.events = (err == SSL_ERROR_WANT_READ) ? POLLRDNORM : POLLWRNORM;
        const int ready = ::WSAPoll(&pfd, 1, wait_ms);
        if (ready == 0) return ssl_result(205);
        if (ready < 0) return ssl_result(206);
#else
        struct pollfd pfd{};
        pfd.fd = conn->socket->fd;
        pfd.events = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
        const int ready = ::poll(&pfd, 1, wait_ms);
        if (ready == 0) return ssl_result(205);
        if (ready < 0 && errno != EINTR) return ssl_result(206);
#endif
    }
}

void tls_conn_handshake(Ctx *ctx) {
    auto conn = find_conn(boot(ctx), ctx->x[0]);
    size_t done = 0;
    ctx->x[0] = tls_do_io(conn.get(), TlsOp::Handshake, nullptr, 0, done);
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] ssl handshake %s -> %#x\n", conn ? conn->host.c_str() : "(no connection)", unsigned(ctx->x[0]));
}

void tls_conn_handshake_certs(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t size_addr = ctx->x[1];
    const uint64_t count_addr = ctx->x[2];
    uint64_t buf_addr = ctx->x[3];
    uint32_t cap = static_cast<uint32_t>(ctx->x[4]);
    if (conn && (!buf_addr || !cap)) {
        buf_addr = conn->cert_buf;
        cap = conn->cert_buf_size;
    }

    size_t done = 0;
    const uint32_t hs_res = tls_do_io(conn.get(), TlsOp::Handshake, nullptr, 0, done);
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] ssl handshake (cert buffer) %s -> %#x\n", conn ? conn->host.c_str() : "(no connection)", hs_res);
    if (hs_res != ResOk) { ctx->x[0] = hs_res; return; }
    if (!conn || !conn->verified) { ctx->x[0] = ssl_result(126); return; }

    // The SDK's nn::ssl::Connection keeps the size and count at +20 and +24, where its own
    // GetServerCertDetail reads them back; the out pointers are optional.
    const uint64_t self_addr = ctx->x[0];
    conn->cert_size = conn->cert_count = 0;
    write_mem(h, self_addr + 20, uint32_t{0});
    write_mem(h, self_addr + 24, uint32_t{0});
    if (size_addr) write_mem(h, size_addr, uint32_t{0});
    if (count_addr) write_mem(h, count_addr, uint32_t{0});
    STACK_OF(X509) *chain = SSL_get_peer_cert_chain(conn->ssl);
    const int n = conn->chain ? (chain ? sk_X509_num(chain) : 0) : 1;
    if (!chain || n <= 0 || n > 32) { ctx->x[0] = ssl_result(999); return; }

    uint32_t lengths[32]{};
    uint32_t offset = conn->chain ? (16u + 8u * static_cast<uint32_t>(n)) : 0u;
    uint32_t total = offset;
    for (int i = 0; i < n; ++i) {
        const int len = i2d_X509(sk_X509_value(chain, i), nullptr);
        if (len <= 0 || static_cast<uint32_t>(len) > UINT32_MAX - total) { ctx->x[0] = ssl_result(999); return; }
        lengths[i] = static_cast<uint32_t>(len);
        total += lengths[i];
    }
    conn->cert_size = total;
    conn->cert_count = static_cast<uint32_t>(n);
    write_mem(h, self_addr + 20, total);
    write_mem(h, self_addr + 24, static_cast<uint32_t>(n));
    if (size_addr) write_mem(h, size_addr, total);
    if (count_addr) write_mem(h, count_addr, static_cast<uint32_t>(n));
    // No buffer (libcurl sets one only to pin a public key): the handshake succeeds and only the
    // size and count are reported.
    if (!buf_addr) { ctx->x[0] = ResOk; return; }
    if (total > cap) { ctx->x[0] = ssl_result(202); return; }

    auto dst = h.arena.writable(buf_addr, total);
    if (dst.size() != total) { ctx->x[0] = ssl_result(202); return; }
    if (conn->chain) {
        std::memcpy(dst.data(), "CertChMN", 8);
        const uint32_t hdr[2] = {static_cast<uint32_t>(n), 0};
        std::memcpy(dst.data() + 8, hdr, sizeof(hdr));
    }
    for (int i = 0; i < n; ++i) {
        if (conn->chain) {
            const uint32_t rec[2] = {lengths[i], offset};
            std::memcpy(dst.data() + 16 + 8 * i, rec, sizeof(rec));
        }
        unsigned char *out = dst.data() + offset;
        if (i2d_X509(sk_X509_value(chain, i), &out) != static_cast<int>(lengths[i])) {
            ctx->x[0] = ssl_result(999);
            return;
        }
        offset += lengths[i];
    }
    ctx->x[0] = ResOk;
}

// Connection::SetServerCertBuffer(char *buf, uint32_t size): the buffer DoHandshake fills when it is
// given none. Kept at +32 and +40 of the guest object, as the SDK does.
void tls_conn_set_cert_buf(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    auto conn = find_conn(h, self_addr);
    if (!conn || !ctx->x[1] || !ctx->x[2]) { ctx->x[0] = ssl_result(126); return; }
    conn->cert_buf = ctx->x[1];
    conn->cert_buf_size = static_cast<uint32_t>(ctx->x[2]);
    write_mem(h, self_addr + 32, conn->cert_buf);
    write_mem(h, self_addr + 40, conn->cert_buf_size);
    ctx->x[0] = ResOk;
}

// Connection::GetServerCertDetail(ServerCertDetail *out, const char *buf, uint32_t index): picks one
// certificate out of what DoHandshake wrote, a "CertChMN" chain or a single DER certificate.
// ServerCertDetail is {uint32_t size; const char *data;}. The SDK's own version is a pure read of
// the buffer, but it first checks nn::ssl's IPC session, which the PC runtime never opens (it serves
// nn::ssl itself), so it would fail every time; libcurl calls it after each handshake.
void tls_conn_cert_detail(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t out_addr = ctx->x[1];
    uint64_t buf_addr = ctx->x[2];
    const uint32_t index = static_cast<uint32_t>(ctx->x[3]);
    if (!conn) { ctx->x[0] = ssl_result(101); return; }
    if (!buf_addr) buf_addr = conn->cert_buf;
    if (!out_addr || !buf_addr) { ctx->x[0] = ssl_result(275); return; }
    uint64_t magic = 0;
    read_mem(h, buf_addr, magic);
    uint32_t size = 0;
    uint64_t data = buf_addr;
    if (std::memcmp(&magic, "CertChMN", 8) == 0) {
        uint32_t count = 0;
        read_mem(h, buf_addr + 8, count);
        if (index >= count) { ctx->x[0] = ssl_result(128); return; }
        uint32_t rec[2]{};
        read_mem(h, buf_addr + 16 + 8ull * index, rec);
        size = rec[0];
        data = buf_addr + rec[1];
    } else {
        if (index != 0) { ctx->x[0] = ssl_result(128); return; } // one DER certificate
        size = conn->cert_size;
    }
    write_mem(h, out_addr, size);
    write_mem(h, out_addr + 8, data);
    ctx->x[0] = ResOk;
    if (grid0_net_trace()) std::fprintf(stderr, "[net] ssl server cert %u: %u bytes\n", index, size);
}

// Connection::DoHandshake(uint32_t *size, uint32_t *count), the C nnsslConnectionDoHandshakeWithCertBuffer:
// fills the buffer SetServerCertBuffer named, if any. (nnsslConnectionDoHandshakeWithBuffer is the
// form that passes its own buffer.)
void tls_conn_handshake_stored(Ctx *ctx) {
    ctx->x[3] = 0;
    ctx->x[4] = 0;
    tls_conn_handshake_certs(ctx);
}

template<TlsOp Op>
void tls_conn_rw_result(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t data_addr = ctx->x[1];
    const uint64_t count_addr = ctx->x[2];
    const uint32_t size = static_cast<uint32_t>(ctx->x[3]);
    if (!count_addr || (size && !data_addr) || size > static_cast<uint32_t>(INT_MAX)) {
        ctx->x[0] = ssl_result(126);
        return;
    }
    size_t done = 0;
    uint32_t res = ResOk;
    if constexpr (Op == TlsOp::Write) {
        const auto src = size ? h.arena.readable_prefix(data_addr, size) : std::span<const uint8_t>{};
        if (src.size() < size) { ctx->x[0] = ssl_result(126); return; }
        res = tls_do_io(conn.get(), Op, const_cast<uint8_t *>(src.data()), size, done);
    } else {
        auto dst = size ? h.arena.writable(data_addr, size) : std::span<uint8_t>{};
        if (dst.size() < size) { ctx->x[0] = ssl_result(126); return; }
        res = tls_do_io(conn.get(), Op, dst.data(), size, done);
    }
    write_mem(h, count_addr, static_cast<int32_t>(done));
    ctx->x[0] = res;
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] ssl %s %u -> %#x done=%zu\n", Op == TlsOp::Write ? "write" : "read", size, res, done);
}

template<TlsOp Op>
void tls_conn_rw_int(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t data_addr = ctx->x[1];
    const uint32_t size = static_cast<uint32_t>(ctx->x[2]);
    if (!conn || (size && !data_addr) || size > static_cast<uint32_t>(INT_MAX)) {
        ctx->x[0] = static_cast<uint64_t>(-1ll);
        return;
    }
    size_t done = 0;
    uint32_t res = ResOk;
    if constexpr (Op == TlsOp::Write) {
        const auto src = size ? h.arena.readable_prefix(data_addr, size) : std::span<const uint8_t>{};
        if (src.size() < size) { ctx->x[0] = static_cast<uint64_t>(-1ll); return; }
        res = tls_do_io(conn.get(), Op, const_cast<uint8_t *>(src.data()), size, done);
    } else {
        auto dst = size ? h.arena.writable(data_addr, size) : std::span<uint8_t>{};
        if (dst.size() < size) { ctx->x[0] = static_cast<uint64_t>(-1ll); return; }
        res = tls_do_io(conn.get(), Op, dst.data(), size, done);
    }
    ctx->x[0] = (res == ResOk) ? static_cast<uint64_t>(done) : static_cast<uint64_t>(-1ll);
    if (grid0_net_trace())
        std::fprintf(stderr, "[net] ssl %s(int) %u -> %#x done=%zu\n", Op == TlsOp::Write ? "write" : "read", size, res, done);
}

void tls_conn_pending(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    if (!conn || !ctx->x[1]) { ctx->x[0] = ssl_result(126); return; }
    write_mem(h, ctx->x[1], static_cast<int32_t>(SSL_pending(conn->ssl)));
    ctx->x[0] = ResOk;
}

void tls_conn_verify_err(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    if (!conn || !ctx->x[1]) { ctx->x[0] = ssl_result(126); return; }
    write_mem(h, ctx->x[1], conn->verify_error);
    ctx->x[0] = ResOk;
}

void tls_conn_poll(Ctx *ctx) {
    auto &h = boot(ctx);
    auto conn = find_conn(h, ctx->x[0]);
    const uint64_t out_addr = ctx->x[1];
    const uint64_t in_addr = ctx->x[2];
    const uint32_t timeout_ms = static_cast<uint32_t>(ctx->x[3]);
    if (!conn || !conn->socket || !conn->socket->valid() || !out_addr || !in_addr) {
        ctx->x[0] = ssl_result(126);
        return;
    }
    uint32_t in_ev = 0;
    read_mem(h, in_addr, in_ev);
    uint32_t out_ev = 0;
    if ((in_ev & 1u) && SSL_pending(conn->ssl) > 0) out_ev |= 1u;
    if (!out_ev) {
#ifdef _WIN32
        WSAPOLLFD pfd{};
        pfd.fd = conn->socket->fd;
        pfd.events = static_cast<short>(((in_ev & 1u) ? POLLRDNORM : 0) | ((in_ev & 2u) ? POLLWRNORM : 0));
        if (::WSAPoll(&pfd, 1, static_cast<int>(timeout_ms)) > 0) {
            if (pfd.revents & (POLLRDNORM | POLLIN | POLLHUP)) out_ev |= 1u;
            if (pfd.revents & (POLLWRNORM | POLLOUT)) out_ev |= 2u;
            if (pfd.revents & POLLERR) out_ev |= 4u;
        }
#else
        struct pollfd pfd{};
        pfd.fd = conn->socket->fd;
        pfd.events = static_cast<short>(((in_ev & 1u) ? POLLIN : 0) | ((in_ev & 2u) ? POLLOUT : 0));
        if (::poll(&pfd, 1, static_cast<int>(timeout_ms)) > 0) {
            if (pfd.revents & (POLLIN | POLLHUP)) out_ev |= 1u;
            if (pfd.revents & POLLOUT) out_ev |= 2u;
            if (pfd.revents & POLLERR) out_ev |= 4u;
        }
#endif
    }
    write_mem(h, out_addr, out_ev);
    ctx->x[0] = ResOk;
    if (grid0_net_trace()) std::fprintf(stderr, "[net] ssl poll in=%#x out=%#x timeout=%u\n", in_ev, out_ev, timeout_ms);
}

// BuiltInManager: writes SwitchNet CA record + DER into guest memory using guest pointers.
struct GuestBuiltInCert {
    int32_t id;
    int32_t status;
    uint64_t size;
    uint64_t der_guest_ptr;
};
static_assert(sizeof(GuestBuiltInCert) == 0x18);

std::vector<uint8_t> active_builtin_ca_der() {
    if (plugins::online()) return plugins::online_authority();
    static const std::vector<uint8_t> der = [] {
        if (const char *extra = std::getenv("DM_GRID0_CA_FILE"); extra && *extra) {
            if (FILE *fp = std::fopen(extra, "rb")) {
                X509 *cert = PEM_read_X509(fp, nullptr, nullptr, nullptr);
                if (!cert) {
                    std::rewind(fp);
                    cert = d2i_X509_fp(fp, nullptr);
                }
                std::fclose(fp);
                if (cert) {
                    unsigned char *buf = nullptr;
                    const int len = i2d_X509(cert, &buf);
                    X509_free(cert);
                    if (len > 0 && buf) {
                        std::vector<uint8_t> out(buf, buf + len);
                        OPENSSL_free(buf);
                        return out;
                    }
                }
                ERR_clear_error();
            }
        }
        return std::vector<uint8_t>(grid0_ca_der, grid0_ca_der + sizeof(grid0_ca_der));
    }();
    return der;
}

uint32_t builtin_buf_size() {
    const auto der = active_builtin_ca_der();
    return static_cast<uint32_t>(2 * sizeof(GuestBuiltInCert) + ((der.size() + 3u) & ~3u));
}

void tls_builtin_size(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t size_addr = ctx->x[0];
    const uint64_t ids_addr = ctx->x[1];
    const uint32_t count = static_cast<uint32_t>(ctx->x[2]);
    if (size_addr) write_mem(h, size_addr, uint32_t{0});
    if (!grid0_host_net_enabled(h) || !size_addr || !ids_addr || !count) {
        ctx->x[0] = ResFail;
        return;
    }
    write_mem(h, size_addr, builtin_buf_size());
    ctx->x[0] = ResOk;
}

void tls_builtin_certs(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t out_addr = ctx->x[0];
    const uint64_t buf_addr = ctx->x[1];
    const uint32_t cap = static_cast<uint32_t>(ctx->x[2]);
    const uint64_t ids_addr = ctx->x[3];
    const uint32_t count = static_cast<uint32_t>(ctx->x[4]);
    if (out_addr) write_mem(h, out_addr, uint64_t{0});
    if (!grid0_host_net_enabled(h) || !out_addr || !buf_addr || !ids_addr || !count) {
        ctx->x[0] = ResFail;
        return;
    }
    const auto der = active_builtin_ca_der();
    if (der.empty()) { ctx->x[0] = ResFail; return; }
    const uint32_t need = static_cast<uint32_t>(2 * sizeof(GuestBuiltInCert) + ((der.size() + 3u) & ~3u));
    if (cap < need) { ctx->x[0] = ssl_result(202); return; }
    auto dst = h.arena.writable(buf_addr, need);
    if (dst.size() != need) { ctx->x[0] = ssl_result(202); return; }
    std::fill(dst.begin(), dst.end(), uint8_t{0});
    const uint64_t header_sz = 2 * sizeof(GuestBuiltInCert);
    const GuestBuiltInCert recs[2] = {
        {0x7e000000, 1, der.size(), buf_addr + header_sz},
        {-1, -1, 0, 0},
    };
    std::memcpy(dst.data(), recs, sizeof(recs));
    std::memcpy(dst.data() + header_sz, der.data(), der.size());
    write_mem(h, out_addr, buf_addr);
    ctx->x[0] = ResOk;
}

struct TlsOverrideEntry { std::string_view name; GuestFn fn; };
constexpr TlsOverrideEntry kTlsOverrides[] = {
    {"_ZN2nn3ssl10InitializeEv", ssl_ret_ok},
    {"_ZN2nn3ssl8FinalizeEv", ssl_ret_ok},
    {"nnsslInitialize", ssl_ret_ok},
    {"nnsslFinalize", ssl_ret_ok},
    {"_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", ssl_ret_ok},
    {"_ZN2nn3ssl7Context7DestroyEv", ssl_ret_ok},
    {"nnsslContextCreate", tls_ctx_create},
    {"nnsslContextDestroy", tls_ctx_destroy},
    {"nnsslContextGetContextId", tls_ctx_get_id},
    {"_ZN2nn3ssl7Context12GetContextIdEPm", tls_ctx_get_id},
    {"_ZN2nn3ssl7Context15ImportClientPkiEPmPKcS4_jj", ssl_imp_fail},
    {"_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE", ssl_imp_fail},
    {"_ZN2nn3ssl7Context9ImportCrlEPmPKcj", ssl_imp_fail},
    {"_ZN2nn3ssl7Context19RegisterInternalPkiEPmNS1_11InternalPkiE", ssl_imp_fail},
    {"_ZN2nn3ssl7Context9RemovePkiEm", ssl_ret_fail},
    {"_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", tls_builtin_size},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", tls_builtin_certs},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj", tls_builtin_certs},

    {"nnsslConnectionCreate", tls_conn_create},
    {"_ZN2nn3ssl10Connection6CreateEPNS0_7ContextE", tls_conn_create},
    {"nnsslConnectionDestroy", tls_conn_destroy},
    {"_ZN2nn3ssl10Connection7DestroyEv", tls_conn_destroy},
    {"nnsslConnectionGetConnectionId", tls_conn_get_id},
    {"_ZN2nn3ssl10Connection15GetConnectionIdEPm", tls_conn_get_id},
    {"nnsslConnectionSetSocketDescriptor", tls_conn_set_socket},
    {"_ZN2nn3ssl10Connection19SetSocketDescriptorEi", tls_conn_set_socket},
    {"nnsslConnectionSetHostName", tls_conn_set_host},
    {"_ZN2nn3ssl10Connection11SetHostNameEPKcj", tls_conn_set_host},
    {"nnsslConnectionSetIoMode", tls_conn_set_mode},
    {"_ZN2nn3ssl10Connection9SetIoModeENS1_6IoModeE", tls_conn_set_mode},
    {"nnsslConnectionSetVerifyOption", tls_conn_ok_if_valid},
    {"_ZN2nn3ssl10Connection15SetVerifyOptionENS1_12VerifyOptionE", tls_conn_ok_if_valid},
    {"nnsslConnectionSetSessionCacheMode", tls_conn_ok_if_valid},
    {"_ZN2nn3ssl10Connection19SetSessionCacheModeENS1_16SessionCacheModeE", tls_conn_ok_if_valid},
    {"nnsslConnectionSetOption", tls_conn_set_opt},
    {"_ZN2nn3ssl10Connection9SetOptionENS1_10OptionTypeEb", tls_conn_set_opt},
    {"nnsslConnectionSetNextAlpnProto", tls_conn_set_alpn},
    {"_ZN2nn3ssl10Connection16SetNextAlpnProtoEPKhj", tls_conn_set_alpn},
    {"nnsslConnectionGetNextAlpnProto", tls_conn_get_alpn},
    {"_ZN2nn3ssl10Connection16GetNextAlpnProtoEPNS1_14AlpnProtoStateEPhPjj", tls_conn_get_alpn},
    {"nnsslConnectionDoHandshake", tls_conn_handshake},
    {"_ZN2nn3ssl10Connection11DoHandshakeEv", tls_conn_handshake},
    {"nnsslConnectionDoHandshakeWithCertBuffer", tls_conn_handshake_stored},
    {"_ZN2nn3ssl10Connection11DoHandshakeEPjS2_", tls_conn_handshake_stored},
    {"nnsslConnectionDoHandshakeWithBuffer", tls_conn_handshake_certs},
    {"_ZN2nn3ssl10Connection11DoHandshakeEPjS2_Pcj", tls_conn_handshake_certs},
    {"nnsslConnectionPeek", tls_conn_rw_result<TlsOp::Peek>},
    {"_ZN2nn3ssl10Connection4PeekEPcPij", tls_conn_rw_result<TlsOp::Peek>},
    {"nnsslConnectionRead", tls_conn_rw_result<TlsOp::Read>},
    {"_ZN2nn3ssl10Connection4ReadEPcPij", tls_conn_rw_result<TlsOp::Read>},
    {"_ZN2nn3ssl10Connection4ReadEPcj", tls_conn_rw_int<TlsOp::Read>},
    {"nnsslConnectionWrite", tls_conn_rw_result<TlsOp::Write>},
    {"_ZN2nn3ssl10Connection5WriteEPKcPij", tls_conn_rw_result<TlsOp::Write>},
    {"_ZN2nn3ssl10Connection5WriteEPKcj", tls_conn_rw_int<TlsOp::Write>},
    {"nnsslConnectionPending", tls_conn_pending},
    {"_ZN2nn3ssl10Connection7PendingEPi", tls_conn_pending},
    {"nnsslConnectionPoll", tls_conn_poll},
    {"_ZN2nn3ssl10Connection4PollEPNS1_9PollEventES3_j", tls_conn_poll},
    {"_ZN2nn3ssl10Connection12GetLastErrorEPNS_6ResultE", ssl_last_err},
    {"nnsslConnectionGetVerifyCertError", tls_conn_verify_err},
    {"nnsslConnectionSetServerCertBuffer", tls_conn_set_cert_buf},
    {"_ZN2nn3ssl10Connection19SetServerCertBufferEPcj", tls_conn_set_cert_buf},
    {"nnsslConnectionGetServerCertDetail", tls_conn_cert_detail},
    {"_ZNK2nn3ssl10Connection19GetServerCertDetailEPNS1_16ServerCertDetailEPKcj", tls_conn_cert_detail},
    {"_ZN2nn3ssl10Connection18GetVerifyCertErrorEPNS_6ResultE", tls_conn_verify_err},
};

} // namespace

Grid0TlsStats grid0_tls_self_check() {
    auto &s = shared_tls_ctx();
    return {s.ctx != nullptr, s.switchnet_loaded, s.os_roots_loaded};
}

GuestFn grid0_tls_override(std::string_view name) {
    for (const auto &entry : kTlsOverrides) {
        if (entry.name == name) return entry.fn;
    }
    return nullptr;
}

} // namespace pc_aot
