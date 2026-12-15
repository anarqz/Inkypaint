// SPDX-License-Identifier: GPL-3.0-or-later
// Grid0+ client TLS. Each connection trusts only the SwitchNet CA and verifies its requested DNS name.
#include "hle.h"
#include "hle_net.h"

#ifdef DM_GRID0_TLS
#include <fcntl.h>
#include <limits.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <unistd.h>

#include "grid0_ca.h"

#define SSL_RESULT(code) ((Result)(123u | ((code) << 9)))
enum { TLS_NONBLOCKING = 2, TLS_CLOSE_OPT = 0, TLS_CHAIN_OPT = 1, TLS_SKIP_VERIFY = 2, TLS_ALPN_OPT = 3 };
typedef struct {
    SSL *ssl;
    int fd, guest_fd, keep_socket, mode, alpn, chain;
    uint64_t socket_generation;
    int verified;
    Result verify_error;
    char host[256];
} grid0_tls;

static pthread_once_t tls_once = PTHREAD_ONCE_INIT;
static SSL_CTX *tls_ctx;

static void tls_init(void) {
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (!context) return;
    const unsigned char *der = grid0_ca_der;
    X509 *root = d2i_X509(NULL, &der, sizeof grid0_ca_der);
    int valid = root && X509_STORE_add_cert(SSL_CTX_get_cert_store(context), root) &&
                SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    X509_free(root);
    if (!valid) { SSL_CTX_free(context); return; }
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_options(context, SSL_OP_NO_RENEGOTIATION);
    SSL_CTX_set_mode(context, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    tls_ctx = context;
}

static grid0_tls *tls_state(const void *self) {
    grid0_tls *state = NULL;
    if (self && dm_net_grid0_online()) memcpy(&state, self, sizeof state);
    return state;
}

static Result tls_create(void *self, void *context) {
    if (!self || !context || !dm_net_grid0_online()) return RES_FAIL;
    grid0_tls *state = NULL;
    memcpy(self, &state, sizeof state);
    pthread_once(&tls_once, tls_init);
    if (!tls_ctx) return SSL_RESULT(999);
    state = calloc(1, sizeof *state);
    if (!state) return SSL_RESULT(102);
    state->fd = -1;
    state->ssl = SSL_new(tls_ctx);
    if (!state->ssl) { free(state); return SSL_RESULT(102); }
    SSL_set_connect_state(state->ssl);
    memcpy(self, &state, sizeof state);
    return RES_OK;
}

static Result tls_destroy(void *self) {
    grid0_tls *state = tls_state(self);
    if (!state) return RES_FAIL;
    SSL_free(state->ssl);
    if (state->fd >= 0) {
        if (!state->keep_socket) dm_sk_close_tls(state->guest_fd, state->socket_generation);
        close(state->fd);
    }
    free(state);
    memset(self, 0, sizeof state);
    return RES_OK;
}

static Result tls_socket(void *self, int fd) {
    grid0_tls *state = tls_state(self);
    if (!state || state->fd >= 0) return SSL_RESULT(106);
    int sock = dm_sk_dup_tls(fd, &state->socket_generation);
    if (sock < 0) return SSL_RESULT(106);
    int flags = fcntl(sock, F_GETFL);
    if (flags < 0 || fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0 || !SSL_set_fd(state->ssl, sock)) {
        close(sock);
        return SSL_RESULT(106);
    }
    state->fd = sock;
    state->guest_fd = fd;
    return RES_OK;
}

static Result tls_host(void *self, const char *host, unsigned size) {
    grid0_tls *state = tls_state(self);
    if (!state || !host || !size || size > sizeof state->host || !SSL_in_before(state->ssl)) return SSL_RESULT(126);
    if (!host[size - 1]) size--;
    if (!size || size >= sizeof state->host || memchr(host, 0, size)) return SSL_RESULT(126);
    char candidate[sizeof state->host];
    memcpy(candidate, host, size);
    if (candidate[size - 1] == '.') size--;
    candidate[size] = 0;
    if (!dm_net_grid0_hostname(candidate)) return SSL_RESULT(301);
    SSL_set_hostflags(state->ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
    if (!SSL_set1_host(state->ssl, candidate) || !SSL_set_tlsext_host_name(state->ssl, candidate)) return SSL_RESULT(999);
    memcpy(state->host, candidate, size + 1);
    return RES_OK;
}

static Result tls_mode(void *self, int mode) {
    grid0_tls *state = tls_state(self);
    if (!state || (mode != 1 && mode != TLS_NONBLOCKING)) return SSL_RESULT(126);
    state->mode = mode;
    return RES_OK;
}

static Result tls_options(void *self, int option, int enabled) {
    grid0_tls *state = tls_state(self);
    if (!state) return RES_FAIL;
    switch (option) {
    case TLS_CLOSE_OPT: state->keep_socket = !!enabled; return RES_OK;
    case TLS_CHAIN_OPT: state->chain = !!enabled; return RES_OK;
    case TLS_SKIP_VERIFY: return RES_OK; // Verification is always enforced by the private trust store.
    case TLS_ALPN_OPT: state->alpn = !!enabled; return RES_OK;
    default: return SSL_RESULT(126);
    }
}

static Result tls_alpn(void *self, const uint8_t *buffer, unsigned size) {
    grid0_tls *state = tls_state(self);
    if (!state || !buffer || size < 2 || size > 65535) return SSL_RESULT(126);
    for (size_t pos = 0; pos < size; pos += 1 + buffer[pos])
        if (!buffer[pos] || buffer[pos] >= size - pos) return SSL_RESULT(126);
    return SSL_set_alpn_protos(state->ssl, buffer, size) ? SSL_RESULT(126) : RES_OK;
}

static Result tls_get_alpn(void *self, int *mode, uint8_t *buffer, unsigned *size, unsigned capacity) {
    grid0_tls *state = tls_state(self);
    if (!state || !mode || !size || (capacity && !buffer)) return SSL_RESULT(126);
    const uint8_t *protocol;
    SSL_get0_alpn_selected(state->ssl, &protocol, size);
    *mode = *size ? 1 : state->alpn && state->verified ? 2 : 0;
    if (capacity) {
        unsigned n = *size < capacity ? *size : capacity - 1;
        if (n) memcpy(buffer, protocol, n);
        buffer[n] = 0;
    }
    return RES_OK;
}

enum { TLS_HANDSHAKE, TLS_READ, TLS_PEEK, TLS_WRITE };
static Result tls_io(grid0_tls *state, int op, void *data, unsigned size, size_t *count) {
    *count = 0;
    if (!state || state->fd < 0 || !state->host[0]) return SSL_RESULT(103);
    if (op != TLS_HANDSHAKE && !state->verified) return SSL_RESULT(208);
    if (op != TLS_HANDSHAKE && !size) return RES_OK;
    if (op == TLS_HANDSHAKE && SSL_in_before(state->ssl)) {
        if (!state->alpn) SSL_set_alpn_protos(state->ssl, NULL, 0);
        else if (!strstr(state->host, "npln") && !strstr(state->host, "gs.nintendo.net"))
            SSL_set_alpn_protos(state->ssl, (const uint8_t *)"\x08http/1.1", 9);
    }
    uint64_t until = guest_ns() + UINT64_C(10000000000);
    for (;;) {
        ERR_clear_error();
        int ret;
        switch (op) {
        case TLS_HANDSHAKE: ret = SSL_do_handshake(state->ssl); break;
        case TLS_READ: ret = SSL_read_ex(state->ssl, data, size, count); break;
        case TLS_PEEK: ret = SSL_peek_ex(state->ssl, data, size, count); break;
        default: ret = SSL_write_ex(state->ssl, data, size, count); break;
        }
        if (ret == 1) {
            if (op == TLS_HANDSHAKE && !state->verified) {
                state->verified = 1;
                LOG("Grid0+ TLS: verified %s", state->host);
            }
            return RES_OK;
        }
        int error = SSL_get_error(state->ssl, ret);
        if (error == SSL_ERROR_ZERO_RETURN && op != TLS_HANDSHAKE) return RES_OK;
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
            long verify = SSL_get_verify_result(state->ssl);
            if (verify != X509_V_OK) {
                state->verify_error = SSL_RESULT(verify == X509_V_ERR_HOSTNAME_MISMATCH ? 301 : 307);
                LOG("Grid0+ TLS: %s: %s", state->host, X509_verify_cert_error_string(verify));
                return state->verify_error;
            }
            LOG("Grid0+ TLS: %s: transport error %d", state->host, error);
            return SSL_RESULT(209);
        }
        if (state->mode == TLS_NONBLOCKING) return SSL_RESULT(204);
        uint64_t now = guest_ns();
        if (now >= until) return SSL_RESULT(205);
        struct pollfd poll_fd = {.fd = state->fd, .events = error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT};
        dm_host_work++;
        int ready = poll(&poll_fd, 1, (int)((until - now + 999999) / 1000000));
        dm_host_work--;
        if (!ready) return SSL_RESULT(205);
        if (ready < 0 && errno != EINTR) return SSL_RESULT(206);
    }
}

static Result tls_handshake(void *self) {
    size_t count;
    return tls_io(tls_state(self), TLS_HANDSHAKE, NULL, 0, &count);
}

static Result tls_certs(grid0_tls *state, unsigned *size, unsigned *count, unsigned char *buffer, unsigned capacity) {
    if (!state || !state->verified || !size || !count) return SSL_RESULT(126);
    *size = *count = 0;
    STACK_OF(X509) *chain = SSL_get_peer_cert_chain(state->ssl);
    int n = state->chain ? sk_X509_num(chain) : 1;
    if (!chain || n <= 0 || n > 32) return SSL_RESULT(999);
    unsigned lengths[32];
    unsigned offset = state->chain ? 16 + 8 * (unsigned)n : 0;
    unsigned total = offset;
    for (int i = 0; i < n; i++) {
        int len = i2d_X509(sk_X509_value(chain, i), NULL);
        if (len <= 0 || (unsigned)len > UINT_MAX - total) return SSL_RESULT(999);
        lengths[i] = (unsigned)len;
        total += lengths[i];
    }
    *size = total;
    *count = (unsigned)n;
    if (!buffer || total > capacity) return SSL_RESULT(202);
    if (state->chain) {
        memcpy(buffer, "CertChMN", 8);
        uint32_t header[] = {(uint32_t)n, 0};
        memcpy(buffer + 8, header, sizeof header);
    }
    for (int i = 0; i < n; i++) {
        if (state->chain) {
            uint32_t record[] = {lengths[i], offset};
            memcpy(buffer + 16 + 8 * i, record, sizeof record);
        }
        unsigned char *out = buffer + offset;
        if (i2d_X509(sk_X509_value(chain, i), &out) != (int)lengths[i]) return SSL_RESULT(999);
        offset += lengths[i];
    }
    return RES_OK;
}

static Result tls_handshake_with_certs(void *self, unsigned *size, unsigned *count, unsigned char *data, unsigned capacity) {
    Result result = tls_handshake(self);
    return result ? result : tls_certs(tls_state(self), size, count, data, capacity);
}

static Result tls_rw(void *self, int op, const void *data, int *count, unsigned size) {
    if (!count || (size && !data) || size > INT_MAX) return SSL_RESULT(126);
    size_t done;
    Result result = tls_io(tls_state(self), op, (void *)data, size, &done);
    *count = (int)done;
    return result;
}

static Result tls_pending(void *self, int *count) {
    grid0_tls *state = tls_state(self);
    if (!state || !count) return SSL_RESULT(126);
    *count = SSL_pending(state->ssl);
    return RES_OK;
}

static Result tls_verify_error(void *self, Result *result) {
    grid0_tls *state = tls_state(self);
    if (!state || !result) return SSL_RESULT(126);
    *result = state->verify_error;
    return RES_OK;
}

// The game also has a gRPC transport that reads the console's certificate table.
// The SDK returns a pointer to {id, status, size, DER pointer} records in the caller's buffer.
typedef struct { int32_t id, status; uint64_t size; const uint8_t *der; } grid0_builtin_cert;
_Static_assert(sizeof(grid0_builtin_cert) == 0x18, "SDK certificate table layout");
static unsigned tls_builtin_size(void) {
    return 2 * sizeof(grid0_builtin_cert) + ((sizeof grid0_ca_der + 3) & ~3u);
}

HLE_FORCE("_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", "reports space for the SwitchNet trust anchor", Result, h_grid0_builtin_size,
          unsigned *size, const void *ids, unsigned count) {
    if (size) *size = 0;
    if (!dm_net_grid0_online() || !size || !ids || !count) return RES_FAIL;
    *size = tls_builtin_size();
    return RES_OK;
}

static Result tls_builtin_certs(void **out, uint8_t *buffer, unsigned capacity, const void *ids, unsigned count) {
    if (out) *out = NULL;
    if (!dm_net_grid0_online() || !out || !buffer || !ids || !count) return RES_FAIL;
    if (capacity < tls_builtin_size()) return SSL_RESULT(202);
    const size_t header_size = 2 * sizeof(grid0_builtin_cert);
    const grid0_builtin_cert records[] = {{0x7e000000, 1, sizeof grid0_ca_der, buffer + header_size}, {-1, -1, 0, NULL}};
    memset(buffer, 0, tls_builtin_size());
    memcpy(buffer, records, sizeof records);
    memcpy(buffer + header_size, grid0_ca_der, sizeof grid0_ca_der);
    *out = buffer;
    return RES_OK;
}

HLE_FORCE("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", "returns the SwitchNet trust anchor", Result, h_grid0_builtin_certs_base,
          void **out, uint8_t *buffer, unsigned capacity, const void *ids, unsigned count) {
    return tls_builtin_certs(out, buffer, capacity, ids, count);
}
HLE_FORCE("_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj", "returns the SwitchNet trust anchor", Result, h_grid0_builtin_certs,
          void **out, uint8_t *buffer, unsigned capacity, const void *ids, unsigned count) {
    return tls_builtin_certs(out, buffer, capacity, ids, count);
}

#define TLS_HOOK(name, cname, ...) HLE_FORCE(name, "Grid0+ TLS using the private trust store", Result, cname, __VA_ARGS__)
#define TLS_PAIR(c, cpp, cname, args, call) TLS_HOOK(c, cname, args) { return call; } TLS_HOOK(cpp, cname##_cpp, args) { return call; }
#define TLS_SELF void *self
#define TLS_SELF_INT TLS_SELF, int value
#define TLS_SELF_CONTEXT TLS_SELF, void *context
#define TLS_HOST_ARGS TLS_SELF, const char *host, unsigned size
#define TLS_HANDSHAKE_ARGS TLS_SELF, unsigned *size, unsigned *count, unsigned char *data, unsigned capacity
#define TLS_ALPN_ARGS TLS_SELF, const uint8_t *buffer, unsigned size
#define TLS_ALPN_OUT TLS_SELF, int *mode, uint8_t *buffer, unsigned *size, unsigned capacity
#define TLS_OPTION_ARGS TLS_SELF, int option, int enabled
#define TLS_RW_ARGS TLS_SELF, void *data, int *count, unsigned size
#define TLS_WRITE_ARGS TLS_SELF, const void *data, int *count, unsigned size
#define TLS_COUNT TLS_SELF, int *count
#define TLS_VERIFY_OUT TLS_SELF, Result *result
#define TLS_ID_ARGS const void *self, uint64_t *id

TLS_PAIR("nnsslConnectionCreate", "_ZN2nn3ssl10Connection6CreateEPNS0_7ContextE", h_grid0_create, TLS_SELF_CONTEXT, tls_create(self, context))
TLS_PAIR("nnsslConnectionDestroy", "_ZN2nn3ssl10Connection7DestroyEv", h_grid0_destroy, TLS_SELF, tls_destroy(self))
TLS_PAIR("nnsslConnectionSetSocketDescriptor", "_ZN2nn3ssl10Connection19SetSocketDescriptorEi", h_grid0_sock, TLS_SELF_INT, tls_socket(self, value))
TLS_PAIR("nnsslConnectionSetHostName", "_ZN2nn3ssl10Connection11SetHostNameEPKcj", h_grid0_host, TLS_HOST_ARGS, tls_host(self, host, size))
TLS_PAIR("nnsslConnectionSetIoMode", "_ZN2nn3ssl10Connection9SetIoModeENS1_6IoModeE", h_grid0_mode, TLS_SELF_INT, tls_mode(self, value))
TLS_PAIR("nnsslConnectionSetVerifyOption", "_ZN2nn3ssl10Connection15SetVerifyOptionENS1_12VerifyOptionE", h_grid0_verify, TLS_SELF_INT, tls_state(self) ? RES_OK : RES_FAIL)
TLS_PAIR("nnsslConnectionSetSessionCacheMode", "_ZN2nn3ssl10Connection19SetSessionCacheModeENS1_16SessionCacheModeE", h_grid0_cache, TLS_SELF_INT, tls_state(self) ? RES_OK : RES_FAIL)
TLS_PAIR("nnsslConnectionSetOption", "_ZN2nn3ssl10Connection9SetOptionENS1_10OptionTypeEb", h_grid0_opt, TLS_OPTION_ARGS, tls_options(self, option, enabled))
TLS_PAIR("nnsslConnectionSetNextAlpnProto", "_ZN2nn3ssl10Connection16SetNextAlpnProtoEPKhj", h_grid0_alpn, TLS_ALPN_ARGS, tls_alpn(self, buffer, size))
TLS_PAIR("nnsslConnectionGetNextAlpnProto", "_ZN2nn3ssl10Connection16GetNextAlpnProtoEPNS1_14AlpnProtoStateEPhPjj", h_grid0_alpn_out, TLS_ALPN_OUT, tls_get_alpn(self, mode, buffer, size, capacity))
TLS_PAIR("nnsslConnectionDoHandshakeWithCertBuffer", "_ZN2nn3ssl10Connection11DoHandshakeEPjS2_Pcj", h_grid0_hs_cert, TLS_HANDSHAKE_ARGS, tls_handshake_with_certs(self, size, count, data, capacity))
TLS_PAIR("nnsslConnectionPeek", "_ZN2nn3ssl10Connection4PeekEPcPij", h_grid0_peek, TLS_RW_ARGS, tls_rw(self, TLS_PEEK, data, count, size))
TLS_PAIR("nnsslConnectionRead", "_ZN2nn3ssl10Connection4ReadEPcPij", h_grid0_read, TLS_RW_ARGS, tls_rw(self, TLS_READ, data, count, size))
TLS_PAIR("nnsslConnectionWrite", "_ZN2nn3ssl10Connection5WriteEPKcPij", h_grid0_write, TLS_WRITE_ARGS, tls_rw(self, TLS_WRITE, data, count, size))
TLS_PAIR("nnsslConnectionPending", "_ZN2nn3ssl10Connection7PendingEPi", h_grid0_pending, TLS_COUNT, tls_pending(self, count))
TLS_PAIR("nnsslConnectionGetVerifyCertError", "_ZN2nn3ssl10Connection18GetVerifyCertErrorEPNS_6ResultE", h_grid0_verify_error, TLS_VERIFY_OUT, tls_verify_error(self, result))
TLS_HOOK("_ZN2nn3ssl10Connection11DoHandshakeEv", h_grid0_hs, void *self) { return tls_handshake(self); }
TLS_HOOK("nnsslContextCreate", h_grid0_ctx_create, void *self, int version) { (void)version; return self && dm_net_grid0_online() ? RES_OK : RES_FAIL; }
TLS_HOOK("nnsslContextDestroy", h_grid0_ctx_destroy, void *self) { return self && dm_net_grid0_online() ? RES_OK : RES_FAIL; }
TLS_PAIR("nnsslContextGetContextId", "_ZN2nn3ssl7Context12GetContextIdEPm", h_grid0_ctx_id, TLS_ID_ARGS, dm_net_grid0_online() && self && id ? (*id = (uintptr_t)self, RES_OK) : RES_FAIL)
TLS_PAIR("nnsslConnectionGetConnectionId", "_ZN2nn3ssl10Connection15GetConnectionIdEPm", h_grid0_id, TLS_ID_ARGS, tls_state(self) && id ? (*id = (uintptr_t)self, RES_OK) : RES_FAIL)
#endif
