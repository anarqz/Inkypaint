#pragma once

// One-file pack of a translated shader library (<key>.spv, <key>.res.json, <key>.c1), so the
// runtime opens one file at boot instead of three per shader. Per-file opens cost ~0.2 ms on
// NTFS through ntfs-3g and similar on Windows (NTFS + antivirus); 31k shaders took ~22 s.
//
// Format (little endian), "shaders.pack" in the shader directory:
//   0  char[8] magic "DMSPVPK1"
//   8  u32 version (1)
//  12  u32 entry count
//  16  u64 index offset
//  24  u64 index FNV-1a 64 (over the index bytes)
//  32  u32 stamp length, then the stamp bytes (the library's .spv-version text, trimmed)
//  ... blobs: for each entry spv, res.json, c1 back to back
//  index: count x 32 bytes sorted by key: u64 key, u64 blob offset, u32 spv_len, u32 res_len,
//         u32 c1_len, u32 reserved. res_len / c1_len 0 = absent.
// The pack is a cache: a bad header, checksum or stamp makes it count as absent.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace nvk {

inline constexpr const char *kShaderPackName = "shaders.pack";

struct ShaderPackEntry {
    uint64_t key = 0;
    uint64_t offset = 0;
    uint32_t spv_len = 0;
    uint32_t res_len = 0;
    uint32_t c1_len = 0;
    uint32_t reserved = 0;
};

// Parse a 16-char hex shader key; false if it is not one.
bool shader_pack_parse_key(std::string_view hex, uint64_t &out);
std::string shader_pack_key_hex(uint64_t key);
// The stamp a pack must carry for this directory: its .spv-version text, trimmed ("" if none).
std::string shader_pack_dir_stamp(const std::filesystem::path &dir);

class ShaderPack {
public:
    ShaderPack() = default;
    ~ShaderPack();
    ShaderPack(const ShaderPack &) = delete;
    ShaderPack &operator=(const ShaderPack &) = delete;

    // Open and validate; on failure the pack stays closed and `error` says why ("" if absent).
    bool open(const std::filesystem::path &file, const std::string &want_stamp, std::string *error = nullptr);
    void close();
    bool is_open() const { return handle_ != invalid_handle(); }
    size_t size() const { return index_.size(); }
    const std::vector<ShaderPackEntry> &entries() const { return index_; }
    const ShaderPackEntry *find(uint64_t key) const;
    // Positional reads; thread-safe on one handle.
    bool read(const ShaderPackEntry &e, std::vector<uint32_t> &spv, std::string &res,
              std::vector<uint8_t> &c1) const;

private:
    bool pread_at(uint64_t offset, void *dst, size_t len) const;
#ifdef _WIN32
    using Handle = void *;
    static Handle invalid_handle() { return reinterpret_cast<Handle>(static_cast<intptr_t>(-1)); }
#else
    using Handle = int;
    static Handle invalid_handle() { return -1; }
#endif
    Handle handle_ = invalid_handle();
    uint64_t file_size_ = 0;
    std::vector<ShaderPackEntry> index_;
};

struct ShaderPackBuildResult {
    bool written = false;     // a new pack replaced (or created) the file
    size_t entries = 0;       // entries in the pack now on disk
    size_t added_loose = 0;   // loose shaders that were not in the old pack
    std::string error;
};

// Write <dir>/shaders.pack holding the old pack's entries (if valid for the stamp) plus every loose
// <key>.spv the old pack lacks. Streams one shader at a time; writes a temp file, then renames it
// over the old one. Does nothing (written=false) when no loose key is missing from a valid pack.
// `cancel` (optional) stops it early, leaving the old pack in place.
ShaderPackBuildResult build_shader_pack(const std::filesystem::path &dir,
                                        const std::atomic<bool> *cancel = nullptr);
// Lower the calling thread's CPU (and on Windows I/O) priority for background pack builds.
void shader_pack_lower_thread_priority();

} // namespace nvk
