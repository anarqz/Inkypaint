// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"

#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace pc_aot {
namespace {
// Reserve a separate page for the argv pointer array and strings. TPIDRRO_EL0
// addresses the first thread's 0x200-byte TLS slot.
// Apple silicon's physical pages are 16 KiB.
constexpr uint64_t ArgsPage = BootTlsBase + 0x4000;
constexpr uint64_t ArgsText = ArgsPage + 0x10;
}

std::vector<StartupPhase> read_startup(const std::filesystem::path &path, bool overrides) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("No startup plan in the linked image directory");
    std::vector<StartupPhase> plan;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream row(line);
        StartupPhase step;
        std::string offset, extra;
        if (!(row >> step.name >> step.module >> offset) || row >> extra || !offset.starts_with("0x"))
            throw std::runtime_error("Invalid AOT startup plan row");
        const char *end = offset.data() + offset.size();
        const auto parsed = std::from_chars(offset.data() + 2, end, step.offset, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
            throw std::runtime_error("Invalid AOT startup entry offset");
        plan.push_back(std::move(step));
    }
    if (!file.eof() || (!overrides && (plan.empty() || plan.back().name != "nnMain")))
        throw std::runtime_error("Incomplete AOT startup plan");
    return plan;
}

void initialize_main_thread(GuestArena &arena, Ctx &context) {
    arena.commit(BootStackBase, BootStackSize, GuestArena::State::Stack);
    arena.commit(BootTlsBase, 0x1000, GuestArena::State::ThreadLocal);
    arena.commit(ArgsPage, 0x1000, GuestArena::State::Normal);
    context.sp = BootStackBase + BootStackSize;
    context.tpidrro_el0 = BootTlsBase;
    st<uint64_t>(ArgsPage, ArgsText);
    constexpr char name[] = "game";
    std::memcpy(hp(ArgsText), name, sizeof name);
}

void startup_arguments(Ctx &context, std::string_view phase) {
    // Each SDK entry is a separate AAPCS call, as on the native nxnative host.
    std::fill_n(context.x, 8, uint64_t{0});
    context.x[30] = 0;
    if (phase == "nnosInitialize") context.x[0] = BootThreadHandle;
    if (phase == "_ZN2nn2os11SetHostArgcEi") context.x[0] = 1;
    if (phase == "_ZN2nn2os11SetHostArgvEPPc") context.x[0] = ArgsPage;
}
} // namespace pc_aot
