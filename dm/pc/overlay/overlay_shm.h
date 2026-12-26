// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

// The in-game overlay's shared memory, between the launcher and the game.
//
// The launcher renders the overlay (Qt Quick, in the launcher's style) and the
// game draws it over its own frame, the way Steam's overlay sits inside the
// game window. The launcher creates a file of kFileSize bytes and passes its
// path to the game in INKYPAINT_OVERLAY_SHM; both map it.
//
//   game -> launcher  visible, view size, input events (ring), heartbeat
//   launcher -> game  frames (triple buffered RGBA8, premultiplied alpha),
//                     toast_active, close requests, heartbeat
//
// Triple buffering without locks: the launcher writes a buffer that is
// neither `published` nor `reading`, then stores its index in `published`
// and bumps `frame_seq`. The game sets `reading` to the published index,
// re-checks that `published` did not change, copies, then clears `reading`.
//
// Plain data and std::atomic of 32/64-bit integers only (lock-free and
// address-free on x86-64 and arm64), so no Qt or runtime headers are needed.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace inky_overlay {

constexpr uint32_t kMagic = 0x4f4b4e49u; // "INKO"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxWidth = 2560;
constexpr uint32_t kMaxHeight = 1440;
constexpr uint32_t kBuffers = 3;
constexpr uint32_t kNoBuffer = 0xffffffffu;
constexpr uint32_t kInputRing = 512;
constexpr const char *kEnvPath = "INKYPAINT_OVERLAY_SHM";

enum class InputType : uint32_t {
    None = 0,
    MouseMove = 1,   // x, y: overlay pixels
    MouseButton = 2, // code: 0 left, 1 right, 2 middle; down: 1/0; x, y
    Wheel = 3,       // y: notches, positive up; x, y of the pointer in fx, fy
    Key = 4,         // code: GLFW key; down: 1/0; mods: GLFW mod bits
    Text = 5,        // code: one Unicode code point
    Nav = 6,         // code: NavCode, from a controller; down: 1/0
};

enum NavCode : uint32_t {
    NavUp = 1, NavDown, NavLeft, NavRight,
    NavAccept,      // A (Switch east)
    NavBack,        // B (Switch south): back, or close the overlay at the top
    NavPrevTab,     // L
    NavNextTab,     // R
    NavAction,      // X: the focused item's secondary action
};

struct InputEvent {
    uint32_t type;  // InputType
    uint32_t code;
    uint32_t down;
    uint32_t mods;
    float x, y;
    float fx, fy;
};
static_assert(sizeof(InputEvent) == 32);

struct alignas(64) Header {
    uint32_t magic;          // kMagic, written last by the launcher once the file is ready
    uint32_t version;        // kVersion
    uint32_t buffer_offset;  // from the start of the file to buffer 0
    uint32_t buffer_stride;  // bytes per buffer (kMaxWidth * kMaxHeight * 4)

    // Game -> launcher.
    std::atomic<uint32_t> visible;      // 1 while the overlay is open (the game toggles it)
    std::atomic<uint32_t> view_width;   // the game window's framebuffer size, for the overlay's size
    std::atomic<uint32_t> view_height;
    std::atomic<uint32_t> game_pid;
    std::atomic<uint64_t> game_heartbeat_ms; // steady clock, every presented frame
    std::atomic<uint32_t> perf_hud;     // the game's F3 performance HUD state, for the overlay's switch
    uint32_t reserved0[3];

    // Launcher -> game.
    std::atomic<uint64_t> launcher_heartbeat_ms;
    std::atomic<uint64_t> frame_seq;    // bumped after each published frame
    std::atomic<uint32_t> published;    // buffer index of the newest frame, or kNoBuffer
    std::atomic<uint32_t> reading;      // buffer the game is copying, or kNoBuffer
    uint32_t frame_width[kBuffers];     // size of each buffer's frame (<= kMax*)
    uint32_t frame_height[kBuffers];
    std::atomic<uint32_t> toast_active; // 1: draw the frame even while closed (a notification)
    std::atomic<uint32_t> request_close; // the launcher asks the game to close the overlay; the game clears it
    std::atomic<uint32_t> request_perf_hud; // 0 none, 1 off, 2 on; the game clears it
    uint32_t reserved1[5];

    // Input, game -> launcher. The game writes ring[in_write % kInputRing] and
    // then bumps in_write; the launcher reads up to in_write and stores
    // in_read. When full, the game drops the event.
    std::atomic<uint32_t> in_write;
    std::atomic<uint32_t> in_read;
    uint32_t reserved2[14];
    InputEvent ring[kInputRing];
};

constexpr uint32_t kBufferOffset = (sizeof(Header) + 4095u) & ~4095u;
constexpr uint32_t kBufferStride = kMaxWidth * kMaxHeight * 4u;
constexpr uint64_t kFileSize = uint64_t(kBufferOffset) + uint64_t(kBufferStride) * kBuffers;

static_assert(std::atomic<uint32_t>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free);

inline uint8_t *buffer(void *base, uint32_t index) {
    return static_cast<uint8_t *>(base) + kBufferOffset + size_t(kBufferStride) * index;
}

} // namespace inky_overlay
