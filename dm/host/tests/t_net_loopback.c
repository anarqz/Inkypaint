// Offline UDP startup self-test and datagram semantics, without opening any host socket.
#include "../hle_net.c"
__thread _Atomic int dm_host_work;
#include <assert.h>
#include <stdio.h>
#include <time.h>

void dm_guest_sleep_ns(int64_t ns) { struct timespec ts = {ns / 1000000000, ns % 1000000000}; nanosleep(&ts, NULL); }
void dm_guest_cond_wait_ns(pthread_cond_t *c, pthread_mutex_t *m, int64_t ns) { struct timespec ts = {ns / 1000000000, ns % 1000000000}; pthread_cond_timedwait_relative_np(c, m, &ts); }
uint64_t guest_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec; }
int dm_detclock_enabled(void) { return 0; }

static void address(uint8_t out[16], uint32_t ip, unsigned port) {
    uint8_t b[16] = {16, 2, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip}; memcpy(out, b, sizeof b);
}
static unsigned port_of(const uint8_t a[16]) { return (unsigned)a[2] << 8 | a[3]; }
static int bound(uint32_t ip, uint8_t a[16]) {
    int s = h_nsk_Socket(2, 2, 0); assert(s >= 0); address(a, ip, 0); assert(h_nsk_Bind(s, a, 16) == 0);
    unsigned n = 16; assert(h_nsk_GetSockName(s, a, &n) == 0 && n == 16 && port_of(a)); return s;
}
typedef struct { int fd; _Atomic int entered; long result; int error; } wait_arg;
static void *receiver(void *p) {
    wait_arg *a = p; uint32_t value; atomic_store(&a->entered, 1); a->result = h_sk_Recv(a->fd, &value, sizeof value, 0); a->error = h_sk_GetLastError(); return NULL;
}
static void *delayed_sender(void *p) {
    uint8_t *addr = p; dm_guest_sleep_ns(20000000); int s = h_nsk_Socket(2, 2, 17); assert(s >= 0);
    assert(dm_sk_sendto(s, "ping", 4, 0, addr, 16) == 4); assert(h_sk_Close(s) == 0); return NULL;
}

#if TARGET_OS_OSX
static _Thread_local int guest_errno;
static int *test_errno_location(void) { return &guest_errno; }
static void grid0_resolver(void) {
    unsetenv("DM_GRID0_GUEST_NETWORK");
    uint32_t offline_ip = UINT32_MAX;
    assert(h_nifm_IpCfg(&offline_ip, NULL, NULL, NULL, NULL) == RES_FAIL && offline_ip == 0);
    void *list = NULL;
    assert(dm_sk_getaddrinfo("example.nintendo.net", "443", NULL, &list) == EAI_FAIL && !list);
    dm_net_set_grid0_online(1, NULL);
    assert(dm_net_grid0_hostname("regional.nintendo.co.jp."));
    assert(!dm_net_grid0_hostname("regional.nintendo.co.jp.example.org"));
    assert(setenv("DM_GRID0_SERVER", "127.0.0.1:8443", 1) == 0);
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    assert(dm_sk_getaddrinfo("example.nintendo.net", "443", &hint, &list) == 0 && list);
    const struct sockaddr_in *address = (const struct sockaddr_in *)((struct addrinfo *)list)->ai_addr;
    assert(address->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && address->sin_port == htons(8443));
    dm_sk_freeaddrinfo(list);
    // Pia reads the sockaddr pointer at offset 0x18 even when there is no canonical name.
    sk_addrinfo pia_hint = {.family = AF_INET};
    sk_addrinfo *pia = NULL;
    assert(h_sk_GetAddrInfo("nncs1-%.n.n.srv.nintendo.net", NULL, &pia_hint, &pia) == 0 && pia);
    for (const sk_addrinfo *entry = pia; entry; entry = entry->next) {
        assert(entry->family == AF_INET && entry->address && entry->length == sizeof(struct sockaddr_in));
        assert(!entry->canonical_name);
        address = (const struct sockaddr_in *)entry->address;
        assert(address->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    }
    h_sk_FreeAddrInfo(pia);
    assert(dm_sk_getaddrinfo("nintendo.net.invalid", "443", &hint, &list) == EAI_NONAME && !list);
    unsetenv("DM_GRID0_SERVER");
    assert(dm_sk_getaddrinfo("nncs2-lp1.n.n.srv.nintendo.net", "10025", &hint, &list) == 0 && list);
    address = (const struct sockaddr_in *)((struct addrinfo *)list)->ai_addr;
    assert(address->sin_addr.s_addr == inet_addr("145.241.167.178") && address->sin_port == htons(10025));
    dm_sk_freeaddrinfo(list);
    dm_net_set_grid0_online(0, NULL);
}

static void host_transport(void) {
    unsetenv("DM_GRID0_GUEST_NETWORK");
    assert(dm_sk_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) == -1);
    assert(setenv("DM_GRID0_GUEST_NETWORK", "1", 1) == 0);

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    assert(listener >= 0);
    struct sockaddr_in local = {.sin_len = sizeof local, .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(listener, (struct sockaddr *)&local, sizeof local) == 0);
    socklen_t native_len = sizeof local;
    assert(getsockname(listener, (struct sockaddr *)&local, &native_len) == 0);
    assert(listen(listener, 1) == 0);
    assert(sk_guest_error(EINPROGRESS) == 115 && sk_guest_error(ECONNREFUSED) == 111);
    dm_net_set_grid0_online(1, test_errno_location);
    h_nsk_SetErrno(111);
    assert(guest_errno == 111 && h_nsk_GetErrno() == 111);
    int stream = dm_sk_socket(AF_INET, SOCK_STREAM, 0);
    assert(stream >= 0);
    assert(dm_sk_fcntl(stream, 4, SK_NONBLOCK_BSD) == 0);
    int result = h_nsk_Connect(stream, &local, sizeof local);
    assert(result == 0 || (result == -1 && guest_errno == 115));
    sk_pollfd connecting = {stream, SK_POLLOUT, 0};
    assert(dm_sk_poll(&connecting, 1, 1000) == 1 && (connecting.revents & SK_POLLOUT));
    int socket_error = -1;
    unsigned error_size = sizeof socket_error;
    assert(dm_sk_getopt(stream, SOL_SOCKET, SO_ERROR, &socket_error, &error_size) == 0 && socket_error == 0);
    int peer = accept(listener, NULL, NULL);
    assert(peer >= 0);
    assert(dm_sk_fcntl(stream, 4, SK_NONBLOCK) == 0 && dm_sk_fcntl(stream, 3, 0) == SK_NONBLOCK);
    char buffer[8];
    assert(dm_sk_read(stream, buffer, sizeof buffer) == -1 && dm_sk_errno() == 11 && guest_errno == 11);
    assert(send(peer, "tcp", 3, 0) == 3);
    sk_pollfd readable = {stream, SK_POLLIN, 0};
    assert(dm_sk_poll(&readable, 1, 1000) == 1 && (readable.revents & SK_POLLIN));
    int event = efd_create(1, 0);
    sk_pollfd fds[] = {{stream, SK_POLLIN, 0}, {event, SK_POLLIN, 0}};
    assert(dm_sk_poll(fds, 2, 0) == 2 && fds[0].revents == SK_POLLIN && fds[1].revents == SK_POLLIN);
    assert(dm_sk_read(stream, buffer, sizeof buffer) == 3 && !memcmp(buffer, "tcp", 3));
    assert(dm_sk_write(stream, "ok", 2) == 2 && recv(peer, buffer, sizeof buffer, 0) == 2 && !memcmp(buffer, "ok", 2));
    struct iovec pieces[] = {{buffer, 2}, {buffer + 2, 1}};
    struct msghdr message = {.msg_iov = pieces, .msg_iovlen = 2};
    assert(h_nsk_RecvMsg(stream, &message, 0) == -1 && guest_errno == 11);
    assert(send(peer, "vec", 3, 0) == 3);
    assert(dm_sk_poll(&readable, 1, 1000) == 1);
    assert(h_nsk_RecvMsg(stream, &message, 0) == 3 && !memcmp(buffer, "vec", 3));
    assert(h_nsk_SendMsg(stream, &message, 0x20000) == 3);
    assert(recv(peer, buffer, 3, MSG_WAITALL) == 3 && !memcmp(buffer, "vec", 3));
    assert(dm_sk_close(stream) == 0 && dm_sk_close(event) == 0);
    close(peer);
    close(listener);

    int udp = dm_sk_socket(AF_INET, SOCK_DGRAM, 0);
    int sender = dm_sk_socket(AF_INET, SOCK_DGRAM, 0);
    local.sin_port = 0;
    assert(udp >= 0 && sender >= 0 && dm_sk_bind(udp, &local, sizeof local) == 0);
    unsigned length = sizeof local;
    assert(dm_sk_name(udp, &local, &length, 0) == 0 && local.sin_port);
    assert(dm_sk_sendto(sender, "udp", 3, 0, &local, length) == 3);
    sk_pollfd packet = {udp, SK_POLLIN, 0};
    assert(dm_sk_poll(&packet, 1, 1000) == 1 && packet.revents == SK_POLLIN);
    assert(dm_sk_recvfrom(udp, buffer, sizeof buffer, SK_MSG_DONTWAIT, &local, &length) == 3 && !memcmp(buffer, "udp", 3));
    assert(dm_sk_close(udp) == 0 && dm_sk_close(sender) == 0);
    dm_net_set_grid0_online(0, NULL);
    unsetenv("DM_GRID0_GUEST_NETWORK");
}
#endif

int main(void) {
    unsetenv("DM_GRID0_GUEST_NETWORK");
    uint8_t a[16], b[16], from[16]; char data[64] = {0}; unsigned n;
    int event = h_sk_EventFd(0, 6); assert(event == 0);
    int self = bound(0, a); assert(self == 1); unsigned port = port_of(a); address(a, 0x7f000001, port);
    // RakNet's offline startup: two UDP descriptors, ANY/loopback bind, four bytes sent to the sender itself.
    int other = bound(0x7f000001, b); assert(other == 2);
    assert(dm_sk_sendto(self, "test", 4, 0, a, 16) == 4);
    n = sizeof from; assert(h_sk_RecvFrom(self, data, sizeof data, SK_MSG_DONTWAIT, from, &n) == 4 && !memcmp(data, "test", 4));
    assert(n == 16 && from[4] == 127 && port_of(from) == port);
    assert(h_sk_Recv(self, data, sizeof data, SK_MSG_DONTWAIT) == -1 && h_sk_GetLastError() == SK_EAGAIN);

    // Both local endpoints can exchange datagrams. Peek leaves the entire packet queued; a short receive consumes the remainder.
    assert(dm_sk_sendto(self, "abcdef", 6, 0, b, 16) == 6);
    assert(h_sk_Recv(other, data, 2, SK_MSG_PEEK) == 2 && !memcmp(data, "ab", 2));
    assert(h_sk_Recv(other, data, 3, 0) == 3 && !memcmp(data, "abc", 3));
    assert(h_sk_Recv(other, data, sizeof data, SK_MSG_DONTWAIT) == -1 && h_sk_GetLastError() == SK_EAGAIN);
    assert(dm_sk_sendto(self, NULL, 0, 0, b, 16) == 0);
    sk_pollfd poll = {other, SK_POLLIN, 0}; assert(h_sk_Poll(&poll, 1, 0) == 1); assert(h_sk_Recv(other, data, sizeof data, 0) == 0);

    // Connect filters the incoming peer, and Send/Recv use the same queue. Fcntl flags use the guest ABI, not Darwin's O_NONBLOCK.
    assert(h_nsk_Connect(self, b, 16) == 0 && h_nsk_Connect(other, a, 16) == 0);
    assert(h_nsk_Send(self, "peer", 4, 0) == 4 && h_nsk_Recv(other, data, sizeof data, 0) == 4);
    assert(h_nsk_Fcntl(other, 4, SK_NONBLOCK) == 0 && h_nsk_Fcntl(other, 3, 0) == SK_NONBLOCK);
    assert(h_nsk_Recv(other, data, sizeof data, 0) == -1 && h_sk_GetLastError() == SK_EAGAIN);
    n = 16; assert(h_nsk_GetPeerName(other, from, &n) == 0 && !memcmp(from, a, 16));
    int stranger = h_nsk_Socket(2, 2, 0); assert(stranger >= 0 && dm_sk_sendto(stranger, "drop", 4, 0, b, 16) == 4);
    assert(h_nsk_Recv(other, data, sizeof data, 0) == -1 && h_sk_GetLastError() == SK_EAGAIN); assert(h_sk_Close(stranger) == 0);

    // Remote traffic and TCP never become host network activity.
    uint8_t remote[16]; address(remote, 0x08080808, 53);
    assert(dm_sk_sendto(self, "dns", 3, 0, remote, 16) == -1 && h_sk_GetLastError() == SK_ENETDOWN);
    assert(h_nsk_Connect(other, remote, 16) == -1 && h_sk_GetLastError() == SK_ENETDOWN);
    assert(h_nsk_Socket(2, 1, 0) == -1 && h_nsk_Socket(10, 2, 0) == -1);
    assert(dm_sk_sendto(self, data, SK_UDP_MAX + 1, 0, a, 16) == -1 && h_sk_GetLastError() == SK_EMSGSIZE);

    // Poll and Select observe UDP and EventFd together, including an arrival after the wait starts.
    assert(h_nsk_Fcntl(other, 4, 0) == 0); pthread_t thread;
    assert(pthread_create(&thread, NULL, delayed_sender, b) == 0);
    // Disconnect the receiver so a packet from a newly created endpoint is eligible.
    uint8_t unspec[16] = {0}; assert(h_nsk_Connect(other, unspec, 16) == 0);
    assert(h_sk_Poll(&poll, 1, 1000) == 1 && poll.revents == SK_POLLIN); pthread_join(thread, NULL);
    assert(h_sk_EventFdWrite(event, 1) == 0);
    uint64_t rs[16] = {0}; rs[0] = (1ull << event) | (1ull << other); int64_t zero[2] = {0, 0};
    assert(h_sk_Select(other + 1, rs, NULL, NULL, zero) == 2 && rs[0] == ((1ull << event) | (1ull << other)));
    assert(h_sk_Recv(other, data, sizeof data, 0) == 4 && !memcmp(data, "ping", 4));
    unsigned long count; assert(h_sk_EventFdRead(event, &count) == 0 && count == 1);
    count = 7; assert(h_nsk_Write(event, &count, sizeof count) == sizeof count);
    count = 0; assert(h_nsk_Read(event, &count, sizeof count) == sizeof count && count == 7);

    // Excess datagrams are dropped at the receiver; bounded queue pressure never exposes an unbounded allocation or blocks a sender.
    for (unsigned i = 0; i < SK_PACKET_MAX + 10; i++) assert(h_nsk_Send(self, "q", 1, 0) == 1);
    unsigned received = 0;
    while (h_sk_Recv(other, data, sizeof data, SK_MSG_DONTWAIT) >= 0) received++;
    assert(received == SK_PACKET_MAX && h_sk_GetLastError() == SK_EAGAIN);

    // A closed receiver wakes with EBADF even when its descriptor number is immediately reused.
    wait_arg arg = {.fd = other}; assert(pthread_create(&thread, NULL, receiver, &arg) == 0);
    while (!atomic_load(&arg.entered)) dm_guest_sleep_ns(1000000);
    dm_guest_sleep_ns(20000000); assert(h_sk_Close(other) == 0); int reused = h_nsk_Socket(2, 2, 0); assert(reused == other);
    pthread_join(thread, NULL); assert(arg.result == -1 && arg.error == SK_EBADF);

    // Receive timeouts terminate a blocked wait; unsupported options are errors, not fictitious successful changes.
    int64_t timeout[2] = {0, 20000}; assert(h_nsk_SetSockOpt(reused, 0xffff, 0x1006, timeout, sizeof timeout) == 0);
    uint64_t start = guest_ns(); assert(h_sk_Recv(reused, data, sizeof data, 0) == -1 && h_sk_GetLastError() == SK_EAGAIN && guest_ns() - start >= 15000000);
    int v = 1; assert(h_nsk_SetSockOpt(reused, 0xffff, 0x12345, &v, sizeof v) == -1);
    assert(h_sk_Close(reused) == 0 && h_sk_Close(self) == 0 && h_sk_Close(event) == 0);

    // SO_REUSEADDR permits a wildcard/specific-address overlap. Delivery chooses the more specific local binding, not whichever fd was allocated first.
    int wildcard = bound(0, a), specific = h_nsk_Socket(2, 2, 0); assert(specific >= 0);
    v = 1; assert(h_nsk_SetSockOpt(wildcard, 0xffff, 4, &v, sizeof v) == 0 && h_nsk_SetSockOpt(specific, 0xffff, 4, &v, sizeof v) == 0);
    address(b, 0x7f000001, port_of(a)); assert(h_nsk_Bind(specific, b, 16) == 0);
    assert(dm_sk_sendto(wildcard, "specific", 8, 0, b, 16) == 8);
    assert(h_sk_Recv(specific, data, sizeof data, SK_MSG_DONTWAIT) == 8 && !memcmp(data, "specific", 8));
    assert(h_sk_Recv(wildcard, data, sizeof data, SK_MSG_DONTWAIT) == -1 && h_sk_GetLastError() == SK_EAGAIN);
    int clash = h_nsk_Socket(2, 2, 0); assert(clash >= 0 && h_nsk_Bind(clash, b, 16) == -1 && h_sk_GetLastError() == SK_EADDRINUSE);
    assert(h_sk_Close(clash) == 0 && h_sk_Close(specific) == 0 && h_sk_Close(wildcard) == 0);
#if TARGET_OS_OSX
    host_transport();
    grid0_resolver();
#endif
    puts("ok t_net_loopback"); return 0;
}
