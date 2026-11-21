// SPDX-License-Identifier: GPL-3.0-or-later
#include "horizon_ipc.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace pc_aot {
namespace {
constexpr uint32_t InvalidSize = 0xca01;
constexpr uint32_t InvalidHandle = 0xe401;
constexpr uint32_t InvalidCombination = 0xe801;
constexpr uint32_t OutOfResource = 0xce01;
constexpr uint32_t SessionClosed = 0xf601;
constexpr uint32_t ServiceNotRegistered = 0xe15;
constexpr uint32_t InvalidServiceManagerClient = 0x415;
constexpr uint32_t UnknownCommand = (221u << 9) | 10u; // sf::cmif::UnknownCommandId
constexpr uint32_t Sfci = 0x49434653;
constexpr uint32_t Sfco = 0x4f434653;

uint32_t read_word(std::span<const uint8_t> bytes, size_t offset) {
    uint32_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

void write_word(std::span<uint8_t> bytes, size_t offset, uint32_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof value);
}

size_t align_cmif(size_t offset) {
    return (offset + 15) & ~size_t(15);
}

struct Request {
    uint32_t type;
    std::span<const uint8_t> raw;
    bool sends_pid;
};

std::optional<Request> parse_hipc(std::span<const uint8_t> bytes) {
    if (bytes.size() < 8) return {};
    const uint32_t header0 = read_word(bytes, 0);
    const uint32_t header1 = read_word(bytes, 4);
    const uint32_t type = header0 & 0xffff;
    size_t raw_offset = 8;
    bool sends_pid = false;
    if (header1 >> 31) {
        if (bytes.size() < 12) return {};
        const uint32_t special = read_word(bytes, 8);
        sends_pid = special & 1;
        raw_offset += 4 + (sends_pid ? 8 : 0)
            + 4 * (((special >> 1) & 15) + ((special >> 5) & 15));
    }
    raw_offset += 8 * ((header0 >> 16) & 15)
        + 12 * (((header0 >> 20) & 15) + ((header0 >> 24) & 15) + (header0 >> 28));
    const size_t raw_end = raw_offset + 4 * (header1 & 0x3ff);
    const unsigned receive_mode = (header1 >> 10) & 15;
    // Mode 2 encodes an automatic receive entry. Higher modes encode an
    // explicit count plus two. The request may specify a receive-list offset.
    const size_t receive_count = receive_mode > 2 ? receive_mode - 2 : receive_mode == 2;
    const size_t receive_offset = 4 * ((header1 >> 20) & 0x7ff);
    if (receive_count && receive_offset && receive_offset < raw_end) return {};
    const size_t receive_end = std::max(receive_offset, raw_end) + 8 * receive_count;
    if (receive_end > bytes.size()) return {};
    if (type >= 4 && type <= 7) raw_offset = align_cmif(raw_offset);
    if (raw_offset > raw_end) return {};
    return Request{type, bytes.subspan(raw_offset, raw_end - raw_offset), sends_pid};
}

bool ipc_trace() {
    static const bool enabled = [] {
        const char *value = std::getenv("DM_PC_IPC_TRACE");
        return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
}

struct Response {
    uint32_t result = 0;
    uint32_t value = 0;
    bool has_value = false;
    uint32_t move_handle = 0;
};

void write_reply(std::span<uint8_t> bytes, bool tipc, uint32_t token, const Response &response) {
    const size_t raw_offset = response.move_handle ? 16 : 8;
    const size_t data = tipc ? raw_offset : align_cmif(raw_offset);
    const size_t end = data + (tipc ? 4 : 16) + (response.has_value ? 4 : 0);
    std::ranges::fill(bytes.first(end), uint8_t{0});
    uint32_t header1 = static_cast<uint32_t>((end - raw_offset) / 4);
    if (response.move_handle) {
        header1 |= uint32_t(1) << 31;
        write_word(bytes, 8, uint32_t(1) << 5); // one moved handle
        write_word(bytes, 12, response.move_handle);
    }
    write_word(bytes, 4, header1);
    if (tipc) {
        write_word(bytes, data, response.result);
    } else {
        write_word(bytes, data, Sfco);
        write_word(bytes, data + 8, response.result);
        write_word(bytes, data + 12, token);
    }
    if (response.has_value) write_word(bytes, end - 4, response.value);
}
} // namespace

uint32_t HorizonIpc::open(Service service) {
    if (sessions.size() >= 4096 || next_handle == 0xe0000) return 0;
    const uint32_t handle = next_handle++;
    sessions.emplace(handle, Session{service});
    return handle;
}

uint32_t HorizonIpc::connect(std::string_view port) {
    return port == "sm:" ? open(Service::Manager) : 0;
}

bool HorizonIpc::close(uint32_t handle) {
    return sessions.erase(handle) != 0;
}

uint32_t HorizonIpc::send(uint32_t handle, std::span<uint8_t> message) {
    auto it = sessions.find(handle);
    if (it == sessions.end()) return InvalidHandle;
    const auto request = parse_hipc(message);
    if (!request) return InvalidSize;
    if (request->type == 2 || request->type == 15) return SessionClosed;
    const bool tipc = request->type >= 16;
    const bool control = request->type == 5 || request->type == 7;
    if (!tipc && !control && request->type != 4 && request->type != 6) return InvalidCombination;

    auto input = request->raw;
    uint32_t command = tipc ? request->type - 16u : 0;
    uint32_t token = 0;
    if (!tipc) {
        if (input.size() < 16 || read_word(input, 0) != Sfci) return InvalidCombination;
        command = read_word(input, 8);
        token = read_word(input, 12);
        input = input.subspan(16);
    }
    // Reserve enough space for the largest reply before changing any session state.
    if (message.size() < (tipc ? 20u : 36u)) return InvalidSize;
    auto &session = it->second;
    const char *service_name = session.service == Service::Manager ? "sm:" : "set:sys";
    if (ipc_trace())
        std::fprintf(stderr, "PC IPC %s %s command %u%s\n",
            tipc ? "TIPC" : "CMIF", service_name, command, control ? " (control)" : "");

    Response response{UnknownCommand};
    if (control) {
        if (command == 3) response = {0, 0, true}; // No server pointer buffer for these services.
    } else if (session.service == Service::Manager) {
        if (command == 0 && request->sends_pid) {
            session.registered = true;
            response = {};
        } else if (command == 1 && input.size() >= 8) {
            const auto name = reinterpret_cast<const char *>(input.data());
            const auto end = std::find(name, name + 8, '\0');
            const std::string_view requested(name, static_cast<size_t>(end - name));
            if (ipc_trace())
                std::fprintf(stderr, "PC IPC sm: requested %.*s\n", static_cast<int>(requested.size()), requested.data());
            if (!session.registered) response.result = InvalidServiceManagerClient;
            else if (requested != "set:sys") {
                response.result = ServiceNotRegistered;
                if (ipc_trace())
                    std::fprintf(stderr, "[RED] Unserved PC IPC service %.*s\n",
                        static_cast<int>(requested.size()), requested.data());
            } else {
                response.move_handle = open(Service::SystemSettings);
                response.result = response.move_handle ? 0 : OutOfResource;
            }
        }
    } else if (!tipc && command == 35) {
        response = {0, std::bit_cast<uint32_t>(1.0f), true}; // Default master vibration volume.
    }
    if (response.result == UnknownCommand && ipc_trace())
        std::fprintf(stderr, "[RED] Unimplemented PC IPC %s command %u\n", service_name, command);
    write_reply(message, tipc, token, response);
    return 0;
}
} // namespace pc_aot
