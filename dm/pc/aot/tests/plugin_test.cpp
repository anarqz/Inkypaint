// SPDX-License-Identifier: GPL-3.0-or-later
// Native plugins with the real loader on a made-up game. Usage: inkypaint-aot-plugin-test <probe> <declining probe>.
#include "grid0_net.h"
#include "horizon_boot.h"
#include "plugin_host.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace pc_aot;
namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                                                   \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

struct EndThread {};

constexpr uint64_t Base = 0x100000;
void guest_nop(Ctx *) {}
void guest_import(Ctx *c) { c->x[0] += 2; }
void guest_pointer(Ctx *c) { c->x[0] += 5; }
void guest_throws(Ctx *) { throw EndThread{}; }
void service(Ctx *c) { c->x[0] += 1; }

const FnEntry functions[] = {{0x00, guest_nop},     {0x20, guest_import}, {0x40, guest_pointer}, {0x60, guest_throws},
                             {0x80, guest_nop},     {0xa0, guest_nop},    {0xc0, guest_import}};

void put_mod(const fs::path &root, const char *name, const char *library) {
    const fs::path dir = root / "mods" / name / "plugin";
    fs::create_directories(dir);
    fs::copy_file(library, dir / fs::path(library).filename(), fs::copy_options::overwrite_existing);
}

int probe_result(const fs::path &root, const char *library) {
    const fs::path file = root / "mods" / "probe" / "plugin" / fs::path(library).filename();
#ifdef _WIN32
    const HMODULE m = GetModuleHandleW(fs::path(file).make_preferred().c_str());
    auto fn = m ? reinterpret_cast<int (*)()>(reinterpret_cast<void *>(GetProcAddress(m, "probe_result"))) : nullptr;
#else
    void *m = dlopen(file.c_str(), RTLD_NOW | RTLD_NOLOAD);
    auto fn = m ? reinterpret_cast<int (*)()>(dlsym(m, "probe_result")) : nullptr;
#endif
    return fn ? fn() : -1;
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const char *probe = argv[1], *declining = argv[2];
    const fs::path root = fs::temp_directory_path() / "inkypaint-aot-plugin-test";
    fs::remove_all(root);

    // Who may run: "asks" is not allowed, "off" is allowed but off, the others are allowed in one way each.
    for (const char *mod : {"asks", "off", "probe"}) put_mod(root, mod, probe);
    put_mod(root, "declines", declining);
    fs::create_directories(root / "mods" / "textures" / "romfs");
    std::ofstream(root / "plugins.txt") << "off\nprobe\n";
#ifdef _WIN32
    _putenv_s("DM_PLUGINS", " declines , nobody");
#else
    setenv("DM_PLUGINS", " declines , nobody", 1);
#endif

    GuestArena arena(1ull << 39);
    GuestRuntime runtime(arena.bytes(), HorizonBoot::service);
    HorizonBoot horizon{arena};
    Ctx context{};
    context.rt = &horizon;
    context.sp = 0x5000;
    uint64_t base = 0;
    runtime.register_image(Base, 0x1000, functions, base);

    plugins::load({arena, runtime, root / "mods", "off", "1.2.3", 0x0100});
    CHECK(plugins::any());
    CHECK(probe_result(root, probe) == 0); // loaded, and the game is not
    plugins::add_module("main", base, 0x1000);
    const auto install = [&](const char *name, uint64_t offset, GuestFn fn) {
        runtime.register_override(base + offset, plugins::install(name, base + offset, fn));
    };
    install("probe_service", 0x80, service);
    install("probe_replace", 0xa0, service);
    install("probe_declined", 0xc0, service);
    plugins::add_import("probe_import", base + 0x20);
    plugins::add_import("probe_throws", base + 0x60);
    plugins::game_loaded();
    plugins::game_starts();
    CHECK(probe_result(root, probe) == 1);

    const auto run = [&](uint64_t offset, uint64_t x0) {
        context.x[0] = x0;
        runtime.call(context, base + offset);
        return context.x[0];
    };
    CHECK(run(0x80, 10) == 1011); // over the runtime's replacement
    CHECK(run(0xa0, 10) == 3000); // in place of it
    CHECK(run(0x20, 10) == 2012); // over the game's own function
    CHECK(run(0x40, 10) == 5015); // by address
    CHECK(run(0xc0, 10) == 11);   // the declined plugin's

    // The end of a guest thread passes through an override, and leaves nothing behind.
    bool ended = false;
    try {
        run(0x60, 0);
    } catch (const EndThread &) {
        ended = true;
    }
    CHECK(ended && context.x[0] != 0xBAD);
    CHECK(run(0x20, 10) == 2012);

    context.x[0] = 7;
    plugins::guest_frame(context);
    CHECK(context.x[0] == 7 && context.x[1] == 1 && context.sp == 0x5000);

    // Online play. The first question finds nobody signed in.
    CHECK(plugins::online() && !horizon.grid0_account.ready() && horizon.grid0_account.ready());
    CHECK(grid0_online(horizon) && grid0_host_net_enabled(horizon));
    CHECK(horizon.grid0_account.current_id() == 0x1122334455667788ull);
    CHECK(horizon.grid0_account.current_token() == "token");
    CHECK(!grid0_unnamed(horizon, "a.p.npln.n.srv.nintendo.net"));
    std::string to_host;
    uint16_t to_port = 1;
    CHECK(plugins::online_route("a.example", 443, to_host, to_port) && to_host == "lobby.example.net" && to_port == 8905);
    CHECK(plugins::online_route("a.example", 0, to_host, to_port) && to_port == 0);
    CHECK(!plugins::online_route("refused.example", 443, to_host, to_port));
    CHECK(!plugins::online_route("bad.example", 443, to_host, to_port));
    CHECK(grid0_is_server_domain("a.example") && !grid0_is_server_domain("refused.example"));
    CHECK(plugins::online_authority().size() == 3);
    const auto friends = plugins::online_friends();
    CHECK(friends && friends->size() == 1 && friends->front().account == 42);
    CHECK(fs::equivalent(plugins::delivery_folder(), root / "mods" / "probe"));

    constexpr uint64_t Out = 0x10100, Uid = 0x10200;
    arena.commit(0x10000, 0x4000, GuestArena::State::Normal);
    context.x[0] = Uid;
    account_override("_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE")(&context);
    context.x[0] = Out;
    context.x[1] = Uid;
    account_override("_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE")(&context);
    CHECK(!context.x[0] && !std::strcmp(reinterpret_cast<const char *>(arena.readable_prefix(Out, 33).data()), "Probe"));

    CHECK(plugins::notice() == "Mod declines does not run: declined on purpose");

    plugins::on_exit();
    plugins::on_exit(); // once only
    std::ifstream settings(root / "mod-settings" / "probe.ini");
    std::string line;
    CHECK(std::getline(settings, line) && line == "exits=once" && !std::getline(settings, line));

    std::printf("plugin: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
