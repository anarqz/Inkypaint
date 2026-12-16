// SPDX-License-Identifier: GPL-3.0-or-later
#include "romfs_service.h"
#include "horizon_boot.h"

#define DM_ROMFS_INDEX_ONLY
#include "../../../host/romfs_image.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_set>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pc_aot {
namespace {
constexpr uint64_t InvalidAddress = 0xcc01;
constexpr uint64_t InvalidHandle = 0xe401;
constexpr uint64_t PathNotFound = 0x202;
constexpr uint64_t PathAlreadyExists = 0x402;
constexpr uint64_t FsFailure = 0x2a2;
constexpr uint64_t TargetNotFound = 0x7d402;

struct GuestDirectoryEntry {
    char name[0x301];
    uint8_t pad0[3];
    int8_t type; // 0 = dir, 1 = file
    uint8_t pad1[3];
    int64_t size;
};
static_assert(sizeof(GuestDirectoryEntry) == 0x310);

int read_at(void *context, void *buffer, size_t size, uint64_t offset) {
    auto &file = *static_cast<std::ifstream *>(context);
    if (offset > uint64_t(std::numeric_limits<std::streamoff>::max()) ||
        size > size_t(std::numeric_limits<std::streamsize>::max())) return 0;
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    return !!file.read(static_cast<char *>(buffer), static_cast<std::streamsize>(size));
}

GuestArena &arena(Ctx *context) {
    return static_cast<HorizonBoot *>(context->rt)->arena;
}

std::optional<std::string_view> guest_string(Ctx *context, uint64_t address, size_t limit) {
    const auto bytes = arena(context).readable_prefix(address, limit);
    if (bytes.empty()) return {};
    const auto *begin = reinterpret_cast<const char *>(bytes.data());
    const auto *end = static_cast<const char *>(std::memchr(begin, 0, bytes.size()));
    if (!end) return {};
    return std::string_view(begin, static_cast<size_t>(end - begin));
}

template<class T>
uint64_t write_guest_val(Ctx *context, uint64_t address, T value) {
    auto output = arena(context).writable(address, sizeof value);
    if (output.empty()) return InvalidAddress;
    std::memcpy(output.data(), &value, sizeof value);
    return 0;
}

std::optional<std::string> normalize_path(std::string_view rest) {
    if (rest.empty() || (rest.front() != '/' && rest.front() != '\\')) return {};
    std::string path;
    while (!rest.empty()) {
        const auto split = rest.find_first_of("/\\");
        const auto component = rest.substr(0, split);
        if (component == "..") {
            if (path.empty()) return {};
            path.resize(path.find_last_of('/'));
        } else if (!component.empty() && component != ".") {
            path.push_back('/');
            path.append(component);
        }
        if (split == rest.npos) break;
        rest.remove_prefix(split + 1);
    }
    return path;
}
} // namespace

struct RomFsService::Image {
    std::ifstream file;
    std::mutex file_mutex;
    uint64_t size = 0;
#ifdef _WIN32
    struct UnmapView {
        void operator()(const uint8_t *data) const { UnmapViewOfFile(data); }
    };
    std::unique_ptr<const uint8_t, UnmapView> mapped;
#elif defined(__linux__)
    struct ImageFd {
        int value = -1;
        ~ImageFd() { if (value >= 0) ::close(value); }
    } fd;
#endif
    std::unique_ptr<romfs_img, decltype(&romfs_image_free_index)> index{nullptr, romfs_image_free_index};
    std::unordered_set<std::string> mounts;
    std::unordered_map<uint64_t, uint64_t> files;
    uint64_t next_handle = 0x10;
    const bool trace = std::getenv("DM_FS") != nullptr;

    explicit Image(const std::filesystem::path &path) {
#ifdef _WIN32
        // A read-only view uses the OS file cache on demand. Loader threads
        // can copy separate parts of the image without sharing a file cursor.
        const HANDLE image = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (image != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER length{};
            if (GetFileSizeEx(image, &length) && length.QuadPart > 0 && uint64_t(length.QuadPart) <= SIZE_MAX) {
                if (const HANDLE mapping = CreateFileMappingW(image, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
                    mapped.reset(static_cast<const uint8_t *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)));
                    CloseHandle(mapping);
                    if (mapped) size = static_cast<uint64_t>(length.QuadPart);
                }
            }
            CloseHandle(image);
        }
#elif defined(__linux__)
        fd.value = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat info{};
        if (fd.value >= 0 && ::fstat(fd.value, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0)
            size = static_cast<uint64_t>(info.st_size);
        else if (fd.value >= 0) {
            ::close(fd.value);
            fd.value = -1;
        }
#endif
        if (!size) {
            file.open(path, std::ios::binary | std::ios::ate);
            const std::streamoff length = file.tellg();
            if (length > 0) size = static_cast<uint64_t>(length);
        }
        if (size) index.reset(romfs_image_load_index(size, [](void *source, void *buf, size_t count, uint64_t off) {
            return int(static_cast<Image *>(source)->read(buf, count, off));
        }, this));
        if (!index) throw std::runtime_error("Invalid or incomplete DMROMFS1 image: " + path.string());
        std::cerr << "Mounted PC RomFS image (" << std::dec << index->n << " entries"
#ifdef _WIN32
                  << (mapped ? ", mapped reads" : ", stream reads")
#elif defined(__linux__)
                  << (fd.value >= 0 ? ", positional reads" : ", stream reads")
#endif
                  << ")\n";
        if (index->damaged)
            std::cerr << "[RED] PC RomFS image " << path.string() << ": damaged files " << index->damaged
                      << ": they failed the NCA's hash check when it was extracted (a damaged NSP, --allow-damaged); a crash or a wrong picture may come from their bytes\n";
    }

    bool read(void *buffer, size_t count, uint64_t offset) {
        if (offset > size || count > size - offset) return false;
        if (!count) return true;
#ifdef _WIN32
        if (mapped) {
            std::memcpy(buffer, mapped.get() + offset, count);
            return true;
        }
#elif defined(__linux__)
        if (fd.value >= 0) {
            // Loader threads read independently and the kernel copies straight into guest memory.
            auto *out = static_cast<uint8_t *>(buffer);
            while (count) {
                const auto read_size = std::min(count, static_cast<size_t>(SSIZE_MAX));
                const ssize_t got = ::pread(fd.value, out, read_size, static_cast<off_t>(offset));
                if (got < 0 && errno == EINTR) continue;
                if (got <= 0) return false;
                offset += got;
                out += got;
                count -= static_cast<size_t>(got);
            }
            return true;
        }
#endif
        std::lock_guard lock(file_mutex);
        return read_at(&file, buffer, count, offset);
    }

    int64_t find(std::string_view path) const {
        const auto colon = path.find(':');
        if (colon == path.npos || !mounts.contains(std::string(path.substr(0, colon)))) return -1;
        const auto normalized = normalize_path(path.substr(colon + 1));
        return normalized ? img_find(index.get(), normalized->c_str()) : -1;
    }
};

// One open handle to a host file (a RomFS mod file, a save opened for reading). Reads are
// positional, so threads read it at once without a shared cursor and without the service lock.
struct RomFsService::HostReader {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit HostReader(const std::filesystem::path &path) {
        handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    ~HostReader() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    bool valid() const { return handle != INVALID_HANDLE_VALUE; }
    std::optional<uint64_t> size() const {
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(handle, &length) || length.QuadPart < 0) return std::nullopt;
        return static_cast<uint64_t>(length.QuadPart);
    }
    bool read(uint8_t *out, uint64_t count, uint64_t offset) const {
        while (count) {
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(offset);
            at.OffsetHigh = static_cast<DWORD>(offset >> 32);
            const DWORD want = static_cast<DWORD>(std::min<uint64_t>(count, 1u << 30));
            DWORD got = 0;
            if (!ReadFile(handle, out, want, &got, &at) || got == 0) return false;
            out += got;
            offset += got;
            count -= got;
        }
        return true;
    }
#else
    int fd = -1;
    explicit HostReader(const std::filesystem::path &path) { fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC); }
    ~HostReader() { if (fd >= 0) ::close(fd); }
    bool valid() const { return fd >= 0; }
    std::optional<uint64_t> size() const {
        struct stat info{};
        if (::fstat(fd, &info) != 0 || info.st_size < 0) return std::nullopt;
        return static_cast<uint64_t>(info.st_size);
    }
    bool read(uint8_t *out, uint64_t count, uint64_t offset) const {
        while (count) {
            const auto want = static_cast<size_t>(std::min<uint64_t>(count, SSIZE_MAX));
            const ssize_t got = ::pread(fd, out, want, static_cast<off_t>(offset));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return false;
            out += got;
            offset += static_cast<uint64_t>(got);
            count -= static_cast<uint64_t>(got);
        }
        return true;
    }
#endif
};

RomFsService::RomFsService() = default;
RomFsService::~RomFsService() = default;

void RomFsService::set_image(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    if (image_) throw std::logic_error("RomFS is already mounted");
    path_ = std::move(path);
}

void RomFsService::set_save_dir(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    save_dir_ = std::move(path);
}

void RomFsService::set_aoc_dir(std::filesystem::path aoc_dir) {
    std::lock_guard lock(mutex_);
    aoc_dir_ = std::move(aoc_dir);
    aoc_sources_.clear();
    aoc_indices_.clear();
    aoc_image_mounts_.clear();
    if (aoc_dir_.empty()) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(aoc_dir_, ec)) return;

    auto parse_idx = [](const std::string &s) -> int {
        if (s.empty()) return -1;
        for (char ch : s) {
            if (ch < '0' || ch > '9') return -1;
        }
        try {
            const long v = std::stol(s);
            return (v > 0 && v <= 2000) ? static_cast<int>(v) : -1;
        } catch (...) {
            return -1;
        }
    };

    for (const auto &entry : std::filesystem::directory_iterator(aoc_dir_, ec)) {
        const std::string fname = entry.path().filename().string();
        if (entry.is_regular_file(ec) && fname.size() > 4 && fname.ends_with(".img")) {
            const int idx = parse_idx(fname.substr(0, fname.size() - 4));
            if (idx > 0) aoc_sources_[idx] = entry.path();
        } else if (entry.is_directory(ec)) {
            const int idx = parse_idx(fname);
            if (idx > 0 && !aoc_sources_.contains(idx)) aoc_sources_[idx] = entry.path();
        }
    }
    aoc_indices_.reserve(aoc_sources_.size());
    for (const auto &[idx, _] : aoc_sources_) aoc_indices_.push_back(idx);
    std::sort(aoc_indices_.begin(), aoc_indices_.end());
    if (!aoc_indices_.empty()) {
        std::cerr << "[PC AOC] discovered " << aoc_indices_.size() << " add-on content package(s) in "
                  << aoc_dir_ << " (indices:";
        for (int idx : aoc_indices_) std::cerr << ' ' << idx;
        std::cerr << ")\n";
    }
}

int RomFsService::aoc_count() const {
    std::lock_guard lock(mutex_);
    return static_cast<int>(aoc_indices_.size());
}

std::vector<int> RomFsService::aoc_indices() const {
    std::lock_guard lock(mutex_);
    return aoc_indices_;
}

void RomFsService::set_mods(std::filesystem::path mods_dir, std::string mods_off) {
    std::lock_guard lock(mutex_);
    romfs_layers_.clear();
    sdmc_layers_.clear();
    if (mods_dir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec)) return;

    std::unordered_set<std::string> disabled;
    size_t pos = 0;
    while (pos <= mods_off.size()) {
        const size_t sep = mods_off.find('/', pos);
        const std::string item = mods_off.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos);
        if (!item.empty()) disabled.insert(item);
        if (sep == std::string::npos) break;
        pos = sep + 1;
    }

    std::vector<std::string> names;
    for (const auto &entry : std::filesystem::directory_iterator(mods_dir, ec)) {
        if (entry.is_symlink(ec) || !entry.is_directory(ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        if (disabled.contains(name)) continue;
        names.push_back(name);
    }
    std::sort(names.begin(), names.end());

    std::vector<std::string> romfs_names;
    std::vector<std::string> sdmc_names;
    for (const auto &name : names) {
        const auto mod_root = mods_dir / name;
        const auto romfs_dir = mod_root / "romfs";
        if (!std::filesystem::is_symlink(romfs_dir, ec) && std::filesystem::is_directory(romfs_dir, ec)) {
            romfs_layers_.push_back(romfs_dir);
            romfs_names.push_back(name);
        }
        const auto sdmc_dir = mod_root / "sdmc";
        if (!std::filesystem::is_symlink(sdmc_dir, ec) && std::filesystem::is_directory(sdmc_dir, ec)) {
            sdmc_layers_.push_back(sdmc_dir);
            sdmc_names.push_back(name);
        }
    }
    if (!romfs_names.empty()) {
        std::cerr << "[PC Mods] layered " << romfs_names.size() << " RomFS mod(s):";
        for (const auto &n : romfs_names) std::cerr << ' ' << n;
        std::cerr << '\n';
    }
    if (!sdmc_names.empty()) {
        std::cerr << "[PC Mods] layered " << sdmc_names.size() << " SDMC mod(s):";
        for (const auto &n : sdmc_names) std::cerr << ' ' << n;
        std::cerr << '\n';
    }
}

std::filesystem::path RomFsService::resolve_romfs_mod(std::string_view path, bool *is_romfs_mount) const {
    if (is_romfs_mount) *is_romfs_mount = false;
    if (!image_) return {};
    const auto colon = path.find(':');
    if (colon == path.npos) return {};
    if (!image_->mounts.contains(std::string(path.substr(0, colon)))) return {};
    if (is_romfs_mount) *is_romfs_mount = true;
    if (romfs_layers_.empty()) return {};
    const auto normalized = normalize_path(path.substr(colon + 1));
    if (!normalized) return {};
    std::error_code ec;
    for (auto it = romfs_layers_.rbegin(); it != romfs_layers_.rend(); ++it) {
        const auto cand = normalized->empty() ? *it : (*it / normalized->substr(1));
        if (std::filesystem::exists(cand, ec)) return cand;
    }
    return {};
}

std::filesystem::path RomFsService::resolve_sdmc_overlay(std::string_view path, bool *is_sdmc_mount) const {
    if (is_sdmc_mount) *is_sdmc_mount = false;
    const auto colon = path.find(':');
    if (colon == path.npos) return {};
    if (!sdmc_mounts_.contains(std::string(path.substr(0, colon)))) return {};
    if (is_sdmc_mount) *is_sdmc_mount = true;
    const auto normalized = normalize_path(path.substr(colon + 1));
    if (!normalized) return {};
    const auto root = default_save_root() / "sdmc";
    return normalized->empty() ? root : (root / normalized->substr(1));
}

std::filesystem::path RomFsService::resolve_sdmc_mod(std::string_view path, bool *is_sdmc_mount,
                                                     bool *from_overlay) const {
    if (is_sdmc_mount) *is_sdmc_mount = false;
    if (from_overlay) *from_overlay = false;
    const auto colon = path.find(':');
    if (colon == path.npos) return {};
    if (!sdmc_mounts_.contains(std::string(path.substr(0, colon)))) return {};
    if (is_sdmc_mount) *is_sdmc_mount = true;
    const auto normalized = normalize_path(path.substr(colon + 1));
    if (!normalized) return {};
    std::error_code ec;
    // Check writable SDMC overlay first so mod-saved configs override bundled defaults.
    const auto overlay_root = default_save_root() / "sdmc";
    const auto overlay_cand = normalized->empty() ? overlay_root : (overlay_root / normalized->substr(1));
    if (std::filesystem::exists(overlay_cand, ec)) {
        if (from_overlay) *from_overlay = true;
        return overlay_cand;
    }
    for (auto it = sdmc_layers_.rbegin(); it != sdmc_layers_.rend(); ++it) {
        const auto cand = normalized->empty() ? *it : (*it / normalized->substr(1));
        if (std::filesystem::exists(cand, ec)) return cand;
    }
    return {};
}

std::filesystem::path RomFsService::default_save_root() const {
    if (!save_dir_.empty()) return save_dir_;
    if (const char *env = std::getenv("DM_SAVE"); env && *env) return std::filesystem::path(env);
    if (const char *env = std::getenv("DM_SAVE_DIR"); env && *env) return std::filesystem::path(env);
    return std::filesystem::temp_directory_path() / "inkypaint-pc-save";
}

std::filesystem::path RomFsService::resolve_host(std::string_view path, bool *read_only) const {
    const auto colon = path.find(':');
    if (colon == path.npos) return {};
    const auto it = host_mounts_.find(std::string(path.substr(0, colon)));
    if (it == host_mounts_.end()) return {};
    const auto normalized = normalize_path(path.substr(colon + 1));
    if (!normalized) return {};
    if (read_only) *read_only = it->second.read_only;
    if (normalized->empty()) return it->second.root;
    return it->second.root / normalized->substr(1);
}

RomFsService &RomFsService::from(Ctx *context) {
    return static_cast<HorizonBoot *>(context->rt)->romfs;
}

GuestFn RomFsService::override_for(std::string_view name) {
    const struct { std::string_view name; GuestFn function; } overrides[] = {
        {"_ZN2nn2fs22QueryMountRomCacheSizeEPm", query_cache},
        {"_ZN2nn2fs8MountRomEPKcPvm", mount},
        {"_ZN2nn2fs8MountRomEPKc", mount},
        {"_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", mount_save},
        {"_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE", mount_save_ro},
        {"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE", is_save_existing},
        {"_ZN2nn2fs17MountCacheStorageEPKc", mount_cache},
        {"_ZN2nn2fs19MountImageDirectoryEPKcNS0_16ImageDirectoryIdE", mount_image_dir},
        {"_ZN2nn2fs17MountAddOnContentEPKciPvm", mount_aoc},
        {"_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", query_aoc_cache},
        {"_ZN2nn2fs11MountSdCardEPKc", mount_sdmc},
        {"_ZN2nn2fs19MountSdCardForDebugEPKc", mount_sdmc},
        {"_ZN2nn2fs7UnmountEPKc", unmount},
        {"_ZN2nn2fs9IsMountedEPKc", is_mounted},
        {"_ZN2nn2fs6CommitEPKc", commit},
        {"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", open},
        {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", read},
        {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE", read},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", read_exact},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvmRKNS0_10ReadOptionE", read_exact},
        {"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", write},
        {"_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvm", write},
        {"_ZN2nn2fs9FlushFileENS0_10FileHandleE", flush},
        {"_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", size},
        {"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", set_size},
        {"_ZN2nn2fs10CreateFileEPKcl", create_file},
        {"_ZN2nn2fs10DeleteFileEPKc", delete_file},
        {"_ZN2nn2fs10RenameFileEPKcS2_", rename_file},
        {"_ZN2nn2fs15CreateDirectoryEPKc", create_dir},
        {"_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc", delete_dir_rec},
        {"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", open_dir},
        {"_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", read_dir},
        {"_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", dir_count},
        {"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", close_dir},
        {"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", entry_type},
        {"_ZN2nn2fs9CloseFileENS0_10FileHandleE", close},
        {"_ZN2nn2fs25EnableGlobalFileDataCacheEPvm", noop},
        {"_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE", noop},
    };
    for (const auto &override : overrides)
        if (override.name == name) return override.function;
    return nullptr;
}

void RomFsService::noop(Ctx *) {}

void RomFsService::query_cache(Ctx *context) {
    context->x[0] = write_guest_val(context, context->x[0], uint64_t(0x1000));
}

void RomFsService::query_aoc_cache(Ctx *context) {
    const int index = static_cast<int>(context->x[1]);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (!service.aoc_sources_.contains(index)) {
        context->x[0] = TargetNotFound;
        return;
    }
    context->x[0] = write_guest_val(context, context->x[0], uint64_t(0x1000));
}

void RomFsService::mount(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name) { context->x[0] = InvalidAddress; return; }
    if (name->empty() || name->find_first_of(":/\\") != name->npos) {
        context->x[0] = FsFailure;
        return;
    }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (service.path_.empty())
        throw std::runtime_error("MountRom requires DM_ROMFS to name a prepared Inkypaint RomFS.img");
    if (!service.image_) service.image_ = std::make_unique<Image>(service.path_);
    service.image_->mounts.emplace(*name);
    context->x[0] = 0;
}

void RomFsService::mount_save(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name || name->empty()) { context->x[0] = FsFailure; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto root = service.default_save_root() / "save";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    service.host_mounts_.insert_or_assign(std::string(*name), HostMount{root, false});
    std::cerr << "Mounted PC SaveData '" << *name << "' at " << root << '\n';
    context->x[0] = 0;
}

void RomFsService::mount_save_ro(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    const uint64_t app_id = context->x[1];
    auto &host = *static_cast<HorizonBoot *>(context->rt);
    if (!name || name->empty()) { context->x[0] = FsFailure; return; }
    if (host.program_id && app_id != host.program_id) {
        context->x[0] = TargetNotFound;
        return;
    }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto root = service.default_save_root() / "save";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    service.host_mounts_.insert_or_assign(std::string(*name), HostMount{root, true});
    context->x[0] = 0;
}

void RomFsService::is_save_existing(Ctx *context) {
    const uint64_t app_id = context->x[0];
    auto &host = *static_cast<HorizonBoot *>(context->rt);
    context->x[0] = (!host.program_id || app_id == host.program_id) ? 1u : 0u;
}

void RomFsService::mount_cache(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name || name->empty()) { context->x[0] = FsFailure; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto root = service.default_save_root() / "cache";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    service.host_mounts_.insert_or_assign(std::string(*name), HostMount{root, false});
    context->x[0] = 0;
}

void RomFsService::mount_image_dir(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name || name->empty()) { context->x[0] = FsFailure; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto root = service.default_save_root() / "album";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    service.host_mounts_.insert_or_assign(std::string(*name), HostMount{root, false});
    context->x[0] = 0;
}

void RomFsService::mount_aoc(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    const int index = static_cast<int>(context->x[1]);
    if (!name || name->empty() || name->find_first_of(":/\\") != name->npos) {
        context->x[0] = FsFailure;
        return;
    }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto it = service.aoc_sources_.find(index);
    if (it == service.aoc_sources_.end()) {
        context->x[0] = TargetNotFound;
        return;
    }
    std::error_code ec;
    if (std::filesystem::is_directory(it->second, ec)) {
        service.host_mounts_.insert_or_assign(std::string(*name), HostMount{it->second, true});
        std::cerr << "[PC AOC] mounted dir #" << index << " as '" << *name << "' (" << it->second << ")\n";
        context->x[0] = 0;
        return;
    }
    try {
        auto &cached = service.aoc_images_[index];
        if (!cached) cached = std::make_shared<Image>(it->second);
        cached->mounts.emplace(*name);
        service.aoc_image_mounts_.insert_or_assign(std::string(*name), cached);
        std::cerr << "[PC AOC] mounted image #" << index << " as '" << *name << "' (" << it->second << ")\n";
        context->x[0] = 0;
    } catch (const std::exception &e) {
        std::cerr << "[RED] PC AOC mount #" << index << " failed: " << e.what() << '\n';
        context->x[0] = FsFailure;
    }
}

void RomFsService::mount_sdmc(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name || name->empty()) { context->x[0] = FsFailure; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    service.sdmc_mounts_.emplace(*name);
    context->x[0] = 0;
}

void RomFsService::unmount(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    if (!name) { context->x[0] = InvalidAddress; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const std::string key(*name);
    service.host_mounts_.erase(key);
    service.sdmc_mounts_.erase(key);
    if (const auto ait = service.aoc_image_mounts_.find(key); ait != service.aoc_image_mounts_.end()) {
        if (ait->second) ait->second->mounts.erase(key);
        service.aoc_image_mounts_.erase(ait);
    }
    if (service.image_) service.image_->mounts.erase(key);
    context->x[0] = 0;
}

void RomFsService::is_mounted(Ctx *context) {
    const auto name = guest_string(context, context->x[0], 32);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool found = false;
    if (name) {
        const std::string key(*name);
        found = service.host_mounts_.count(key) != 0 ||
                service.sdmc_mounts_.count(key) != 0 ||
                service.aoc_image_mounts_.count(key) != 0 ||
                (service.image_ && service.image_->mounts.count(key) != 0);
    }
    context->x[0] = found ? 1u : 0u;
}

void RomFsService::commit(Ctx *context) {
    context->x[0] = 0;
}

// A file written as read by nx_extract --allow-damaged is named once, at its first open, as dm/host/hle_fs.c does: the log then says which damaged file the game reached before a crash
static void report_damaged(img_ent &ent, std::string_view path) {
    if (!(ent.flags & IMG_ENT_DAMAGED)) return;
    if (__atomic_fetch_or(&ent.flags, IMG_ENT_REPORTED, __ATOMIC_RELAXED) & IMG_ENT_REPORTED) return;
    std::cerr << "[RED] PC RomFS " << path << " failed the NCA's hash check when it was extracted (a damaged NSP, --allow-damaged); its bytes may be wrong\n";
}

void RomFsService::open(Ctx *context) {
    const auto path = guest_string(context, context->x[1], 0x301);
    const uint32_t mode = static_cast<uint32_t>(context->x[2]);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (!path) { context->x[0] = InvalidAddress; return; }

    bool ro = false;
    std::filesystem::path host_path = service.resolve_host(*path, &ro);
    if (host_path.empty()) {
        bool is_sdmc = false;
        bool from_overlay = false;
        host_path = service.resolve_sdmc_mod(*path, &is_sdmc, &from_overlay);
        if (is_sdmc) {
            if (host_path.empty()) { context->x[0] = PathNotFound; return; }
            if (mode & 6u) { // OpenMode_Write or OpenMode_AllowAppend
                if (!from_overlay) {
                    const auto dst = service.resolve_sdmc_overlay(*path);
                    std::error_code ec;
                    std::filesystem::create_directories(dst.parent_path(), ec);
                    std::filesystem::copy_file(host_path, dst, std::filesystem::copy_options::overwrite_existing, ec);
                    if (ec) { context->x[0] = FsFailure; return; }
                    host_path = dst;
                }
                ro = false;
            } else {
                ro = true;
            }
        }
    }
    if (host_path.empty()) {
        const auto mod_path = service.resolve_romfs_mod(*path);
        if (!mod_path.empty()) {
            if (mode != 1) { context->x[0] = FsFailure; return; }
            host_path = mod_path;
            ro = true;
        }
    }
    if (!host_path.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(host_path, ec)) {
            context->x[0] = PathNotFound;
            return;
        }
        const uint64_t handle = service.next_host_handle_;
        auto out = arena(context).writable(context->x[0], sizeof handle);
        if (out.empty()) { context->x[0] = InvalidAddress; return; }
        HostFile file{host_path, mode, {}, ro};
        if (ro) {
            auto reader = std::make_shared<HostReader>(host_path);
            if (reader->valid()) file.reader = std::move(reader);
        }
        service.host_files_.emplace(handle, std::move(file));
        service.next_host_handle_ += 16;
        std::memcpy(out.data(), &handle, sizeof handle);
        context->x[0] = 0;
        return;
    }

    if (!service.aoc_image_mounts_.empty()) {
        const auto colon = path->find(':');
        if (colon != path->npos) {
            if (const auto ait = service.aoc_image_mounts_.find(std::string(path->substr(0, colon)));
                ait != service.aoc_image_mounts_.end() && ait->second) {
                if (mode != 1) { context->x[0] = FsFailure; return; }
                const auto entry = ait->second->find(*path);
                if (entry < 0 || !ait->second->index->e[entry].type) { context->x[0] = PathNotFound; return; }
                report_damaged(ait->second->index->e[entry], *path);
                const uint64_t handle = service.next_aoc_handle_;
                auto out = arena(context).writable(context->x[0], sizeof handle);
                if (out.empty()) { context->x[0] = InvalidAddress; return; }
                service.aoc_files_.emplace(handle, AocFile{ait->second, static_cast<uint64_t>(entry)});
                service.next_aoc_handle_ += 16;
                std::memcpy(out.data(), &handle, sizeof handle);
                context->x[0] = 0;
                return;
            }
        }
    }

    auto *image = service.image_.get();
    if (!image) { context->x[0] = PathNotFound; return; }
    if (mode != 1) { context->x[0] = FsFailure; return; }
    const auto entry = image->find(*path);
    if (entry < 0 || !image->index->e[entry].type) { context->x[0] = PathNotFound; return; }
    report_damaged(image->index->e[entry], *path);
    const auto handle = image->next_handle;
    auto out = arena(context).writable(context->x[0], sizeof handle);
    if (out.empty()) { context->x[0] = InvalidAddress; return; }
    image->files.emplace(handle, entry);
    image->next_handle += 16;
    std::memcpy(out.data(), &handle, sizeof handle);
    if (image->trace) std::cerr << "PC RomFS open " << *path << " (handle " << handle << ")\n";
    context->x[0] = 0;
}

void RomFsService::read(Ctx *context) { read_file(context, false); }
void RomFsService::read_exact(Ctx *context) { read_file(context, true); }

void RomFsService::read_file(Ctx *context, bool exact) {
    const auto *args = context->x + (exact ? 0 : 1);
    auto &service = from(context);
    std::unique_lock lock(service.mutex_);

    if (const auto hf = service.host_files_.find(args[0]); hf != service.host_files_.end() && hf->second.reader) {
        const auto reader = hf->second.reader;
        lock.unlock();
        const auto offset = args[1], requested = args[3];
        const auto fsize = reader->size();
        if (offset > INT64_MAX || !fsize) { context->x[0] = FsFailure; return; }
        const uint64_t available = offset < *fsize ? *fsize - offset : 0;
        const uint64_t count = std::min(requested, available);
        auto output_size = exact ? std::span<uint8_t>{} : arena(context).writable(context->x[0], sizeof count);
        auto output = arena(context).writable(args[2], count);
        if ((!exact && output_size.empty()) || (count && output.size() != count)) {
            context->x[0] = InvalidAddress;
            return;
        }
        if (count && !reader->read(output.data(), count, offset)) { context->x[0] = FsFailure; return; }
        if (!exact) std::memcpy(output_size.data(), &count, sizeof count);
        context->x[0] = exact && count != requested ? FsFailure : 0;
        return;
    }

    if (const auto hf = service.host_files_.find(args[0]); hf != service.host_files_.end()) {
        const auto offset = args[1], requested = args[3];
        if (offset > INT64_MAX) { context->x[0] = FsFailure; return; }
        std::ifstream f(hf->second.path, std::ios::binary | std::ios::ate);
        if (!f) { context->x[0] = FsFailure; return; }
        const uint64_t fsize = static_cast<uint64_t>(std::max<std::streamoff>(0, f.tellg()));
        const uint64_t available = offset < fsize ? fsize - offset : 0;
        const uint64_t count = std::min(requested, available);
        auto output_size = exact ? std::span<uint8_t>{} : arena(context).writable(context->x[0], sizeof count);
        auto output = arena(context).writable(args[2], count);
        if ((!exact && output_size.empty()) || (count && output.size() != count)) {
            context->x[0] = InvalidAddress;
            return;
        }
        if (count) {
            f.seekg(static_cast<std::streamoff>(offset));
            if (!f.read(reinterpret_cast<char *>(output.data()), static_cast<std::streamsize>(count))) {
                context->x[0] = FsFailure;
                return;
            }
        }
        if (!exact) std::memcpy(output_size.data(), &count, sizeof count);
        context->x[0] = exact && count != requested ? FsFailure : 0;
        return;
    }

    if (const auto af = service.aoc_files_.find(args[0]); af != service.aoc_files_.end()) {
        auto img = af->second.image;
        const auto entry = img->index->e[af->second.entry];
        lock.unlock();
        const auto offset = args[1], requested = args[3];
        if (offset > INT64_MAX) { context->x[0] = FsFailure; return; }
        const uint64_t available = offset < entry.b ? entry.b - offset : 0;
        const uint64_t count = std::min(requested, available);
        auto output_size = exact ? std::span<uint8_t>{} : arena(context).writable(context->x[0], sizeof count);
        auto output = arena(context).writable(args[2], count);
        if ((!exact && output_size.empty()) || (count && output.size() != count)) {
            context->x[0] = InvalidAddress;
            return;
        }
        if (count && !img->read(output.data(), count, entry.a + offset)) {
            context->x[0] = FsFailure;
            return;
        }
        if (!exact) std::memcpy(output_size.data(), &count, sizeof count);
        context->x[0] = exact && count != requested ? FsFailure : 0;
        return;
    }

    auto *image = service.image_.get();
    if (!image) { context->x[0] = InvalidHandle; return; }
    const auto file = image->files.find(args[0]);
    if (file == image->files.end()) { context->x[0] = InvalidHandle; return; }
    const auto &entry = image->index->e[file->second];
    // The image and its index stay alive after a guest handle is closed.
    lock.unlock();
    const auto offset = args[1], requested = args[3];
    if (offset > INT64_MAX) { context->x[0] = FsFailure; return; }
    const uint64_t available = offset < entry.b ? entry.b - offset : 0;
    const uint64_t count = std::min(requested, available);

    auto output_size = exact ? std::span<uint8_t>{} : arena(context).writable(context->x[0], sizeof count);
    auto output = arena(context).writable(args[2], count);
    if ((!exact && output_size.empty()) || (count && output.size() != count)) {
        context->x[0] = InvalidAddress;
        return;
    }
    if (count && !image->read(output.data(), count, entry.a + offset)) {
        context->x[0] = FsFailure;
        return;
    }
    if (image->trace) std::cerr << "PC RomFS read " << count << " bytes from handle " << args[0] << '\n';
    if (!exact) std::memcpy(output_size.data(), &count, sizeof count);
    context->x[0] = exact && count != requested ? FsFailure : 0;
}

void RomFsService::write(Ctx *context) {
    const uint64_t handle = context->x[0];
    const uint64_t offset = context->x[1];
    const uint64_t buf_addr = context->x[2];
    const uint64_t count = context->x[3];
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto hf = service.host_files_.find(handle);
    if (hf == service.host_files_.end() || hf->second.read_only) {
        context->x[0] = FsFailure;
        return;
    }
    const auto bytes = arena(context).readable_prefix(buf_addr, count);
    if (bytes.size() != count) { context->x[0] = InvalidAddress; return; }
    std::fstream f(hf->second.path, std::ios::binary | std::ios::in | std::ios::out);
    if (!f) { context->x[0] = FsFailure; return; }
    f.seekp(static_cast<std::streamoff>(offset));
    if (count) f.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(count));
    f.flush();
    context->x[0] = f.good() ? 0 : FsFailure;
}

void RomFsService::flush(Ctx *context) {
    context->x[0] = 0;
}

void RomFsService::size(Ctx *context) {
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (const auto hf = service.host_files_.find(context->x[1]); hf != service.host_files_.end()) {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(hf->second.path, ec);
        context->x[0] = ec ? FsFailure : write_guest_val(context, context->x[0], static_cast<int64_t>(sz));
        return;
    }
    if (const auto af = service.aoc_files_.find(context->x[1]); af != service.aoc_files_.end()) {
        context->x[0] = write_guest_val(context, context->x[0], af->second.image->index->e[af->second.entry].b);
        return;
    }
    auto *image = service.image_.get();
    if (!image) { context->x[0] = InvalidHandle; return; }
    const auto file = image->files.find(context->x[1]);
    context->x[0] = file == image->files.end() ? InvalidHandle :
                    write_guest_val(context, context->x[0], image->index->e[file->second].b);
}

void RomFsService::set_size(Ctx *context) {
    const uint64_t handle = context->x[0];
    const int64_t new_size = static_cast<int64_t>(context->x[1]);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto hf = service.host_files_.find(handle);
    if (hf == service.host_files_.end() || hf->second.read_only || new_size < 0) {
        context->x[0] = FsFailure;
        return;
    }
    std::error_code ec;
    std::filesystem::resize_file(hf->second.path, static_cast<uintmax_t>(new_size), ec);
    context->x[0] = ec ? FsFailure : 0;
}

void RomFsService::create_file(Ctx *context) {
    const auto path = guest_string(context, context->x[0], 0x301);
    const int64_t sz = static_cast<int64_t>(context->x[1]);
    if (!path || sz < 0) { context->x[0] = FsFailure; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool ro = false;
    auto host_path = service.resolve_host(*path, &ro);
    if (host_path.empty()) host_path = service.resolve_sdmc_overlay(*path);
    if (host_path.empty() || ro) { context->x[0] = FsFailure; return; }
    std::error_code ec;
    if (std::filesystem::exists(host_path, ec)) { context->x[0] = PathAlreadyExists; return; }
    std::filesystem::create_directories(host_path.parent_path(), ec);
    {
        std::ofstream f(host_path, std::ios::binary | std::ios::trunc);
        if (!f) { context->x[0] = FsFailure; return; }
    }
    if (sz > 0) std::filesystem::resize_file(host_path, static_cast<uintmax_t>(sz), ec);
    context->x[0] = ec ? FsFailure : 0;
}

void RomFsService::delete_file(Ctx *context) {
    const auto path = guest_string(context, context->x[0], 0x301);
    if (!path) { context->x[0] = InvalidAddress; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool ro = false;
    auto host_path = service.resolve_host(*path, &ro);
    if (host_path.empty()) host_path = service.resolve_sdmc_overlay(*path);
    if (host_path.empty() || ro) { context->x[0] = FsFailure; return; }
    std::error_code ec;
    const bool removed = std::filesystem::remove(host_path, ec);
    context->x[0] = (!ec && removed) ? 0 : PathNotFound;
}

void RomFsService::rename_file(Ctx *context) {
    const auto src = guest_string(context, context->x[0], 0x301);
    const auto dst = guest_string(context, context->x[1], 0x301);
    if (!src || !dst) { context->x[0] = InvalidAddress; return; }
    const auto src_colon = src->find(':');
    const auto dst_colon = dst->find(':');
    if (src_colon == src->npos || dst_colon == dst->npos ||
        src->substr(0, src_colon) != dst->substr(0, dst_colon)) {
        context->x[0] = FsFailure;
        return;
    }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool src_ro = false, dst_ro = false;
    std::filesystem::path src_path = service.resolve_host(*src, &src_ro);
    std::filesystem::path dst_path = service.resolve_host(*dst, &dst_ro);
    bool copy_only = false;
    if (src_path.empty() && dst_path.empty()) {
        bool is_sdmc = false, from_overlay = false;
        src_path = service.resolve_sdmc_mod(*src, &is_sdmc, &from_overlay);
        if (!is_sdmc) { context->x[0] = FsFailure; return; }
        if (src_path.empty()) { context->x[0] = PathNotFound; return; }
        dst_path = service.resolve_sdmc_overlay(*dst);
        copy_only = !from_overlay;
    } else if (src_path.empty() || dst_path.empty() || src_ro || dst_ro) {
        context->x[0] = FsFailure;
        return;
    }
    if (dst_path.empty()) { context->x[0] = FsFailure; return; }
    std::error_code ec;
    if (!std::filesystem::exists(src_path, ec)) { context->x[0] = PathNotFound; return; }
    if (src_path != dst_path && std::filesystem::exists(dst_path, ec)) {
        context->x[0] = PathAlreadyExists;
        return;
    }
    std::filesystem::create_directories(dst_path.parent_path(), ec);
    if (copy_only) {
        std::filesystem::copy_file(src_path, dst_path, std::filesystem::copy_options::none, ec);
    } else {
        std::filesystem::rename(src_path, dst_path, ec);
    }
    context->x[0] = ec ? FsFailure : 0;
}

void RomFsService::create_dir(Ctx *context) {
    const auto path = guest_string(context, context->x[0], 0x301);
    if (!path) { context->x[0] = InvalidAddress; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool ro = false;
    auto host_path = service.resolve_host(*path, &ro);
    if (host_path.empty()) host_path = service.resolve_sdmc_overlay(*path);
    if (host_path.empty() || ro) { context->x[0] = FsFailure; return; }
    std::error_code ec;
    if (std::filesystem::exists(host_path, ec)) { context->x[0] = PathAlreadyExists; return; }
    std::filesystem::create_directories(host_path, ec);
    context->x[0] = ec ? FsFailure : 0;
}

void RomFsService::delete_dir_rec(Ctx *context) {
    const auto path = guest_string(context, context->x[0], 0x301);
    if (!path) { context->x[0] = InvalidAddress; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    bool ro = false;
    auto host_path = service.resolve_host(*path, &ro);
    if (host_path.empty()) host_path = service.resolve_sdmc_overlay(*path);
    if (host_path.empty() || ro) { context->x[0] = FsFailure; return; }
    std::error_code ec;
    std::filesystem::remove_all(host_path, ec);
    context->x[0] = ec ? FsFailure : 0;
}

void RomFsService::open_dir(Ctx *context) {
    const auto path = guest_string(context, context->x[1], 0x301);
    const uint32_t mode = static_cast<uint32_t>(context->x[2]); // bit 0=dirs, bit 1=files
    if (!path) { context->x[0] = InvalidAddress; return; }
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);

    OpenDir dir{};
    bool found = false;
    const auto host_path = service.resolve_host(*path);
    if (!host_path.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_directory(host_path, ec)) { context->x[0] = PathNotFound; return; }
        found = true;
        for (const auto &it : std::filesystem::directory_iterator(host_path, ec)) {
            const bool is_dir = it.is_directory(ec);
            if (is_dir && !(mode & 1)) continue;
            if (!is_dir && !(mode & 2)) continue;
            OpenDir::Entry e{};
            e.name = it.path().filename().string();
            e.type = is_dir ? 0 : 1;
            e.size = is_dir ? 0 : static_cast<int64_t>(it.file_size(ec));
            dir.entries.push_back(std::move(e));
        }
    } else {
        std::unordered_map<std::string, size_t> seen;
        auto add_entry = [&](OpenDir::Entry e) {
            if (const auto sit = seen.find(e.name); sit != seen.end()) {
                dir.entries[sit->second] = std::move(e);
            } else {
                seen.emplace(e.name, dir.entries.size());
                dir.entries.push_back(std::move(e));
            }
        };
        if (auto *image = service.image_.get()) {
            const auto entry = image->find(*path);
            if (entry >= 0 && image->index->e[entry].type == 0) {
                found = true;
                const auto &parent = image->index->e[entry];
                for (uint64_t k = parent.a; k < parent.a + parent.b && k < image->index->n; ++k) {
                    const auto &child = image->index->e[k];
                    const bool is_dir = child.type == 0;
                    if (is_dir && !(mode & 1)) continue;
                    if (!is_dir && !(mode & 2)) continue;
                    OpenDir::Entry e{};
                    e.name.assign(image->index->names + child.name, child.nlen);
                    e.type = is_dir ? 0 : 1;
                    e.size = is_dir ? 0 : static_cast<int64_t>(child.b);
                    add_entry(std::move(e));
                }
            }
            const auto colon = path->find(':');
            if (colon != path->npos && image->mounts.contains(std::string(path->substr(0, colon)))) {
                const auto normalized = normalize_path(path->substr(colon + 1));
                if (normalized) {
                    std::error_code ec;
                    for (const auto &layer : service.romfs_layers_) {
                        const auto cand = normalized->empty() ? layer : (layer / normalized->substr(1));
                        if (!std::filesystem::is_directory(cand, ec)) continue;
                        found = true;
                        for (const auto &it : std::filesystem::directory_iterator(cand, ec)) {
                            const bool is_dir = it.is_directory(ec);
                            if (is_dir && !(mode & 1)) continue;
                            if (!is_dir && !(mode & 2)) continue;
                            OpenDir::Entry e{};
                            e.name = it.path().filename().string();
                            e.type = is_dir ? 0 : 1;
                            e.size = is_dir ? 0 : static_cast<int64_t>(it.file_size(ec));
                            add_entry(std::move(e));
                        }
                    }
                }
            }
        }
        const auto colon = path->find(':');
        if (colon != path->npos) {
            if (const auto ait = service.aoc_image_mounts_.find(std::string(path->substr(0, colon)));
                ait != service.aoc_image_mounts_.end() && ait->second) {
                const auto entry = ait->second->find(*path);
                if (entry >= 0 && ait->second->index->e[entry].type == 0) {
                    found = true;
                    const auto &parent = ait->second->index->e[entry];
                    for (uint64_t k = parent.a; k < parent.a + parent.b && k < ait->second->index->n; ++k) {
                        const auto &child = ait->second->index->e[k];
                        const bool is_dir = child.type == 0;
                        if (is_dir && !(mode & 1)) continue;
                        if (!is_dir && !(mode & 2)) continue;
                        OpenDir::Entry e{};
                        e.name.assign(ait->second->index->names + child.name, child.nlen);
                        e.type = is_dir ? 0 : 1;
                        e.size = is_dir ? 0 : static_cast<int64_t>(child.b);
                        add_entry(std::move(e));
                    }
                }
            }
        }
        if (colon != path->npos && service.sdmc_mounts_.contains(std::string(path->substr(0, colon)))) {
            const auto normalized = normalize_path(path->substr(colon + 1));
            if (normalized) {
                std::error_code ec;
                for (const auto &layer : service.sdmc_layers_) {
                    const auto cand = normalized->empty() ? layer : (layer / normalized->substr(1));
                    if (!std::filesystem::is_directory(cand, ec)) continue;
                    found = true;
                    for (const auto &it : std::filesystem::directory_iterator(cand, ec)) {
                        const bool is_dir = it.is_directory(ec);
                        if (is_dir && !(mode & 1)) continue;
                        if (!is_dir && !(mode & 2)) continue;
                        OpenDir::Entry e{};
                        e.name = it.path().filename().string();
                        e.type = is_dir ? 0 : 1;
                        e.size = is_dir ? 0 : static_cast<int64_t>(it.file_size(ec));
                        add_entry(std::move(e));
                    }
                }
                const auto overlay_root = service.default_save_root() / "sdmc";
                const auto overlay_cand = normalized->empty() ? overlay_root : (overlay_root / normalized->substr(1));
                if (std::filesystem::is_directory(overlay_cand, ec)) {
                    found = true;
                    for (const auto &it : std::filesystem::directory_iterator(overlay_cand, ec)) {
                        const bool is_dir = it.is_directory(ec);
                        if (is_dir && !(mode & 1)) continue;
                        if (!is_dir && !(mode & 2)) continue;
                        OpenDir::Entry e{};
                        e.name = it.path().filename().string();
                        e.type = is_dir ? 0 : 1;
                        e.size = is_dir ? 0 : static_cast<int64_t>(it.file_size(ec));
                        add_entry(std::move(e));
                    }
                }
            }
        }
    }
    if (!found) { context->x[0] = PathNotFound; return; }
    const uint64_t handle = service.next_dir_handle_;
    service.next_dir_handle_ += 16;
    service.open_dirs_.emplace(handle, std::move(dir));
    context->x[0] = write_guest_val(context, context->x[0], handle);
}

void RomFsService::read_dir(Ctx *context) {
    const uint64_t out_count_addr = context->x[0];
    const uint64_t out_buf_addr = context->x[1];
    const uint64_t handle = context->x[2];
    const int64_t max_entries = static_cast<int64_t>(context->x[3]);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    auto it = service.open_dirs_.find(handle);
    if (it == service.open_dirs_.end()) { context->x[0] = InvalidHandle; return; }
    auto &dir = it->second;
    int64_t written = 0;
    while (written < max_entries && dir.cursor < dir.entries.size()) {
        const auto &src = dir.entries[dir.cursor++];
        GuestDirectoryEntry dst{};
        const size_t n = std::min(src.name.size(), sizeof(dst.name) - 1);
        std::memcpy(dst.name, src.name.data(), n);
        dst.type = src.type;
        dst.size = src.size;
        if (write_guest_val(context, out_buf_addr + static_cast<uint64_t>(written) * sizeof(dst), dst) != 0) {
            context->x[0] = InvalidAddress;
            return;
        }
        ++written;
    }
    context->x[0] = write_guest_val(context, out_count_addr, written);
}

void RomFsService::dir_count(Ctx *context) {
    const uint64_t out_count_addr = context->x[0];
    const uint64_t handle = context->x[1];
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    const auto it = service.open_dirs_.find(handle);
    if (it == service.open_dirs_.end()) { context->x[0] = InvalidHandle; return; }
    context->x[0] = write_guest_val(context, out_count_addr, static_cast<int64_t>(it->second.entries.size()));
}

void RomFsService::close_dir(Ctx *context) {
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    service.open_dirs_.erase(context->x[0]);
}

void RomFsService::entry_type(Ctx *context) {
    const auto path = guest_string(context, context->x[1], 0x301);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (!path) { context->x[0] = InvalidAddress; return; }
    std::filesystem::path host_path = service.resolve_host(*path);
    if (host_path.empty()) {
        bool is_sdmc = false;
        host_path = service.resolve_sdmc_mod(*path, &is_sdmc);
        if (is_sdmc && host_path.empty()) { context->x[0] = PathNotFound; return; }
    }
    if (host_path.empty()) host_path = service.resolve_romfs_mod(*path);
    if (!host_path.empty()) {
        std::error_code ec;
        if (!std::filesystem::exists(host_path, ec)) { context->x[0] = PathNotFound; return; }
        const uint32_t type = std::filesystem::is_directory(host_path, ec) ? 0u : 1u;
        context->x[0] = write_guest_val(context, context->x[0], type);
        return;
    }
    if (!service.aoc_image_mounts_.empty()) {
        const auto colon = path->find(':');
        if (colon != path->npos) {
            if (const auto ait = service.aoc_image_mounts_.find(std::string(path->substr(0, colon)));
                ait != service.aoc_image_mounts_.end() && ait->second) {
                const auto entry = ait->second->find(*path);
                context->x[0] = entry < 0 ? PathNotFound :
                                write_guest_val(context, context->x[0], uint32_t(ait->second->index->e[entry].type));
                return;
            }
        }
    }
    auto *image = service.image_.get();
    if (!image) { context->x[0] = PathNotFound; return; }
    const auto entry = image->find(*path);
    context->x[0] = entry < 0 ? PathNotFound :
                    write_guest_val(context, context->x[0], uint32_t(image->index->e[entry].type));
}

void RomFsService::close(Ctx *context) {
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    service.host_files_.erase(context->x[0]);
    service.aoc_files_.erase(context->x[0]);
    if (service.image_) service.image_->files.erase(context->x[0]);
}

} // namespace pc_aot
