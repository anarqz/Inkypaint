// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Dolphin-style directional analog stick calibration, after Dolphin Emulator's
// InputCommon/ControllerEmu/StickGate.{h,cpp} (Copyright 2018 Dolphin Emulator Project,
// GPL-2.0-or-later): the stick's measured travel boundary, stored as the maximum radius at
// each of 32 evenly spaced angles, reshaped at run time onto the circular gate the game
// expects. A stick that only reaches 82% north-east then produces the same full deflection
// there as anywhere else, without a global sensitivity multiplier.
//
// The math lives here with no SDL, Qt or engine dependency so the same code collects the
// samples (the Qt launcher's calibration page) and applies them (the PC runtime's pad poll
// path). Only the store touches the file; only the callers know where input comes from.

#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace pc_aot {
namespace stickcal {

// Dolphin's ReshapableInput::CALIBRATION_SAMPLE_COUNT: the input radius at each of 32
// evenly spaced angles around the circle.
inline constexpr int kSamples = 32;
// Bumped when the file layout changes; a file with another version is ignored, which
// leaves every controller uncalibrated rather than misread.
inline constexpr int kFormatVersion = 1;
inline constexpr float kTau = 6.28318530717958647692f;

// Collecting a boundary below this radius would only amplify rest jitter, and a stored
// profile whose furthest sample is below it means the stick was never pushed out.
inline constexpr float kMinRecordRadius = 0.20f;
inline constexpr float kMinSaveRadius = 0.30f;
// Sectors (of kSamples) that must hold a sample before the profile may be stored; the
// rest are interpolated, so a nearly complete sweep still stores predictably.
inline constexpr int kMinSectorsForSave = 24;
// The stick at rest, before the first movement, sets the center.
inline constexpr float kRestRadius = 0.35f;
inline constexpr float kMaxCenterRadius = 0.30f;
// A raw magnitude cannot exceed sqrt(2) on axes in [-1, 1]; anything above this in a
// saved file is corrupt data and becomes a missing sample.
inline constexpr float kMaxPlausibleRadius = 1.45f;

// One stick's saved boundary. radius[i] is the largest raw magnitude seen at the angle
// i * kTau / kSamples; 0 means the sweep never reached that sector.
struct StickCalibration {
    bool calibrated = false;
    float center_x = 0.0f;
    float center_y = 0.0f;
    std::array<float, kSamples> radius{};
};

// One controller's profile. `id` is the controller identity the file is keyed by (see
// make_controller_id) and `name` is only for the settings UI.
struct ControllerCalibration {
    std::string id;
    std::string name;
    bool left_enabled = false;
    bool right_enabled = false;
    // A profile with a stick enabled owns both deadzones for its controller, in place of
    // the global stick deadzone, so nothing is ever applied twice.
    float inner_deadzone = 0.20f;
    float outer_deadzone = 0.0f;
    StickCalibration left;
    StickCalibration right;

    const StickCalibration &stick(bool left_stick) const { return left_stick ? left : right; }
    StickCalibration &stick(bool left_stick) { return left_stick ? left : right; }
    bool enabled(bool left_stick) const { return left_stick ? left_enabled : right_enabled; }
    void set_enabled(bool left_stick, bool on) { (left_stick ? left_enabled : right_enabled) = on; }
    // True when at least one stick's correction is on and has a stored boundary: the state
    // in which this profile replaces the global deadzone and reshapes input.
    bool active() const {
        return (left_enabled && left.calibrated) || (right_enabled && right.calibrated);
    }
};

// The controller id a profile is keyed by. The SDL GUID when the driver gives one (the
// same string the launcher and the runtime both derive from SDL3), plus the pad's serial
// when it reports one so two units of the same model do not share a profile; else the
// vendor and product ids with the device name, sanitized so it stays one ini section.
// Saving replaces only this id's entry: every other controller's profile in the file is
// kept, and the UI shows the name the profile was saved with.
std::string make_controller_id(const char *guid, const char *serial, uint16_t vendor,
                              uint16_t product, const char *name);

// ---------------------------------------------------------------------------
// Collection (the calibration page feeds raw samples in; nothing here knows about SDL)
// ---------------------------------------------------------------------------

class CalibrationSession {
public:
    // Forget everything, including the center estimate: Retry and Start both begin here.
    void reset();

    // One raw stick sample, x right and y up, either axis in [-1, 1] as SDL reports it
    // after the y flip. Samples are chained: each new one extends the boundary polygon
    // with the chord from the previous one, the way Dolphin's UpdateCalibrationData does.
    void note(float x, float y);

    const StickCalibration &stick() const { return cal_; }
    // The center found while the stick was still at rest (0 when it was already moving).
    float center_x() const { return cal_.center_x; }
    float center_y() const { return cal_.center_y; }
    int covered() const;
    float coverage() const { return static_cast<float>(covered()) / kSamples; }
    float max_radius() const;
    bool complete() const { return covered() == kSamples; }
    // Enough of the boundary was seen to store: most sectors reached, and the stick was
    // actually pushed toward the edge. A session below this is discarded, never saved.
    bool savable() const;

private:
    StickCalibration cal_;
    float prev_x_ = 0.0f;
    float prev_y_ = 0.0f;
    bool have_prev_ = false;
    float rest_sum_x_ = 0.0f;
    float rest_sum_y_ = 0.0f;
    int rest_count_ = 0;
    bool rest_done_ = false;
};

// ---------------------------------------------------------------------------
// Geometry and reshaping (Dolphin's ray/chord interpolation and Reshape)
// ---------------------------------------------------------------------------

// Distance along the unit ray (ray_x, ray_y) to where it crosses the segment p1-p2, or a
// negative value when it does not cross it. Dolphin's GetRayLineIntersection.
float ray_segment_distance(float ray_x, float ray_y, float p1x, float p1y, float p2x, float p2y);

// The calibrated radius at an angle in [0, kTau): the ray at that angle against the chord
// between the two neighbouring samples (Dolphin's GetCalibrationDataRadiusAtAngle).
float radius_at_angle(const std::array<float, kSamples> &radius, float angle);

// Fill the sectors a sweep never reached from their neighbours, in place, so a nearly
// complete profile interpolates instead of dividing by zero. False when no sector holds
// a usable sample at all: nothing was measured, so there is no boundary to reshape to.
bool resolve_radius(const StickCalibration &cal, std::array<float, kSamples> &out);

// Grow the boundary with one observed chord (Dolphin's UpdateCalibrationData): every
// sector's ray that the segment from (p1) to (p2) crosses takes the larger of what it
// already had and the crossing distance.
void note_sample(StickCalibration &cal, float p1x, float p1y, float p2x, float p2y);

// Correct one raw stick vector: subtract the calibrated center, divide by the boundary
// radius at that angle (interpolated between the neighbouring samples), apply the inner
// and then the outer deadzone to that normalized magnitude, and put the result back on
// the unit circle so the direction is preserved and the magnitude never exceeds 1.
// False when the calibration holds no usable boundary: the caller falls back to the plain
// deadzone, so a broken profile behaves like no profile at all.
bool reshape(const StickCalibration &cal, float raw_x, float raw_y, float inner, float outer,
             float &out_x, float &out_y);

// Radial deadzone on an already-normalized magnitude: 0 inside `inner`, then rescaled to
// fill [0, 1]; `outer` (0 for none) reaches full output before magnitude 1.
void apply_deadzone(float x, float y, float inner, float outer, float &out_x, float &out_y);

// The input pipeline for one stick: the saved profile when this controller has one and
// its correction is on (calibration, then inner deadzone, then outer deadzone), otherwise
// exactly the plain global deadzone the pipeline used before calibration existed.
// x and y are raw in [-1, 1] with y already flipped to the Switch's up-positive frame;
// out is the Npad int32 range.
void process(const ControllerCalibration *profile, bool left, float raw_x, float raw_y,
             float global_deadzone, int32_t &out_x, int32_t &out_y);

// Radius-32767 clamping of an Npad vector (KbmInput::clamp_stick, moved here so the
// launcher's copy of this file stays standalone).
void clamp_stick(int32_t &x, int32_t &y);

// ---------------------------------------------------------------------------
// The file: one ini, sections keyed by controller id, written by the launcher and read
// by the runtime. Anything unreadable in a section leaves that controller uncalibrated.
// ---------------------------------------------------------------------------

std::string serialize(const std::vector<ControllerCalibration> &profiles);
bool parse(std::string_view text, std::vector<ControllerCalibration> &out);
bool load_file(const std::filesystem::path &path, std::vector<ControllerCalibration> &out);
bool save_file(const std::filesystem::path &path, const std::vector<ControllerCalibration> &profiles);

// The runtime's side: profiles from <settings ini>.stickcal (or DM_PC_STICKCAL), reloaded
// when the file changes so a calibration saved while the game runs takes effect without a
// restart, and applied per connected controller.
class Store {
public:
    // Load this file now (empty path clears every profile).
    void set_path(const std::filesystem::path &path);
    // Apply the saved profile for this controller id, or the plain global deadzone when
    // there is none. Also the store's throttled reload point: called from the input poll.
    void process(std::string_view id, bool left, float raw_x, float raw_y, float global_deadzone,
                 int32_t &out_x, int32_t &out_y);
    // Copy out the profile for this id; false when the controller has none. Reads the
    // file's path on first use, so call process() (the input poll) or set_path() first.
    bool copy_profile(std::string_view id, ControllerCalibration &out) const;
    std::filesystem::path path() const;

private:
    void init_env_locked();
    void reload_locked();
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    std::vector<ControllerCalibration> profiles_;
    std::filesystem::file_time_type mtime_{};
    bool env_ready_ = false;
    bool loaded_ = false;
    unsigned polls_ = 0;
};

// Process-wide store, as global_kbm_input() is for the keyboard and mouse settings.
Store &store();

} // namespace stickcal
} // namespace pc_aot
