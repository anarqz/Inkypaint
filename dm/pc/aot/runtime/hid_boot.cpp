// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_memory.h"
#include "npad_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#if defined(__linux__)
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

uint32_t style(const HorizonBoot &state, uint32_t id) {
    if (!state.operation_mode) return id == HandheldId ? Handheld : 0;
    if (id) return 0;
    const auto supported = state.hid_styles.load(std::memory_order_relaxed);
    return !(supported & FullKey) && (supported & JoyDual) ? JoyDual : FullKey;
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

template<size_t Points, bool History> void get_touch(Ctx *ctx) {
    // nxnative's empty TouchScreenState: i64 sampling, i32 count, i32
    // reserved, then Points records of 0x28 bytes.
    constexpr size_t stride = 0x10 + Points * 0x28;
    const auto count = History ? std::clamp(static_cast<int32_t>(ctx->x[1]), 0, int(MaxHistory)) : 1;
    if (count > 0) {
        const auto size = count * stride;
        auto output = horizon(ctx).arena.writable(ctx->x[0], size);
        if (output.size() != size) throw std::runtime_error("Invalid HID touch buffer");
        std::ranges::fill(output, uint8_t{0});
        auto sampling = int64_t(host_cntvct() / (host_cntfrq() / 250)) + MaxHistory;
        for (int i = 0; i < count; ++i, --sampling)
            std::memcpy(output.data() + i * stride, &sampling, sizeof sampling);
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

struct LinuxImuReader {
    std::mutex mu;
    float acc[3]{0.0f, 0.0f, -1.0f};
    float gyro[3]{0.0f, 0.0f, 0.0f};
    float angle[3]{0.0f, 0.0f, 0.0f};
    float dir[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
    int64_t sampling = 1 << 16;
    bool active = false;
    std::atomic_bool started{false};

    void ensure_started() {
        if (started.exchange(true)) return;
#if defined(__linux__)
        std::thread([this] { run_linux(); }).detach();
#endif
    }

#if defined(__linux__)
    static void ortho_integrate(float dir[9], const float gyro_rev_s[3], float dt) {
        constexpr float TwoPi = 6.28318530718f;
        const float wx = gyro_rev_s[0] * TwoPi * dt;
        const float wy = gyro_rev_s[1] * TwoPi * dt;
        const float wz = gyro_rev_s[2] * TwoPi * dt;
        // Small-angle right-multiply: R' = R * (I + [w]_x)
        float n[9];
        for (int r = 0; r < 3; ++r) {
            const float rx = dir[r * 3 + 0], ry = dir[r * 3 + 1], rz = dir[r * 3 + 2];
            n[r * 3 + 0] = rx + ry * wz - rz * wy;
            n[r * 3 + 1] = ry + rz * wx - rx * wz;
            n[r * 3 + 2] = rz + rx * wy - ry * wx;
        }
        // Gram-Schmidt orthonormalize rows.
        auto norm3 = [](float *v) {
            const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (l > 1e-6f) { v[0] /= l; v[1] /= l; v[2] /= l; }
        };
        norm3(&n[0]);
        const float d01 = n[0] * n[3] + n[1] * n[4] + n[2] * n[5];
        for (int i = 0; i < 3; ++i) n[3 + i] -= d01 * n[i];
        norm3(&n[3]);
        n[6] = n[1] * n[5] - n[2] * n[4];
        n[7] = n[2] * n[3] - n[0] * n[5];
        n[8] = n[0] * n[4] - n[1] * n[3];
        std::memcpy(dir, n, sizeof n);
    }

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
                gyro_scale = rx.resolution > 0 ? 1.0f / (float(rx.resolution) * 360.0f) : (1.0f / (1024.0f * 360.0f));
                is_sony = (std::strstr(name, "Sony") != nullptr || std::strstr(name, "DualSense") != nullptr ||
                           std::strstr(name, "DualShock") != nullptr);
                std::fprintf(stderr, "PC HID IMU opened: %s (%s, acc_res=%d, gyro_res=%d)\n",
                             path, name, ax.resolution, rx.resolution);
                found_fd = fd;
                break;
            }
            close(fd);
        }
        closedir(d);
        return found_fd;
    }

    bool run_sdl3() {
        void *dl = dlopen("libSDL3.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!dl) return false;
        using InitFn = bool (*)(uint32_t);
        using GetPadsFn = uint32_t *(*)(int *);
        using OpenPadFn = void *(*)(uint32_t);
        using ClosePadFn = void (*)(void *);
        using NameFn = const char *(*)(void *);
        using HasSensorFn = bool (*)(void *, int);
        using SetSensorFn = bool (*)(void *, int, bool);
        using GetSensorFn = bool (*)(void *, int, float *, int);
        using UpdateFn = void (*)();
        using FreeFn = void (*)(void *);
        auto sdl_init = reinterpret_cast<InitFn>(dlsym(dl, "SDL_InitSubSystem"));
        auto sdl_get_pads = reinterpret_cast<GetPadsFn>(dlsym(dl, "SDL_GetGamepads"));
        auto sdl_open = reinterpret_cast<OpenPadFn>(dlsym(dl, "SDL_OpenGamepad"));
        auto sdl_close = reinterpret_cast<ClosePadFn>(dlsym(dl, "SDL_CloseGamepad"));
        auto sdl_name = reinterpret_cast<NameFn>(dlsym(dl, "SDL_GetGamepadName"));
        auto sdl_has = reinterpret_cast<HasSensorFn>(dlsym(dl, "SDL_GamepadHasSensor"));
        auto sdl_set = reinterpret_cast<SetSensorFn>(dlsym(dl, "SDL_SetGamepadSensorEnabled"));
        auto sdl_get = reinterpret_cast<GetSensorFn>(dlsym(dl, "SDL_GetGamepadSensorData"));
        auto sdl_update = reinterpret_cast<UpdateFn>(dlsym(dl, "SDL_UpdateGamepads"));
        auto sdl_free = reinterpret_cast<FreeFn>(dlsym(dl, "SDL_free"));
        if (!sdl_init || !sdl_get_pads || !sdl_open || !sdl_has || !sdl_set || !sdl_get || !sdl_update) {
            dlclose(dl);
            return false;
        }
        // SDL_INIT_GAMEPAD=0x2000 | SDL_INIT_SENSOR=0x8000; SDL_SENSOR_ACCEL=1, SDL_SENSOR_GYRO=2.
        if (!sdl_init(0x2000u | 0x8000u)) {
            dlclose(dl);
            return false;
        }
        void *pad = nullptr;
        bool has_accel = false, has_gyro = false;
        auto last_t = std::chrono::steady_clock::now();
        for (;;) {
            sdl_update();
            if (!pad) {
                int count = 0;
                uint32_t *ids = sdl_get_pads(&count);
                if (ids && count > 0) {
                    pad = sdl_open(ids[0]);
                    if (pad) {
                        has_accel = sdl_has(pad, 1);
                        has_gyro = sdl_has(pad, 2);
                        if (has_accel) sdl_set(pad, 1, true);
                        if (has_gyro) sdl_set(pad, 2, true);
                        const char *nm = sdl_name ? sdl_name(pad) : "Gamepad";
                        std::fprintf(stderr, "PC HID SDL3 IMU opened: %s (accel=%d gyro=%d)\n",
                                     nm ? nm : "Gamepad", int(has_accel), int(has_gyro));
                        std::lock_guard lock(mu);
                        active = has_accel || has_gyro;
                    }
                }
                if (ids && sdl_free) sdl_free(ids);
                if (!pad) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
            }
            float a[3]{0.0f, 9.80665f, 0.0f}, g[3]{0.0f, 0.0f, 0.0f};
            if (has_accel) sdl_get(pad, 1, a, 3);
            if (has_gyro) sdl_get(pad, 2, g, 3);
            const auto now = std::chrono::steady_clock::now();
            const float dt = std::clamp(std::chrono::duration<float>(now - last_t).count(), 0.001f, 0.05f);
            last_t = now;
            constexpr float InvG = 1.0f / 9.80665f;
            constexpr float InvTwoPi = 1.0f / 6.28318530718f;
            // SDL3 gamepad sensor frame: +X right, +Y up (+9.81 flat), +Z toward player.
            // Switch SixAxis frame: +X right, +Y forward, +Z up (-1g flat).
            const float sa[3] = {a[0] * InvG, -a[2] * InvG, -a[1] * InvG};
            const float sg[3] = {g[0] * InvTwoPi, -g[2] * InvTwoPi, g[1] * InvTwoPi};
            {
                std::lock_guard lock(mu);
                std::memcpy(acc, sa, sizeof sa);
                std::memcpy(gyro, sg, sizeof sg);
                for (int k = 0; k < 3; ++k) angle[k] += sg[k] * dt;
                ortho_integrate(dir, sg, dt);
                ++sampling;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        if (pad && sdl_close) sdl_close(pad);
        return true;
    }

    void run_linux() {
        if (run_sdl3()) return;
        float acc_scale = 1.0f / 8192.0f;
        float gyro_scale = 1.0f / (1024.0f * 360.0f);
        bool is_sony = true;
        int fd = open_imu_device(acc_scale, gyro_scale, is_sony);
        if (fd < 0) return;
        float raw_a[3]{0, 0, 0}, raw_g[3]{0, 0, 0};
        auto last_t = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(mu);
            active = true;
        }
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
                    const auto now = std::chrono::steady_clock::now();
                    const float dt = std::clamp(std::chrono::duration<float>(now - last_t).count(), 0.0005f, 0.05f);
                    last_t = now;
                    float sa[3], sg[3];
                    if (is_sony) {
                        // DualSense/DualShock Linux hid-playstation: X=right, Y=up(+1g flat), Z=toward player.
                        // Switch SixAxis: X=right, Y=forward, Z=up(-1g flat).
                        sa[0] = raw_a[0];
                        sa[1] = -raw_a[2];
                        sa[2] = -raw_a[1];
                        sg[0] = raw_g[0];
                        sg[1] = -raw_g[2];
                        sg[2] = raw_g[1];
                    } else {
                        // Nintendo Pro/Joy-Con hid-nintendo already matches Switch axes.
                        sa[0] = raw_a[0]; sa[1] = raw_a[1]; sa[2] = raw_a[2];
                        sg[0] = raw_g[0]; sg[1] = raw_g[1]; sg[2] = raw_g[2];
                    }
                    std::lock_guard lock(mu);
                    std::memcpy(acc, sa, sizeof sa);
                    std::memcpy(gyro, sg, sizeof sg);
                    for (int k = 0; k < 3; ++k) angle[k] += sg[k] * dt;
                    ortho_integrate(dir, sg, dt);
                    ++sampling;
                }
            }
        }
    }
#endif

    SixAxisState snapshot() {
        ensure_started();
        std::lock_guard lock(mu);
        SixAxisState s{};
        s.delta_ns = 5'000'000;
        s.sampling = active ? sampling : (++sampling);
        std::memcpy(s.acc, acc, sizeof acc);
        std::memcpy(s.gyro, gyro, sizeof gyro);
        std::memcpy(s.angle, angle, sizeof angle);
        std::memcpy(s.dir, dir, sizeof dir);
        s.attributes = 1u; // IsConnected
        return s;
    }
};

LinuxImuReader &imu_reader() {
    static LinuxImuReader reader;
    return reader;
}

void get_six_axis_handles(Ctx *ctx) {
    const uint64_t out_addr = ctx->x[0];
    const int32_t max_count = static_cast<int32_t>(ctx->x[1]);
    if (!out_addr || max_count <= 0) {
        ctx->x[0] = 0;
        return;
    }
    imu_reader().ensure_started();
    const uint32_t handle = 1u;
    write_guest(ctx, out_addr, handle);
    ctx->x[0] = 1;
}

void get_six_axis_state(Ctx *ctx) {
    const auto s = imu_reader().snapshot();
    write_guest(ctx, ctx->x[0], s);
}

void get_six_axis_states(Ctx *ctx) {
    const int32_t count = std::clamp(static_cast<int32_t>(ctx->x[1]), 0, int32_t(MaxHistory));
    if (count > 0) {
        const size_t bytes = size_t(count) * sizeof(SixAxisState);
        auto out = horizon(ctx).arena.writable(ctx->x[0], bytes);
        if (out.size() == bytes) {
            auto s = imu_reader().snapshot();
            for (int32_t i = 0; i < count; ++i, --s.sampling)
                std::memcpy(out.data() + size_t(i) * sizeof s, &s, sizeof s);
        }
    }
    ctx->x[0] = static_cast<uint64_t>(count);
}

void clear_keyboard_state(Ctx *ctx) {
    auto out = horizon(ctx).arena.writable(ctx->x[0], 0x30);
    if (out.size() == 0x30) std::ranges::fill(out, uint8_t{0});
}
} // namespace

GuestFn hid_override(std::string_view name) {
    if (name == "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE")
        return get_six_axis_handles;
    if (name == "_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE")
        return get_six_axis_state;
    if (name == "_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE")
        return get_six_axis_states;
    if (name == "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE" ||
        name == "_ZN2nn3hid25GetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleE" ||
        name == "_ZN2nn3hid29IsUsbFullKeyControllerEnabledEv")
        return no_states;
    if (name == "_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE" ||
        name == "_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE" ||
        name == "_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE" ||
        name == "_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE" ||
        name == "_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE" ||
        name == "_ZN2nn3hid14DisconnectNpadERKj" ||
        name == "_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE" ||
        name == "_ZN2nn3hid26EnableUsbFullKeyControllerEb")
        return hid_noop;
    if (name == "_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE") return clear_keyboard_state;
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
        name == "_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi" ||
        name == "_ZN2nn3hid20IsVibrationPermittedEv")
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
} // namespace pc_aot
