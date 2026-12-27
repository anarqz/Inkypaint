// SPDX-License-Identifier: GPL-3.0-or-later
// Loads native plugins and implements the tables they get (nx/nx_plugin.h, nx/nx_online.h). See plugin_host.h.
#include "plugin_host.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#endif

#ifndef INKYPAINT_VERSION
#define INKYPAINT_VERSION ""
#endif

namespace fs = std::filesystem;

namespace pc_aot::plugins {
static_assert(offsetof(Ctx, x) == 0 && sizeof(NxCpu) == sizeof(Ctx::x), "NxCpu is the start of Ctx");

namespace {

#ifdef _WIN32
constexpr const char *LibraryExtension = ".dll";
#elif defined(__linux__)
constexpr const char *LibraryExtension = ".so";
#else
constexpr const char *LibraryExtension = nullptr; // no plugins on this system
#endif

// Guest memory for guest_alloc, between the command overflow arena and the top of the address space.
constexpr uint64_t GuestMemoryBase = 0x3d00000000ull;
constexpr size_t GuestMemoryMax = 64u << 20; // all plugins together
// What override_address hands back as *original. Not guest memory: only call() knows these addresses.
constexpr uint64_t OriginalBase = 0xffff'0000'0000'0000ull;
constexpr size_t MaxOverrides = 256;
constexpr auto NoticeTime = std::chrono::seconds(7);

fs::path path_of(std::string_view utf8) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t *>(utf8.data()), utf8.size()));
}
std::string utf8_of(const fs::path &path) {
    const auto s = path.generic_u8string();
    return {s.begin(), s.end()};
}

template<class F>
struct Callback {
    F fn;
    void *user;
};

// What one plugin registers, or what all of them did.
struct Hooks {
    std::vector<std::pair<std::string, NxGuestFn>> symbols;
    std::vector<Callback<void (*)(void *)>> game_loaded, exit;
    std::vector<Callback<void (*)(const char *, uint64_t, uint64_t, void *)>> module_loaded;
    std::vector<Callback<void (*)(NxCpu *, uint64_t, void *)>> frame;
    std::optional<NxOnlineProvider> online;
    std::string online_mod;
    fs::path delivery;
};

struct Plugin {
    NxPluginApi api{}; // first: what a plugin hands back is its Plugin
    std::string mod, dir;
};
static_assert(offsetof(Plugin, api) == 0);

struct Module {
    std::string name;
    uint64_t base, size;
};

// One installed override: a guest function pointer carries no data, so each has a slot with a function of its own.
struct Override {
    NxGuestFn plugin = nullptr;
    GuestFn before = nullptr;  // what ran at `address` before, null: the game's own
    uint64_t address = 0;
};

struct Symbol {
    uint64_t address = 0;
    GuestFn service = nullptr;
};

struct State {
    std::optional<Host> host;
    std::string data_dir, game_version;
    std::vector<std::unique_ptr<Plugin>> plugins; // declined ones too: their library stays, so their table must
    Hooks hooks;                                  // what runs: fixed once load() is done
    Hooks *registering = nullptr;                 // the plugin in nx_plugin_init registers here
    std::vector<Module> modules;
    std::unordered_map<std::string, Symbol> symbols;
    std::array<Override, MaxOverrides> overrides{};
    size_t override_count = 0;
    std::unordered_map<uint64_t, size_t> override_at;
    bool loaded = false, started = false;
    std::atomic<uint64_t> frame{0};
};
State &state() {
    static State s;
    return s;
}

const Plugin &self(const NxPluginApi *api) { return *reinterpret_cast<const Plugin *>(api); }
Ctx &ctx_of(NxCpu *c) { return *reinterpret_cast<Ctx *>(c); }
const Ctx &ctx_of(const NxCpu *c) { return *reinterpret_cast<const Ctx *>(c); }
NxCpu *cpu_of(Ctx *c) { return reinterpret_cast<NxCpu *>(c); }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
void log(const char *format, ...) {
    char line[1600];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    std::fprintf(stderr, "[PC Plugins] %s\n", line);
}

// ---- guest exceptions ---------------------------------------------------------------------------------------------
// The runtime ends a guest thread by throwing through it, and so does a failed guest call. A plugin may be written in a
// language that cannot let a C++ exception pass, so none ever does: it waits here, unwinding() says so, and the
// plugin's caller throws it on. Kept by context: a guest fiber can resume on another host thread in the middle of a
// call.
std::atomic<uint32_t> pending_count{0};
std::mutex pending_mutex;
std::unordered_map<const Ctx *, std::exception_ptr> pending;

bool is_pending(const Ctx &context) {
    if (!pending_count.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(pending_mutex);
    return pending.contains(&context);
}

void hold(const Ctx &context, std::exception_ptr exception) {
    std::lock_guard lock(pending_mutex);
    if (pending.emplace(&context, std::move(exception)).second) pending_count.fetch_add(1, std::memory_order_release);
}

void throw_pending(const Ctx &context) {
    if (!pending_count.load(std::memory_order_acquire)) return;
    std::exception_ptr exception;
    {
        std::lock_guard lock(pending_mutex);
        const auto found = pending.find(&context);
        if (found == pending.end()) return;
        exception = std::move(found->second);
        pending.erase(found);
        pending_count.fetch_sub(1, std::memory_order_release);
    }
    std::rethrow_exception(exception);
}

// The guest context of the plugin code that runs on this thread. Never inlined: a fiber can come back on another thread,
// and a caller must not keep the old one's address.
thread_local Ctx *running = nullptr;
[[gnu::noinline]] Ctx *get_running() { return running; }
[[gnu::noinline]] void set_running(Ctx *context) { running = context; }

template<class F>
void in_plugin(Ctx &context, F &&f) {
    Ctx *const outer = get_running();
    set_running(&context);
    f();
    set_running(outer);
    throw_pending(context);
}

template<class F>
uint64_t guest_call(NxCpu *c, F &&f) {
    Ctx &context = ctx_of(c);
    if (is_pending(context)) return 0; // the plugin went on in spite of unwinding()
    try {
        f(context);
    } catch (...) {
        hold(context, std::current_exception());
    }
    set_running(&context);
    return context.x[0];
}

// ---- override slots -----------------------------------------------------------------------------------------------

template<size_t Slot>
void run_override(Ctx *context) {
    in_plugin(*context, [&] { state().overrides[Slot].plugin(cpu_of(context)); });
}
template<size_t... Slot>
constexpr std::array<GuestFn, sizeof...(Slot)> override_table(std::index_sequence<Slot...>) {
    return {run_override<Slot>...};
}
constexpr auto override_functions = override_table(std::make_index_sequence<MaxOverrides>());

GuestFn take_slot(uint64_t address, NxGuestFn plugin, GuestFn before) {
    auto &s = state();
    if (s.override_count == MaxOverrides) {
        log("no room for another override (at most %zu)", MaxOverrides);
        return nullptr;
    }
    const size_t slot = s.override_count++;
    s.overrides[slot] = {plugin, before, address};
    s.override_at[address] = slot;
    return override_functions[slot];
}

void run_before(Ctx &context, const Override &entry) {
    if (entry.before) entry.before(&context);
    else state().host->runtime.call_original(context, entry.address);
}

// ---- small text files ---------------------------------------------------------------------------------------------

std::string trimmed(std::string_view s) {
    constexpr const char *space = " \t\r\n";
    const size_t first = s.find_first_not_of(space);
    return first == s.npos ? std::string() : std::string(s.substr(first, s.find_last_not_of(space) - first + 1));
}

std::vector<std::string> split(std::string_view s, char separator) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const size_t end = s.find(separator);
        if (auto part = trimmed(s.substr(0, end)); !part.empty()) out.push_back(std::move(part));
        s = end == s.npos ? std::string_view() : s.substr(end + 1);
    }
    return out;
}

std::vector<std::string> read_lines(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return split(std::string(std::istreambuf_iterator<char>(file), {}), '\n');
}

// Whole or not at all: a crash while writing leaves the old file.
bool write_lines(const fs::path &path, const std::vector<std::string> &lines) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path part = path;
    part += ".tmp";
    {
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        for (const auto &line : lines) file << line << '\n';
        if (!file.flush()) return false;
    }
    fs::rename(part, path, ec);
    return !ec;
}

bool contains(const std::vector<std::string> &list, const std::string &name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

// ---- notices ------------------------------------------------------------------------------------------------------

std::mutex notice_mutex;
std::deque<std::string> notices;
std::optional<std::chrono::steady_clock::time_point> notice_until; // of the first, once it was drawn
std::atomic<bool> has_notice{false};

void add_notice(std::string text) {
    log("notice: %s", text.c_str());
    std::lock_guard lock(notice_mutex);
    if (notices.size() >= 8 || (!notices.empty() && notices.back() == text)) return;
    notices.push_back(std::move(text));
    has_notice.store(true, std::memory_order_release);
}

// ---- the table ----------------------------------------------------------------------------------------------------

void api_log(const NxPluginApi *api, const char *format, ...) {
    char line[1536];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    std::fprintf(stderr, "[%s] %s\n", self(api).mod.c_str(), line);
}

void api_notice(const char *utf8) {
    if (utf8 && *utf8) add_notice(utf8);
}

std::mutex settings_mutex;

fs::path settings_file(const NxPluginApi *api) {
    return path_of(state().data_dir) / "mod-settings" / path_of(self(api).mod + ".ini");
}

bool setting_key_ok(const char *key) { return key && *key && !std::strpbrk(key, "=\r\n") && trimmed(key) == key; }

int api_setting_get(const NxPluginApi *api, const char *key, char *out, size_t cap) {
    if (!setting_key_ok(key)) return 0;
    std::lock_guard lock(settings_mutex);
    for (const auto &line : read_lines(settings_file(api))) {
        // The keys are trimmed: a launcher may write "key = value".
        const size_t equals = line.find('=');
        if (equals == line.npos || trimmed(std::string_view(line).substr(0, equals)) != key) continue;
        if (out && cap) std::snprintf(out, cap, "%s", trimmed(std::string_view(line).substr(equals + 1)).c_str());
        return 1;
    }
    return 0;
}

int api_setting_set(const NxPluginApi *api, const char *key, const char *value) {
    if (!setting_key_ok(key) || (value && std::strpbrk(value, "\r\n"))) return 0;
    std::lock_guard lock(settings_mutex);
    auto lines = read_lines(settings_file(api));
    std::erase_if(lines, [&](const std::string &line) {
        const size_t equals = line.find('=');
        return equals != line.npos && trimmed(std::string_view(line).substr(0, equals)) == key;
    });
    if (value) lines.push_back(std::string(key) + "=" + value);
    return write_lines(settings_file(api), lines);
}

uint64_t api_guest_alloc(size_t size) {
    static std::mutex mutex;
    static size_t used = 0;
    auto &host = state().host;
    if (!host || !size || size > GuestMemoryMax) return 0;
    const size_t page = std::max<size_t>(host->arena.page_size(), 0x1000);
    size = (size + page - 1) & ~(page - 1);
    std::lock_guard lock(mutex);
    if (used + size > GuestMemoryMax) return 0;
    try {
        host->arena.commit(GuestMemoryBase + used, size, GuestArena::State::Normal);
    } catch (const std::exception &error) {
        log("guest_alloc: %s", error.what());
        return 0;
    }
    const uint64_t address = GuestMemoryBase + used;
    used += size;
    return address;
}

uint64_t api_guest_symbol(const char *name) {
    const auto &s = state();
    if (!name || !s.loaded) return 0;
    const auto found = s.symbols.find(name);
    return found == s.symbols.end() ? 0 : found->second.address;
}

uint64_t api_module_base(const char *name) {
    const auto &s = state();
    if (!name || !s.loaded) return 0;
    for (const auto &module : s.modules)
        if (module.name == name) return module.base;
    return 0;
}

// The registration entries: a list of the plugin that is starting, refused at any other time.
template<class T>
int enlist(std::vector<T> Hooks::*list, T entry, bool valid, const char *what) {
    auto *registering = state().registering;
    if (!registering || !valid) {
        log("%s refused: %s", what, valid ? "only from nx_plugin_init" : "a null argument");
        return 0;
    }
    (registering->*list).push_back(std::move(entry));
    return 1;
}

int api_override_symbol(const char *name, NxGuestFn fn) {
    return enlist(&Hooks::symbols, {std::string(name ? name : ""), fn}, name && *name && fn, "override_symbol");
}
int api_on_game_loaded(void (*cb)(void *), void *user) {
    return enlist(&Hooks::game_loaded, {cb, user}, cb != nullptr, "on_game_loaded");
}
int api_on_module_loaded(void (*cb)(const char *, uint64_t, uint64_t, void *), void *user) {
    return enlist(&Hooks::module_loaded, {cb, user}, cb != nullptr, "on_module_loaded");
}
int api_on_guest_frame(void (*cb)(NxCpu *, uint64_t, void *), void *user) {
    return enlist(&Hooks::frame, {cb, user}, cb != nullptr, "on_guest_frame");
}
int api_on_exit(void (*cb)(void *), void *user) {
    return enlist(&Hooks::exit, {cb, user}, cb != nullptr, "on_exit");
}

int api_override_address(uint64_t address, NxGuestFn fn, uint64_t *original) {
    auto &s = state();
    const char *why = nullptr;
    if (!fn) why = "a null argument";
    else if (!s.loaded) why = "the game is not loaded yet";
    // The table of overrides is read by every guest thread without a lock.
    else if (s.started) why = "the game runs: do it in on_game_loaded";
    else if (!s.host->runtime.has_function(address)) why = "no function starts there";
    if (!why) {
        const auto found = s.override_at.find(address);
        const GuestFn before = found != s.override_at.end() ? override_functions[found->second]
                                                            : s.host->runtime.override_at(address);
        const GuestFn mine = take_slot(address, fn, before);
        if (!mine) return 0;
        s.host->runtime.replace_override(address, mine);
        if (original) *original = OriginalBase + 4 * (s.override_count - 1);
        return 1;
    }
    log("override_address(%#llx) refused: %s", static_cast<unsigned long long>(address), why);
    return 0;
}

uint64_t api_call(NxCpu *c, uint64_t address, int n, ...) {
    if (!c || n < 0 || n > 8) {
        log("call refused: %d arguments (0 to 8)", n);
        return 0;
    }
    va_list args;
    va_start(args, n);
    if (!is_pending(ctx_of(c)))
        for (int i = 0; i < n; ++i) c->x[i] = va_arg(args, uint64_t);
    va_end(args);
    return guest_call(c, [&](Ctx &context) {
        auto &s = state();
        const uint64_t slot = (address - OriginalBase) / 4;
        if (address >= OriginalBase && slot < s.override_count) run_before(context, s.overrides[slot]);
        else s.host->runtime.call(context, address);
    });
}

uint64_t api_call_original(NxCpu *c, const char *name) {
    if (!c || !name) return 0;
    return guest_call(c, [&](Ctx &context) {
        const auto &s = state();
        const auto found = s.symbols.find(name);
        if (found == s.symbols.end()) throw std::runtime_error(std::string("Plugin: unknown symbol ") + name);
        if (found->second.service) found->second.service(&context);
        else s.host->runtime.call_original(context, found->second.address);
    });
}

int api_unwinding(const NxCpu *c) { return c && is_pending(ctx_of(c)); }
NxCpu *api_current_cpu() { return cpu_of(get_running()); }
uint64_t api_sp_get(const NxCpu *c) { return ctx_of(c).sp; }
void api_sp_set(NxCpu *c, uint64_t sp) { ctx_of(c).sp = sp; }

int api_vreg_get(const NxCpu *c, int n, void *out16) {
    if (!c || !out16 || n < 0 || n > 31) return 0;
    std::memcpy(out16, &ctx_of(c).v[n], 16);
    return 1;
}
int api_vreg_set(NxCpu *c, int n, const void *in16) {
    if (!c || !in16 || n < 0 || n > 31) return 0;
    std::memcpy(&ctx_of(c).v[n], in16, 16);
    return 1;
}

// ---- extensions ---------------------------------------------------------------------------------------------------

int online_provide(const NxPluginApi *api, const NxOnlineProvider *provider) {
    auto &s = state();
    const char *why = nullptr;
    if (!s.registering) why = "only from nx_plugin_init";
    else if (!api || !provider || provider->size < sizeof(NxOnlineProvider) || !provider->player ||
             !provider->id_token || !provider->route) why = "an entry is missing";
    else if (s.hooks.online) why = "another plugin provides it already";
    if (why) {
        log("online refused: %s", why);
        return 0;
    }
    s.registering->online = *provider;
    s.registering->online_mod = self(api).mod;
    return 1;
}

int delivery_provide(const NxPluginApi *, const char *folder) {
    auto &s = state();
    if (!s.registering || !folder || !*folder || !s.hooks.delivery.empty()) return 0;
    s.registering->delivery = path_of(folder);
    return 1;
}

constexpr NxOnlineApi online_api{sizeof(NxOnlineApi), NX_ONLINE_VERSION, online_provide};
constexpr NxDeliveryApi delivery_api{sizeof(NxDeliveryApi), NX_DELIVERY_VERSION, delivery_provide};

const void *api_extension(const NxPluginApi *, const char *name, uint32_t version) {
    if (!name) return nullptr;
    if (!std::strcmp(name, NX_ONLINE_NAME) && version == NX_ONLINE_VERSION) return &online_api;
    if (!std::strcmp(name, NX_DELIVERY_NAME) && version == NX_DELIVERY_VERSION) return &delivery_api;
    return nullptr;
}

NxPluginApi make_api(const Plugin &plugin) {
    const auto &s = state();
    NxPluginApi a{};
    a.size = sizeof a;
    a.version = NX_PLUGIN_API_VERSION;
    a.runtime_version = INKYPAINT_VERSION;
    a.game_id = "splatoon3";
    a.game_version = s.game_version.c_str();
    a.program_id = s.host->program_id;
    a.mod_name = plugin.mod.c_str();
    a.mod_dir = plugin.dir.c_str();
    a.data_dir = s.data_dir.c_str();
    a.guest_base = reinterpret_cast<uintptr_t>(s.host->arena.bytes().data());
    a.log = api_log;
    a.notice = api_notice;
    a.setting_get = api_setting_get;
    a.setting_set = api_setting_set;
    a.guest_alloc = api_guest_alloc;
    a.extension = api_extension;
    a.guest_symbol = api_guest_symbol;
    a.module_base = api_module_base;
    a.override_symbol = api_override_symbol;
    a.on_game_loaded = api_on_game_loaded;
    a.on_module_loaded = api_on_module_loaded;
    a.on_guest_frame = api_on_guest_frame;
    a.on_exit = api_on_exit;
    a.override_address = api_override_address;
    a.call = api_call;
    a.call_original = api_call_original;
    a.unwinding = api_unwinding;
    a.current_cpu = api_current_cpu;
    a.sp_get = api_sp_get;
    a.sp_set = api_sp_set;
    a.vreg_get = api_vreg_get;
    a.vreg_set = api_vreg_set;
    return a;
}

// ---- loading ------------------------------------------------------------------------------------------------------

std::vector<fs::path> libraries(const fs::path &mod) {
    std::vector<fs::path> out;
    if (!LibraryExtension) return out;
    std::error_code ec;
    for (fs::directory_iterator it(mod / "plugin", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code file_ec;
        if (it->is_regular_file(file_ec) && it->path().extension() == LibraryExtension) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end()); // a folder's own order differs between PCs, and overrides depend on it
    return out;
}

// The library's nx_plugin_init, or null with why filled in. The library is never closed again: it may have started a
// thread. The path is absolute, so the libraries a plugin brings along are found next to it on Windows.
NxPluginInit open_library(const fs::path &path, std::string &why) {
    NxPluginInit init = nullptr;
#ifdef _WIN32
    const HMODULE library = LoadLibraryExW(path.wstring().c_str(), nullptr,
                                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!library) {
        why = "Windows could not load it (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    init = reinterpret_cast<NxPluginInit>(reinterpret_cast<void *>(GetProcAddress(library, NX_PLUGIN_INIT_NAME)));
#elif defined(__linux__)
    void *library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        const char *error = dlerror();
        why = error ? error : "dlopen failed";
        return nullptr;
    }
    init = reinterpret_cast<NxPluginInit>(dlsym(library, NX_PLUGIN_INIT_NAME));
#else
    (void)path;
#endif
    if (!init) why = "it has no " NX_PLUGIN_INIT_NAME;
    return init;
}

template<class T>
void append(std::vector<T> &to, std::vector<T> &from) {
    to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
}

void load_one(const std::string &mod, const fs::path &dir, const fs::path &file) {
    auto &s = state();
    const std::string name = mod + "/plugin/" + utf8_of(file.filename());
    log("loading %s", name.c_str()); // before it runs: the log of a crash names it
    std::string why;
    if (const auto init = open_library(file, why)) {
        auto plugin = std::make_unique<Plugin>();
        plugin->mod = mod;
        plugin->dir = utf8_of(dir);
        plugin->api = make_api(*plugin);
        Hooks hooks;
        const char *message = nullptr;
        s.registering = &hooks;
        const int code = init(&plugin->api, &message);
        s.registering = nullptr;
        s.plugins.push_back(std::move(plugin));
        if (code == 0) {
            const size_t symbols = hooks.symbols.size();
            append(s.hooks.symbols, hooks.symbols);
            append(s.hooks.game_loaded, hooks.game_loaded);
            append(s.hooks.module_loaded, hooks.module_loaded);
            append(s.hooks.frame, hooks.frame);
            append(s.hooks.exit, hooks.exit);
            if (hooks.online) {
                s.hooks.online = hooks.online;
                s.hooks.online_mod = hooks.online_mod;
            }
            if (!hooks.delivery.empty()) s.hooks.delivery = std::move(hooks.delivery);
            log("%s runs (%zu symbols%s)", name.c_str(), symbols, hooks.online ? ", online play" : "");
            return;
        }
        why = message && *message ? message : "it declined (code " + std::to_string(code) + ")";
    }
    log("%s does not run: %s", name.c_str(), why.c_str());
    add_notice("Mod " + mod + " does not run: " + why);
}

// The last plugin that overrides `name` has it.
NxGuestFn override_for(std::string_view name) {
    NxGuestFn found = nullptr;
    for (const auto &[symbol, fn] : state().hooks.symbols)
        if (symbol == name) found = fn;
    return found;
}

} // namespace

void load(const Host &host) {
    auto &s = state();
    if (!LibraryExtension || host.mods_dir.empty() || s.host) return;
    std::error_code ec;
    const fs::path root = fs::absolute(host.mods_dir, ec).lexically_normal();
    s.host.emplace(host);
    s.game_version = host.game_version;
    const fs::path data = root.has_filename() ? root.parent_path() : root.parent_path().parent_path();
    s.data_dir = utf8_of(data);

    const auto off = split(host.mods_off, '/');
    const char *named = std::getenv("DM_PLUGINS");
    const char *none = std::getenv("DM_NO_PLUGINS");
    auto allowed = split(named ? named : "", ',');
    for (auto &name : read_lines(data / "plugins.txt")) allowed.push_back(std::move(name));

    std::vector<fs::path> mods;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code dir_ec;
        const std::string name = utf8_of(it->path().filename());
        if (name[0] != '.' && it->is_directory(dir_ec) && !it->is_symlink(dir_ec) && !contains(off, name))
            mods.push_back(it->path());
    }
    std::sort(mods.begin(), mods.end());
    for (const auto &dir : mods) {
        const std::string mod = utf8_of(dir.filename());
        const auto files = libraries(dir);
        if (files.empty()) continue;
        if (none && !std::strcmp(none, "1")) log("%s not loaded: DM_NO_PLUGINS=1", mod.c_str());
        else if (!contains(allowed, mod))
            log("%s brings code and is not allowed to run it (plugins.txt, DM_PLUGINS)", mod.c_str());
        else
            for (const auto &file : files) load_one(mod, dir, file);
    }
}

bool any() { return !state().plugins.empty(); }

void add_module(std::string_view name, uint64_t base, uint64_t size) {
    if (any()) state().modules.push_back({std::string(name), base, size});
}

GuestFn install(std::string_view name, uint64_t address, GuestFn service) {
    if (!any()) return service;
    auto &s = state();
    s.symbols[std::string(name)] = {address, service};
    const NxGuestFn plugin = override_for(name);
    if (!plugin) return service;
    const GuestFn mine = take_slot(address, plugin, service);
    if (mine) log("override %.*s", static_cast<int>(name.size()), name.data());
    return mine ? mine : service;
}

void add_import(std::string_view name, uint64_t address) {
    if (any()) state().symbols.try_emplace(std::string(name), Symbol{address, nullptr});
}

void game_loaded() {
    if (!any()) return;
    auto &s = state();
    for (const auto &[name, unused] : s.hooks.symbols) {
        const auto found = s.symbols.find(name);
        if (found == s.symbols.end()) {
            log("override %s: no function of that name is known in this game", name.c_str());
            continue;
        }
        const uint64_t address = found->second.address;
        if (s.override_at.contains(address)) continue;
        if (s.host->runtime.override_at(address)) {
            log("override %s refused: the runtime needs its own", name.c_str());
            continue;
        }
        if (const GuestFn mine = take_slot(address, override_for(name), nullptr)) {
            s.host->runtime.replace_override(address, mine);
            log("override %s", name.c_str());
        }
    }
    s.loaded = true;
    for (const auto &cb : s.hooks.game_loaded) cb.fn(cb.user);
}

void game_starts() { state().started = true; }

void guest_frame(Ctx &context) {
    auto &s = state();
    if (s.hooks.frame.empty()) return;
    const uint64_t frame = s.frame.fetch_add(1, std::memory_order_relaxed);
    const uint64_t result = context.x[0];
    for (const auto &cb : s.hooks.frame)
        in_plugin(context, [&] { cb.fn(cpu_of(&context), frame, cb.user); });
    context.x[0] = result;
}

void on_exit() {
    static std::atomic_flag done = ATOMIC_FLAG_INIT;
    if (done.test_and_set()) return;
    for (const auto &cb : state().hooks.exit) cb.fn(cb.user);
}

std::string notice() {
    if (!has_notice.load(std::memory_order_acquire)) return {};
    std::lock_guard lock(notice_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (notice_until && now >= *notice_until) {
        notices.pop_front();
        notice_until.reset();
    }
    if (notices.empty()) {
        has_notice.store(false, std::memory_order_release);
        return {};
    }
    if (!notice_until) notice_until = now + NoticeTime;
    return notices.front();
}

// ---- the extensions, from the runtime's side ----------------------------------------------------------------------

bool online() { return state().hooks.online.has_value(); }

std::optional<NxOnlinePlayer> online_player() {
    const auto &provider = state().hooks.online;
    NxOnlinePlayer player{};
    if (!provider || !provider->player(provider->user, &player)) return std::nullopt;
    player.name[sizeof player.name - 1] = 0;
    if (!player.account) player.online = 0;
    return player;
}

std::string online_token() {
    const auto &provider = state().hooks.online;
    std::string token(8192, '\0');
    const size_t size = provider ? provider->id_token(provider->user, token.data(), token.size()) : 0;
    token.resize(size <= token.size() ? size : 0);
    return token;
}

bool online_route(const std::string &host, uint16_t port, std::string &to_host, uint16_t &to_port) {
    const auto &provider = state().hooks.online;
    std::array<char, 256> answer{};
    to_port = 0;
    if (!provider || !provider->route(provider->user, host.c_str(), port, answer.data(), answer.size(), &to_port))
        return false;
    answer.back() = 0;
    to_host = answer.data();
    // A name for getaddrinfo, nothing else.
    return !to_host.empty() && std::all_of(to_host.begin(), to_host.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    });
}

std::vector<uint8_t> online_authority() {
    const auto &provider = state().hooks.online;
    if (!provider || !provider->authority) return {};
    std::vector<uint8_t> der(16384);
    const size_t size = provider->authority(provider->user, der.data(), der.size());
    der.resize(size <= der.size() ? size : 0);
    return der;
}

std::optional<std::vector<NxOnlineFriend>> online_friends() {
    const auto &provider = state().hooks.online;
    if (!provider || !provider->friends) return std::nullopt;
    std::vector<NxOnlineFriend> list(NX_ONLINE_FRIENDS_MAX);
    const int count = provider->friends(provider->user, list.data(), static_cast<int>(list.size()));
    if (count < 0) return std::nullopt;
    list.resize(std::min<size_t>(static_cast<size_t>(count), list.size()));
    for (auto &entry : list) entry.name[sizeof entry.name - 1] = 0;
    return list;
}

fs::path delivery_folder() { return state().hooks.delivery; }

} // namespace pc_aot::plugins
