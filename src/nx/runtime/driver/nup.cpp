// SPDX-License-Identifier: GPL-3.0-or-later
// Independent reader of https://github.com/a55uka/nup/blob/meow/SPEC.md (NUP v1).
#include "nup.h"
#include <openssl/evp.h>
#include <zstd.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr uint64_t title = 0x0400380020056000ull;
constexpr uint32_t absent = 0xffffffffu;
using Bytes = std::vector<unsigned char>;
fs::path fromUtf8(const std::string& s) {
#ifdef __cpp_char8_t
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
#else
    return fs::u8path(s);
#endif
}
std::string utf8(const fs::path& p) {
    auto s = p.generic_u8string(); return {reinterpret_cast<const char*>(s.data()), s.size()};
}
volatile std::sig_atomic_t cancelled = 0;
void interrupt(int) { cancelled = 1; }
struct Signals {
    using Handler = void (*)(int);
    Handler term, intr;
    Signals() : term(std::signal(SIGTERM, interrupt)), intr(std::signal(SIGINT, interrupt)) { cancelled = 0; }
    ~Signals() { std::signal(SIGTERM, term); std::signal(SIGINT, intr); }
};
void require(bool yes, const std::string& why) { if (!yes) throw std::runtime_error(why); }
bool nodeExists(const fs::path& path) {
    std::error_code ec;
    auto status = fs::symlink_status(path, ec);
    require(!ec || ec == std::errc::no_such_file_or_directory, "Cannot inspect NUP output path.");
    return status.type() != fs::file_type::not_found;
}
uint64_t le(const unsigned char* p, unsigned n) {
    uint64_t v = 0; for (unsigned i = 0; i < n; ++i) v |= uint64_t(p[i]) << (8 * i); return v;
}
struct Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    Hash() { require(context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) == 1, "Cannot initialize SHA-256."); }
    void add(const void* p, size_t n) { require(EVP_DigestUpdate(context.get(), p, n) == 1, "Cannot hash NUP content."); }
    std::array<unsigned char, 32> finish() {
        std::array<unsigned char, 32> out{}; unsigned n = 0;
        require(EVP_DigestFinal_ex(context.get(), out.data(), &n) == 1 && n == out.size(), "Cannot finish SHA-256."); return out;
    }
};
struct Package { uint64_t id; uint32_t root, exefs, romfs, version; unsigned kind, flags; };
struct Entry { uint32_t file; fs::path path; };
class Archive {
    std::ifstream stream;
    uint64_t length, blob, dirs, files, strings, stringSize, dirAt, fileAt, childAt, childCount;
    Bytes toc;
    std::vector<Package> packages;
    std::vector<unsigned char> seen;
    uint64_t completed = 0, total = 0;
    void range(uint64_t at, uint64_t size, uint64_t limit) { require(at <= limit && size <= limit - at, "NUP range is outside its container."); }
    void read(uint64_t at, void* out, size_t size) {
        range(at, size, length); stream.clear(); stream.seekg(static_cast<std::streamoff>(at));
        require(bool(stream.read(static_cast<char*>(out), size)), "NUP is truncated or unreadable.");
    }
    const unsigned char* record(uint64_t start, uint64_t index, uint64_t size) const { return toc.data() + start + index * size; }
    std::string name(const unsigned char* p) {
        uint64_t off = le(p, 4), size = le(p + 4, 4); range(off, size, stringSize);
        std::string n(reinterpret_cast<const char*>(toc.data() + strings + off), size);
        require(!n.empty() && n.size() <= 240 && n != "." && n != ".." && n.back() != '.' && n.back() != ' ', "NUP has an unsafe file name.");
        for (unsigned char c : n) require(c >= 32 && c != 127 && std::strchr("/\\:<>\"|?*", c) == nullptr, "NUP has an unsafe file name.");
        std::string stem = n.substr(0, n.find('.'));
        for (char& c : stem) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        require(stem != "CON" && stem != "PRN" && stem != "AUX" && stem != "NUL" &&
                !(stem.size() == 4 && (stem.substr(0, 3) == "COM" || stem.substr(0, 3) == "LPT") && stem[3] >= '1' && stem[3] <= '9'), "NUP has a reserved file name.");
        // Reject invalid UTF-8, including overlong sequences and surrogate code points.
        for (size_t i = 0; i < n.size();) {
            unsigned char c = n[i++]; if (c < 128) continue;
            unsigned count = c >= 0xf0 && c <= 0xf4 ? 3 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xc2 && c <= 0xdf ? 1 : 0;
            require(count && count <= n.size() - i, "NUP name is not valid UTF-8.");
            uint32_t code = c & ((1u << (6 - count)) - 1);
            for (unsigned j = 0; j < count; ++j) { unsigned char b = n[i++]; require((b & 0xc0) == 0x80, "NUP name is not valid UTF-8."); code = (code << 6) | (b & 63); }
            require(code >= (count == 1 ? 0x80u : count == 2 ? 0x800u : 0x10000u) && code <= 0x10ffff && !(code >= 0xd800 && code <= 0xdfff), "NUP name is not valid UTF-8.");
        }
        return n;
    }
    void tree(uint32_t id, const fs::path& base, std::vector<Entry>& entries, unsigned depth = 0) {
        require(id < dirs && depth < 128 && !seen[id], "NUP has a cyclic, shared or excessively deep directory tree.");
        seen[id] = 1;
        entries.push_back({absent, base});
        const auto* d = record(dirAt, id, 24);
        uint64_t first = le(d + 8, 4), count = le(d + 12, 4); range(first, count, childCount);
        std::set<std::string> names;
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t node = le(toc.data() + childAt + (first + i) * 4, 4);
            require(node < dirs + files, "NUP child index is invalid.");
            const auto* p = node < dirs ? record(dirAt, node, 24) : record(fileAt, node - dirs, 80);
            auto n = name(p), folded = n;
            for (char& c : folded) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            require(names.insert(folded).second, "NUP contains colliding file names.");
            auto target = base / fromUtf8(n);
            require(target.u8string().size() < 4096, "NUP path is too long.");
            if (node < dirs) tree(uint32_t(node), target, entries, depth + 1);
            else entries.push_back({uint32_t(node - dirs), target});
        }
    }
    void extract(const Entry& e, const fs::path& output) {
        const auto* f = record(fileAt, e.file, 80);
        uint64_t size = le(f + 8, 8), at = le(f + 16, 8), stored = le(f + 24, 8);
        auto destination = output / e.path;
        fs::create_directories(destination.parent_path());
        // New staging trees contain no symlinks; never reuse an existing output node.
        require(!nodeExists(destination), "NUP output paths collide.");
        std::ofstream out(destination, std::ios::binary);
        require(bool(out), "Cannot create extracted file: " + utf8(destination));
        Hash hash;
        uint64_t written = 0;
        auto emit = [&](const void* bytes, size_t n) {
            require(n <= size - written, "NUP content exceeds its declared size.");
            require(bool(out.write(static_cast<const char*>(bytes), n)), "Cannot write NUP content (check free disk space).");
            hash.add(bytes, n); written += n;
        };
        std::array<unsigned char, 128 * 1024> input{}, buffer{};
        stream.clear(); stream.seekg(static_cast<std::streamoff>(at));
        std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> zstd(nullptr, ZSTD_freeDCtx);
        if (f[64] == 1) {
            zstd.reset(ZSTD_createDCtx()); require(bool(zstd), "Cannot allocate the NUP decompressor.");
            require(!ZSTD_isError(ZSTD_DCtx_setParameter(zstd.get(), ZSTD_d_windowLogMax, 27)), "Cannot limit NUP decompressor memory.");
        }
        size_t remaining = 1;
        for (uint64_t left = stored; left;) {
            require(!cancelled, "NUP extraction was cancelled.");
            size_t n = size_t(std::min<uint64_t>(left, input.size()));
            require(bool(stream.read(reinterpret_cast<char*>(input.data()), n)), "NUP payload is truncated."); left -= n;
            if (zstd && stored - left == n) require(ZSTD_getFrameContentSize(input.data(), n) == size, "NUP Zstandard frame has no matching content size.");
            if (!zstd) emit(input.data(), n);
            else {
                ZSTD_inBuffer in{input.data(), n, 0};
                while (in.pos < in.size) {
                    ZSTD_outBuffer dest{buffer.data(), buffer.size(), 0};
                    remaining = ZSTD_decompressStream(zstd.get(), &dest, &in);
                    require(!ZSTD_isError(remaining), "NUP Zstandard payload is corrupt."); emit(buffer.data(), dest.pos);
                    if (!remaining) { require(in.pos == in.size && left == 0, "NUP payload contains trailing frames or bytes."); break; }
                }
            }
        }
        require(!zstd || remaining == 0, "NUP Zstandard frame is incomplete.");
        require(written == size, "NUP content size does not match its record.");
        auto digest = hash.finish();
        require(std::memcmp(digest.data(), f + 32, 32) == 0, "NUP file SHA-256 mismatch: " + utf8(e.path));
        out.close(); require(bool(out), "Cannot finish extracted NUP file.");
        completed += size;
        std::printf("  extracted %llu of %llu MB (%u%%)\n", (unsigned long long)(completed >> 20), (unsigned long long)(total >> 20), total ? unsigned(completed * 100 / total) : 100);
        std::fflush(stdout);
    }
public:
    explicit Archive(const fs::path& input) : stream(input, std::ios::binary) {
        require(bool(stream), "Cannot open NUP file."); length = fs::file_size(input);
        require(length <= uint64_t(INT64_MAX), "NUP file is too large.");
        std::array<unsigned char, 128> h{}; read(0, h.data(), h.size());
        require(std::memcmp(h.data(), "NUP\1", 4) == 0, "Not a supported NUP v1 file.");
        uint64_t header = le(h.data() + 4, 2), offset = le(h.data() + 8, 8), size = le(h.data() + 16, 8);
        blob = le(h.data() + 56, 8);
        uint64_t count = le(h.data() + 72, 4);
        require(header >= 128 && le(h.data() + 6, 2) == 1 && offset == header && le(h.data() + 64, 8) == length && le(h.data() + 76, 4) == 0, "Invalid or unsupported NUP header.");
        range(offset, size, length);
        require(count > 0 && count <= 4096 && size >= 48 && size <= 128 * 1024 * 1024 && blob >= offset + size && blob <= length && blob % 16 == 0, "Invalid NUP table or blob layout.");
        toc.resize(size_t(size)); read(offset, toc.data(), toc.size());
        Hash hash; hash.add(toc.data(), toc.size()); auto digest = hash.finish();
        require(std::memcmp(digest.data(), h.data() + 24, 32) == 0, "NUP table SHA-256 mismatch.");
        require(std::memcmp(toc.data(), "TOC\1", 4) == 0 && le(toc.data() + 4, 4) == count, "Invalid NUP table header.");
        dirs = le(toc.data() + 8, 8); files = le(toc.data() + 16, 8);
        strings = le(toc.data() + 24, 8); stringSize = le(toc.data() + 32, 8);
        require(dirs <= 1000000 && files <= 1000000 && dirs + files <= UINT32_MAX, "NUP has too many entries.");
        dirAt = 48 + count * 64; fileAt = dirAt + dirs * 24; childAt = fileAt + files * 80;
        require(childAt <= strings && strings <= toc.size() && (strings - childAt) % 4 == 0, "Invalid NUP node layout.");
        range(strings, stringSize, toc.size()); childCount = (strings - childAt) / 4;
        seen.resize(size_t(dirs));
        struct Region { uint64_t at, size; const unsigned char* file; };
        std::vector<Region> regions;
        for (uint64_t i = 0; i < count; ++i) {
            const auto* p = toc.data() + 48 + i * 64;
            Package pkg{le(p, 8), uint32_t(le(p + 8, 4)), uint32_t(le(p + 12, 4)), uint32_t(le(p + 16, 4)), uint32_t(le(p + 20, 4)), p[24], p[25]};
            require(pkg.kind <= 2 && (pkg.flags & ~1u) == 0 && pkg.root < dirs && (pkg.exefs == absent || pkg.exefs < dirs) && (pkg.romfs == absent || pkg.romfs < dirs), "Unsupported NUP package or directory index.");
            uint64_t meta = le(p + 32, 8), metaSize = le(p + 40, 4);
            if (metaSize) { require(meta >= blob, "Invalid NUP metadata offset."); range(meta, metaSize, length); regions.push_back({meta, metaSize, nullptr}); }
            packages.push_back(pkg);
        }
        // Validate every file record, including content not selected for extraction.
        for (uint64_t i = 0; i < files; ++i) {
            const auto* f = record(fileAt, i, 80); name(f);
            uint64_t n = le(f + 8, 8), at = le(f + 16, 8), stored = le(f + 24, 8);
            require(f[64] <= 1 && f[65] == 0 && n <= (1ull << 40), "Unsupported NUP codec or file size.");
            if (!n) require(!stored && !at && f[64] == 0, "Invalid empty NUP file.");
            else { require(at >= blob && at % 16 == 0 && stored > 0, "Invalid NUP payload location."); range(at, stored, length); regions.push_back({at, stored, f}); }
            require(f[64] != 0 || stored == n, "Invalid raw NUP payload size.");
        }
        std::sort(regions.begin(), regions.end(), [](const Region& a, const Region& b) { return a.at < b.at || (a.at == b.at && a.size < b.size); });
        for (size_t i = 1; i < regions.size(); ++i) {
            const auto& a = regions[i - 1]; const auto& b = regions[i];
            if (a.at + a.size <= b.at) continue;
            require(a.file && b.file && a.at == b.at && a.size == b.size &&
                    le(a.file + 8, 8) == le(b.file + 8, 8) && a.file[64] == b.file[64] &&
                    std::memcmp(a.file + 32, b.file + 32, 32) == 0, "NUP regions overlap without matching deduplicated content.");
        }
        // Check each complete package tree before using its ExeFS/RomFS references.
        for (const auto& pkg : packages) {
            std::fill(seen.begin(), seen.end(), 0);
            std::vector<Entry> ignored;
            tree(pkg.root, {}, ignored);
            const auto* root = record(dirAt, pkg.root, 24);
            uint64_t first = le(root + 8, 4), countChildren = le(root + 12, 4);
            auto direct = [&](uint32_t node, const char* label) {
                if (node == absent) return;
                bool found = false;
                for (uint64_t j = 0; j < countChildren; ++j) if (le(toc.data() + childAt + (first + j) * 4, 4) == node) found = true;
                require(found && name(record(dirAt, node, 24)) == label, "NUP package subtree does not match its directory record.");
            };
            direct(pkg.exefs, "exefs"); direct(pkg.romfs, "romfs");
        }
    }
    void unpack(const fs::path& output) {
        const Package *base = nullptr, *update = nullptr;
        std::set<uint32_t> versions;
        for (const auto& pkg : packages) if (pkg.kind == 0) {
            require(!base && pkg.id == title && !pkg.flags, "NUP must contain exactly one Splatoon Raiders base game.");
            base = &pkg;
        }
        require(base, "NUP has no Raiders base game; standalone update packages are not supported.");
        for (const auto& pkg : packages) {
            if (pkg.kind == 1) {
                require((pkg.id == title || pkg.id == title + 0x800) && !pkg.flags, "NUP update does not match the Raiders base game.");
                require(versions.insert(pkg.version).second, "NUP has ambiguous update versions.");
                if (!update || pkg.version > update->version) update = &pkg;
            } else if (pkg.kind != 0) throw std::runtime_error("This NUP contains DLC. Import a base/update-only Raiders NUP; NUP DLC is not supported yet.");
        }
        require(base->exefs != absent && base->romfs != absent, "NUP base game must contain ExeFS and RomFS.");
        std::vector<Entry> entries;
        auto add = [&](uint32_t root, const char* folder) { std::fill(seen.begin(), seen.end(), 0); tree(root, fs::path(folder), entries); };
        add(base->exefs, "exefs");
        if (update) {
            require(update->exefs != absent && update->romfs != absent, "Newest NUP update needs ExeFS and a complete RomFS tree.");
            add(update->exefs, "exefs"); add(update->romfs, "romfs");
        } else add(base->romfs, "romfs");
        std::map<std::string, Entry> selected;
        for (const auto& e : entries) selected.insert_or_assign(utf8(e.path), e);
        require(selected.count("exefs/main") && selected.at("exefs/main").file != absent, "NUP has no exefs/main executable.");
        std::set<std::string> folded;
        for (const auto& pair : selected) {
            auto key = pair.first; for (char& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            require(folded.insert(key).second, "NUP overlay contains case-colliding paths.");
            if (pair.second.file == absent) continue;
            uint64_t n = le(record(fileAt, pair.second.file, 80) + 8, 8);
            require(n <= (2ull << 40) - total, "NUP expanded content exceeds import limits."); total += n;
        }
        auto free = fs::space(output.parent_path());
        require(total <= free.available, "Not enough free disk space to extract this NUP.");
        for (const auto& pair : selected) {
            if (pair.second.file == absent) require(fs::create_directory(output / pair.second.path), "NUP directory paths collide on this filesystem.");
            else extract(pair.second, output);
        }
    }
};
}
int snx_nup_extract(const char* input, const char* output) {
    Signals signals;
    fs::path staging;
    try {
        require(input && *input, "NUP extraction requires an input file.");
        require(output && *output, "NUP extraction requires --out DIR.");
        auto destination = fs::absolute(fromUtf8(output));
        require(!nodeExists(destination), "NUP output already exists; choose a new extraction folder.");
        Archive archive(fromUtf8(input));
        fs::create_directories(destination.parent_path());
        // An exclusively created staging directory cannot contain a symlink from an earlier import.
        for (unsigned i = 0; i < 1000; ++i) {
            auto candidate = destination; candidate += ".extracting-" + std::to_string(i);
            if (nodeExists(candidate)) continue;
            if (fs::create_directory(candidate)) { staging = std::move(candidate); break; }
        }
        require(!staging.empty(), "Cannot allocate a NUP extraction directory.");
        archive.unpack(staging);
        require(!nodeExists(destination), "NUP output appeared during extraction; it was not replaced.");
        fs::rename(staging, destination);
        std::printf("Extracted Raiders NUP into %s\n", output);
        return 0;
    } catch (const std::exception& error) {
        if (!staging.empty()) { std::error_code ec; fs::remove_all(staging, ec); }
        std::fprintf(stderr, "scarletnx: %s\n", error.what()); return 1;
    }
}
