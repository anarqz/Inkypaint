#include "shader_pack.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nvk {
namespace {

constexpr char kMagic[8] = {'D', 'M', 'S', 'P', 'V', 'P', 'K', '1'};
constexpr uint32_t kVersion = 1;
constexpr size_t kHeaderSize = 36; // up to and including the stamp length
constexpr uint32_t kMaxStamp = 256;
static_assert(sizeof(ShaderPackEntry) == 32); // u64,u64,u32x4: no padding, dumped as is
static_assert(std::endian::native == std::endian::little, "shaders.pack is little endian");

uint64_t fnv1a(const void *data, size_t len, uint64_t h = 0xcbf29ce484222325ull) {
    const auto *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

template <typename T> void put(std::vector<uint8_t> &out, T v) {
    const auto *p = reinterpret_cast<const uint8_t *>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

bool read_whole(const std::filesystem::path &p, std::vector<uint8_t> &out) {
    out.clear();
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto len = f.tellg();
    if (len < 0) return false;
    out.resize(static_cast<size_t>(len));
    f.seekg(0);
    return len == 0 || static_cast<bool>(f.read(reinterpret_cast<char *>(out.data()), len));
}

} // namespace

bool shader_pack_parse_key(std::string_view hex, uint64_t &out) {
    if (hex.size() != 16) return false;
    uint64_t v = 0;
    for (char c : hex) {
        uint32_t d;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else return false; // the library writes lowercase keys only
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

std::string shader_pack_key_hex(uint64_t key) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(key));
    return buf;
}

std::string shader_pack_dir_stamp(const std::filesystem::path &dir) {
    std::vector<uint8_t> raw;
    if (!read_whole(dir / ".spv-version", raw)) return {};
    std::string s(raw.begin(), raw.end());
    const auto ws = " \t\r\n";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string::npos) return {};
    s = s.substr(b, s.find_last_not_of(ws) - b + 1);
    if (s.size() > kMaxStamp) s.resize(kMaxStamp);
    return s;
}

ShaderPack::~ShaderPack() { close(); }

void ShaderPack::close() {
    if (handle_ != invalid_handle()) {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        ::close(handle_);
#endif
    }
    handle_ = invalid_handle();
    file_size_ = 0;
    index_.clear();
}

bool ShaderPack::pread_at(uint64_t offset, void *dst, size_t len) const {
    if (len == 0) return true;
    if (offset > file_size_ || len > file_size_ - offset) return false;
    auto *p = static_cast<uint8_t *>(dst);
#ifdef _WIN32
    while (len) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len, 1u << 30));
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD got = 0;
        if (!ReadFile(handle_, p, chunk, &got, &ov) || got == 0) return false;
        p += got;
        offset += got;
        len -= got;
    }
#else
    while (len) {
        const ssize_t got = ::pread(handle_, p, len, static_cast<off_t>(offset));
        if (got <= 0) return false;
        p += got;
        offset += static_cast<uint64_t>(got);
        len -= static_cast<size_t>(got);
    }
#endif
    return true;
}

bool ShaderPack::open(const std::filesystem::path &file, const std::string &want_stamp, std::string *error) {
    close();
    auto fail = [&](const char *why) {
        if (error) *error = why;
        close();
        return false;
    };
    if (error) error->clear();
#ifdef _WIN32
    // Share delete so the background refresh can replace the file while this handle reads it.
    handle_ = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (handle_ == invalid_handle()) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(handle_, &sz)) return fail("size unavailable");
    file_size_ = static_cast<uint64_t>(sz.QuadPart);
#else
    handle_ = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (handle_ < 0) {
        handle_ = invalid_handle();
        return false;
    }
    struct stat st {};
    if (fstat(handle_, &st) != 0) return fail("size unavailable");
    file_size_ = static_cast<uint64_t>(st.st_size);
#endif
    uint8_t hdr[kHeaderSize];
    if (!pread_at(0, hdr, sizeof hdr)) return fail("short header");
    if (std::memcmp(hdr, kMagic, 8) != 0) return fail("bad magic");
    uint32_t version, count, stamp_len;
    uint64_t index_off, index_sum;
    std::memcpy(&version, hdr + 8, 4);
    std::memcpy(&count, hdr + 12, 4);
    std::memcpy(&index_off, hdr + 16, 8);
    std::memcpy(&index_sum, hdr + 24, 8);
    std::memcpy(&stamp_len, hdr + 32, 4);
    if (version != kVersion) return fail("unknown version");
    if (stamp_len > kMaxStamp) return fail("bad stamp length");
    std::string stamp(stamp_len, '\0');
    if (!pread_at(kHeaderSize, stamp.data(), stamp_len)) return fail("short stamp");
    if (stamp != want_stamp) return fail("stamp differs from the library's .spv-version");
    const uint64_t index_bytes = static_cast<uint64_t>(count) * sizeof(ShaderPackEntry);
    if (index_off < kHeaderSize + stamp_len || index_off + index_bytes != file_size_) return fail("bad index offset");
    std::vector<ShaderPackEntry> index(count);
    if (!pread_at(index_off, index.data(), static_cast<size_t>(index_bytes))) return fail("short index");
    if (fnv1a(index.data(), static_cast<size_t>(index_bytes)) != index_sum) return fail("index checksum");
    for (size_t i = 0; i < index.size(); ++i) {
        const auto &e = index[i];
        if (i && index[i - 1].key >= e.key) return fail("index not sorted");
        const uint64_t len = uint64_t{e.spv_len} + e.res_len + e.c1_len;
        if (e.spv_len < 20 || e.spv_len % 4 || e.offset < kHeaderSize || e.offset + len > index_off)
            return fail("bad index entry");
    }
    index_ = std::move(index);
    return true;
}

const ShaderPackEntry *ShaderPack::find(uint64_t key) const {
    const auto it = std::lower_bound(index_.begin(), index_.end(), key,
                                     [](const ShaderPackEntry &e, uint64_t k) { return e.key < k; });
    return it != index_.end() && it->key == key ? &*it : nullptr;
}

bool ShaderPack::read(const ShaderPackEntry &e, std::vector<uint32_t> &spv, std::string &res,
                      std::vector<uint8_t> &c1) const {
    // One read for the three adjacent blobs.
    std::vector<uint8_t> buf(size_t{e.spv_len} + e.res_len + e.c1_len);
    if (!pread_at(e.offset, buf.data(), buf.size())) return false;
    spv.resize(e.spv_len / 4);
    std::memcpy(spv.data(), buf.data(), e.spv_len);
    res.assign(reinterpret_cast<const char *>(buf.data()) + e.spv_len, e.res_len);
    c1.assign(buf.begin() + e.spv_len + e.res_len, buf.end());
    return true;
}

void shader_pack_lower_thread_priority() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, 0, 19); // per thread on Linux
#endif
}

ShaderPackBuildResult build_shader_pack(const std::filesystem::path &dir, const std::atomic<bool> *cancel) {
    ShaderPackBuildResult r;
    namespace fs = std::filesystem;
    const std::string stamp = shader_pack_dir_stamp(dir);
    const fs::path pack_path = dir / kShaderPackName;
    ShaderPack old;
    std::string why;
    old.open(pack_path, stamp, &why);

    // One listing of the directory.
    std::vector<uint64_t> loose;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.size() != 20 || name.compare(16, 4, ".spv") != 0) continue;
        uint64_t key;
        if (shader_pack_parse_key(std::string_view(name).substr(0, 16), key) && !old.find(key)) loose.push_back(key);
    }
    if (ec) {
        r.error = "cannot list " + dir.string() + ": " + ec.message();
        return r;
    }
    if (old.is_open() && loose.empty()) {
        r.entries = old.size();
        return r;
    }
    std::sort(loose.begin(), loose.end());

    const fs::path tmp = dir / (std::string(kShaderPackName) + ".tmp");
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
        r.error = "cannot write " + tmp.string();
        return r;
    }
    std::vector<uint8_t> head(kHeaderSize, 0);
    out.write(reinterpret_cast<const char *>(head.data()), static_cast<std::streamsize>(head.size()));
    out.write(stamp.data(), static_cast<std::streamsize>(stamp.size()));
    uint64_t pos = kHeaderSize + stamp.size();

    std::vector<ShaderPackEntry> index;
    index.reserve((old.is_open() ? old.size() : 0) + loose.size());
    std::vector<uint32_t> spv;
    std::string res;
    std::vector<uint8_t> c1, raw, rbytes, cbytes;
    auto emit = [&](uint64_t key, const void *s, size_t sl, const void *rs, size_t rl, const void *cs, size_t cl) {
        ShaderPackEntry e{key, pos, static_cast<uint32_t>(sl), static_cast<uint32_t>(rl), static_cast<uint32_t>(cl), 0};
        out.write(static_cast<const char *>(s), static_cast<std::streamsize>(sl));
        if (rl) out.write(static_cast<const char *>(rs), static_cast<std::streamsize>(rl));
        if (cl) out.write(static_cast<const char *>(cs), static_cast<std::streamsize>(cl));
        pos += sl + rl + cl;
        index.push_back(e);
    };
    // Merge the old pack's (sorted) entries with the sorted loose keys so the index stays sorted.
    const auto &olds = old.entries();
    size_t oi = 0, li = 0;
    while (out && (oi < olds.size() || li < loose.size())) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            out.close();
            fs::remove(tmp, ec);
            r.error = "cancelled";
            return r;
        }
        if (li >= loose.size() || (oi < olds.size() && olds[oi].key < loose[li])) {
            const auto &e = olds[oi++];
            if (!old.read(e, spv, res, c1)) continue;
            emit(e.key, spv.data(), spv.size() * 4, res.data(), res.size(), c1.data(), c1.size());
        } else {
            const uint64_t key = loose[li++];
            const auto hex = shader_pack_key_hex(key);
            if (!read_whole(dir / (hex + ".spv"), raw) || raw.size() < 20 || raw.size() % 4) continue;
            if (!read_whole(dir / (hex + ".res.json"), rbytes)) rbytes.clear();
            if (!read_whole(dir / (hex + ".c1"), cbytes)) cbytes.clear();
            emit(key, raw.data(), raw.size(), rbytes.data(), rbytes.size(), cbytes.data(), cbytes.size());
            ++r.added_loose;
        }
    }
    old.close();
    const uint64_t index_off = pos;
    out.write(reinterpret_cast<const char *>(index.data()),
              static_cast<std::streamsize>(index.size() * sizeof(ShaderPackEntry)));
    head.clear();
    head.insert(head.end(), kMagic, kMagic + 8);
    put(head, kVersion);
    put(head, static_cast<uint32_t>(index.size()));
    put(head, index_off);
    put(head, fnv1a(index.data(), index.size() * sizeof(ShaderPackEntry)));
    put(head, static_cast<uint32_t>(stamp.size()));
    out.seekp(0);
    out.write(reinterpret_cast<const char *>(head.data()), static_cast<std::streamsize>(head.size()));
    out.flush();
    const bool ok = static_cast<bool>(out);
    out.close();
    if (!ok) {
        fs::remove(tmp, ec);
        r.error = "write failed for " + tmp.string();
        return r;
    }
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), pack_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmp, ec);
        r.error = "cannot replace " + pack_path.string();
        return r;
    }
#else
    fs::rename(tmp, pack_path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        r.error = "cannot replace " + pack_path.string();
        return r;
    }
#endif
    r.written = true;
    r.entries = index.size();
    return r;
}

} // namespace nvk
