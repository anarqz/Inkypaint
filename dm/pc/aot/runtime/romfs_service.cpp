// SPDX-License-Identifier: GPL-3.0-or-later
#include "romfs_service.h"
#include "horizon_boot.h"

#define DM_ROMFS_INDEX_ONLY
#include "../../../host/romfs_image.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_set>

namespace pc_aot {
namespace {
constexpr uint64_t InvalidAddress = 0xcc01;
constexpr uint64_t InvalidHandle = 0xe401;
constexpr uint64_t PathNotFound = 0x202;
constexpr uint64_t FsFailure = 0x2a2;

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
uint64_t write_guest(Ctx *context, uint64_t address, T value) {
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
}

struct RomFsService::Image {
    std::ifstream file;
    std::unique_ptr<romfs_img, decltype(&romfs_image_free_index)> index{nullptr, romfs_image_free_index};
    std::unordered_set<std::string> mounts;
    std::unordered_map<uint64_t, uint64_t> files;
    uint64_t next_handle = 0x10;
    const bool trace = std::getenv("DM_FS") != nullptr;

    explicit Image(const std::filesystem::path &path) : file(path, std::ios::binary | std::ios::ate) {
        const std::streamoff size = file.tellg();
        if (size >= 0) index.reset(romfs_image_load_index(size, read_at, &file));
        if (!index) throw std::runtime_error("Invalid or incomplete DMROMFS1 image: " + path.string());
        std::cerr << "Mounted PC RomFS image (" << std::dec << index->n << " entries)\n";
        if (index->damaged)
            std::cerr << "[RED] PC RomFS image contains " << index->damaged << " damaged entries\n";
    }

    int64_t find(std::string_view path) const {
        const auto colon = path.find(':');
        if (colon == path.npos || !mounts.contains(std::string(path.substr(0, colon)))) return -1;
        const auto normalized = normalize_path(path.substr(colon + 1));
        return normalized ? img_find(index.get(), normalized->c_str()) : -1;
    }
};

RomFsService::RomFsService() = default;
RomFsService::~RomFsService() = default;
void RomFsService::set_image(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    if (image_) throw std::logic_error("RomFS is already mounted");
    path_ = std::move(path);
}

RomFsService &RomFsService::from(Ctx *context) {
    return static_cast<HorizonBoot *>(context->rt)->romfs;
}

GuestFn RomFsService::override_for(std::string_view name) {
    const struct { std::string_view name; GuestFn function; } overrides[] = {
        {"_ZN2nn2fs22QueryMountRomCacheSizeEPm", query_cache},
        {"_ZN2nn2fs8MountRomEPKcPvm", mount},
        {"_ZN2nn2fs8MountRomEPKc", mount},
        {"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", open},
        {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", read},
        {"_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE", read},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", read_exact},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleElPvmRKNS0_10ReadOptionE", read_exact},
        {"_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", size},
        {"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", entry_type},
        {"_ZN2nn2fs9CloseFileENS0_10FileHandleE", close},
    };
    for (const auto &override : overrides)
        if (override.name == name) return override.function;
    return nullptr;
}

void RomFsService::query_cache(Ctx *context) {
    context->x[0] = write_guest(context, context->x[0], uint64_t(0x1000));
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

void RomFsService::open(Ctx *context) {
    const auto path = guest_string(context, context->x[1], 0x301);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    auto *image = service.image_.get();
    if (!path) { context->x[0] = InvalidAddress; return; }
    if (!image) { context->x[0] = PathNotFound; return; }
    if (static_cast<uint32_t>(context->x[2]) != 1) { context->x[0] = FsFailure; return; }
    const auto entry = image->find(*path);
    if (entry < 0 || !image->index->e[entry].type) { context->x[0] = PathNotFound; return; }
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
    std::lock_guard lock(service.mutex_);
    auto *image = service.image_.get();
    if (!image) { context->x[0] = InvalidHandle; return; }
    const auto file = image->files.find(args[0]);
    if (file == image->files.end()) { context->x[0] = InvalidHandle; return; }
    const auto &entry = image->index->e[file->second];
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
    if (count && !read_at(&image->file, output.data(), count, entry.a + offset)) {
        context->x[0] = FsFailure;
        return;
    }
    if (image->trace) std::cerr << "PC RomFS read " << count << " bytes from handle " << args[0] << '\n';
    if (!exact) std::memcpy(output_size.data(), &count, sizeof count);
    context->x[0] = exact && count != requested ? FsFailure : 0;
}

void RomFsService::size(Ctx *context) {
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    auto *image = service.image_.get();
    if (!image) { context->x[0] = InvalidHandle; return; }
    const auto file = image->files.find(context->x[1]);
    context->x[0] = file == image->files.end() ? InvalidHandle :
                    write_guest(context, context->x[0], image->index->e[file->second].b);
}

void RomFsService::entry_type(Ctx *context) {
    const auto path = guest_string(context, context->x[1], 0x301);
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    auto *image = service.image_.get();
    if (!path) { context->x[0] = InvalidAddress; return; }
    if (!image) { context->x[0] = PathNotFound; return; }
    const auto entry = image->find(*path);
    context->x[0] = entry < 0 ? PathNotFound :
                    write_guest(context, context->x[0], uint32_t(image->index->e[entry].type));
}

void RomFsService::close(Ctx *context) {
    auto &service = from(context);
    std::lock_guard lock(service.mutex_);
    if (service.image_) service.image_->files.erase(context->x[0]);
}

} // namespace pc_aot
