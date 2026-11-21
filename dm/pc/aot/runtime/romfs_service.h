// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string_view>

namespace pc_aot {

class RomFsService {
public:
    RomFsService();
    ~RomFsService();

    void set_image(std::filesystem::path path);
    static GuestFn override_for(std::string_view name);

private:
    struct Image;
    std::mutex mutex_;
    std::filesystem::path path_;
    std::unique_ptr<Image> image_;

    static RomFsService &from(Ctx *context);
    static void query_cache(Ctx *context);
    static void mount(Ctx *context);
    static void open(Ctx *context);
    static void read(Ctx *context);
    static void read_exact(Ctx *context);
    static void size(Ctx *context);
    static void entry_type(Ctx *context);
    static void close(Ctx *context);
    static void read_file(Ctx *context, bool exact);
};

} // namespace pc_aot
