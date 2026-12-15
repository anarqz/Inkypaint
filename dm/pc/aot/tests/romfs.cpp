// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"
#include "kbm_input.h"
#include "sdl3_gamepad.h"

#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <thread>

int main(int argc, char **argv) {
    try {
        if (argc != 2) throw std::runtime_error("Expected a RomFS fixture image");
        pc_aot::GuestArena arena(1ull << 39);
        pc_aot::HorizonBoot horizon{arena};
        pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
        horizon.romfs.set_image(argv[1]);
        Ctx context{};
        context.rt = &horizon;
        pc_aot::initialize_main_thread(arena, context);
        const auto call = [&](std::string_view name, std::initializer_list<uint64_t> arguments) {
            const auto fn = pc_aot::RomFsService::override_for(name);
            if (!fn) throw std::runtime_error("Missing RomFS override");
            std::copy(arguments.begin(), arguments.end(), context.x);
            fn(&context);
            return context.x[0];
        };
        const auto memory = pc_aot::BootStackBase;
        const auto path = memory + 0x20, handle_out = memory + 0x80;
        const auto count_out = memory + 0x90, buffer = memory + 0xa0;
        std::memcpy(hp(memory), "rom", 4);
        constexpr char name[] = "rom:/data\\./test";
        std::memcpy(hp(path), name, sizeof name);
        if (call("_ZN2nn2fs8MountRomEPKcPvm", {memory, 0, 0}))
            throw std::runtime_error("Could not mount fixture RomFS");
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 1}))
            throw std::runtime_error("Could not open fixture entry");
        const uint64_t handle = ld<uint64_t>(handle_out);
        if (!handle || handle % 16) throw std::runtime_error("Invalid RomFS handle");
        if (call("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {count_out, handle}) ||
            ld<uint64_t>(count_out) != 9)
            throw std::runtime_error("Incorrect fixture size");
        if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, handle, 4, buffer, 12}) ||
            ld<uint64_t>(count_out) != 5 || std::memcmp(hp(buffer), "paint", 5))
            throw std::runtime_error("Incorrect bounded read");
        if (!call("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", {handle, 4, buffer, 12}))
            throw std::runtime_error("ReadFileExact accepted a short read");
        if (!call("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", {handle, 0, 0, 4}))
            throw std::runtime_error("ReadFile accepted an unmapped destination");

        const auto read_exact = pc_aot::RomFsService::override_for("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm");
        const auto read_range = [&](uint64_t offset, uint64_t dest, std::string_view expected, bool &ok) {
            auto *out = arena.writable(dest, expected.size()).data();
            Ctx reader{};
            reader.rt = &horizon;
            for (int i = 0; i < 256; ++i) {
                reader.x[0] = handle;
                reader.x[1] = offset;
                reader.x[2] = dest;
                reader.x[3] = expected.size();
                read_exact(&reader);
                if (reader.x[0] || std::memcmp(out, expected.data(), expected.size())) return;
            }
            ok = true;
        };
        bool first_ok = false, second_ok = false;
        std::thread first(read_range, 0, buffer, "inky", std::ref(first_ok));
        std::thread second(read_range, 4, buffer + 16, "paint", std::ref(second_ok));
        first.join();
        second.join();
        if (!first_ok || !second_ok)
            throw std::runtime_error("Concurrent RomFS reads returned incorrect data");

        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {handle});
        if (call("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {count_out, handle}) != 0xe401)
            throw std::runtime_error("Closed RomFS handle remained usable");

        // Verify RomFS + SDMC mod layering and mods_off filtering.
        namespace fs = std::filesystem;
        const auto mods_root = fs::temp_directory_path() / "inkypaint-romfs-mods-test";
        const auto save_root = fs::temp_directory_path() / "inkypaint-romfs-save-test";
        std::error_code ec;
        fs::remove_all(mods_root, ec);
        fs::remove_all(save_root, ec);
        horizon.romfs.set_save_dir(save_root);
        fs::create_directories(mods_root / "01-first/romfs/data");
        fs::create_directories(mods_root / "02-second/romfs/data");
        fs::create_directories(mods_root / "02-second/sdmc/flexlion3");
        fs::create_directories(mods_root / "03-disabled/romfs/data");
        { std::ofstream(mods_root / "01-first/romfs/data/test", std::ios::binary) << "first_mod"; }
        { std::ofstream(mods_root / "02-second/romfs/data/test", std::ios::binary) << "winner_mod"; }
        { std::ofstream(mods_root / "02-second/sdmc/flexlion3/cfg.txt", std::ios::binary) << "sd_ok"; }
        { std::ofstream(mods_root / "03-disabled/romfs/data/test", std::ios::binary) << "disabled!"; }
        horizon.romfs.set_mods(mods_root.string(), "03-disabled");
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 1}))
            throw std::runtime_error("Could not open modded RomFS entry");
        const uint64_t mod_handle = ld<uint64_t>(handle_out);
        if (call("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {count_out, mod_handle}) ||
            ld<uint64_t>(count_out) != 10)
            throw std::runtime_error("Incorrect modded file size");
        if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, mod_handle, 0, buffer, 10}) ||
            ld<uint64_t>(count_out) != 10 || std::memcmp(hp(buffer), "winner_mod", 10))
            throw std::runtime_error("Mod priority or mods_off failed");
        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {mod_handle});

        std::memcpy(hp(memory), "sdmc", 5);
        constexpr char sd_path[] = "sdmc:/flexlion3/cfg.txt";
        std::memcpy(hp(path), sd_path, sizeof sd_path);
        if (call("_ZN2nn2fs11MountSdCardEPKc", {memory}))
            throw std::runtime_error("MountSdCard failed");
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 1}))
            throw std::runtime_error("Could not open SDMC mod entry");
        const uint64_t sd_handle = ld<uint64_t>(handle_out);
        if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, sd_handle, 0, buffer, 5}) ||
            ld<uint64_t>(count_out) != 5 || std::memcmp(hp(buffer), "sd_ok", 5))
            throw std::runtime_error("Incorrect SDMC mod read");
        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {sd_handle});

        // Writable SDMC overlay: copy-on-write over bundled mod file + CreateFile/WriteFile.
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 3}))
            throw std::runtime_error("Could not open SDMC mod file for write");
        const uint64_t sd_rw = ld<uint64_t>(handle_out);
        std::memcpy(hp(buffer), "sd_rw", 5);
        if (call("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvm", {sd_rw, 0, buffer, 5}))
            throw std::runtime_error("WriteFile on SDMC overlay failed");
        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {sd_rw});
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 1}))
            throw std::runtime_error("Could not re-open SDMC overlay file");
        const uint64_t sd_verify = ld<uint64_t>(handle_out);
        std::memset(hp(buffer), 0, 5);
        if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, sd_verify, 0, buffer, 5}) ||
            ld<uint64_t>(count_out) != 5 || std::memcmp(hp(buffer), "sd_rw", 5))
            throw std::runtime_error("SDMC overlay write did not take precedence");
        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {sd_verify});
        // Original bundled mod file must stay untouched.
        {
            std::string orig;
            std::ifstream f(mods_root / "02-second/sdmc/flexlion3/cfg.txt", std::ios::binary);
            std::getline(f, orig);
            if (orig != "sd_ok") throw std::runtime_error("Bundled SDMC mod file was mutated");
        }

        // Verify segmented module mapping and svcMapProcessMemory / svcUnmapProcessMemory (exlaunch RwPages).
        {
            const auto mod_img = mods_root / "segmod.img";
            std::vector<uint8_t> bytes(0x3000, 0x11);
            std::fill(bytes.begin() + 0x1000, bytes.begin() + 0x2000, 0x22);
            std::fill(bytes.begin() + 0x2000, bytes.end(), 0x33);
            {
                std::ofstream out(mod_img, std::ios::binary);
                out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
            constexpr uint64_t mod_base = 0x200000;
            constexpr uint64_t alias_base = 0x400000;
            arena.map_image(mod_base, 0x3000, mod_img, 0x1000, 0x2000);
            const auto r_text = arena.query(mod_base);
            const auto r_ro = arena.query(mod_base + 0x1000);
            const auto r_data = arena.query(mod_base + 0x2000);
            if (r_text.state != pc_aot::GuestArena::State::Code || r_text.permission != 5 || r_text.size != 0x1000 ||
                r_ro.state != pc_aot::GuestArena::State::Code || r_ro.permission != 1 || r_ro.size != 0x1000 ||
                r_data.state != pc_aot::GuestArena::State::CodeData || r_data.permission != 3 || r_data.size != 0x1000)
                throw std::runtime_error("Segmented module QueryMemory state/permissions mismatch");
            if (arena.readable_prefix(mod_base, 0x3000).size() != 0x3000)
                throw std::runtime_error("readable_prefix failed to span contiguous module segments");
            if (!arena.map_process_memory(alias_base, mod_base, 0x2000))
                throw std::runtime_error("map_process_memory failed");
            if (std::memcmp(hp(mod_base), hp(alias_base), 0x2000) != 0)
                throw std::runtime_error("map_process_memory contents differ from source");
            st<uint32_t>(alias_base + 0x1004, 0xdeadbeefu);
            if (!arena.unmap_process_memory(alias_base, mod_base, 0x2000))
                throw std::runtime_error("unmap_process_memory failed");
            if (ld<uint32_t>(mod_base + 0x1004) != 0xdeadbeefu)
                throw std::runtime_error("map_process_memory write did not persist to source module");

            // Regression test: multi-module map_process_memory must NOT match an earlier smaller module
            // (previously `backing.size - (source - backing.address)` underflowed on rtld + main).
            const auto rtld_img = mods_root / "rtld_small.img";
            const auto main_img = mods_root / "main_large.img";
            {
                std::vector<uint8_t> small_bytes(0x6000, 0xaa);
                std::ofstream out(rtld_img, std::ios::binary);
                out.write(reinterpret_cast<const char *>(small_bytes.data()), static_cast<std::streamsize>(small_bytes.size()));
            }
            {
                std::vector<uint8_t> big_bytes(0x40000);
                for (size_t i = 0; i < big_bytes.size(); ++i) big_bytes[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xffu);
                std::ofstream out(main_img, std::ios::binary);
                out.write(reinterpret_cast<const char *>(big_bytes.data()), static_cast<std::streamsize>(big_bytes.size()));
            }
            constexpr uint64_t rtld_base = 0x8000000;
            constexpr uint64_t main_base = 0x8200000;
            constexpr uint64_t main_alias = 0x10167000;
            arena.map_image(rtld_base, 0x6000, rtld_img, 0x2000, 0x4000);
            arena.map_image(main_base, 0x40000, main_img, 0x20000, 0x30000);
            if (!arena.map_process_memory(main_alias, main_base, 0x40000))
                throw std::runtime_error("Multi-module map_process_memory failed on second module");
            if (std::memcmp(hp(main_base), hp(main_alias), 0x40000) != 0)
                throw std::runtime_error("Multi-module map_process_memory mapped wrong backing");
            st<uint32_t>(main_alias + 0x28000, 0x1337c0deu);
#ifdef __linux__
            if (ld<uint32_t>(main_base + 0x28000) != 0x1337c0deu)
                throw std::runtime_error("Multi-module map_process_memory alias write did not reflect in main");
#endif
            if (!arena.unmap_process_memory(main_alias, main_base, 0x40000))
                throw std::runtime_error("Multi-module unmap_process_memory failed");
            // Windows copies alias writes back at unmap because the arena uses VirtualAlloc.
            if (ld<uint32_t>(main_base + 0x28000) != 0x1337c0deu)
                throw std::runtime_error("Multi-module map_process_memory write did not persist to main");

            // Verify map_stack / unmap_stack works from RW CodeData (.bss thread stacks, e.g. Flexlion).
            constexpr uint64_t bss_stack_src = main_base + 0x34000;
            constexpr uint64_t bss_stack_dst = pc_aot::BootStackBase + 0x200000;
            st<uint64_t>(bss_stack_src + 0x100, 0xfeedfacecafebeefull);
            if (!arena.map_stack(bss_stack_dst, bss_stack_src, 0x4000))
                throw std::runtime_error("map_stack from RW CodeData (.bss) failed");
            if (ld<uint64_t>(bss_stack_dst + 0x100) != 0xfeedfacecafebeefull)
                throw std::runtime_error("map_stack from CodeData did not copy contents");
            if (arena.query(bss_stack_src).permission != 0)
                throw std::runtime_error("Borrowed CodeData stack source must report permission 0");
            if (!arena.unmap_stack(bss_stack_dst, bss_stack_src, 0x4000))
                throw std::runtime_error("unmap_stack from RW CodeData failed");
            if (arena.query(bss_stack_src).permission != 3)
                throw std::runtime_error("Restored CodeData stack source must report permission 3");

            // Verify map_physical_memory / unmap_physical_memory in AliasBase.
            int64_t delta = 0;
            constexpr uint64_t phys_addr = 0x1105400000ull + 0x100000;
            if (!arena.map_physical_memory(phys_addr, 0x20000, &delta) || delta != 0x20000)
                throw std::runtime_error("map_physical_memory failed");
            st<uint64_t>(phys_addr + 0x1000, 0xcafebabe12345678ull);
            if (ld<uint64_t>(phys_addr + 0x1000) != 0xcafebabe12345678ull)
                throw std::runtime_error("map_physical_memory readback mismatch");
            if (!arena.unmap_physical_memory(phys_addr + 0x10000, 0x10000, &delta) || delta != -0x10000)
                throw std::runtime_error("Partial unmap_physical_memory failed");
            if (arena.query(phys_addr).state != pc_aot::GuestArena::State::Normal ||
                arena.query(phys_addr + 0x10000).state != pc_aot::GuestArena::State::Free)
                throw std::runtime_error("Partial unmap_physical_memory left wrong region state");
            if (!arena.unmap_physical_memory(phys_addr, 0x10000, &delta) || delta != -0x10000)
                throw std::runtime_error("Final unmap_physical_memory failed");
        }

        // Verify MountImageDirectory + RenameFile overrides (Flexlion album/config support).
        {
            const uint64_t album_mount = pc_aot::BootStackBase + 0x500;
            const uint64_t src_p = pc_aot::BootStackBase + 0x540;
            const uint64_t dst_p = pc_aot::BootStackBase + 0x580;
            std::memcpy(hp(album_mount), "album", 6);
            if (call("_ZN2nn2fs19MountImageDirectoryEPKcNS0_16ImageDirectoryIdE", {album_mount, 0}))
                throw std::runtime_error("MountImageDirectory failed");
            std::memcpy(hp(src_p), "album:/shot1.jpg", 17);
            std::memcpy(hp(dst_p), "album:/shot2.jpg", 17);
            if (call("_ZN2nn2fs10CreateFileEPKcl", {src_p, 8}))
                throw std::runtime_error("CreateFile on album mount failed");
            if (call("_ZN2nn2fs10RenameFileEPKcS2_", {src_p, dst_p}))
                throw std::runtime_error("RenameFile on album mount failed");
            if (call("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", {count_out, dst_p}) ||
                ld<uint32_t>(count_out) != 1)
                throw std::runtime_error("Renamed album file not found");
            if (call("_ZN2nn2fs10RenameFileEPKcS2_", {dst_p, path}) == 0)
                throw std::runtime_error("Cross-mount RenameFile must fail");
        }

        // Verify DLC / Add-On Content (nn::aoc + nn::fs::MountAddOnContent for both .img and dir).
        {
            const auto aoc_root = fs::temp_directory_path() / "inkypaint-pc-aoc-test";
            fs::remove_all(aoc_root, ec);
            fs::create_directories(aoc_root / "2/Pack", ec);
            fs::copy_file(argv[1], aoc_root / "1.img", fs::copy_options::overwrite_existing, ec);
            {
                std::ofstream f(aoc_root / "2/Pack/dlc.txt", std::ios::binary);
                f << "side_order_ok";
            }
            horizon.romfs.set_aoc_dir(aoc_root);
            if (horizon.romfs.aoc_count() != 2)
                throw std::runtime_error("AOC discovery count mismatch");

            auto call_svc = [&](std::string_view name, std::initializer_list<uint64_t> arguments) {
                const auto fn = pc_aot::HorizonServices::override_for(name);
                if (!fn) throw std::runtime_error("Missing HorizonServices override: " + std::string(name));
                std::copy(arguments.begin(), arguments.end(), context.x);
                fn(&context);
                return context.x[0];
            };
            if (call_svc("_ZN2nn3aoc17CountAddOnContentEv", {}) != 2)
                throw std::runtime_error("nn::aoc::CountAddOnContent mismatch");
            const uint64_t aoc_list_buf = pc_aot::BootStackBase + 0x600;
            if (call_svc("_ZN2nn3aoc16ListAddOnContentEPiii", {aoc_list_buf, 0, 8}) != 2 ||
                ld<int32_t>(aoc_list_buf) != 1 || ld<int32_t>(aoc_list_buf + 4) != 2)
                throw std::runtime_error("nn::aoc::ListAddOnContent mismatch");

            const uint64_t aoc_mount1 = pc_aot::BootStackBase + 0x620;
            const uint64_t aoc_mount2 = pc_aot::BootStackBase + 0x640;
            const uint64_t aoc_file2  = pc_aot::BootStackBase + 0x660;
            std::memcpy(hp(aoc_mount1), "aoc1", 5);
            std::memcpy(hp(aoc_mount2), "aoc2", 5);
            std::memcpy(hp(aoc_file2), "aoc2:/Pack/dlc.txt", 19);
            if (call("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", {count_out, 1}) ||
                ld<uint64_t>(count_out) == 0)
                throw std::runtime_error("QueryMountAddOnContentCacheSize failed for index 1");
            if (call("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", {count_out, 99}) == 0)
                throw std::runtime_error("QueryMountAddOnContentCacheSize must fail for missing index");
            if (call("_ZN2nn2fs17MountAddOnContentEPKciPvm", {aoc_mount1, 1, 0, 0}) ||
                call("_ZN2nn2fs9IsMountedEPKc", {aoc_mount1}) != 1)
                throw std::runtime_error("MountAddOnContent(.img) failed");
            if (call("_ZN2nn2fs17MountAddOnContentEPKciPvm", {aoc_mount2, 2, 0, 0}))
                throw std::runtime_error("MountAddOnContent(dir) failed");
            if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, aoc_file2, 1}))
                throw std::runtime_error("OpenFile on AOC dir mount failed");
            const uint64_t af = ld<uint64_t>(handle_out);
            std::memset(hp(buffer), 0, 32);
            if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, af, 0, buffer, 13}) ||
                ld<uint64_t>(count_out) != 13 || std::memcmp(hp(buffer), "side_order_ok", 13) != 0)
                throw std::runtime_error("ReadFile on AOC mount returned wrong payload");
            call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {af});
            if (call("_ZN2nn2fs7UnmountEPKc", {aoc_mount1}) ||
                call("_ZN2nn2fs9IsMountedEPKc", {aoc_mount1}) != 0)
                throw std::runtime_error("Unmount on AOC .img failed");
            if (call("_ZN2nn2fs7UnmountEPKc", {aoc_mount2}))
                throw std::runtime_error("Unmount on AOC dir failed");
            fs::remove_all(aoc_root, ec);
        }

        // Verify SDL3 Steam Controller icon detection, HD Rumble dual-motor mapping, and nn::hid vibration HLE.
        {
            if (pc_aot::detect_sdl3_gamepad_icon_style(0x28de, 1, "Steam Controller") != pc_aot::ICON_XBOX)
                throw std::runtime_error("Steam Controller VID 0x28de must map to Xbox icon layout");
            if (pc_aot::detect_sdl3_gamepad_icon_style(0x054c, 6, "DualSense") != pc_aot::ICON_PS5)
                throw std::runtime_error("Sony VID 0x054c must map to PS5 icon layout");
            if (pc_aot::KbmInput::detect_gamepad_icon_style("Valve Steam Controller", "03000000de2800004211000000000000") != pc_aot::ICON_XBOX)
                throw std::runtime_error("Steam Controller GUID must map to Xbox icon layout");

            const auto zero_r = pc_aot::map_hd_rumble_to_dual_motor({0.0f, 160.0f, 0.0f, 320.0f}, {0.0f, 160.0f, 0.0f, 320.0f});
            if (zero_r.low != 0 || zero_r.high != 0)
                throw std::runtime_error("Idle HD rumble must map to 0/0");
            const auto half_r = pc_aot::map_hd_rumble_to_dual_motor({0.5f, 160.0f, 0.25f, 320.0f}, {0.0f, 160.0f, 0.0f, 320.0f});
            if (half_r.low < 32000 || half_r.low > 33500 || half_r.high < 16000 || half_r.high > 16800)
                throw std::runtime_error("Single-motor HD rumble mapping out of expected range");
            const auto nan_r = pc_aot::map_hd_rumble_to_dual_motor({NAN, 160.0f, -2.0f, 320.0f}, {INFINITY, 160.0f, 0.0f, 320.0f});
            if (nan_r.low != 0 || nan_r.high != 0)
                throw std::runtime_error("Non-finite/negative HD rumble must sanitize to 0");

            auto call_hid = [&](std::string_view name, std::initializer_list<uint64_t> arguments) {
                const auto fn = pc_aot::hid_override(name);
                if (!fn) throw std::runtime_error("Missing HID override: " + std::string(name));
                std::copy(arguments.begin(), arguments.end(), context.x);
                fn(&context);
                return context.x[0];
            };
            const uint64_t npad_id_addr = pc_aot::BootStackBase + 0x700;
            const uint64_t vib_handles  = pc_aot::BootStackBase + 0x710;
            const uint64_t vib_info     = pc_aot::BootStackBase + 0x720;
            const uint64_t vib_val_in   = pc_aot::BootStackBase + 0x730;
            const uint64_t vib_val_out  = pc_aot::BootStackBase + 0x750;
            st<uint32_t>(npad_id_addr, 0u);
            if (call_hid("_ZN2nn3hid20IsVibrationPermittedEv", {}) != 1)
                throw std::runtime_error("IsVibrationPermitted must be enabled by default");
            if (call_hid("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE",
                         {vib_handles, 2, npad_id_addr, 1u}) != 2)
                throw std::runtime_error("GetVibrationDeviceHandles must return 2 handles for FullKey");
            call_hid("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE",
                     {vib_info, vib_handles});
            if (ld<uint32_t>(vib_info) != 1 || ld<uint32_t>(vib_info + 4) != 1)
                throw std::runtime_error("GetVibrationDeviceInfo left motor mismatch");
            if (call_hid("_ZN2nn3hid24IsVibrationDeviceMountedERKNS0_21VibrationDeviceHandleE", {vib_handles}) != 1)
                throw std::runtime_error("IsVibrationDeviceMounted must be true for valid handle");
            const pc_aot::VibrationValue test_v{0.6f, 160.0f, 0.4f, 320.0f};
            std::memcpy(hp(vib_val_in), &test_v, sizeof(test_v));
            call_hid("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE",
                     {vib_handles, vib_val_in});
            call_hid("_ZN2nn3hid23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE",
                     {vib_val_out, vib_handles});
            pc_aot::VibrationValue got_v{};
            std::memcpy(&got_v, hp(vib_val_out), sizeof(got_v));
            if (std::fabs(got_v.amplitude_low - 0.6f) > 1e-4f || std::fabs(got_v.amplitude_high - 0.4f) > 1e-4f)
                throw std::runtime_error("GetActualVibrationValue did not match sent VibrationValue");
            pc_aot::sdl3_gamepad().stop_rumble();
        }

        fs::remove_all(mods_root, ec);
        fs::remove_all(save_root, ec);

        std::cout << "Verified PC mount, path lookup, read, close, RomFS/SDMC mods, AOC DLC, vibration HLE, and code-mod memory mapping\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
