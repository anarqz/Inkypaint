// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"

namespace pc_aot {
namespace {
template<typename State> void defaults(Ctx *context) {
    write_guest(context, context->x[0], State{});
}

void set_format(Ctx *context) {
    auto state = read_guest<va_st>(context, context->x[0]);
    if (context->x[2] >= (1u << 19))
        throw std::runtime_error("[RED] NVN vertex attribute offset exceeds the packed range");
    state.fmt = static_cast<uint32_t>(context->x[1]);
    state.offset = static_cast<uint32_t>(context->x[2]);
    write_guest(context, context->x[0], state);
}

void get_format(Ctx *context) {
    const auto state = read_guest<va_st>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(state.fmt));
    if (context->x[2]) write_guest(context, context->x[2], uint64_t(state.offset));
}

void set_stream(Ctx *context) {
    auto state = read_guest<va_st>(context, context->x[0]);
    state.stream = static_cast<uint32_t>(context->x[1]);
    write_guest(context, context->x[0], state);
}

void get_stream(Ctx *context) {
    context->x[0] = read_guest<va_st>(context, context->x[0]).stream;
}

template<auto Field> void set_stream_state(Ctx *context) {
    auto state = read_guest<vs_st>(context, context->x[0]);
    state.*Field = static_cast<uint32_t>(context->x[1]);
    write_guest(context, context->x[0], state);
}

template<auto Field> void get_stream_state(Ctx *context) {
    context->x[0] = read_guest<vs_st>(context, context->x[0]).*Field;
}
} // namespace

GuestFn nvn_vertex_override(std::string_view name) {
    if (name == "nvnVertexAttribStateSetDefaults") return defaults<va_st>;
    if (name == "nvnVertexAttribStateSetFormat") return set_format;
    if (name == "nvnVertexAttribStateGetFormat") return get_format;
    if (name == "nvnVertexAttribStateSetStreamIndex") return set_stream;
    if (name == "nvnVertexAttribStateGetStreamIndex") return get_stream;
    if (name == "nvnVertexStreamStateSetDefaults") return defaults<vs_st>;
    if (name == "nvnVertexStreamStateSetStride") return set_stream_state<&vs_st::stride>;
    if (name == "nvnVertexStreamStateSetDivisor") return set_stream_state<&vs_st::divisor>;
    if (name == "nvnVertexStreamStateGetStride") return get_stream_state<&vs_st::stride>;
    if (name == "nvnVertexStreamStateGetDivisor") return get_stream_state<&vs_st::divisor>;
    return nullptr;
}
} // namespace pc_aot
