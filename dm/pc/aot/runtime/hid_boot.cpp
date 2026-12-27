// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <cmath>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "guest_memory.h"
#include "kbm_input.h"
#include "motion_fusion.h"
#include "npad_state.h"
#include "dsu_client.h"
#include "sdl3_gamepad.h"
#include "touch_input.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <setupapi.h>
#elif defined(__linux__)
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace pc_aot {
namespace {
constexpr uint32_t FullKey = 1, Handheld = 2, JoyDual = 4, JoyLeft = 8, JoyRight = 16;
constexpr uint32_t HandheldId = 0x20;
constexpr uint32_t MaxHistory = 16;

std::atomic<int> g_style_poke_samples{0};

uint32_t style(const HorizonBoot &state, uint32_t id) {
    if (!state.operation_mode) return id == HandheldId ? Handheld : 0;
    if (id) return 0;
    const auto supported = state.hid_styles.load(std::memory_order_relaxed);
    const uint32_t base = !(supported & FullKey) && (supported & JoyDual) ? JoyDual : FullKey;
    if (g_style_poke_samples.load(std::memory_order_relaxed) > 0) {
        if (base == FullKey && (supported & JoyDual)) return JoyDual;
        if (base == JoyDual && (supported & FullKey)) return FullKey;
    }
    return base;
}

void get_style(Ctx *ctx) {
    ctx->x[0] = style(horizon(ctx), read_guest<uint32_t>(ctx, ctx->x[0]));
}

void set_styles(Ctx *ctx) { horizon(ctx).hid_styles.store(uint32_t(ctx->x[0]), std::memory_order_relaxed); }
void get_styles(Ctx *ctx) { ctx->x[0] = horizon(ctx).hid_styles.load(std::memory_order_relaxed); }

NpadState sample(Ctx *ctx, uint32_t id, uint32_t requested) {
    auto &state = horizon(ctx);
    NpadState result{};
    result.sampling = state.hid_sampling.fetch_add(1, std::memory_order_relaxed) + 1;
    if (id == 0) {
        int cur_poke = g_style_poke_samples.load(std::memory_order_relaxed);
        while (cur_poke > 0 && !g_style_poke_samples.compare_exchange_weak(cur_poke, cur_poke - 1, std::memory_order_relaxed)) {
        }
    }
    if (style(state, id) & requested) {
        result.attributes = ATTR_CONNECTED | ATTR_LEFT_CONN | ATTR_RIGHT_CONN;
        if (id == HandheldId) result.attributes |= ATTR_WIRED | ATTR_LEFT_WIRED | ATTR_RIGHT_WIRED;
        NpadLiveState live{};
        if (state.gpu_backend && state.gpu_backend->poll_input(live)) {
            result.buttons = live.buttons;
            result.lx = live.lx;
            result.ly = live.ly;
            result.rx = live.rx;
            result.ry = live.ry;
        } else {
            result.buttons = state.hid_buttons.load(std::memory_order_relaxed);
            result.lx = state.hid_lx.load(std::memory_order_relaxed);
            result.ly = state.hid_ly.load(std::memory_order_relaxed);
            result.rx = state.hid_rx.load(std::memory_order_relaxed);
            result.ry = state.hid_ry.load(std::memory_order_relaxed);
        }
    }
    return result;
}

template<uint32_t Style, bool History> void get_npad(Ctx *ctx) {
    const auto id = read_guest<uint32_t>(ctx, ctx->x[History ? 2 : 1]);
    const auto count = History ? std::clamp(static_cast<int32_t>(ctx->x[1]), 0, int(MaxHistory)) : 1;
    if (count > 0) {
        const auto size = count * sizeof(NpadState);
        auto output = horizon(ctx).arena.writable(ctx->x[0], size);
        if (output.size() != size) throw std::runtime_error("Invalid HID state buffer");
        auto current = sample(ctx, id, Style);
        for (int i = 0; i < count; ++i, --current.sampling)
            std::memcpy(output.data() + i * sizeof current, &current, sizeof current);
    }
    if constexpr (History) ctx->x[0] = count;
}

std::mutex g_touch_mutex;
MouseTouch g_mouse_touch;

template<size_t Points, bool History> void get_touch(Ctx *ctx) {
    // nn::hid::TouchScreenState<Points>: i64 sampling, i32 count, i32 reserved, then Points
    // TouchState records of 0x28 bytes. The mouse is one finger (touch_input.h); the history
    // is the finger's own, newest first, padded with older empty samples.
    constexpr size_t stride = 0x10 + Points * 0x28;
    const auto count = History ? std::clamp(static_cast<int32_t>(ctx->x[1]), 0, int(MaxHistory)) : 1;
    if (count > 0) {
        const auto size = count * stride;
        auto output = horizon(ctx).arena.writable(ctx->x[0], size);
        if (output.size() != size) throw std::runtime_error("Invalid HID touch buffer");
        std::ranges::fill(output, uint8_t{0});
        auto sampling = int64_t(host_cntvct() / (host_cntfrq() / 250)) + MaxHistory;
        float nx = 0.0f, ny = 0.0f;
        uint32_t press = 0;
        const bool down = global_kbm_input().touch_state(nx, ny, press);
        std::array<TouchSnapshot, MaxHistory> snaps{};
        size_t have = 0;
        {
            std::lock_guard lock(g_touch_mutex);
            g_mouse_touch.step(sampling, down, press, nx, ny);
            have = g_mouse_touch.history(snaps.data(), size_t(count));
        }
        int64_t prev = sampling + 1;
        for (int i = 0; i < count; ++i) {
            uint8_t *entry = output.data() + i * stride;
            if (size_t(i) < have) {
                const auto &s = snaps[size_t(i)];
                prev = s.sampling;
                const int32_t n = std::min<int32_t>(s.count, int32_t(Points));
                std::memcpy(entry, &s.sampling, sizeof s.sampling);
                std::memcpy(entry + 8, &n, sizeof n);
                if (n) std::memcpy(entry + 0x10, &s.touch, sizeof s.touch);
            } else {
                --prev;
                std::memcpy(entry, &prev, sizeof prev);
            }
        }
    }
    if constexpr (History) ctx->x[0] = count;
}

void initialize(Ctx *) {
    // The bootstrap exposes an idle controller and an empty touch screen
    // through the same SDK interface as nxnative's desktop frontend.
}

void no_states(Ctx *ctx) { ctx->x[0] = 0; }

void hid_noop(Ctx *) {}

// Six-axis IMU (accelerometer + gyroscope) state matching nn::hid::SixAxisSensorState (0x60 bytes).
struct SixAxisState {
    int64_t delta_ns;
    int64_t sampling;
    float acc[3];
    float gyro[3];
    float angle[3];
    float dir[9];
    uint32_t attributes;
    uint32_t pad;
};
static_assert(sizeof(SixAxisState) == 0x60);

struct MotionSample {
    uint64_t t_ns = 0;
    float acc[3]{0.0f, 0.0f, -1.0f};
    float gyro[3]{0.0f, 0.0f, 0.0f};
    float angle[3]{0.0f, 0.0f, 0.0f};
    float dir[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
};

// Cross-platform Six-Axis IMU reader & sensor fusion ported from nxnative's Apple Silicon
// motion_fusion.h + hle_hid.c (Mahony tilt correction, automatic rest-offset bias learning,
// 128-entry timestamped ring with 5 ms interpolation).
struct HostImuReader {
    static constexpr uint64_t SixPeriodNs = 5'000'000ull;
    static constexpr uint64_t MotionStaleNs = 300'000'000ull;
    static constexpr uint64_t RestGapNs = 100'000'000ull;
    static constexpr uint64_t BlendMaxNs = 50'000'000ull;
    static constexpr size_t RingSize = 128;

    std::mutex mu;
    motion_state st{};
    motion_rest rest{};
    motion_map axis_map{{0, 1, 2}, {1, 1, 1}, 1, 1};
    float motion_gain = 0.5f;
    float gyro_wake_rad = 0.0f;
    uint64_t wake_last_ns = 0; // the last physical sample's time, for note_gyro_wake
    bool motion_off = false;
    bool motion_log = false;
    uint64_t last_sample_ns = 0;
    uint64_t last_physical_ns = 0;
    uint64_t last_mouse_ns = 0;
    uint64_t logged_ns = 0;
    MotionSample ring[RingSize]{};
    size_t ring_head = 0;
    size_t ring_count = 0;
    int64_t hwm_tick = 0;
    std::atomic_bool started{false};
    std::atomic_bool env_loaded{false};

    static uint64_t monotonic_ns() {
        static const auto t0 = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()) +
            SixPeriodNs * 64ull;
    }

    void load_env_once() {
        if (env_loaded.exchange(true)) return;
        std::lock_guard lock(mu);
        motion_reset(&st);
        motion_rest_reset(&rest);
        if (const char *e = std::getenv("DM_MOTION"); e && *e) motion_off = (std::atoi(e) == 0);
        if (const char *e = std::getenv("DM_MOTION_AXES"); e && *e) {
            if (!motion_map_parse(&axis_map, e))
                std::fprintf(stderr, "[hid] DM_MOTION_AXES='%s' invalid; using identity x,y,z\n", e);
        }
        if (const char *e = std::getenv("DM_MOTION_ACC_SIGN"); e && std::atof(e) < 0.0)
            axis_map.acc_sign = -1.0f;
        if (const char *e = std::getenv("DM_MOTION_GAIN"); e && *e)
            motion_gain = static_cast<float>(std::atof(e));
        if (const char *e = std::getenv("DM_MOTION_LOG"); e && std::atoi(e) != 0)
            motion_log = true;
    }

    void ensure_started() {
        load_env_once();
        if (motion_off) return;
        if (started.exchange(true)) return;
        // Prefer the unified SDL3 backend (covers Steam Controller, DualSense, DualShock 4,
        // Switch Pro on both Linux and Windows) and fall back to raw HID/evdev if unavailable.
        sdl3_gamepad().set_imu_callback([this](const float acc_sw[3], const float rot_sw[3]) {
            push_switch_sample(acc_sw, rot_sw);
        });
        sdl3_gamepad().ensure_started();
        // Motion from a DSU server, for pads that SDL drives without sensors:
        // Switch 2 controllers through a Bluetooth bridge, for one. Only when
        // the active SDL pad has no sensors of its own.
        DsuClient::start([this](const float acc_sw[3], const float rot_sw[3]) { push_switch_sample(acc_sw, rot_sw); },
                         [] { return !sdl3_gamepad().has_imu(); });
#if defined(_WIN32)
        std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            if (sdl3_gamepad().is_available()) return;
            run_windows();
        }).detach();
#elif defined(__linux__)
        std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            if (sdl3_gamepad().is_available()) return;
            run_linux();
        }).detach();
#endif
    }

    // Detect deliberate physical controller rotation (~8 deg at >= 0.45 rad/s) so picking up
    // the controller and aiming with gyro switches out of mouse-cam mode automatically.
    void note_gyro_wake(const float rot[3], float dt) {
        if (!(dt > 0.0f && dt < 0.1f)) return;
        const float rot_mag = std::sqrt(rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2]);
        if (rot_mag >= 0.45f) {
            gyro_wake_rad = std::min(1.0f, gyro_wake_rad + rot_mag * dt);
            if (gyro_wake_rad >= 0.14f) {
                global_kbm_input().note_controller_gyro_activity();
                gyro_wake_rad = 0.0f;
            }
        } else {
            gyro_wake_rad = std::max(0.0f, gyro_wake_rad - 0.6f * dt);
        }
    }

    // Push one sample already mapped into Switch SixAxis frame:
    // acc_sw: gravity vector in G ((0, 0, -1) lying flat face-up)
    // rot_sw: angular velocity in rad/s (+X pitch nose up, +Y roll right-down, +Z yaw left)
    void push_switch_sample(const float acc_in[3], const float rot_in[3], uint64_t sample_ns = 0) {
        if (motion_off) return;
        // While the in-game overlay is open the game gets no input; gyro aim
        // would otherwise keep turning the camera behind it.
        if (global_kbm_input().overlay_open()) return;
        // The player's gyro inversion, applied to every physical source here (SDL3,
        // DSU, the direct HID readers) and before rest-bias learning, so the bias is
        // learnt in the same frame it is subtracted in. Settings are read once at start.
        float acc_sw[3]{acc_in[0], acc_in[1], acc_in[2]};
        float rot_sw[3]{rot_in[0], rot_in[1], rot_in[2]};
        {
            const InputSettings &cfg = global_kbm_input().settings();
            KbmInput::apply_gyro_invert(cfg.gyro_invert_x, cfg.gyro_invert_y, acc_sw, rot_sw);
        }
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(acc_sw[i]) || !std::isfinite(rot_sw[i])) return;
        const uint64_t now = monotonic_ns();
        const uint64_t t = sample_ns ? sample_ns : now;
        std::lock_guard lock(mu);
        // The mouse aims through motion (maybe_push_mouse_motion): this controller's samples
        // would turn the sensor back to its own pose, so they stay out until a deliberate turn
        // hands the camera to it.
        if (global_kbm_input().mouse_motion_aim_active()) {
            const float wake_dt = wake_last_ns && t > wake_last_ns ? static_cast<float>(double(t - wake_last_ns) * 1e-9) : 0.0f;
            wake_last_ns = t;
            note_gyro_wake(rot_sw, wake_dt);
            return;
        }
        wake_last_ns = t;
        if (!last_sample_ns || now - last_sample_ns > MotionStaleNs) {
            motion_reset(&st);
            ring_head = 0;
            ring_count = 0;
            if (last_sample_ns) motion_rest_reset(&rest);
            last_sample_ns = 0;
        } else if (t > last_sample_ns && (t - last_sample_ns) > RestGapNs) {
            motion_rest_break(&rest);
        }
        if (last_sample_ns && t <= last_sample_ns) return;
        const float dt = last_sample_ns ? static_cast<float>(double(t - last_sample_ns) * 1e-9) : 0.0f;
        const double t_sec = double(t) * 1e-9;
        // Learn and smoothly subtract controller gyro rest bias (Apple Silicon motion_fusion.h).
        float rot_corr[3];
        motion_rest_update(&rest, acc_sw, rot_sw, t_sec);
        motion_rest_apply(&rest, rot_sw, t_sec, rot_corr);
        motion_update(&st, &axis_map, acc_sw, rot_corr, dt, motion_gain);
        note_gyro_wake(rot_corr, dt);
        if (motion_log && (!logged_ns || t - logged_ns > 1'000'000'000ull)) {
            logged_ns = t;
            std::fprintf(stderr,
                         "[hid] motion: acc %+.2f %+.2f %+.2f G, gyro %+.3f %+.3f %+.3f rev/s "
                         "(flat still = acc 0 0 -1)\n",
                         st.acc[0], st.acc[1], st.acc[2], st.gyro[0], st.gyro[1], st.gyro[2]);
        }
        last_sample_ns = t;
        last_physical_ns = t;
        MotionSample &slot = ring[(ring_head + ring_count) % RingSize];
        slot.t_ns = t;
        motion_fill(&st, slot.acc, slot.gyro, slot.angle, slot.dir);
        if (ring_count < RingSize) ++ring_count;
        else ring_head = (ring_head + 1) % RingSize;
    }

    // Feed synthetic mouse-aim gyro directly into the Switch SixAxis ring (exact mode:
    // no rest bias learning and identity axis map, matching upstream hid_motion.c).
    void maybe_push_mouse_motion(uint64_t now) {
        if (motion_off) return;
        std::lock_guard lock(mu);
        if (last_physical_ns && now >= last_physical_ns && (now - last_physical_ns) < 100'000'000ull) {
            return; // physical controller IMU is actively streaming
        }
        const uint64_t dt_ns = last_mouse_ns && now > last_mouse_ns ? (now - last_mouse_ns) : SixPeriodNs;
        if (last_mouse_ns && dt_ns < 2'000'000ull) return;
        const KbmMotionSample ms = global_kbm_input().sample_gyro_motion(dt_ns);
        if (!ms.valid) {
            last_mouse_ns = 0;
            return;
        }
        if (!last_sample_ns || now - last_sample_ns > MotionStaleNs) {
            motion_reset(&st);
            ring_head = 0;
            ring_count = 0;
            last_sample_ns = 0;
        }
        const uint64_t t = (last_sample_ns && now <= last_sample_ns) ? (last_sample_ns + 1000ull) : now;
        const float dt = last_sample_ns ? static_cast<float>(double(t - last_sample_ns) * 1e-9) : 0.005f;
        const motion_map identity = {{0, 1, 2}, {1, 1, 1}, 1, 1};
        motion_update(&st, &identity, ms.acc, ms.gyro_rad, dt, 1.0f);
        last_sample_ns = t;
        last_mouse_ns = t;
        MotionSample &slot = ring[(ring_head + ring_count) % RingSize];
        slot.t_ns = t;
        motion_fill(&st, slot.acc, slot.gyro, slot.angle, slot.dir);
        if (ring_count < RingSize) ++ring_count;
        else ring_head = (ring_head + 1) % RingSize;
    }

    static void sample_at(const MotionSample *r, size_t n, uint64_t t, MotionSample &o) {
        if (t <= r[0].t_ns) { o = r[0]; o.t_ns = t; return; }
        if (t >= r[n - 1].t_ns) { o = r[n - 1]; o.t_ns = t; return; }
        size_t lo = 0, hi = n - 1;
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) / 2;
            if (r[mid].t_ns <= t) lo = mid; else hi = mid;
        }
        const MotionSample &a = r[lo], &b = r[hi];
        const float f = static_cast<float>(double(t - a.t_ns) / double(b.t_ns - a.t_ns));
        o.t_ns = t;
        for (int i = 0; i < 3; ++i) {
            o.acc[i] = a.acc[i] + (b.acc[i] - a.acc[i]) * f;
            o.gyro[i] = a.gyro[i] + (b.gyro[i] - a.gyro[i]) * f;
            o.angle[i] = a.angle[i] + (b.angle[i] - a.angle[i]) * f;
        }
        const MotionSample &nearest = (f < 0.5f) ? a : b;
        std::memcpy(o.dir, nearest.dir, sizeof o.dir);
        if (b.t_ns - a.t_ns > BlendMaxNs) return;
        float R[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                R[i][j] = a.dir[3 * i + j] + (b.dir[3 * i + j] - a.dir[3 * i + j]) * f;
        for (int j = 0; j < 3; ++j)
            if (R[0][j] * R[0][j] + R[1][j] * R[1][j] + R[2][j] * R[2][j] < 0.25f) return;
        m3_orthonormalize(R);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                o.dir[3 * i + j] = R[i][j];
    }

    bool is_at_rest() {
        ensure_started();
        std::lock_guard lock(mu);
        if (!last_sample_ns || monotonic_ns() - last_sample_ns > MotionStaleNs) return true;
        const float g2 = st.gyro[0] * st.gyro[0] + st.gyro[1] * st.gyro[1] + st.gyro[2] * st.gyro[2];
        return g2 < (0.01f * 0.01f);
    }

    int fill_states(SixAxisState *out, int count) {
        ensure_started();
        if (!out || count <= 0) return 0;
        const uint64_t now = monotonic_ns();
        maybe_push_mouse_motion(now);
        MotionSample hist[RingSize];
        size_t hist_n = 0;
        int64_t tick = static_cast<int64_t>(now / SixPeriodNs);
        {
            std::lock_guard lock(mu);
            if (tick < hwm_tick) tick = hwm_tick;
            else hwm_tick = tick;
            if (last_sample_ns && ring_count > 0 && now >= last_sample_ns && (now - last_sample_ns) <= MotionStaleNs) {
                for (size_t i = 0; i < ring_count; ++i)
                    hist[i] = ring[(ring_head + i) % RingSize];
                hist_n = ring_count;
            }
        }
        for (int i = 0; i < count; ++i) {
            const int64_t samp = tick - i;
            SixAxisState &s = out[i];
            std::memset(&s, 0, sizeof s);
            s.delta_ns = static_cast<int64_t>(SixPeriodNs);
            s.sampling = samp;
            s.attributes = 1u; // IsConnected
            if (hist_n > 0) {
                MotionSample ms{};
                sample_at(hist, hist_n, static_cast<uint64_t>(samp) * SixPeriodNs, ms);
                std::memcpy(s.acc, ms.acc, sizeof s.acc);
                std::memcpy(s.gyro, ms.gyro, sizeof s.gyro);
                std::memcpy(s.angle, ms.angle, sizeof s.angle);
                std::memcpy(s.dir, ms.dir, sizeof s.dir);
            } else {
                s.acc[2] = -1.0f;
                s.dir[0] = s.dir[4] = s.dir[8] = 1.0f;
            }
        }
        return count;
    }

#if defined(_WIN32)
    static int16_t read_i16_le(const uint8_t *p) {
        return static_cast<int16_t>(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
    }

    enum class WinPadKind { None, DualSense, DualShock4, SwitchPro };

    struct SonyCal {
        float gyro_bias[3]{0.0f, 0.0f, 0.0f};
        float gyro_scale[3]{
            (2000.0f / 32768.0f) * (3.14159265359f / 180.0f),
            (2000.0f / 32768.0f) * (3.14159265359f / 180.0f),
            (2000.0f / 32768.0f) * (3.14159265359f / 180.0f),
        };
        float acc_bias[3]{0.0f, 0.0f, 0.0f};
        float acc_scale[3]{1.0f / 8192.0f, 1.0f / 8192.0f, 1.0f / 8192.0f};
        bool calibrated = false;
    };

    static bool load_sony_calibration(HANDLE h, WinPadKind kind, size_t feat_len, bool &is_bt, SonyCal &cal) {
        cal = {};
        is_bt = false;
        constexpr float DegToRad = 3.14159265359f / 180.0f;
        const size_t buf_len = std::max<size_t>(feat_len, 64);
        std::vector<uint8_t> buf(buf_len, 0);

        // Reading Feature Report 0x05 both fetches factory IMU calibration AND switches
        // Bluetooth DualSense (0x31) / DualShock 4 (0x11) into full IMU report mode.
        if (kind == WinPadKind::DualSense) {
            buf[0] = 0x05;
            if (!HidD_GetFeature(h, buf.data(), static_cast<ULONG>(buf.size()))) return false;
            const int16_t g_bias[3] = {read_i16_le(&buf[1]), read_i16_le(&buf[3]), read_i16_le(&buf[5])};
            const int16_t g_plus[3] = {read_i16_le(&buf[7]), read_i16_le(&buf[11]), read_i16_le(&buf[15])};
            const int16_t g_minus[3] = {read_i16_le(&buf[9]), read_i16_le(&buf[13]), read_i16_le(&buf[17])};
            const int32_t speed_2x = int32_t(read_i16_le(&buf[19])) + int32_t(read_i16_le(&buf[21]));
            const int16_t a_plus[3] = {read_i16_le(&buf[23]), read_i16_le(&buf[27]), read_i16_le(&buf[31])};
            const int16_t a_minus[3] = {read_i16_le(&buf[25]), read_i16_le(&buf[29]), read_i16_le(&buf[33])};
            if (speed_2x > 0) {
                for (int i = 0; i < 3; ++i) {
                    const int32_t denom = int32_t(g_plus[i]) - int32_t(g_minus[i]);
                    if (denom > 0) {
                        cal.gyro_bias[i] = float(g_bias[i]);
                        cal.gyro_scale[i] = (float(speed_2x) / float(denom)) * DegToRad;
                    }
                    const int32_t range_2g = int32_t(a_plus[i]) - int32_t(a_minus[i]);
                    if (range_2g > 0) {
                        cal.acc_bias[i] = float(a_plus[i]) - float(range_2g) * 0.5f;
                        cal.acc_scale[i] = 2.0f / float(range_2g);
                    }
                }
                cal.calibrated = true;
            }
            return true;
        }

        if (kind == WinPadKind::DualShock4) {
            // Try USB report 0x02 first, then BT report 0x05 (which also enables BT 0x11 IMU).
            buf[0] = 0x02;
            bool ok = HidD_GetFeature(h, buf.data(), static_cast<ULONG>(buf.size())) != FALSE;
            if (!ok) {
                std::fill(buf.begin(), buf.end(), 0);
                buf[0] = 0x05;
                ok = HidD_GetFeature(h, buf.data(), static_cast<ULONG>(buf.size())) != FALSE;
                if (ok) is_bt = true;
            }
            if (!ok) return false;
            const int16_t g_bias[3] = {read_i16_le(&buf[1]), read_i16_le(&buf[3]), read_i16_le(&buf[5])};
            int16_t g_plus[3], g_minus[3];
            if (!is_bt) {
                g_plus[0] = read_i16_le(&buf[7]);  g_minus[0] = read_i16_le(&buf[9]);
                g_plus[1] = read_i16_le(&buf[11]); g_minus[1] = read_i16_le(&buf[13]);
                g_plus[2] = read_i16_le(&buf[15]); g_minus[2] = read_i16_le(&buf[17]);
            } else {
                g_plus[0] = read_i16_le(&buf[7]);  g_plus[1] = read_i16_le(&buf[9]);  g_plus[2] = read_i16_le(&buf[11]);
                g_minus[0] = read_i16_le(&buf[13]); g_minus[1] = read_i16_le(&buf[15]); g_minus[2] = read_i16_le(&buf[17]);
            }
            const int32_t speed_2x = int32_t(read_i16_le(&buf[19])) + int32_t(read_i16_le(&buf[21]));
            const int16_t a_plus[3] = {read_i16_le(&buf[23]), read_i16_le(&buf[27]), read_i16_le(&buf[31])};
            const int16_t a_minus[3] = {read_i16_le(&buf[25]), read_i16_le(&buf[29]), read_i16_le(&buf[33])};
            if (speed_2x > 0) {
                for (int i = 0; i < 3; ++i) {
                    const int32_t denom = int32_t(g_plus[i]) - int32_t(g_minus[i]);
                    if (denom > 0) {
                        cal.gyro_bias[i] = float(g_bias[i]);
                        cal.gyro_scale[i] = (float(speed_2x) / float(denom)) * DegToRad;
                    }
                    const int32_t range_2g = int32_t(a_plus[i]) - int32_t(a_minus[i]);
                    if (range_2g > 0) {
                        cal.acc_bias[i] = float(a_plus[i]) - float(range_2g) * 0.5f;
                        cal.acc_scale[i] = 2.0f / float(range_2g);
                    }
                }
                cal.calibrated = true;
            }
            return true;
        }
        return false;
    }

    static HANDLE open_windows_imu_device(WinPadKind &out_kind, uint16_t &out_vid, uint16_t &out_pid,
                                          size_t &out_in_len, size_t &out_feat_len) {
        GUID hid_guid{};
        HidD_GetHidGuid(&hid_guid);
        HDEVINFO devs = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devs == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

        HANDLE found = INVALID_HANDLE_VALUE;
        SP_DEVICE_INTERFACE_DATA if_data{};
        if_data.cbSize = sizeof if_data;
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, nullptr, &hid_guid, idx, &if_data); ++idx) {
            DWORD req = 0;
            SetupDiGetDeviceInterfaceDetailW(devs, &if_data, nullptr, 0, &req, nullptr);
            if (!req) continue;
            std::vector<uint8_t> detail_buf(req);
            auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(detail_buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(devs, &if_data, detail, req, nullptr, nullptr)) continue;

            HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                h = CreateFileW(detail->DevicePath, GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED, nullptr);
            }
            if (h == INVALID_HANDLE_VALUE) continue;

            HIDD_ATTRIBUTES attrs{};
            attrs.Size = sizeof attrs;
            WinPadKind kind = WinPadKind::None;
            if (HidD_GetAttributes(h, &attrs)) {
                if (attrs.VendorID == 0x054Cu) {
                    if (attrs.ProductID == 0x0CE6u || attrs.ProductID == 0x0DF2u)
                        kind = WinPadKind::DualSense;
                    else if (attrs.ProductID == 0x05C4u || attrs.ProductID == 0x09CCu || attrs.ProductID == 0x0BA0u)
                        kind = WinPadKind::DualShock4;
                } else if (attrs.VendorID == 0x057Eu && attrs.ProductID == 0x2009u) {
                    kind = WinPadKind::SwitchPro;
                }
            }
            if (kind == WinPadKind::None) {
                CloseHandle(h);
                continue;
            }
            PHIDP_PREPARSED_DATA ppd = nullptr;
            HIDP_CAPS caps{};
            bool ok_caps = HidD_GetPreparsedData(h, &ppd) &&
                           HidP_GetCaps(ppd, &caps) == HIDP_STATUS_SUCCESS &&
                           caps.UsagePage == 0x01u && (caps.Usage == 0x05u || caps.Usage == 0x04u) &&
                           caps.InputReportByteLength >= 32;
            if (ppd) HidD_FreePreparsedData(ppd);
            if (!ok_caps) {
                CloseHandle(h);
                continue;
            }
            out_kind = kind;
            out_vid = attrs.VendorID;
            out_pid = attrs.ProductID;
            out_in_len = caps.InputReportByteLength;
            out_feat_len = caps.FeatureReportByteLength;
            found = h;
            break;
        }
        SetupDiDestroyDeviceInfoList(devs);
        return found;
    }

    void run_windows() {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) return;
        for (;;) {
            WinPadKind kind = WinPadKind::None;
            uint16_t vid = 0, pid = 0;
            size_t in_len = 0, feat_len = 0;
            HANDLE h = open_windows_imu_device(kind, vid, pid, in_len, feat_len);
            if (h == INVALID_HANDLE_VALUE) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            SonyCal cal{};
            bool is_bt = false;
            if (kind == WinPadKind::DualSense || kind == WinPadKind::DualShock4) {
                load_sony_calibration(h, kind, feat_len, is_bt, cal);
            }
            const char *kind_name = (kind == WinPadKind::DualSense) ? "DualSense"
                                  : (kind == WinPadKind::DualShock4) ? "DualShock 4"
                                  : "Switch Pro";
            std::fprintf(stderr, "PC HID IMU opened (Windows): %s (%04x:%04x, in=%zu, feat=%zu, cal=%d)\n",
                         kind_name, vid, pid, in_len, feat_len, int(cal.calibrated));

            std::vector<uint8_t> buf(std::max<size_t>(in_len, 128), 0);
            for (;;) {
                ResetEvent(ev);
                OVERLAPPED ov{};
                ov.hEvent = ev;
                DWORD got = 0;
                BOOL ok = ReadFile(h, buf.data(), static_cast<DWORD>(in_len), &got, &ov);
                if (!ok) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        const DWORD w = WaitForSingleObject(ev, 500);
                        if (w == WAIT_TIMEOUT) {
                            CancelIo(h);
                            GetOverlappedResult(h, &ov, &got, TRUE);
                            continue;
                        }
                        if (w != WAIT_OBJECT_0 || !GetOverlappedResult(h, &ov, &got, FALSE)) break;
                    } else {
                        break;
                    }
                }
                if (got < 28) continue;

                const uint8_t rid = buf[0];
                if (kind == WinPadKind::DualSense || kind == WinPadKind::DualShock4) {
                    size_t gyro_off = 0, acc_off = 0;
                    if (kind == WinPadKind::DualSense) {
                        // USB input report 0x01 has in_len == 64; Bluetooth uses 0x31 (in_len == 78)
                        // while Bluetooth 0x01 is a 10-byte legacy report without IMU (zero-padded by hidclass).
                        if (rid == 0x01 && in_len == 64 && got >= 28) { gyro_off = 16; acc_off = 22; }
                        else if (rid == 0x31 && got >= 29) { gyro_off = 17; acc_off = 23; }
                        else continue;
                    } else {
                        if (rid == 0x01 && in_len == 64 && got >= 25) { gyro_off = 13; acc_off = 19; }
                        else if (rid == 0x11 && got >= 27) { gyro_off = 15; acc_off = 21; }
                        else continue;
                    }
                    const float gx = (float(read_i16_le(&buf[gyro_off + 0])) - cal.gyro_bias[0]) * cal.gyro_scale[0];
                    const float gy = (float(read_i16_le(&buf[gyro_off + 2])) - cal.gyro_bias[1]) * cal.gyro_scale[1];
                    const float gz = (float(read_i16_le(&buf[gyro_off + 4])) - cal.gyro_bias[2]) * cal.gyro_scale[2];
                    const float ax = (float(read_i16_le(&buf[acc_off + 0])) - cal.acc_bias[0]) * cal.acc_scale[0];
                    const float ay = (float(read_i16_le(&buf[acc_off + 2])) - cal.acc_bias[1]) * cal.acc_scale[1];
                    const float az = (float(read_i16_le(&buf[acc_off + 4])) - cal.acc_bias[2]) * cal.acc_scale[2];
                    // DualSense/DS4 sensor frame (matches dm/host/motion_pro.h ds4_motion_decode):
                    // +X right, +Y up (+1g specific force flat), +Z toward player.
                    // Switch SixAxis frame: +X right, +Y forward, +Z up (-1g gravity flat).
                    const float acc_sw[3] = {-ax, az, -ay};
                    const float rot_sw[3] = {gx, -gz, gy};
                    push_switch_sample(acc_sw, rot_sw);
                } else if (kind == WinPadKind::SwitchPro && rid == 0x30 && got >= 49) {
                    // Switch Pro report 0x30 (matches dm/host/motion_pro.h pro_motion_decode):
                    // 3 IMU frames starting at byte 13 (12 bytes each, 5 ms apart), LSM6DS3 70 mdps/LSB.
                    constexpr float ProAccG = 1.0f / 4096.0f;
                    constexpr float ProGyroRad = 0.070f * (3.14159265359f / 180.0f);
                    const uint64_t now = monotonic_ns();
                    for (int k = 0; k < 3; ++k) {
                        const size_t off = 13 + size_t(k) * 12;
                        const float ax = float(read_i16_le(&buf[off + 0])) * ProAccG;
                        const float ay = float(read_i16_le(&buf[off + 2])) * ProAccG;
                        const float az = float(read_i16_le(&buf[off + 4])) * ProAccG;
                        const float gx = float(read_i16_le(&buf[off + 6])) * ProGyroRad;
                        const float gy = float(read_i16_le(&buf[off + 8])) * ProGyroRad;
                        const float gz = float(read_i16_le(&buf[off + 10])) * ProGyroRad;
                        const float acc_sw[3] = {ay, -ax, -az};
                        const float rot_sw[3] = {-gy, gx, gz};
                        const uint64_t ts = now - uint64_t(2 - k) * SixPeriodNs;
                        push_switch_sample(acc_sw, rot_sw, ts);
                    }
                }
            }
            std::fprintf(stderr, "PC HID IMU disconnected (Windows): %s\n", kind_name);
            CloseHandle(h);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        CloseHandle(ev);
    }
#elif defined(__linux__)
    static int open_imu_device(float &acc_scale, float &gyro_scale, bool &is_sony) {
        DIR *d = opendir("/dev/input");
        if (!d) return -1;
        int found_fd = -1;
        while (auto *ent = readdir(d)) {
            if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
            char path[64];
            std::snprintf(path, sizeof path, "/dev/input/%s", ent->d_name);
            int fd = open(path, O_RDONLY | O_NONBLOCK);
            if (fd < 0) continue;
            unsigned long props[2]{};
            if (ioctl(fd, EVIOCGPROP(sizeof props), props) >= 0 &&
                (props[0] & (1UL << INPUT_PROP_ACCELEROMETER))) {
                char name[128]{};
                ioctl(fd, EVIOCGNAME(sizeof name), name);
                input_absinfo ax{}, rx{};
                ioctl(fd, EVIOCGABS(ABS_X), &ax);
                ioctl(fd, EVIOCGABS(ABS_RX), &rx);
                acc_scale = ax.resolution > 0 ? 1.0f / float(ax.resolution) : (1.0f / 8192.0f);
                constexpr float DegToRad = 3.14159265359f / 180.0f;
                gyro_scale = rx.resolution > 0 ? (DegToRad / float(rx.resolution)) : (DegToRad / 1024.0f);
                is_sony = (std::strstr(name, "Sony") != nullptr || std::strstr(name, "DualSense") != nullptr ||
                           std::strstr(name, "DualShock") != nullptr);
                std::fprintf(stderr, "PC HID IMU opened (Linux): %s (%s, acc_res=%d, gyro_res=%d)\n",
                             path, name, ax.resolution, rx.resolution);
                found_fd = fd;
                break;
            }
            close(fd);
        }
        closedir(d);
        return found_fd;
    }

    void run_linux() {
        float acc_scale = 1.0f / 8192.0f;
        float gyro_scale = (3.14159265359f / 180.0f) / 1024.0f;
        bool is_sony = true;
        int fd = open_imu_device(acc_scale, gyro_scale, is_sony);
        if (fd < 0) return;
        float raw_a[3]{0, 0, 0}, raw_g[3]{0, 0, 0};
        for (;;) {
            input_event ev[32];
            const ssize_t n = read(fd, ev, sizeof ev);
            if (n <= 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const size_t cnt = static_cast<size_t>(n) / sizeof(input_event);
            for (size_t i = 0; i < cnt; ++i) {
                if (ev[i].type == EV_ABS) {
                    switch (ev[i].code) {
                    case ABS_X: raw_a[0] = float(ev[i].value) * acc_scale; break;
                    case ABS_Y: raw_a[1] = float(ev[i].value) * acc_scale; break;
                    case ABS_Z: raw_a[2] = float(ev[i].value) * acc_scale; break;
                    case ABS_RX: raw_g[0] = float(ev[i].value) * gyro_scale; break;
                    case ABS_RY: raw_g[1] = float(ev[i].value) * gyro_scale; break;
                    case ABS_RZ: raw_g[2] = float(ev[i].value) * gyro_scale; break;
                    default: break;
                    }
                } else if (ev[i].type == EV_SYN && ev[i].code == SYN_REPORT) {
                    float acc_sw[3], rot_sw[3];
                    if (is_sony) {
                        acc_sw[0] = -raw_a[0];
                        acc_sw[1] = raw_a[2];
                        acc_sw[2] = -raw_a[1];
                        rot_sw[0] = raw_g[0];
                        rot_sw[1] = -raw_g[2];
                        rot_sw[2] = raw_g[1];
                    } else {
                        acc_sw[0] = raw_a[0]; acc_sw[1] = raw_a[1]; acc_sw[2] = raw_a[2];
                        rot_sw[0] = raw_g[0]; rot_sw[1] = raw_g[1]; rot_sw[2] = raw_g[2];
                    }
                    push_switch_sample(acc_sw, rot_sw);
                }
            }
        }
    }
#endif
};

HostImuReader &imu_reader() {
    static HostImuReader reader;
    return reader;
}

uint32_t six_style_index(uint32_t s) {
    if (s & (FullKey | (1u << 5))) return 3;
    if (s & Handheld) return 4;
    if (s & JoyDual) return 5;
    if (s & JoyLeft) return 6;
    if (s & JoyRight) return 7;
    return 0;
}

void get_six_axis_handles(Ctx *ctx) {
    const uint64_t out_addr = ctx->x[0];
    const int32_t max_count = static_cast<int32_t>(ctx->x[1]);
    const uint32_t id = ctx->x[2] ? read_guest<uint32_t>(ctx, ctx->x[2]) : 0u;
    const uint32_t req_style = static_cast<uint32_t>(ctx->x[3]);
    if (!out_addr || max_count <= 0) {
        ctx->x[0] = 0;
        return;
    }
    imu_reader().ensure_started();
    const uint32_t shown = six_style_index(req_style & style(horizon(ctx), id & 0xffu));
    const uint32_t idx = shown ? shown : six_style_index(req_style);
    if (!idx) {
        ctx->x[0] = 0;
        return;
    }
    const int32_t want = (req_style & (Handheld | JoyDual)) ? 2 : 1;
    const int32_t count = std::min(want, max_count);
    const uint32_t dev0 = (idx == 7u) ? 1u : 0u;
    for (int32_t i = 0; i < count; ++i) {
        const uint32_t handle = idx | ((id & 0xffu) << 8) | ((uint32_t(i) + dev0) << 16);
        write_guest(ctx, out_addr + uint64_t(i) * sizeof(uint32_t), handle);
    }
    ctx->x[0] = static_cast<uint64_t>(count);
}

void get_six_axis_state(Ctx *ctx) {
    SixAxisState s{};
    imu_reader().fill_states(&s, 1);
    write_guest(ctx, ctx->x[0], s);
}

void get_six_axis_states(Ctx *ctx) {
    const int32_t count = std::clamp(static_cast<int32_t>(ctx->x[1]), 0, int32_t(MaxHistory));
    if (count > 0) {
        const size_t bytes = size_t(count) * sizeof(SixAxisState);
        auto out = horizon(ctx).arena.writable(ctx->x[0], bytes);
        if (out.size() == bytes) {
            std::array<SixAxisState, MaxHistory> tmp{};
            imu_reader().fill_states(tmp.data(), count);
            std::memcpy(out.data(), tmp.data(), bytes);
        }
    }
    ctx->x[0] = static_cast<uint64_t>(count);
}

void get_gyro_zero_drift_mode(Ctx *ctx) {
    // Match nxnative Apple Silicon hle_hid.c: Standard zero-drift mode (1).
    ctx->x[0] = 1;
}

void start_six_axis_sensor(Ctx *) {
    imu_reader().ensure_started();
}

void is_six_axis_at_rest(Ctx *ctx) {
    ctx->x[0] = imu_reader().is_at_rest() ? 1u : 0u;
}

bool decode_vib_handle(const HorizonBoot &state, uint32_t handle, int &motor) {
    const uint32_t type = handle & 0xffu;
    const uint32_t id = (handle >> 8) & 0xffu;
    const uint32_t dev = (handle >> 16) & 0xffu;
    if ((handle >> 24) != 0 || dev > 1u || type < 3u || type > 7u) return false;
    if (style(state, id) == 0) return false;
    motor = (type == 7u) ? 1 : static_cast<int>(dev & 1u);
    return true;
}

void get_vibration_handles(Ctx *ctx) {
    const uint64_t out_addr = ctx->x[0];
    const int32_t max_count = static_cast<int32_t>(ctx->x[1]);
    const uint32_t id = ctx->x[2] ? read_guest<uint32_t>(ctx, ctx->x[2]) : 0u;
    const uint32_t req_style = static_cast<uint32_t>(ctx->x[3]);
    if (!out_addr || max_count <= 0) {
        ctx->x[0] = 0;
        return;
    }
    sdl3_gamepad().ensure_started();
    const uint32_t active = style(horizon(ctx), id & 0xffu);
    if (!(req_style & active)) {
        ctx->x[0] = 0;
        return;
    }
    const uint32_t idx = six_style_index(req_style & active);
    if (!idx) {
        ctx->x[0] = 0;
        return;
    }
    const int32_t want = (idx == 6u || idx == 7u) ? 1 : 2;
    const int32_t count = std::min(want, max_count);
    for (int32_t i = 0; i < count; ++i) {
        const uint32_t handle = idx | ((id & 0xffu) << 8) | (uint32_t(i) << 16);
        write_guest(ctx, out_addr + uint64_t(i) * sizeof(uint32_t), handle);
    }
    ctx->x[0] = static_cast<uint64_t>(count);
}

void init_vibration_device(Ctx *ctx) {
    sdl3_gamepad().ensure_started();
    int motor = 0;
    const uint32_t handle = ctx->x[0] ? read_guest<uint32_t>(ctx, ctx->x[0]) : 0u;
    if (decode_vib_handle(horizon(ctx), handle, motor)) {
        sdl3_gamepad().set_motor_vibration(motor, VibrationValue{0.0f, 160.0f, 0.0f, 320.0f});
    }
}

void send_vibration_value(Ctx *ctx) {
    if (!ctx->x[0] || !ctx->x[1]) return;
    int motor = 0;
    const uint32_t handle = read_guest<uint32_t>(ctx, ctx->x[0]);
    if (!decode_vib_handle(horizon(ctx), handle, motor)) return;
    const VibrationValue val = read_guest<VibrationValue>(ctx, ctx->x[1]);
    sdl3_gamepad().set_motor_vibration(motor, val);
}

void send_vibration_values(Ctx *ctx) {
    const uint64_t handles_addr = ctx->x[0];
    const uint64_t values_addr = ctx->x[1];
    const int32_t count = std::clamp(static_cast<int32_t>(ctx->x[2]), 0, 16);
    if (handles_addr && values_addr && count > 0) {
        VibrationValue left{}, right{};
        bool have_left = false, have_right = false;
        const auto &state = horizon(ctx);
        for (int32_t i = 0; i < count; ++i) {
            int motor = 0;
            const uint32_t handle = read_guest<uint32_t>(ctx, handles_addr + uint64_t(i) * sizeof(uint32_t));
            if (!decode_vib_handle(state, handle, motor)) continue;
            const VibrationValue val = read_guest<VibrationValue>(ctx, values_addr + uint64_t(i) * sizeof(VibrationValue));
            if (motor == 0) { left = val; have_left = true; }
            else { right = val; have_right = true; }
        }
        if (have_left || have_right) {
            sdl3_gamepad().set_motors_vibration(have_left ? &left : nullptr, have_right ? &right : nullptr);
        }
    }
    ctx->x[0] = 0;
}

void get_vibration_device_info(Ctx *ctx) {
    if (!ctx->x[0]) return;
    int motor = 0;
    const uint32_t handle = ctx->x[1] ? read_guest<uint32_t>(ctx, ctx->x[1]) : 0u;
    const bool valid = decode_vib_handle(horizon(ctx), handle, motor);
    const uint32_t info[2] = {valid ? 1u : 0u, valid ? uint32_t(1 + motor) : 0u};
    write_guest(ctx, ctx->x[0], info[0]);
    write_guest(ctx, ctx->x[0] + 4, info[1]);
}

void is_vibration_device_mounted(Ctx *ctx) {
    int motor = 0;
    const uint32_t handle = ctx->x[0] ? read_guest<uint32_t>(ctx, ctx->x[0]) : 0u;
    ctx->x[0] = decode_vib_handle(horizon(ctx), handle, motor) ? 1u : 0u;
}

void get_actual_vibration_value(Ctx *ctx) {
    if (!ctx->x[0]) return;
    int motor = 0;
    const uint32_t handle = ctx->x[1] ? read_guest<uint32_t>(ctx, ctx->x[1]) : 0u;
    const VibrationValue val = decode_vib_handle(horizon(ctx), handle, motor)
        ? sdl3_gamepad().actual_vibration(motor)
        : VibrationValue{0.0f, 160.0f, 0.0f, 320.0f};
    write_guest(ctx, ctx->x[0], val);
}

void is_vibration_permitted(Ctx *ctx) {
    ctx->x[0] = sdl3_gamepad().rumble_enabled() ? 1u : 0u;
}

void clear_keyboard_state(Ctx *ctx) {
    auto out = horizon(ctx).arena.writable(ctx->x[0], 0x30);
    if (out.size() == 0x30) std::ranges::fill(out, uint8_t{0});
}

void clear_mouse_state(Ctx *ctx) {
    auto out = horizon(ctx).arena.writable(ctx->x[0], 0x28);
    if (out.size() == 0x28) std::ranges::fill(out, uint8_t{0});
}

void bind_capture_button_event(Ctx *ctx) {
    auto &h = horizon(ctx);
    const uint64_t ev_addr = ctx->x[0];
    const bool auto_clear = (ctx->x[1] == 1);
    if (ev_addr && h.attach_readable_event) {
        const uint32_t handle = h.create_event(false, auto_clear);
        if (handle) {
            Ctx sub{};
            sub.rt = ctx->rt;
            sub.sp = ctx->sp;
            sub.tpidrro_el0 = ctx->tpidrro_el0;
            sub.x[0] = ev_addr;
            sub.x[1] = handle;
            sub.x[2] = 1; // SDK owns readable handle
            sub.x[3] = auto_clear ? 1u : 0u;
            call_indirect(&sub, h.attach_readable_event);
        }
    }
    ctx->x[0] = 0;
}
} // namespace

GuestFn hid_override(std::string_view name) {
    if (name == "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE")
        return get_six_axis_handles;
    if (name == "_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE")
        return get_six_axis_state;
    if (name == "_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE")
        return get_six_axis_states;
    if (name == "_ZN2nn3hid25GetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleE")
        return get_gyro_zero_drift_mode;
    if (name == "_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE")
        return is_six_axis_at_rest;
    if (name == "_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE")
        return start_six_axis_sensor;
    if (name == "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE")
        return get_vibration_handles;
    if (name == "_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE")
        return init_vibration_device;
    if (name == "_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE")
        return send_vibration_value;
    if (name == "_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi")
        return send_vibration_values;
    if (name == "_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE")
        return get_vibration_device_info;
    if (name == "_ZN2nn3hid24IsVibrationDeviceMountedERKNS0_21VibrationDeviceHandleE" ||
        name == "_ZN2nn3hid29IsOunceVibrationDeviceMountedERKNS0_21VibrationDeviceHandleE")
        return is_vibration_device_mounted;
    if (name == "_ZN2nn3hid23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE")
        return get_actual_vibration_value;
    if (name == "_ZN2nn3hid20IsVibrationPermittedEv")
        return is_vibration_permitted;
    if (name == "_ZN2nn3hid29IsUsbFullKeyControllerEnabledEv")
        return no_states;
    if (name == "_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE" ||
        name == "_ZN2nn3hid32SetSixAxisSensorFusionParametersERKNS0_19SixAxisSensorHandleEff" ||
        name == "_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE" ||
        name == "_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE" ||
        name == "_ZN2nn3hid14DisconnectNpadERKj" ||
        name == "_ZN2nn3hid27BeginForcedVibrationSessionEv" ||
        name == "_ZN2nn3hid25EndForcedVibrationSessionEv" ||
        name == "_ZN2nn3hid26EnableUsbFullKeyControllerEb")
        return hid_noop;
    if (name == "_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE") return clear_keyboard_state;
    if (name == "_ZN2nn3hid13GetMouseStateEPNS0_10MouseStateE") return clear_mouse_state;
    if (name == "_ZN2nn3hid6system22BindCaptureButtonEventEPNS_2os15SystemEventTypeENS2_14EventClearModeE")
        return bind_capture_button_event;
    if (name == "_ZN2nn3hid14InitializeNpadEv" ||
        name == "_ZN2nn3hid21InitializeTouchScreenEv" ||
        name == "_ZN2nn3hid21InitializeTouchScreenEii" ||
        name == "_ZN2nn3hid17InitializeGestureEv" ||
        name == "_ZN2nn3hid17InitializeGestureEii" ||
        name == "_ZN2nn3hid15InitializeMouseEv" ||
        name == "_ZN2nn3hid18InitializeKeyboardEv" ||
        name == "_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm")
        return initialize;
    if (name == "_ZN2nn3hid15GetNpadStyleSetERKj") return get_style;
    if (name == "_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE") return set_styles;
    if (name == "_ZN2nn3hid24GetSupportedNpadStyleSetEv") return get_styles;
    if (name == "_ZN2nn3hid16GetGestureStatesEPNS0_12GestureStateEi" ||
        name == "_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi")
        return no_states;
    if (name == "_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj") return get_npad<FullKey, false>;
    if (name == "_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj") return get_npad<Handheld, false>;
    if (name == "_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj") return get_npad<JoyDual, false>;
    if (name == "_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj") return get_npad<JoyLeft, false>;
    if (name == "_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj") return get_npad<JoyRight, false>;
    if (name == "_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj") return get_npad<FullKey, true>;
    if (name == "_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj") return get_npad<Handheld, true>;
    if (name == "_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj") return get_npad<JoyDual, true>;
    if (name == "_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj") return get_npad<JoyLeft, true>;
    if (name == "_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj") return get_npad<JoyRight, true>;
    constexpr std::array<GuestFn, 16> current{
        get_touch<1, false>, get_touch<2, false>, get_touch<3, false>, get_touch<4, false>,
        get_touch<5, false>, get_touch<6, false>, get_touch<7, false>, get_touch<8, false>,
        get_touch<9, false>, get_touch<10, false>, get_touch<11, false>, get_touch<12, false>,
        get_touch<13, false>, get_touch<14, false>, get_touch<15, false>, get_touch<16, false>,
    };
    constexpr std::array<GuestFn, 16> history{
        get_touch<1, true>, get_touch<2, true>, get_touch<3, true>, get_touch<4, true>,
        get_touch<5, true>, get_touch<6, true>, get_touch<7, true>, get_touch<8, true>,
        get_touch<9, true>, get_touch<10, true>, get_touch<11, true>, get_touch<12, true>,
        get_touch<13, true>, get_touch<14, true>, get_touch<15, true>, get_touch<16, true>,
    };
    for (size_t i = 0; i < current.size(); ++i) {
        const auto points = std::to_string(i + 1);
        if (name == "_ZN2nn3hid19GetTouchScreenStateILm" + points + "EEEvPNS0_16TouchScreenStateIXT_EEE") return current[i];
        if (name == "_ZN2nn3hid20GetTouchScreenStatesILm" + points + "EEEiPNS0_16TouchScreenStateIXT_EEEi") return history[i];
    }
    return nullptr;
}

void hid_poke_style() {
    g_style_poke_samples.store(30, std::memory_order_relaxed);
}
} // namespace pc_aot
