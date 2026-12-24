// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
//
// Automated tests for the Dolphin-style stick calibration (stick_calibration.{h,cpp}).
// Every number here is synthetic: axes in [-1, 1] are generated from known shapes (a
// circular and an elliptical gate, a rest offset), never measured on hardware, so these
// tests prove the algorithm and the file format, not a particular controller's behaviour.
//
// The twelve scenarios:
//   1. the fixed 32-sample angular layout and angle -> radius lookup,
//   2. session collection: center from rest, boundary growth, coverage and save gates,
//   3. directional reshaping: a weak direction is boosted, direction is preserved,
//   4. Dolphin's ray/chord interpolation and gap filling of an incomplete sweep,
//   5. the inner deadzone applies to the calibrated magnitude (after calibration),
//   6. the outer deadzone applies after the inner one and before the clamp,
//   7. left and right sticks are calibrated independently,
//   8. controllers are independent and saving one never overwrites another,
//   9. save/load round-trip and survival across a restart,
//  10. no profile (or a disabled one) is bit-identical to the old deadzone pipeline,
//  11. invalid or incomplete data is tolerated and never applied wrongly,
//  12. the runtime store picks a changed file up without a restart, from the env path.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "stick_calibration.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace pc_aot::stickcal;

static int g_checks = 0;

#define CHECK(x)                                                                 \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(x)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);     \
            return 1;                                                            \
        }                                                                        \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                    \
    do {                                                                         \
        ++g_checks;                                                              \
        const double va = (a), vb = (b), vt = (tol);                             \
        if (!(std::fabs(va - vb) <= vt)) {                                       \
            std::fprintf(stderr, "FAIL %s:%d: |%s - %s| = |%g - %g| > %g\n",      \
                         __FILE__, __LINE__, #a, #b, va, vb, vt);                \
            return 1;                                                            \
        }                                                                        \
    } while (0)

// The deadzone pipeline exactly as it stood before calibration existed
// (KbmInput::apply_radial_deadzone), for scenario 10's bit-for-bit comparison.
static void legacy(float x, float y, float deadzone, int32_t &out_x, int32_t &out_y) {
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

// The ellipse a calibration was taken from: semi-axis a along x, b along y. The stored
// radius at angle t is the distance to that ellipse along the ray at t.
static float ellipse_radius(float t, float a, float b) {
    const float c = std::cos(t), s = std::sin(t);
    return a * b / std::sqrt(b * b * c * c + a * a * s * s);
}

static StickCalibration ellipse_cal(float a, float b) {
    StickCalibration cal;
    cal.calibrated = true;
    for (int i = 0; i < kSamples; ++i)
        cal.radius[i] = ellipse_radius(kTau * static_cast<float>(i) / kSamples, a, b);
    return cal;
}

// The absolute difference between two angles, wrapped to the shorter way around.
static double angle_delta(double a, double b) {
    const double tau = 6.283185307179586;
    double d = std::fmod(a - b, tau);
    if (d < 0.0) d += tau;
    if (d > tau / 2.0) d -= tau;
    return std::fabs(d);
}

static ControllerCalibration ellipse_profile(const std::string &id, float a, float b) {
    ControllerCalibration p;
    p.id = id;
    p.name = "Synthetic Pad";
    p.left_enabled = true;
    p.left = ellipse_cal(a, b);
    return p;
}

static fs::path test_dir() {
    const fs::path dir = fs::temp_directory_path() / "inkypaint_stickcal_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

#ifdef _WIN32
static void set_env(const char *name, const char *value) { _putenv_s(name, value); }
static void clear_env(const char *name) { _putenv_s(name, ""); }
#else
static void set_env(const char *name, const char *value) { setenv(name, value, 1); }
static void clear_env(const char *name) { unsetenv(name); }
#endif

// ---------------------------------------------------------------------------
// Scenario 1: the fixed 32-sample angular layout.
// ---------------------------------------------------------------------------
static int scenario_layout() {
    CHECK(kSamples == 32);
    CHECK(kFormatVersion == 1);

    std::array<float, kSamples> radius{};
    for (int i = 0; i < kSamples; ++i) radius[i] = 0.5f + 0.01f * static_cast<float>(i);

    // At a sample's own angle the lookup returns that sample (the chord's start point).
    for (int i = 0; i < kSamples; i += 5) {
        const float a = kTau * static_cast<float>(i) / kSamples;
        CHECK_NEAR(radius_at_angle(radius, a), radius[i], 1e-4);
        // Angles are periodic: a full turn away, and a negative angle, are the same ray.
        CHECK_NEAR(radius_at_angle(radius, a + kTau), radius[i], 1e-4);
        CHECK_NEAR(radius_at_angle(radius, a - kTau), radius[i], 1e-4);
    }
    // Between two samples the crossing lies on their chord: between the two radii
    // (up to the chord's slight dip toward the origin).
    const float mid = kTau * 0.5f / kSamples; // halfway into sector 0
    const float r = radius_at_angle(radius, mid);
    CHECK(r >= radius[0] * 0.98f && r <= std::max(radius[0], radius[1]));
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 2: session collection, coverage and the save gates.
// ---------------------------------------------------------------------------
static int scenario_session() {
    CalibrationSession s;
    CHECK(s.covered() == 0);
    CHECK(!s.complete());
    CHECK(!s.savable());
    CHECK(s.max_radius() == 0.0f);

    // At rest: samples accumulate as the center estimate, nothing is recorded.
    for (int i = 0; i < 8; ++i) s.note(0.05f, -0.03f);
    CHECK(s.covered() == 0);

    // A full sweep of an elliptical gate (a=0.9 east, b=0.55 north) around the rest
    // position: 128 points, one every 2.8125 degrees, so every 32-degree sector gets
    // an exact sample on its own angle.
    const float cx = 0.05f, cy = -0.03f;
    for (int k = 0; k < 128; ++k) {
        const float t = kTau * static_cast<float>(k) / 128.0f;
        const float r = ellipse_radius(t, 0.9f, 0.55f);
        s.note(cx + r * std::cos(t), cy + r * std::sin(t));
    }
    // The still samples before the first movement became the center.
    CHECK_NEAR(s.center_x(), cx, 1e-5);
    CHECK_NEAR(s.center_y(), cy, 1e-5);
    CHECK(s.complete());
    CHECK(s.covered() == kSamples);
    CHECK_NEAR(s.coverage(), 1.0f, 1e-6);
    CHECK(s.savable());
    // The stored boundary is the gate itself, east and north included.
    CHECK_NEAR(s.stick().radius[0], 0.9f, 0.02);  // sector 0: east
    CHECK_NEAR(s.stick().radius[8], 0.55f, 0.02); // sector 8: north
    CHECK(s.max_radius() > 0.85f && s.max_radius() < 0.95f);
    CHECK(s.stick().calibrated);

    // Start / Retry: everything, center included, is forgotten.
    s.reset();
    CHECK(s.covered() == 0);
    CHECK(s.center_x() == 0.0f && s.center_y() == 0.0f);
    CHECK(!s.stick().calibrated);

    // A gate too weak to save: complete, but never past kMinSaveRadius. The sweep runs
    // around an offset center so the session starts (its first point passes the rest
    // threshold) while every recorded radius stays under the save floor.
    CalibrationSession weak;
    for (int i = 0; i < 6; ++i) weak.note(0.28f, 0.0f);
    weak.note(0.53f, 0.0f); // the push that starts the rotation
    for (int k = 0; k < 128; ++k) {
        const float t = kTau * static_cast<float>(k) / 128.0f;
        weak.note(0.28f + 0.25f * std::cos(t), 0.25f * std::sin(t));
    }
    CHECK(weak.complete());
    CHECK(weak.max_radius() < kMinSaveRadius);
    CHECK(!weak.savable()); // complete is not enough: it was barely pushed out

    // A half sweep: most sectors missing, so the save is blocked by coverage.
    CalibrationSession half;
    half.note(1.0f, 0.0f);
    for (int k = 0; k <= 64; ++k) {
        const float t = kTau * static_cast<float>(k) / 128.0f;
        half.note(std::cos(t), std::sin(t));
    }
    CHECK(!half.complete());
    CHECK(half.covered() < kMinSectorsForSave);
    CHECK(!half.savable());
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 3: directional reshaping.
// ---------------------------------------------------------------------------
static int scenario_reshape() {
    const StickCalibration cal = ellipse_cal(1.0f, 0.5f); // reaches 1.0 east, 0.5 north

    // Full deflection of the gate is 1 everywhere, whatever direction it is in.
    for (float t : {0.0f, 1.1f, kTau * 0.25f, 2.4f, 4.7f, 5.9f}) {
        const float r = ellipse_radius(t, 1.0f, 0.5f);
        float ox = 0.0f, oy = 0.0f;
        CHECK(reshape(cal, r * std::cos(t), r * std::sin(t), 0.0f, 0.0f, ox, oy));
        CHECK_NEAR(std::hypot(ox, oy), 1.0f, 0.03);
        // The direction is untouched: out lies on the same ray as in.
        CHECK(angle_delta(std::atan2(oy, ox), t) < 1e-4);
    }

    // The same physical magnitude maps differently per direction: 40% of the gate's
    // reach east is 0.4, north (the weak direction) is 0.8. This is the whole point of
    // the calibration, and it is what a global sensitivity multiplier cannot do.
    float ox = 0.0f, oy = 0.0f;
    CHECK(reshape(cal, 0.4f, 0.0f, 0.0f, 0.0f, ox, oy));
    CHECK_NEAR(std::hypot(ox, oy), 0.4f, 0.02);
    CHECK(reshape(cal, 0.0f, 0.4f, 0.0f, 0.0f, ox, oy));
    CHECK_NEAR(std::hypot(ox, oy), 0.8f, 0.02);
    CHECK_NEAR(ox, 0.0f, 1e-6);

    // Past the calibrated edge clamps to 1, never beyond.
    CHECK(reshape(cal, 1.4f, 0.0f, 0.0f, 0.0f, ox, oy));
    CHECK_NEAR(std::hypot(ox, oy), 1.0f, 1e-4);

    // The stick at dead center is zero, and a profile without any measured boundary
    // refuses to reshape (the caller then falls back to the plain deadzone).
    CHECK(reshape(cal, 0.0f, 0.0f, 0.1f, 0.0f, ox, oy));
    CHECK(ox == 0.0f && oy == 0.0f);
    StickCalibration empty;
    CHECK(!reshape(empty, 0.5f, 0.0f, 0.0f, 0.0f, ox, oy));
    StickCalibration zeros = cal;
    zeros.radius.fill(0.0f);
    CHECK(!reshape(zeros, 0.5f, 0.0f, 0.0f, 0.0f, ox, oy));
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 4: Dolphin's ray/chord interpolation and gap filling.
// ---------------------------------------------------------------------------
static int scenario_geometry() {
    // A ray at +x crossing the vertical segment x=0.5 at half the distance.
    CHECK_NEAR(ray_segment_distance(1.0f, 0.0f, 0.5f, -1.0f, 0.5f, 1.0f), 0.5f, 1e-6);
    // Behind the origin: no crossing (a negative distance).
    CHECK(ray_segment_distance(1.0f, 0.0f, -0.5f, -1.0f, -0.5f, 1.0f) < 0.0f);
    // Parallel to the ray, and a segment the ray never reaches along its length.
    CHECK(ray_segment_distance(1.0f, 0.0f, 1.0f, -1.0f, 2.0f, -1.0f) < 0.0f);
    CHECK(ray_segment_distance(1.0f, 0.0f, 0.5f, 1.0f, 0.5f, 2.0f) < 0.0f);
    // Both ends on top of each other.
    CHECK(ray_segment_distance(1.0f, 0.0f, 0.5f, 0.0f, 0.5f, 0.0f) < 0.0f);

    // Two neighbouring samples at radius 1: half a sector in, the chord sits at
    // cos(halfstep) of the arc, exactly the chord crossing.
    std::array<float, kSamples> radius{};
    radius[0] = radius[1] = 1.0f;
    CHECK_NEAR(radius_at_angle(radius, kTau * 0.5f / kSamples),
               std::cos(kTau * 0.5f / kSamples), 1e-4);

    // An incomplete sweep: gaps are filled from the nearest measured sectors on each
    // side, in proportion, so the boundary stays continuous and never divides by zero.
    StickCalibration gap;
    gap.calibrated = true;
    gap.radius[0] = 1.0f;
    gap.radius[10] = 0.5f;
    std::array<float, kSamples> resolved{};
    CHECK(resolve_radius(gap, resolved));
    CHECK_NEAR(resolved[5], 0.75f, 1e-5); // exactly between sectors 0 and 10
    CHECK_NEAR(resolved[0], 1.0f, 1e-6);
    CHECK_NEAR(resolved[10], 0.5f, 1e-6);
    for (int i = 0; i < kSamples; ++i) CHECK(resolved[i] > 0.0f);

    // A single measured sector fills the whole circle with it.
    StickCalibration one;
    one.calibrated = true;
    one.radius[7] = 0.8f;
    CHECK(resolve_radius(one, resolved));
    for (int i = 0; i < kSamples; ++i) CHECK_NEAR(resolved[i], 0.8f, 1e-6);

    // Nothing measured at all: there is no boundary to reshape to.
    StickCalibration none;
    CHECK(!resolve_radius(none, resolved));

    // A measured value above what axes in [-1, 1] can produce is corrupt: it becomes a
    // gap (filled from the neighbours), not a boundary a stick can never reach.
    StickCalibration corrupt = one;
    corrupt.radius[7] = 9.9f;
    corrupt.radius[8] = 0.6f;
    CHECK(resolve_radius(corrupt, resolved));
    CHECK(resolved[7] < 1.5f);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 5: the inner deadzone applies after calibration.
// ---------------------------------------------------------------------------
static int scenario_inner_deadzone() {
    // North is the weak direction: the gate reaches only 0.5 there.
    ControllerCalibration p = ellipse_profile("pad", 1.0f, 0.5f);
    p.inner_deadzone = 0.2f;
    p.outer_deadzone = 0.0f;

    int32_t x = 0, y = 0;
    // Half of the calibrated reach north (raw 0.25 = 0.5 * 0.5) normalizes to 0.5,
    // then the inner deadzone rescales it to (0.5 - 0.2) / 0.8 = 0.375.
    // If the deadzone had run first on the raw 0.25 the answer would be 0.0625, so
    // this pins the order: calibration, then deadzone.
    process(&p, true, 0.0f, 0.25f, 0.4f, x, y);
    CHECK_NEAR(std::fabs(static_cast<double>(y)) / 32767.0, 0.375, 0.02);
    CHECK(x == 0);

    // Inside the inner deadzone: zero, whatever the global deadzone says (the profile
    // owns the deadzone for its controller, nothing is applied twice).
    process(&p, true, 0.0f, 0.075f, 0.4f, x, y); // 0.15 of the reach
    CHECK(x == 0 && y == 0);
    // Exactly at the edge of the deadzone is still zero.
    process(&p, true, 0.0f, 0.10f, 0.4f, x, y); // 0.20 of the reach
    CHECK(x == 0 && y == 0);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 6: the outer deadzone applies after the inner one, before the clamp.
// ---------------------------------------------------------------------------
static int scenario_outer_deadzone() {
    float ox = 0.0f, oy = 0.0f;

    // Inner 0.2, outer 0.1: full output from 0.9 of the gate on.
    apply_deadzone(0.5f, 0.0f, 0.2f, 0.1f, ox, oy);
    // (0.5 - 0.2) / 0.8 = 0.375, then / 0.9
    CHECK_NEAR(ox, 0.375 / 0.9, 1e-5);
    apply_deadzone(1.0f, 0.0f, 0.2f, 0.1f, ox, oy);
    CHECK_NEAR(ox, 1.0f, 1e-6); // the physical edge is full output
    apply_deadzone(0.95f, 0.0f, 0.2f, 0.1f, ox, oy);
    CHECK_NEAR(ox, 1.0f, 1e-6); // 0.9375 after inner is past 0.9

    // Order matters and is fixed: inner first. Outer first would give 0.4444 here.
    ControllerCalibration p = ellipse_profile("pad", 1.0f, 1.0f); // circle gate
    p.inner_deadzone = 0.2f;
    p.outer_deadzone = 0.1f;
    int32_t x = 0, y = 0;
    process(&p, true, 0.5f, 0.0f, 0.0f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, 0.375 / 0.9, 0.01);
    CHECK_NEAR(static_cast<double>(y) / 32767.0, 0.0, 1e-6);

    // Outer deadzone alone: 0.45 of the gate reaches full output at 0.9.
    apply_deadzone(0.45f, 0.0f, 0.0f, 0.1f, ox, oy);
    CHECK_NEAR(ox, 0.5f, 1e-5);
    apply_deadzone(0.2f, 0.0f, 0.0f, 0.1f, ox, oy);
    CHECK_NEAR(ox, 0.2f / 0.9, 1e-5);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 7: left and right sticks are independent.
// ---------------------------------------------------------------------------
static int scenario_per_stick() {
    ControllerCalibration p = ellipse_profile("pad", 1.0f, 0.5f); // left calibrated
    p.inner_deadzone = 0.2f;
    p.outer_deadzone = 0.0f;
    CHECK(p.active());
    CHECK(!p.right_enabled);
    CHECK(!p.right.calibrated);

    int32_t x = 0, y = 0;
    // The left stick is reshaped against its own gate (scenario 5's number)...
    process(&p, true, 0.0f, 0.25f, 0.4f, x, y);
    CHECK_NEAR(std::fabs(static_cast<double>(y)) / 32767.0, 0.375, 0.02);

    // ...while the right stick, uncalibrated, is only deadzoned with the profile's
    // values (no reshape of a boundary it does not have, still no global deadzone).
    process(&p, false, 0.6f, 0.0f, 0.4f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, (0.6 - 0.2) / 0.8, 0.01);
    CHECK(y == 0);

    // Give the right stick its own circular gate: the same raw input now maps
    // differently per stick, each against its own boundary.
    p.right_enabled = true;
    p.right = ellipse_cal(1.0f, 1.0f);
    process(&p, true, 0.0f, 0.4f, 0.0f, x, y);
    const double left_north = std::fabs(static_cast<double>(y)) / 32767.0;
    process(&p, false, 0.0f, 0.4f, 0.0f, x, y);
    const double right_north = std::fabs(static_cast<double>(y)) / 32767.0;
    CHECK_NEAR(left_north, (0.4 / 0.5 - 0.2) / 0.8, 0.02);  // gate reaches 0.5 north
    CHECK_NEAR(right_north, (0.4 / 1.0 - 0.2) / 0.8, 0.02); // gate reaches 1.0 north
    CHECK(std::fabs(left_north - right_north) > 0.2);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 8: controllers are independent; saving one keeps the others.
// ---------------------------------------------------------------------------
static int scenario_per_controller(const fs::path &dir) {
    ControllerCalibration a = ellipse_profile("padA", 1.0f, 1.0f);
    a.inner_deadzone = 0.20f;
    ControllerCalibration b = ellipse_profile("padB", 1.0f, 1.0f);
    b.inner_deadzone = 0.35f;
    const std::vector<ControllerCalibration> both{a, b};

    const fs::path file = dir / "controllers.stickcal";
    CHECK(save_file(file, both));

    Store store;
    store.set_path(file);
    int32_t x = 0, y = 0;
    store.process("padA", true, 0.6f, 0.0f, 0.15f, x, y);
    const double via_a = static_cast<double>(x) / 32767.0;
    store.process("padB", true, 0.6f, 0.0f, 0.15f, x, y);
    const double via_b = static_cast<double>(x) / 32767.0;
    CHECK_NEAR(via_a, (0.6 - 0.20) / 0.80, 0.01);
    CHECK_NEAR(via_b, (0.6 - 0.35) / 0.65, 0.01);
    CHECK(std::fabs(via_a - via_b) > 0.1);

    // A controller with no profile in the file falls back to the global deadzone.
    store.process("padC", true, 0.6f, 0.0f, 0.15f, x, y);
    int32_t ex = 0, ey = 0;
    legacy(0.6f, 0.0f, 0.15f, ex, ey);
    CHECK(x == ex && y == ey);

    // Saving padA back with a changed deadzone keeps padB's entry untouched.
    std::vector<ControllerCalibration> reloaded;
    CHECK(load_file(file, reloaded));
    CHECK(reloaded.size() == 2);
    reloaded[0].inner_deadzone = 0.25f;
    CHECK(save_file(file, reloaded));
    std::vector<ControllerCalibration> again;
    CHECK(load_file(file, again));
    CHECK(again.size() == 2);
    CHECK_NEAR(again[0].inner_deadzone, 0.25f, 1e-6);
    CHECK_NEAR(again[1].inner_deadzone, 0.35f, 1e-6);
    CHECK(again[1].id == "padB");
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 9: save/load round-trip and survival across a restart.
// ---------------------------------------------------------------------------
static int scenario_persistence(const fs::path &dir) {
    ControllerCalibration p;
    p.id = "030000005e0400008e02000014010000-SER123";
    p.name = "Xbox Controller";
    p.left_enabled = true;
    p.right_enabled = true;
    p.inner_deadzone = 0.18f;
    p.outer_deadzone = 0.05f;
    p.left = ellipse_cal(1.0f, 0.6f);
    p.left.center_x = 0.031f;
    p.left.center_y = -0.017f;
    p.right = ellipse_cal(0.85f, 0.9f);

    const fs::path file = dir / "persist.stickcal";
    CHECK(save_file(file, {p}));

    std::vector<ControllerCalibration> back;
    CHECK(load_file(file, back));
    CHECK(back.size() == 1);
    const ControllerCalibration &q = back[0];
    CHECK(q.id == p.id);
    CHECK(q.name == p.name);
    CHECK(q.left_enabled && q.right_enabled);
    CHECK_NEAR(q.inner_deadzone, 0.18f, 1e-3);  // written with three decimals
    CHECK_NEAR(q.outer_deadzone, 0.05f, 1e-3);
    CHECK(q.left.calibrated && q.right.calibrated);
    CHECK_NEAR(q.left.center_x, 0.031f, 1e-5);
    CHECK_NEAR(q.left.center_y, -0.017f, 1e-5);
    for (int i = 0; i < kSamples; ++i) {
        CHECK_NEAR(q.left.radius[i], p.left.radius[i], 1e-4);
        CHECK_NEAR(q.right.radius[i], p.right.radius[i], 1e-4);
    }

    // The file carries its format version and its sections.
    const std::string text = serialize({p});
    CHECK(text.find("version=1") != std::string::npos);
    CHECK(text.find("[" + p.id + "]") != std::string::npos);

    // A restart: a brand-new store, pointed at the same file, applies the profile.
    Store fresh;
    fresh.set_path(file);
    ControllerCalibration found;
    CHECK(fresh.copy_profile(p.id, found));
    CHECK_NEAR(found.inner_deadzone, 0.18f, 1e-3);
    int32_t x = 0, y = 0;
    // Input at the calibrated center plus 0.6 of the gate along +x, so the center
    // cancels and the expectation is the plain deadzone math on a normalized 0.6.
    fresh.process(p.id, true, 0.631f, -0.017f, 0.5f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, ((0.6 - 0.18) / 0.82) / 0.95, 0.01);
    CHECK_NEAR(static_cast<double>(y) / 32767.0, 0.0, 1e-4);
    ControllerCalibration missing;
    CHECK(!fresh.copy_profile("other-pad", missing));
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 10: no profile (or a disabled one) is the old pipeline, exactly.
// ---------------------------------------------------------------------------
static int scenario_legacy_untouched() {
    const float axes[] = {-1.0f, -0.7f, -0.3f, -0.05f, 0.0f, 0.1f, 0.45f, 0.9f, 1.0f};
    const float deadzones[] = {0.0f, 0.1f, 0.2f, 0.4f};

    ControllerCalibration off = ellipse_profile("off", 1.0f, 1.0f);
    off.left_enabled = false; // saved but switched off in the UI
    off.right_enabled = false;
    CHECK(!off.active());

    ControllerCalibration broken = ellipse_profile("broken", 1.0f, 1.0f);
    broken.left.calibrated = false; // enabled, but no measured boundary survived
    CHECK(!broken.active());

    for (float dz : deadzones) {
        for (float xin : axes) {
            for (float yin : axes) {
                int32_t ox = 0, oy = 0, ex = 0, ey = 0;
                legacy(xin, yin, dz, ex, ey);
                process(nullptr, true, xin, yin, dz, ox, oy);
                CHECK(ox == ex && oy == ey);
                process(&off, false, xin, yin, dz, ox, oy);
                CHECK(ox == ex && oy == ey);
                process(&broken, true, xin, yin, dz, ox, oy);
                CHECK(ox == ex && oy == ey);
            }
        }
    }

    // A store with no file at all behaves the same way.
    Store empty;
    empty.set_path("");
    for (float dz : deadzones) {
        int32_t ox = 0, oy = 0, ex = 0, ey = 0;
        legacy(0.7f, -0.2f, dz, ex, ey);
        empty.process("any-pad", true, 0.7f, -0.2f, dz, ox, oy);
        CHECK(ox == ex && oy == ey);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 11: invalid or incomplete data is tolerated, never applied wrongly.
// ---------------------------------------------------------------------------
static int scenario_invalid_data(const fs::path &dir) {
    std::vector<ControllerCalibration> out;

    // Nothing, no version, or a future version: no profile is taken from it.
    CHECK(!parse("", out) && out.empty());
    CHECK(!parse("[pad]\nleft_enabled=1\n", out) && out.empty());
    CHECK(!parse("version=2\n[pad]\nleft_enabled=1\n", out) && out.empty());

    // One stick's radius line is short (a truncated save): that stick stays
    // uncalibrated, the rest of the file is kept.
    ControllerCalibration good = ellipse_profile("good", 1.0f, 0.7f);
    good.inner_deadzone = 0.22f;
    std::string short_line = "version=1\n\n[good]\n";
    short_line += "name=Good\nleft_enabled=1\nright_enabled=1\n";
    short_line += "inner_deadzone=0.22\nouter_deadzone=0\n";
    short_line += "left_radius=";
    for (int i = 0; i < 31; ++i) short_line += (i ? " 0.9" : "0.9");
    short_line += "\n";
    short_line += "right_radius=";
    for (int i = 0; i < kSamples; ++i) short_line += (i ? " 0.8" : "0.8");
    short_line += "\n";
    CHECK(parse(short_line, out));
    CHECK(out.size() == 1);
    CHECK(!out[0].left.calibrated);
    CHECK(out[0].right.calibrated);
    CHECK(out[0].left_enabled); // the flags around it still read
    CHECK_NEAR(out[0].inner_deadzone, 0.22f, 1e-6);

    // A non-finite value in the radius line invalidates that line only.
    std::string nan_text = "version=1\n\n[pad]\nleft_enabled=1\nleft_radius=";
    for (int i = 0; i < kSamples; ++i) nan_text += (i == 3 ? " nan" : " 0.9");
    nan_text += "\n";
    CHECK(parse(nan_text, out));
    CHECK(out.size() == 1 && !out[0].left.calibrated);

    // Unknown keys and lines without '=' are ignored; a repeated section keeps the
    // first entry rather than merging two profiles that share an id.
    CHECK(parse("version=1\n[pad]\ninner_deadzone=0.2\nfuture_key=7\nnot a kv line\n"
                "[pad]\ninner_deadzone=0.4\n",
                out));
    CHECK(out.size() == 1);
    CHECK_NEAR(out[0].inner_deadzone, 0.2f, 1e-6);

    // A missing file is not an error to survive: no profiles, no crash.
    CHECK(!load_file(dir / "does-not-exist.stickcal", out));
    CHECK(out.empty());

    // A file the runtime finds but cannot read (rewritten as junk while running)
    // clears the profiles instead of guessing at them.
    const fs::path junk = dir / "junk.stickcal";
    {
        FILE *f = std::fopen(junk.string().c_str(), "wb");
        CHECK(f != nullptr);
        std::fputs("version=9\n\x01\x02 garbage", f);
        std::fclose(f);
    }
    Store store;
    store.set_path(junk);
    int32_t x = 0, y = 0, ex = 0, ey = 0;
    legacy(0.6f, 0.0f, 0.15f, ex, ey);
    store.process("pad", true, 0.6f, 0.0f, 0.15f, x, y);
    CHECK(x == ex && y == ey);

    // An enabled stick whose boundary never measured anything (all zeros) falls back
    // to the profile's deadzone, not to the global one: the profile is active.
    ControllerCalibration zeros = ellipse_profile("zeros", 1.0f, 1.0f);
    zeros.left.radius.fill(0.0f);
    zeros.inner_deadzone = 0.2f;
    CHECK(zeros.active());
    process(&zeros, true, 0.6f, 0.0f, 0.5f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, (0.6 - 0.2) / 0.8, 0.01);

    // The controller id: the GUID (plus serial) when there is one, sanitized to a
    // single ini section, and a stable fallback without one.
    CHECK(make_controller_id("030000005e0400008e02000014010000", "SER 1", 0, 0, "Pad") ==
          "030000005e0400008e02000014010000-SER_1");
    CHECK(make_controller_id(nullptr, nullptr, 0x045e, 0x028e, "Xbox 360 Controller") ==
          "045e:028e:Xbox_360_Controller");
    const std::string long_id = make_controller_id(nullptr, nullptr, 1, 2, std::string(300, 'n').c_str());
    CHECK(long_id.size() <= 128);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario 12: the store reloads a changed file, from the path the env gives it.
// ---------------------------------------------------------------------------
static int scenario_live_reload(const fs::path &dir) {
    const fs::path file = dir / "live.stickcal";
    ControllerCalibration p = ellipse_profile("live", 1.0f, 1.0f);
    p.inner_deadzone = 0.10f;
    CHECK(save_file(file, {p}));

    // DM_PC_STICKCAL names the file directly.
    set_env("DM_PC_STICKCAL", file.string().c_str());
    Store store;
    int32_t x = 0, y = 0;
    store.process("live", true, 0.6f, 0.0f, 0.5f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, (0.6 - 0.10) / 0.90, 0.01);
    CHECK(store.path() == file);

    // The launcher saves while the game runs: the next polls pick the change up.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    p.inner_deadzone = 0.30f;
    CHECK(save_file(file, {p}));
    for (int i = 0; i < 80; ++i) // the reload is throttled to every 64th poll
        store.process("live", true, 0.6f, 0.0f, 0.5f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, (0.6 - 0.30) / 0.70, 0.01);
    clear_env("DM_PC_STICKCAL");

    // Without DM_PC_STICKCAL the file sits beside the settings ini, same stem.
    const fs::path ini = dir / "0100C2500FC20000.ini";
    set_env("DM_PC_SETTINGS_INI", ini.string().c_str());
    Store derived;
    derived.process("live", true, 0.6f, 0.0f, 0.5f, x, y);
    CHECK(derived.path() == dir / "0100C2500FC20000.stickcal");

    // And a store reads that derived file when one is there.
    const fs::path derived_file = dir / "0100C2500FC20000.stickcal";
    p.inner_deadzone = 0.25f;
    CHECK(save_file(derived_file, {p}));
    Store derived2;
    derived2.process("live", true, 0.6f, 0.0f, 0.5f, x, y);
    CHECK_NEAR(static_cast<double>(x) / 32767.0, (0.6 - 0.25) / 0.75, 0.01);
    clear_env("DM_PC_SETTINGS_INI");
    return 0;
}

int main() {
    const fs::path dir = test_dir();

    struct Step {
        const char *name;
        int (*run)(const fs::path &);
    };
    const Step steps[] = {
        {"1 layout", [](const fs::path &) { return scenario_layout(); }},
        {"2 session", [](const fs::path &) { return scenario_session(); }},
        {"3 reshape", [](const fs::path &) { return scenario_reshape(); }},
        {"4 geometry", [](const fs::path &) { return scenario_geometry(); }},
        {"5 inner deadzone", [](const fs::path &) { return scenario_inner_deadzone(); }},
        {"6 outer deadzone", [](const fs::path &) { return scenario_outer_deadzone(); }},
        {"7 per stick", [](const fs::path &) { return scenario_per_stick(); }},
        {"8 per controller", scenario_per_controller},
        {"9 persistence", scenario_persistence},
        {"10 legacy untouched", [](const fs::path &) { return scenario_legacy_untouched(); }},
        {"11 invalid data", scenario_invalid_data},
        {"12 live reload", scenario_live_reload},
    };
    for (const Step &s : steps) {
        const int rc = s.run(dir);
        if (rc != 0) {
            std::fprintf(stderr, "scenario %s failed\n", s.name);
            return rc;
        }
        std::printf("ok  %s\n", s.name);
    }
    std::printf("stick calibration: %d checks passed\n", g_checks);
    return 0;
}
