// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_memory.h"
#include "npad_state.h"

#include <algorithm>
#include <array>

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
} // namespace

GuestFn hid_override(std::string_view name) {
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
