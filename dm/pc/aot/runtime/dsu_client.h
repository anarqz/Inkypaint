// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>

namespace pc_aot {

// A DSU (cemuhook, protocol 1001) client: motion from a UDP server.
//
// Switch 2 controllers (Pro Controller 2, Joy-Con 2, the NSO GameCube pad)
// speak a Bluetooth LE protocol that SDL does not drive. A bridge such as
// switch2-controllers-linux turns each into an evdev gamepad, which has no
// sensors, and serves its gyro and accelerometer over DSU instead, the way
// Ryujinx, Eden and Dolphin read them. Other DSU servers (DS4Windows,
// joycond-cemuhook, BetterJoy) work the same way.
//
// DM_DSU_SERVER=host:port (default 127.0.0.1:26760), DM_DSU_SLOT (default 0),
// DM_DSU=0 to turn it off.
class DsuClient {
public:
    // acc_sw in G and rot_sw in rad/s, in the Switch SixAxis frame (see
    // HostImuReader::push_switch_sample).
    using Sample = std::function<void(const float acc_sw[3], const float rot_sw[3])>;

    // Starts the client thread once. `want` is asked per sample: false drops
    // it (another source, such as an SDL pad with its own sensors, is active).
    static void start(Sample sample, std::function<bool()> want);

    // Maps one DSU motion sample to the Switch frame. DSU carries the DS4's
    // axes (accel in G; gyro pitch, yaw, roll in deg/s), the same frame SDL
    // reports, so this matches the SDL path and the mapping Ryujinx and Eden
    // use: accel (-x, z, -y), gyro (pitch, roll, -yaw).
    static void to_switch(const float accel[3], const float gyro[3], float acc_sw[3], float rot_sw[3]);

    // Parses a DSUS pad-data packet. Returns false if it is not one, is
    // truncated, fails its CRC, or is for another slot or a disconnected pad.
    static bool parse_pad_data(const uint8_t *data, size_t size, uint8_t slot, float accel[3], float gyro[3]);

    // Builds the DSUC request for pad data of one slot (36 bytes).
    static size_t build_request(uint8_t *out, size_t cap, uint32_t client_id, uint8_t slot);
};

} // namespace pc_aot
