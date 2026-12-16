// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pc_aot {

class RomFsService {
public:
    RomFsService();
    ~RomFsService();

    void set_image(std::filesystem::path path);
    void set_save_dir(std::filesystem::path path);
    // The save root (DM_SAVE): save/, cache/, album/ and sdmc/ are in it.
    std::filesystem::path save_root() const { return default_save_root(); }
    void set_mods(std::filesystem::path mods_dir, std::string mods_off = {});
    void set_aoc_dir(std::filesystem::path aoc_dir);
    int aoc_count() const;
    std::vector<int> aoc_indices() const;
    static GuestFn override_for(std::string_view name);

private:
    struct Image;
    struct HostMount {
        std::filesystem::path root;
        bool read_only = false;
    };
    struct HostReader;
    struct HostFile {
        std::filesystem::path path;
        uint32_t mode = 1;
        // Read-only files keep one OS handle and read by position, outside the service lock.
        std::shared_ptr<HostReader> reader;
        bool read_only = false;
    };
    struct OpenDir {
        struct Entry {
            std::string name;
            int8_t type = 0; // 0=dir, 1=file
            int64_t size = 0;
        };
        std::vector<Entry> entries;
        size_t cursor = 0;
    };

    mutable std::mutex mutex_;
    std::filesystem::path path_;
    std::filesystem::path save_dir_;
    std::filesystem::path aoc_dir_;
    std::vector<int> aoc_indices_;
    std::unordered_map<int, std::filesystem::path> aoc_sources_;
    std::unordered_map<int, std::shared_ptr<Image>> aoc_images_;
    std::unordered_map<std::string, std::shared_ptr<Image>> aoc_image_mounts_;
    struct AocFile {
        std::shared_ptr<Image> image;
        uint64_t entry = 0;
    };
    std::unordered_map<uint64_t, AocFile> aoc_files_;
    std::vector<std::filesystem::path> romfs_layers_;
    std::vector<std::filesystem::path> sdmc_layers_;
    std::unordered_set<std::string> sdmc_mounts_;
    std::unique_ptr<Image> image_;
    std::unordered_map<std::string, HostMount> host_mounts_;
    std::unordered_map<uint64_t, HostFile> host_files_;
    std::unordered_map<uint64_t, OpenDir> open_dirs_;
    uint64_t next_host_handle_ = 0x10000010ull;
    uint64_t next_dir_handle_ = 0x20000010ull;
    uint64_t next_aoc_handle_ = 0x30000010ull;

    std::filesystem::path resolve_host(std::string_view path, bool *read_only = nullptr) const;
    std::filesystem::path resolve_romfs_mod(std::string_view path, bool *is_romfs_mount = nullptr) const;
    std::filesystem::path resolve_sdmc_mod(std::string_view path, bool *is_sdmc_mount = nullptr,
                                           bool *from_overlay = nullptr) const;
    std::filesystem::path resolve_sdmc_overlay(std::string_view path, bool *is_sdmc_mount = nullptr) const;
    std::filesystem::path default_save_root() const;

    static RomFsService &from(Ctx *context);
    static void query_cache(Ctx *context);
    static void mount(Ctx *context);
    static void mount_save(Ctx *context);
    static void mount_save_ro(Ctx *context);
    static void is_save_existing(Ctx *context);
    static void mount_cache(Ctx *context);
    static void mount_image_dir(Ctx *context);
    static void mount_aoc(Ctx *context);
    static void mount_sdmc(Ctx *context);
    static void query_aoc_cache(Ctx *context);
    static void unmount(Ctx *context);
    static void is_mounted(Ctx *context);
    static void commit(Ctx *context);
    static void open(Ctx *context);
    static void read(Ctx *context);
    static void read_exact(Ctx *context);
    static void write(Ctx *context);
    static void flush(Ctx *context);
    static void size(Ctx *context);
    static void set_size(Ctx *context);
    static void create_file(Ctx *context);
    static void delete_file(Ctx *context);
    static void rename_file(Ctx *context);
    static void create_dir(Ctx *context);
    static void delete_dir_rec(Ctx *context);
    static void open_dir(Ctx *context);
    static void read_dir(Ctx *context);
    static void dir_count(Ctx *context);
    static void close_dir(Ctx *context);
    static void entry_type(Ctx *context);
    static void close(Ctx *context);
    static void noop(Ctx *context);
    static void read_file(Ctx *context, bool exact);
};

} // namespace pc_aot
