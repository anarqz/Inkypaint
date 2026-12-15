// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>

namespace pc_aot {
class HorizonIpc {
public:
    uint32_t connect(std::string_view port);
    bool close(uint32_t handle);
    uint32_t send(uint32_t handle, std::span<uint8_t> message);

private:
    enum class Service { Manager, SystemSettings };
    struct Session {
        Service service;
        bool registered = false;
    };

    uint32_t open(Service service);
    uint32_t next_handle = 0xd0000;
    std::unordered_map<uint32_t, Session> sessions;
};
} // namespace pc_aot
