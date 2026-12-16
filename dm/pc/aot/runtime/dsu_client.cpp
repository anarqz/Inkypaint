// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsu_client.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using dsu_socket = SOCKET;
static constexpr dsu_socket kBadSocket = INVALID_SOCKET;
static void dsu_close(dsu_socket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using dsu_socket = int;
static constexpr dsu_socket kBadSocket = -1;
static void dsu_close(dsu_socket s) { close(s); }
#endif

namespace pc_aot {
namespace {

constexpr uint16_t kProtocol = 1001;
constexpr uint32_t kMsgPadData = 0x100002;
constexpr size_t kHeader = 16;
// Header, message type, then the pad data: the shared slot header (11),
// connected (1), packet number (4), buttons and sticks (32), two touches
// (12), timestamp (8), accel (12), gyro (12).
constexpr size_t kPadDataSize = 100;
constexpr size_t kAccelAt = 76;
constexpr size_t kGyroAt = 88;

uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

uint16_t rd16(const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void wr16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void wr32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }
float rdf(const uint8_t *p) {
    const uint32_t bits = rd32(p);
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

} // namespace

void DsuClient::to_switch(const float accel[3], const float gyro[3], float acc_sw[3], float rot_sw[3]) {
    constexpr float kRad = 3.14159265358979f / 180.0f;
    acc_sw[0] = -accel[0];
    acc_sw[1] = accel[2];
    acc_sw[2] = -accel[1];
    rot_sw[0] = gyro[0] * kRad;  // pitch
    rot_sw[1] = gyro[2] * kRad;  // roll
    rot_sw[2] = -gyro[1] * kRad; // yaw
}

bool DsuClient::parse_pad_data(const uint8_t *data, size_t size, uint8_t slot, float accel[3], float gyro[3]) {
    if (size < kPadDataSize || std::memcmp(data, "DSUS", 4) != 0) return false;
    const size_t length = rd16(data + 6);
    if (kHeader + length > size || kHeader + length < kPadDataSize) return false;
    uint8_t copy[kPadDataSize];
    std::memcpy(copy, data, kPadDataSize);
    std::memset(copy + 8, 0, 4);
    // The CRC covers the whole message, which may be longer than what is read here.
    if (kHeader + length == kPadDataSize && crc32(copy, kPadDataSize) != rd32(data + 8)) return false;
    if (kHeader + length != kPadDataSize) {
        std::string whole(reinterpret_cast<const char *>(data), kHeader + length);
        std::memset(whole.data() + 8, 0, 4);
        if (crc32(reinterpret_cast<const uint8_t *>(whole.data()), whole.size()) != rd32(data + 8)) return false;
    }
    if (rd32(data + 16) != kMsgPadData) return false;
    if (data[20] != slot || data[31] == 0) return false;
    for (int i = 0; i < 3; ++i) {
        accel[i] = rdf(data + kAccelAt + 4 * i);
        gyro[i] = rdf(data + kGyroAt + 4 * i);
    }
    return true;
}

size_t DsuClient::build_request(uint8_t *out, size_t cap, uint32_t client_id, uint8_t slot) {
    constexpr size_t kSize = kHeader + 4 + 8; // type, flags, slot, MAC
    if (cap < kSize) return 0;
    std::memset(out, 0, kSize);
    std::memcpy(out, "DSUC", 4);
    wr16(out + 4, kProtocol);
    wr16(out + 6, uint16_t(kSize - kHeader));
    wr32(out + 12, client_id);
    wr32(out + 16, kMsgPadData);
    out[20] = 1; // register by slot
    out[21] = slot;
    wr32(out + 8, crc32(out, kSize));
    return kSize;
}

void DsuClient::start(Sample sample, std::function<bool()> want) {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    if (const char *e = std::getenv("DM_DSU"); e && std::atoi(e) == 0) return;

    std::string host = "127.0.0.1";
    std::string port = "26760";
    if (const char *e = std::getenv("DM_DSU_SERVER"); e && *e) {
        const std::string s = e;
        const size_t colon = s.rfind(':');
        host = colon == std::string::npos ? s : s.substr(0, colon);
        if (colon != std::string::npos) port = s.substr(colon + 1);
    }
    uint8_t slot = 0;
    if (const char *e = std::getenv("DM_DSU_SLOT"); e && *e) slot = uint8_t(std::atoi(e) & 3);

    std::thread([sample = std::move(sample), want = std::move(want), host, port, slot] {
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
#endif
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo *server = nullptr;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &server) != 0 || !server) return;
        const dsu_socket s = socket(server->ai_family, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kBadSocket) {
            freeaddrinfo(server);
            return;
        }
#if defined(_WIN32)
        DWORD timeout_ms = 250;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof timeout_ms);
#else
        timeval tv{0, 250000};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
        const uint32_t client_id = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count());
        uint8_t request[64];
        const size_t request_size = build_request(request, sizeof request, client_id, slot);
        auto last_request = std::chrono::steady_clock::time_point{};
        bool told = false;
        uint8_t packet[512];
        for (;;) {
            // Servers drop clients that stop asking (5 s in the cemuhook
            // reference), so ask again every second. With no server this is
            // one small datagram a second to a closed port.
            const auto now = std::chrono::steady_clock::now();
            if (now - last_request >= std::chrono::seconds(1)) {
                sendto(s, reinterpret_cast<const char *>(request), int(request_size), 0, server->ai_addr,
                       socklen_t(server->ai_addrlen));
                last_request = now;
            }
            const auto got = recv(s, reinterpret_cast<char *>(packet), sizeof packet, 0);
            if (got <= 0) continue;
            float accel[3], gyro[3];
            if (!parse_pad_data(packet, size_t(got), slot, accel, gyro)) continue;
            if (!want()) continue;
            if (!told) {
                std::fprintf(stderr, "[motion] gyro from the DSU server at %s:%s, slot %u\n", host.c_str(),
                             port.c_str(), unsigned(slot));
                told = true;
            }
            float acc_sw[3], rot_sw[3];
            to_switch(accel, gyro, acc_sw, rot_sw);
            sample(acc_sw, rot_sw);
        }
    }).detach();
}

} // namespace pc_aot
