// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The game's touch screen from the PC mouse: while the mouse is not captured, a left press
// inside the window is one finger at the pointer's place on the 1280x720 touch screen.
// Pure, so tests/ checks it; hid_boot.cpp feeds it from KbmInput and writes the SDK's
// nn::hid::TouchScreenState records.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace pc_aot {

// nn::hid::TouchState (0x28 bytes).
struct TouchRecord {
    uint64_t delta_time = 0;
    uint32_t attributes = 0; // nn::hid::TouchAttribute: bit 0 Start, bit 1 End
    int32_t finger_id = 0;
    int32_t x = 0, y = 0;
    int32_t diameter_x = 0, diameter_y = 0;
    int32_t rotation_angle = 0;
    int32_t reserved = 0;
};
static_assert(sizeof(TouchRecord) == 0x28);

inline constexpr uint32_t kTouchStart = 1u, kTouchEnd = 2u;
inline constexpr int32_t kTouchWidth = 1280, kTouchHeight = 720;
inline constexpr int32_t kTouchDiameter = 90; // as ScarletNX (and Eden) report a finger

// A window-normalised pointer (0..1, top-left origin) on the touch screen. The window maps
// to the whole 16:9 screen, as ui_menu_pointer_buttons maps it to the 1920x1080 UI.
inline void pointer_to_touch(float nx, float ny, int32_t &x, int32_t &y) {
    if (!std::isfinite(nx)) nx = 0.0f;
    if (!std::isfinite(ny)) ny = 0.0f;
    x = std::clamp(static_cast<int32_t>(nx * float(kTouchWidth)), 0, kTouchWidth - 1);
    y = std::clamp(static_cast<int32_t>(ny * float(kTouchHeight)), 0, kTouchHeight - 1);
}

struct TouchSnapshot {
    int64_t sampling = 0;
    int32_t count = 0; // 0 or 1
    TouchRecord touch{};
};

// One mouse finger with a short history. step() advances once per sampling number, so a game
// that reads the state several times in a frame sees the Start (or End) attribute every time
// in that sample, not only on its first read. A press starts with Start; a release reports one
// sample with End at the last place, then no touch.
class MouseTouch {
public:
    static constexpr size_t kHistory = 16;

    // down: the left button holds a touch now; press: a counter that grows with each new press
    // (a release and press between two samples is a new finger, not a move).
    void step(int64_t sampling, bool down, uint32_t press, float nx, float ny) {
        if (size_ && ring_[head_].sampling == sampling) return;
        TouchSnapshot s{};
        s.sampling = sampling;
        if (down) {
            int32_t x = 0, y = 0;
            pointer_to_touch(nx, ny, x, y);
            const bool fresh = !active_ || press != press_;
            active_ = true;
            press_ = press;
            last_x_ = x;
            last_y_ = y;
            s.count = 1;
            s.touch = record(fresh ? kTouchStart : 0u);
        } else if (active_) {
            active_ = false;
            s.count = 1;
            s.touch = record(kTouchEnd);
        }
        head_ = (head_ + 1) % kHistory;
        ring_[head_] = s;
        size_ = std::min(size_ + 1, kHistory);
    }

    // Newest first; at most max entries. Returns how many were written.
    size_t history(TouchSnapshot *out, size_t max) const {
        const size_t n = std::min(max, size_);
        for (size_t i = 0; i < n; ++i) out[i] = ring_[(head_ + kHistory - i) % kHistory];
        return n;
    }

private:
    TouchRecord record(uint32_t attributes) const {
        TouchRecord r{};
        r.attributes = attributes;
        r.finger_id = 0; // the mouse is one finger
        r.x = last_x_;
        r.y = last_y_;
        r.diameter_x = r.diameter_y = kTouchDiameter;
        return r;
    }

    std::array<TouchSnapshot, kHistory> ring_{};
    size_t head_ = 0, size_ = 0;
    bool active_ = false;
    uint32_t press_ = 0;
    int32_t last_x_ = 0, last_y_ = 0;
};

} // namespace pc_aot
