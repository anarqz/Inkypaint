// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
//
// A stand-in for the launcher's side of the in-game overlay (overlay_shm.h),
// to check the game's side without the launcher: it creates the shared file,
// keeps the launcher heartbeat alive, publishes a test frame at the game's view
// size and prints the input events the game sends.
//
// Build (Linux):
//   g++ -std=c++20 -O2 -Wall -o /tmp/overlay_test_producer dm/pc/overlay/overlay_test_producer.cpp
// Run, then start the game with the path it prints:
//   /tmp/overlay_test_producer [/dev/shm/inky-overlay-test] [--toast]
//   INKYPAINT_OVERLAY_SHM=/dev/shm/inky-overlay-test <game>
// Shift+Tab or Home opens the overlay in the game. A controller's B (NavBack)
// makes this producer ask the game to close it, as the launcher does at its top
// level; P asks the game to flip its perf HUD.

#include "overlay_shm.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

using namespace inky_overlay;

namespace {

volatile std::sig_atomic_t g_stop = 0;

uint64_t now_ms() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// A centered panel: 60% alpha dark fill with an opaque bright border, the rest
// transparent. Premultiplied RGBA8, as the protocol says.
void draw(uint8_t *px, uint32_t w, uint32_t h, uint32_t tick) {
    const uint32_t x0 = w / 6, x1 = w - w / 6, y0 = h / 6, y1 = h - h / 6;
    const uint32_t border = std::max(2u, h / 180);
    // A moving bar shows that new frames arrive.
    const uint32_t bar = x0 + (tick * 8) % std::max(1u, x1 - x0);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = px + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *p = row + size_t(x) * 4;
            if (x < x0 || x >= x1 || y < y0 || y >= y1) {
                p[0] = p[1] = p[2] = p[3] = 0;
            } else if (x < x0 + border || x >= x1 - border || y < y0 + border || y >= y1 - border) {
                p[0] = 0x40; p[1] = 0xe0; p[2] = 0xff; p[3] = 0xff;
            } else if (x >= bar && x < bar + 6 && y > y1 - 40) {
                p[0] = 0xff; p[1] = 0x60; p[2] = 0xa0; p[3] = 0xff;
            } else {
                const float a = 0.6f;
                p[0] = uint8_t(0x18 * a); p[1] = uint8_t(0x18 * a); p[2] = uint8_t(0x28 * a);
                p[3] = uint8_t(255 * a);
            }
        }
    }
}

const char *type_name(uint32_t t) {
    switch (InputType(t)) {
    case InputType::MouseMove: return "move";
    case InputType::MouseButton: return "button";
    case InputType::Wheel: return "wheel";
    case InputType::Key: return "key";
    case InputType::Text: return "text";
    case InputType::Nav: return "nav";
    default: return "?";
    }
}

} // namespace

int main(int argc, char **argv) {
    std::string path = "/dev/shm/inky-overlay-test";
    bool toast = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--toast") == 0) toast = true;
        else path = argv[i];
    }
    std::signal(SIGINT, [](int) { g_stop = 1; });
    std::signal(SIGTERM, [](int) { g_stop = 1; });

    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ftruncate(fd, off_t(kFileSize)) != 0) {
        std::perror(path.c_str());
        return 1;
    }
    void *base = mmap(nullptr, size_t(kFileSize), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (base == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    auto *h = static_cast<Header *>(base);
    h->version = kVersion;
    h->buffer_offset = kBufferOffset;
    h->buffer_stride = kBufferStride;
    h->published.store(kNoBuffer);
    h->reading.store(kNoBuffer);
    h->launcher_heartbeat_ms.store(now_ms());
    h->toast_active.store(toast ? 1u : 0u);
    std::atomic_ref<uint32_t>(h->magic).store(kMagic, std::memory_order_release);
    std::printf("overlay file ready: INKYPAINT_OVERLAY_SHM=%s\n", path.c_str());
    std::fflush(stdout);

    const uint64_t start = now_ms();
    uint32_t tick = 0;
    uint32_t last_visible = 0;
    while (!g_stop) {
        h->launcher_heartbeat_ms.store(now_ms(), std::memory_order_release);
        if (toast && now_ms() - start > 3000) {
            h->toast_active.store(0);
            toast = false;
        }
        const uint32_t vis = h->visible.load();
        if (vis != last_visible) {
            std::printf("visible=%u view=%ux%u pid=%u perf_hud=%u\n", vis, h->view_width.load(),
                        h->view_height.load(), h->game_pid.load(), h->perf_hud.load());
            last_visible = vis;
        }

        // Publish into a buffer the game is neither showing nor copying.
        const uint32_t vw = std::min(h->view_width.load(), kMaxWidth);
        const uint32_t vh = std::min(h->view_height.load(), kMaxHeight);
        const uint32_t w = vw ? vw : 1280, hh = vh ? vh : 720;
        if (vis || h->toast_active.load()) {
            const uint32_t pub = h->published.load(), rd = h->reading.load();
            uint32_t idx = 0;
            while (idx == pub || idx == rd) ++idx;
            draw(buffer(base, idx), w, hh, tick++);
            h->frame_width[idx] = w;
            h->frame_height[idx] = hh;
            h->published.store(idx, std::memory_order_release);
            h->frame_seq.fetch_add(1, std::memory_order_release);
        }

        const uint32_t wr = h->in_write.load(std::memory_order_acquire);
        uint32_t rd = h->in_read.load();
        for (; rd != wr; ++rd) {
            const InputEvent &e = h->ring[rd % kInputRing];
            std::printf("%-6s code=%u down=%u mods=%u x=%.1f y=%.1f fx=%.1f fy=%.1f\n", type_name(e.type), e.code,
                        e.down, e.mods, e.x, e.y, e.fx, e.fy);
            if (e.type == uint32_t(InputType::Nav) && e.code == NavBack && e.down)
                h->request_close.store(1);
            if (e.type == uint32_t(InputType::Key) && e.code == 'P' && e.down)
                h->request_perf_hud.store(h->perf_hud.load() ? 1u : 2u);
        }
        h->in_read.store(rd, std::memory_order_release);
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    munmap(base, size_t(kFileSize));
    unlink(path.c_str());
    return 0;
}
