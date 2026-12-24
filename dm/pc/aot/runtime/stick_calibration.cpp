// SPDX-License-Identifier: GPL-3.0-or-later
#include "stick_calibration.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace pc_aot {
namespace stickcal {
namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// strtof on a copy: accepts the file's floats anywhere and reports whether one was there.
bool parse_float(std::string_view s, float &out) {
    s = trim(s);
    if (s.empty() || s.size() > 64) return false;
    const std::string copy(s);
    char *end = nullptr;
    const float v = std::strtof(copy.c_str(), &end);
    if (end == copy.c_str() || (end && *end != '\0')) return false;
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_bool(std::string_view s, bool &out) {
    const std::string v = lower(trim(s));
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v.empty() || v == "0" || v == "false" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

int sector_of_angle(float angle) {
    float a = std::fmod(angle, kTau);
    if (a < 0.0f) a += kTau;
    int i = static_cast<int>(a / kTau * kSamples);
    if (i < 0) i = 0;
    if (i >= kSamples) i = kSamples - 1;
    return i;
}

// One raw magnitude as a boundary sample: finite, above the rest jitter, and no larger
// than a vector on axes in [-1, 1] can be. Anything else is not a measurement.
float sanitize_radius(float v) {
    if (!std::isfinite(v) || v <= 0.0f || v > kMaxPlausibleRadius) return 0.0f;
    return v;
}

void write_radius_line(std::string &out, const char *key, const StickCalibration &cal) {
    if (!cal.calibrated) return;
    out += key;
    out += '=';
    char buf[32];
    for (int i = 0; i < kSamples; ++i) {
        std::snprintf(buf, sizeof buf, i ? " %.4f" : "%.4f", cal.radius[i]);
        out += buf;
    }
    out += '\n';
}

void write_center_line(std::string &out, const char *key, const StickCalibration &cal) {
    if (!cal.calibrated) return;
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s=%.5f %.5f\n", key, cal.center_x, cal.center_y);
    out += buf;
}

// Parse "r r r ..." (kSamples of them) into the stick; a line with any other count or a
// value that cannot be a measurement leaves the stick uncalibrated rather than half read.
bool parse_radius_line(std::string_view value, StickCalibration &cal) {
    std::array<float, kSamples> radius{};
    int count = 0;
    size_t pos = 0;
    while (pos < value.size() && count < kSamples) {
        const size_t sp = value.find(' ', pos);
        const std::string_view tok = value.substr(pos, sp == std::string_view::npos ? sp : sp - pos);
        float v = 0.0f;
        if (!parse_float(tok, v)) return false;
        radius[count++] = sanitize_radius(v);
        if (sp == std::string_view::npos) break;
        pos = sp + 1;
        while (pos < value.size() && value[pos] == ' ') ++pos;
    }
    if (count != kSamples) return false;
    bool any = false;
    for (float v : radius) any = any || v > 0.0f;
    if (!any) return false;
    cal.radius = radius;
    cal.calibrated = true;
    return true;
}

void parse_center_line(std::string_view value, StickCalibration &cal) {
    float x = 0.0f, y = 0.0f;
    const size_t sp = value.find(' ');
    if (sp == std::string_view::npos) return;
    if (!parse_float(value.substr(0, sp), x) || !parse_float(value.substr(sp + 1), y)) return;
    // A center far from the middle of the axis range is corrupt, not a drifted stick.
    if (std::fabs(x) > 0.5f || std::fabs(y) > 0.5f) return;
    cal.center_x = x;
    cal.center_y = y;
}

} // namespace

// ---------------------------------------------------------------------------
// Collection
// ---------------------------------------------------------------------------

void CalibrationSession::reset() {
    cal_ = StickCalibration{};
    prev_x_ = prev_y_ = 0.0f;
    have_prev_ = false;
    rest_sum_x_ = rest_sum_y_ = 0.0f;
    rest_count_ = 0;
    rest_done_ = false;
}

void CalibrationSession::note(float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    x = std::clamp(x, -kMaxPlausibleRadius, kMaxPlausibleRadius);
    y = std::clamp(y, -kMaxPlausibleRadius, kMaxPlausibleRadius);
    const float len = std::hypot(x, y);

    if (!rest_done_) {
        if (len > kRestRadius) {
            // The rotation started: the still samples before it are the center, when there
            // were enough of them and they sit where a resting stick sits.
            rest_done_ = true;
            if (rest_count_ >= 4) {
                const float cx = rest_sum_x_ / static_cast<float>(rest_count_);
                const float cy = rest_sum_y_ / static_cast<float>(rest_count_);
                if (std::hypot(cx, cy) <= kMaxCenterRadius) {
                    cal_.center_x = cx;
                    cal_.center_y = cy;
                }
            }
        } else {
            rest_sum_x_ += x;
            rest_sum_y_ += y;
            ++rest_count_;
            return; // at rest: no boundary sample yet
        }
    }

    const float sx = x - cal_.center_x;
    const float sy = y - cal_.center_y;
    const float slen = std::hypot(sx, sy);
    if (slen < kMinRecordRadius) return; // crossing the middle: nothing to measure there

    if (have_prev_) note_sample(cal_, prev_x_, prev_y_, sx, sy);
    const int sector = sector_of_angle(std::atan2(sy, sx));
    cal_.radius[sector] = std::max(cal_.radius[sector], slen);
    cal_.calibrated = true; // one measured boundary sample is enough to count
    prev_x_ = sx;
    prev_y_ = sy;
    have_prev_ = true;
}

int CalibrationSession::covered() const {
    int n = 0;
    for (float v : cal_.radius)
        if (v > 0.0f) ++n;
    return n;
}

float CalibrationSession::max_radius() const {
    float m = 0.0f;
    for (float v : cal_.radius) m = std::max(m, v);
    return m;
}

bool CalibrationSession::savable() const {
    return covered() >= kMinSectorsForSave && max_radius() >= kMinSaveRadius;
}

// ---------------------------------------------------------------------------
// Geometry and reshaping
// ---------------------------------------------------------------------------

float ray_segment_distance(float ray_x, float ray_y, float p1x, float p1y, float p2x, float p2y) {
    const float dx = p2x - p1x;
    const float dy = p2y - p1y;
    // Both points on top of each other (or the segment parallel to the ray): no crossing.
    const float dot = dx * -ray_y + dy * ray_x;
    if (std::fabs(dot) < 1.0e-5f) return -1.0f;
    const float u = (p1x * ray_y - p1y * ray_x) / dot;
    if (u < -1.0e-5f || u > 1.0f + 1.0e-5f) return -1.0f;
    return (p1x * dy - p1y * dx) / dot;
}

float radius_at_angle(const std::array<float, kSamples> &radius, float angle) {
    float a = std::fmod(angle, kTau);
    if (a < 0.0f) a += kTau;
    const int i0 = sector_of_angle(a);
    const int i1 = (i0 + 1) % kSamples;
    const float a0 = kTau * static_cast<float>(i0) / kSamples;
    const float a1 = kTau * static_cast<float>(i1) / kSamples;
    const float rx = std::cos(a);
    const float ry = std::sin(a);
    const float t = ray_segment_distance(rx, ry, std::cos(a0) * radius[i0], std::sin(a0) * radius[i0],
                                         std::cos(a1) * radius[i1], std::sin(a1) * radius[i1]);
    // Neighbouring sectors are at most one step apart, so their chord always crosses the
    // ray ahead of the center; a non-positive distance means the points coincide.
    return t > 0.0f ? t : radius[i0];
}

bool resolve_radius(const StickCalibration &cal, std::array<float, kSamples> &out) {
    std::array<float, kSamples> raw{};
    int measured = 0;
    for (int i = 0; i < kSamples; ++i) {
        raw[i] = sanitize_radius(cal.radius[i]);
        if (raw[i] > 0.0f) ++measured;
    }
    out = raw;
    if (measured == 0) return false;
    if (measured == kSamples) return true;

    // A sweep that missed a sector takes the straight line between the nearest sectors it
    // did reach, on each side, so the boundary stays continuous across the gap.
    for (int i = 0; i < kSamples; ++i) {
        if (raw[i] > 0.0f) continue;
        int lo = -1, hi = -1;
        float lo_d = 0.0f, hi_d = 0.0f;
        for (int d = 1; d < kSamples; ++d) {
            if (lo < 0 && raw[(i - d + kSamples * 2) % kSamples] > 0.0f) {
                lo = (i - d + kSamples * 2) % kSamples;
                lo_d = static_cast<float>(d);
            }
            if (hi < 0 && raw[(i + d) % kSamples] > 0.0f) {
                hi = (i + d) % kSamples;
                hi_d = static_cast<float>(d);
            }
            if (lo >= 0 && hi >= 0) break;
        }
        if (lo < 0 || hi < 0) continue; // unreachable with measured >= 1
        if (lo == hi) {
            out[i] = raw[lo];
        } else {
            const float total = lo_d + hi_d;
            out[i] = (raw[lo] * hi_d + raw[hi] * lo_d) / total;
        }
    }
    return true;
}

void note_sample(StickCalibration &cal, float p1x, float p1y, float p2x, float p2y) {
    for (int i = 0; i < kSamples; ++i) {
        const float a = kTau * static_cast<float>(i) / kSamples;
        const float t = ray_segment_distance(std::cos(a), std::sin(a), p1x, p1y, p2x, p2y);
        // A chord can only ever add what one of its ends already measured, so a sweep that
        // jumps across the middle (t near or below 0) cannot grow the boundary wrongly.
        if (t > cal.radius[i]) cal.radius[i] = t;
    }
}

bool reshape(const StickCalibration &cal, float raw_x, float raw_y, float inner, float outer,
             float &out_x, float &out_y) {
    std::array<float, kSamples> radius{};
    if (!resolve_radius(cal, radius)) return false;

    const float x = raw_x - cal.center_x;
    const float y = raw_y - cal.center_y;
    const float len = std::hypot(x, y);
    if (!(len > 0.0f)) {
        out_x = out_y = 0.0f;
        return true;
    }
    float angle = std::atan2(y, x);
    if (angle < 0.0f) angle += kTau;

    const float max_dist = radius_at_angle(radius, angle);
    if (!(max_dist > 0.0f)) {
        out_x = out_y = 0.0f;
        return true;
    }

    // Normalize against the measured boundary of this direction: reaching the physical
    // edge anywhere gives 1, and everything inside scales with it, direction unchanged.
    float dist = len / max_dist;

    // Deadzones on that normalized magnitude, inner first: a percentage of the calibrated
    // shape, as Dolphin applies it, then the outer one that reaches full output before
    // the edge, then the round gate's own clamp.
    inner = std::clamp(inner, 0.0f, 0.95f);
    outer = std::clamp(outer, 0.0f, 0.50f);
    if (inner > 0.0f) dist = dist <= inner ? 0.0f : (dist - inner) / (1.0f - inner);
    if (outer > 0.0f) {
        const float full = 1.0f - outer;
        dist = dist >= full ? 1.0f : dist / full;
    }
    if (dist > 1.0f) dist = 1.0f;

    out_x = std::cos(angle) * dist;
    out_y = std::sin(angle) * dist;
    return true;
}

void apply_deadzone(float x, float y, float inner, float outer, float &out_x, float &out_y) {
    const float len = std::hypot(x, y);
    if (!(len > 0.0f)) {
        out_x = out_y = 0.0f;
        return;
    }
    inner = std::clamp(inner, 0.0f, 0.95f);
    outer = std::clamp(outer, 0.0f, 0.50f);
    float mag = len;
    if (inner > 0.0f) mag = mag <= inner ? 0.0f : (mag - inner) / (1.0f - inner);
    if (outer > 0.0f) {
        const float full = 1.0f - outer;
        mag = mag >= full ? 1.0f : mag / full;
    }
    if (mag > 1.0f) mag = 1.0f;
    const float s = mag / len;
    out_x = x * s;
    out_y = y * s;
}

void clamp_stick(int32_t &x, int32_t &y) {
    const double dx = static_cast<double>(x);
    const double dy = static_cast<double>(y);
    const double len = std::hypot(dx, dy);
    if (len > 32767.0) {
        const double s = 32767.0 / len;
        x = static_cast<int32_t>(std::lround(dx * s));
        y = static_cast<int32_t>(std::lround(dy * s));
    }
}

namespace {

// The pipeline's original deadzone math, kept operation for operation so a controller
// without a profile produces exactly the numbers it produced before calibration.
void apply_deadzone_int(float x, float y, float deadzone, int32_t &out_x, int32_t &out_y) {
    const float len = std::hypot(x, y);
    if (len <= deadzone || deadzone >= 0.99f) {
        out_x = 0;
        out_y = 0;
        return;
    }
    const float mag = std::min(1.0f, (len - deadzone) / (1.0f - deadzone));
    const float s = (mag / len) * 32767.0f;
    out_x = static_cast<int32_t>(std::lround(x * s));
    out_y = static_cast<int32_t>(std::lround(y * s));
    clamp_stick(out_x, out_y);
}

} // namespace

void process(const ControllerCalibration *profile, bool left, float raw_x, float raw_y,
             float global_deadzone, int32_t &out_x, int32_t &out_y) {
    if (!profile || !profile->active()) {
        apply_deadzone_int(raw_x, raw_y, global_deadzone, out_x, out_y);
        return;
    }
    const float inner = profile->inner_deadzone;
    const float outer = profile->outer_deadzone;
    float fx = 0.0f;
    float fy = 0.0f;
    const StickCalibration &cal = profile->stick(left);
    const bool reshaped = profile->enabled(left) && cal.calibrated &&
                          reshape(cal, raw_x, raw_y, inner, outer, fx, fy);
    if (!reshaped) {
        // This stick has no boundary of its own, but the profile owns the controller's
        // deadzones, so they still apply (and nothing is applied twice).
        apply_deadzone(raw_x, raw_y, inner, outer, fx, fy);
    }
    out_x = static_cast<int32_t>(std::lround(std::clamp(fx, -1.0f, 1.0f) * 32767.0f));
    out_y = static_cast<int32_t>(std::lround(std::clamp(fy, -1.0f, 1.0f) * 32767.0f));
    clamp_stick(out_x, out_y);
}

std::string make_controller_id(const char *guid, const char *serial, uint16_t vendor,
                              uint16_t product, const char *name) {
    std::string id;
    if (guid && *guid) {
        id = guid;
        // Two identical units share a GUID; their serials keep them apart so calibrating
        // one never overwrites the other. A pad that stops reporting its serial falls
        // back to the plain GUID, which reads its profile again instead of a wrong one.
        if (serial && *serial) {
            id += '-';
            id += serial;
        }
    } else {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%04x:%04x", unsigned(vendor), unsigned(product));
        id = buf;
        id += ':';
        id += (name && *name) ? name : "unknown";
    }
    // One ini section per line: keep it to characters that need no escaping, and short
    // enough that a long device name cannot make the file unwieldy.
    for (char &c : id) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == '.' || c == '_' || c == '-' || c == ':')) c = '_';
    }
    if (id.size() > 128) id.resize(128);
    return id;
}

// ---------------------------------------------------------------------------
// The file
// ---------------------------------------------------------------------------

std::string serialize(const std::vector<ControllerCalibration> &profiles) {
    std::string out;
    out += "; inkypaint joystick calibration\n";
    out += "version=" + std::to_string(kFormatVersion) + "\n";
    for (const ControllerCalibration &p : profiles) {
        if (p.id.empty()) continue;
        out += "\n[" + p.id + "]\n";
        std::string name = p.name;
        for (char &c : name)
            if (c == '\n' || c == '\r') c = ' ';
        out += "name=" + name + "\n";
        out += p.left_enabled ? "left_enabled=1\n" : "left_enabled=0\n";
        out += p.right_enabled ? "right_enabled=1\n" : "right_enabled=0\n";
        char buf[64];
        std::snprintf(buf, sizeof buf, "inner_deadzone=%.3f\n", p.inner_deadzone);
        out += buf;
        std::snprintf(buf, sizeof buf, "outer_deadzone=%.3f\n", p.outer_deadzone);
        out += buf;
        write_center_line(out, "left_center", p.left);
        write_radius_line(out, "left_radius", p.left);
        write_center_line(out, "right_center", p.right);
        write_radius_line(out, "right_radius", p.right);
    }
    return out;
}

bool parse(std::string_view text, std::vector<ControllerCalibration> &out) {
    out.clear();
    bool version_seen = false;
    ControllerCalibration *current = nullptr;
    std::string line;
    std::istringstream stream{std::string(text)};
    while (std::getline(stream, line)) {
        const std::string_view s = trim(line);
        if (s.empty() || s.front() == ';' || s.front() == '#') continue;
        if (s.front() == '[' && s.back() == ']') {
            const std::string id(trim(s.substr(1, s.size() - 2)));
            if (id.empty()) {
                current = nullptr;
                continue;
            }
            // A repeated section keeps the first: one entry per controller, never a merge
            // of two profiles that happen to share an id.
            bool seen = false;
            for (const ControllerCalibration &p : out)
                if (p.id == id) seen = true;
            if (seen) {
                current = nullptr;
                continue;
            }
            out.push_back(ControllerCalibration{});
            out.back().id = id;
            current = &out.back();
            continue;
        }
        const size_t eq = s.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = trim(s.substr(0, eq));
        const std::string_view value = trim(s.substr(eq + 1));

        if (key == "version") {
            int v = 0;
            bool ok = true;
            for (char c : value)
                if (c < '0' || c > '9') ok = false;
            if (ok && !value.empty()) v = std::atoi(std::string(value).c_str());
            if (v != kFormatVersion) {
                // A file from another version is not guessed at: no profile from it is
                // applied, which leaves every controller on the plain deadzone.
                out.clear();
                return false;
            }
            version_seen = true;
            continue;
        }
        if (!current) continue;
        if (key == "name") {
            current->name = std::string(value);
        } else if (key == "left_enabled") {
            parse_bool(value, current->left_enabled);
        } else if (key == "right_enabled") {
            parse_bool(value, current->right_enabled);
        } else if (key == "inner_deadzone") {
            float v = 0.0f;
            if (parse_float(value, v)) current->inner_deadzone = std::clamp(v, 0.0f, 0.95f);
        } else if (key == "outer_deadzone") {
            float v = 0.0f;
            if (parse_float(value, v)) current->outer_deadzone = std::clamp(v, 0.0f, 0.50f);
        } else if (key == "left_center") {
            parse_center_line(value, current->left);
        } else if (key == "right_center") {
            parse_center_line(value, current->right);
        } else if (key == "left_radius") {
            StickCalibration cal = current->left;
            if (parse_radius_line(value, cal)) current->left = cal;
        } else if (key == "right_radius") {
            StickCalibration cal = current->right;
            if (parse_radius_line(value, cal)) current->right = cal;
        }
        // Unknown keys are ignored so a later version can add fields without breaking this
        // reader; a section without a version line is not trusted either.
    }
    if (!version_seen) {
        out.clear();
        return false;
    }
    return true;
}

bool load_file(const std::filesystem::path &path, std::vector<ControllerCalibration> &out) {
    out.clear();
    if (path.empty()) return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream buf;
    buf << file.rdbuf();
    return parse(buf.str(), out);
}

bool save_file(const std::filesystem::path &path,
               const std::vector<ControllerCalibration> &profiles) {
    if (path.empty()) return false;
    // Write-then-replace so a crash mid-write cannot leave a half file for the runtime to
    // read as calibration.
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        const std::string text = serialize(profiles);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!file) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

// ---------------------------------------------------------------------------
// The runtime's store
// ---------------------------------------------------------------------------

void Store::set_path(const std::filesystem::path &path) {
    std::lock_guard lock(mutex_);
    path_ = path;
    env_ready_ = true;
    reload_locked();
}

void Store::init_env_locked() {
    if (env_ready_) return;
    env_ready_ = true;
    if (const char *p = std::getenv("DM_PC_STICKCAL"); p && *p) {
        path_ = p;
    } else if (const char *ini = std::getenv("DM_PC_SETTINGS_INI"); ini && *ini) {
        path_ = std::filesystem::path(ini);
        path_.replace_extension(".stickcal");
    }
    reload_locked();
}

void Store::reload_locked() {
    std::error_code ec;
    if (path_.empty()) {
        profiles_.clear();
        mtime_ = {};
        loaded_ = false;
        return;
    }
    const auto mtime = std::filesystem::last_write_time(path_, ec);
    if (ec) {
        // No file (yet): no profiles, and nothing to re-read until one appears.
        profiles_.clear();
        mtime_ = {};
        loaded_ = false;
        return;
    }
    if (loaded_ && mtime == mtime_) return;
    std::vector<ControllerCalibration> parsed;
    load_file(path_, parsed); // a file this build cannot read disables calibration
    profiles_ = std::move(parsed);
    mtime_ = mtime;
    loaded_ = true;
}

void Store::process(std::string_view id, bool left, float raw_x, float raw_y, float global_deadzone,
                    int32_t &out_x, int32_t &out_y) {
    std::lock_guard lock(mutex_);
    if (!env_ready_) init_env_locked();
    // The launcher saves while the game may be running: pick a changed file up within about
    // half a second, cheaply, without a watcher thread.
    if ((polls_++ % 64u) == 0u) reload_locked();
    const ControllerCalibration *profile = nullptr;
    for (const ControllerCalibration &p : profiles_) {
        if (p.id == id) {
            profile = &p;
            break;
        }
    }
    if (!profile || !profile->active()) {
        apply_deadzone_int(raw_x, raw_y, global_deadzone, out_x, out_y);
        return;
    }
    stickcal::process(profile, left, raw_x, raw_y, global_deadzone, out_x, out_y);
}

bool Store::copy_profile(std::string_view id, ControllerCalibration &out) const {
    std::lock_guard lock(mutex_);
    for (const ControllerCalibration &p : profiles_) {
        if (p.id == id) {
            out = p;
            return true;
        }
    }
    return false;
}

std::filesystem::path Store::path() const {
    std::lock_guard lock(mutex_);
    return path_;
}

Store &store() {
    static Store instance;
    return instance;
}

} // namespace stickcal
} // namespace pc_aot
