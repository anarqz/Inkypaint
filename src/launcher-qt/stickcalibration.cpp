// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "stickcalibration.h"

#include "controllerinput.h"

#include <QDir>
#include <QFileInfo>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

namespace stickcal = pc_aot::stickcal;

// Qt gives paths as UTF-16; the file helpers take std::filesystem::path, whose narrow
// form is the platform's own encoding (not UTF-8 on Windows).
std::filesystem::path toFsPath(const QString& s) {
#ifdef _WIN32
    return std::filesystem::path(s.toStdWString());
#else
    return std::filesystem::path(s.toStdString());
#endif
}

// The controller id a pad's profile is keyed by (see stickcal::make_controller_id).
QString idOf(const QVariantMap& m) {
    const QByteArray guid = m.value(QLatin1String("guid")).toString().toLatin1();
    const QByteArray serial = m.value(QLatin1String("serial")).toString().toLatin1();
    const QByteArray name = m.value(QLatin1String("name")).toString().toUtf8();
    return QString::fromStdString(stickcal::make_controller_id(
        guid.isEmpty() ? nullptr : guid.constData(),
        serial.isEmpty() ? nullptr : serial.constData(), 0, 0,
        name.isEmpty() ? nullptr : name.constData()));
}

// The profile's defaults for a controller that has never been calibrated: the inner
// deadzone replaces the global one once the profile is active (see ControllerCalibration).
constexpr float kDefaultInner = 0.20f;
constexpr float kDefaultOuter = 0.0f;

} // namespace

StickCalibration::StickCalibration(QObject* parent) : QObject(parent) {
    timer_.setInterval(30);
    connect(&timer_, &QTimer::timeout, this, &StickCalibration::tick);
}

void StickCalibration::setPads(ControllerInput* pads) {
    if (pads_ == pads) return;
    pads_ = pads;
    refreshPads();
}

void StickCalibration::setSettingsPath(const QString& path) {
    if (settings_path_ == path) return;
    // The sweep would be saved into the new game's file: drop it rather than carry a
    // boundary across games.
    if (collecting()) abandonSweep();
    settings_path_ = path;
    loadProfile();
    emit settingsPathChanged();
    emit stateChanged(); // canSave depends on the path
}

QString StickCalibration::controllerName() const {
    if (index_ >= 0 && index_ < controllers_.size())
        return controllers_[index_].toMap().value(QLatin1String("name")).toString();
    return profile_.name.empty() ? QString() : QString::fromStdString(profile_.name);
}

int StickCalibration::covered() const {
    if (phase_ == QLatin1String("left")) return left_.covered();
    if (phase_ == QLatin1String("right")) return right_.covered();
    return 0;
}

bool StickCalibration::savable() const {
    if (phase_ == QLatin1String("left")) return left_.savable();
    if (phase_ == QLatin1String("right")) return right_.savable();
    if (phase_ == QLatin1String("review")) return left_.savable() || right_.savable();
    return false;
}

bool StickCalibration::canSave() const {
    if (phase_ != QLatin1String("review") || stickcalPath().isEmpty()) return false;
    // A sweep that reached the bar, or any edit to a profile that already exists (the
    // deadzones and enable flags only matter for a stick with a stored boundary).
    return savable() || profile_.left.calibrated || profile_.right.calibrated;
}

QString StickCalibration::stickcalPath() const {
    if (settings_path_.isEmpty()) return QString();
    const QFileInfo fi(settings_path_);
    // <workDir>/<titleId>.ini -> <workDir>/<titleId>.stickcal, the same file the runtime
    // derives from DM_PC_SETTINGS_INI (Store::init_env_locked).
    return fi.dir().filePath(fi.completeBaseName() + QLatin1String(".stickcal"));
}

QString StickCalibration::controllerId() const {
    if (index_ < 0 || index_ >= controllers_.size()) return QString();
    return idOf(controllers_[index_].toMap());
}

void StickCalibration::refreshPads() {
    const QString keep = controllerId();
    controllers_.clear();
    if (pads_) {
        for (const ControllerInput::OpenPad& pad : pads_->openPads()) {
            QVariantMap m;
            m.insert(QLatin1String("name"), pad.name);
            m.insert(QLatin1String("guid"), pad.guid);
            m.insert(QLatin1String("serial"), pad.serial);
            m.insert(QLatin1String("sdlId"), static_cast<qulonglong>(pad.id));
            controllers_.append(m);
        }
    }
    // Keep the selection on the same physical pad when it is still attached; otherwise
    // fall back to the first pad so the card is usable the moment one is plugged in.
    index_ = -1;
    bool kept = keep.isEmpty();
    for (int i = 0; i < controllers_.size(); ++i) {
        if (idOf(controllers_[i].toMap()) == keep) { index_ = i; kept = true; break; }
    }
    if (index_ < 0 && !controllers_.isEmpty()) index_ = 0;
    // A sweep only survives a rescan that found the same pad again: feeding it another
    // pad's axes would record the wrong boundary.
    if (collecting() && !kept) abandonSweep();
    loadProfile();
    emit controllersChanged();
    emit controllerChanged();
    emit stateChanged();
    emit profileChanged();
}

void StickCalibration::selectController(int index) {
    if (index < 0 || index >= controllers_.size()) index = -1;
    if (index == index_) return;
    abandonSweep();
    index_ = index;
    loadProfile();
    emit controllerChanged();
    emit stateChanged();
}

void StickCalibration::loadProfile() {
    profile_ = stickcal::ControllerCalibration{};
    profile_.inner_deadzone = kDefaultInner;
    profile_.outer_deadzone = kDefaultOuter;
    const QString id = controllerId();
    const QString path = stickcalPath();
    if (!id.isEmpty() && !path.isEmpty()) {
        std::vector<stickcal::ControllerCalibration> profiles;
        if (stickcal::load_file(toFsPath(path), profiles)) {
            for (const auto& p : profiles) {
                if (p.id == id.toStdString()) { profile_ = p; break; }
            }
        }
    }
    emit profileChanged();
}

void StickCalibration::start() {
    if (controllers_.isEmpty() || settings_path_.isEmpty()) return;
    left_.reset();
    right_.reset();
    phase_ = QStringLiteral("left");
    raw_visible_ = true;
    timer_.start();
    emit stateChanged();
    emit rawChanged();
}

void StickCalibration::next() {
    if (phase_ == QLatin1String("left")) {
        phase_ = QStringLiteral("right");
        emit stateChanged();
    } else if (phase_ == QLatin1String("right")) {
        stopCollecting();
        phase_ = QStringLiteral("review");
        emit stateChanged();
    }
}

void StickCalibration::retry() {
    if (!collecting()) return;
    if (phase_ == QLatin1String("left")) left_.reset();
    else right_.reset();
    emit stateChanged();
}

void StickCalibration::cancel() {
    abandonSweep();
    loadProfile(); // back to what is stored, discarding unsaved enable/deadzone edits
    emit stateChanged();
}

// Stop the sweep timer without touching the sessions: review and save still read them.
void StickCalibration::stopCollecting() {
    timer_.stop();
    raw_visible_ = false;
    emit rawChanged();
}

// Throw the sweep away entirely and go back to the idle state.
void StickCalibration::abandonSweep() {
    stopCollecting();
    left_.reset();
    right_.reset();
    phase_ = QStringLiteral("idle");
}

void StickCalibration::tick() {
    if (!collecting() || !pads_ || index_ < 0 || index_ >= controllers_.size()) {
        abandonSweep();
        emit stateChanged();
        return;
    }
    const QVariantMap m = controllers_[index_].toMap();
    const auto sdl_id = static_cast<SDL_JoystickID>(m.value(QLatin1String("sdlId")).toULongLong());
    const bool stick_left = phase_ == QLatin1String("left");
    float x = 0.0f, y = 0.0f;
    if (!pads_->readStick(sdl_id, stick_left, x, y)) {
        // The pad went away mid-sweep: keep whatever was collected, but stop feeding it.
        abandonSweep();
        emit stateChanged();
        return;
    }
    // SDL reports y down; the session and the runtime's poll path both work y up.
    if (stick_left) left_.note(x, -y);
    else right_.note(x, -y);
    raw_x_ = x;
    raw_y_ = -y;
    emit rawChanged();
    emit stateChanged();
}

bool StickCalibration::buildProfile(stickcal::ControllerCalibration& out) const {
    const QString id = controllerId();
    if (id.isEmpty()) return false;
    out = profile_;
    out.id = id.toStdString();
    const QByteArray name = controllerName().toUtf8();
    out.name = name.constData();
    // A sweep that reached the save bar replaces its stick's stored boundary and turns
    // the stick on; a partial sweep is discarded (the stored one, if any, stays).
    if (left_.savable()) {
        out.left = left_.stick();
        out.left_enabled = true;
    }
    if (right_.savable()) {
        out.right = right_.stick();
        out.right_enabled = true;
    }
    return out.left.calibrated || out.right.calibrated;
}

bool StickCalibration::save() {
    if (!canSave()) return false;
    stickcal::ControllerCalibration p;
    if (!buildProfile(p)) return false;
    const QString path = stickcalPath();
    if (path.isEmpty()) return false;
    std::vector<stickcal::ControllerCalibration> profiles;
    stickcal::load_file(toFsPath(path), profiles); // absent file: an empty list
    bool replaced = false;
    for (auto& existing : profiles) {
        if (existing.id == p.id) { existing = p; replaced = true; break; }
    }
    if (!replaced) profiles.push_back(p);
    if (!stickcal::save_file(toFsPath(path), profiles)) return false;
    profile_ = p;
    // The stored profile now holds exactly what the sweep measured, so the review state
    // redraws from it and the sweep itself is no longer needed.
    stopCollecting();
    left_.reset();
    right_.reset();
    emit stateChanged();
    emit profileChanged();
    return true;
}

void StickCalibration::resetProfile() {
    const QString id = controllerId();
    const QString path = stickcalPath();
    if (id.isEmpty() || path.isEmpty()) return;
    std::vector<stickcal::ControllerCalibration> profiles;
    if (stickcal::load_file(toFsPath(path), profiles)) {
        const std::string want = id.toStdString();
        profiles.erase(std::remove_if(profiles.begin(), profiles.end(),
                                      [&](const auto& p) { return p.id == want; }),
                       profiles.end());
        stickcal::save_file(toFsPath(path), profiles);
    }
    abandonSweep();
    loadProfile();
    emit stateChanged();
}

void StickCalibration::setLeftEnabled(bool on) {
    if (profile_.left_enabled == on) return;
    profile_.left_enabled = on;
    emit profileChanged();
}

void StickCalibration::setRightEnabled(bool on) {
    if (profile_.right_enabled == on) return;
    profile_.right_enabled = on;
    emit profileChanged();
}

void StickCalibration::setInnerDeadzone(qreal v) {
    // Below 1 so the inner rescale (m - inner) / (1 - inner) can never divide by zero.
    const float f = static_cast<float>(std::clamp(v, 0.0, 0.9));
    if (profile_.inner_deadzone == f) return;
    profile_.inner_deadzone = f;
    emit profileChanged();
}

void StickCalibration::setOuterDeadzone(qreal v) {
    const float f = static_cast<float>(std::clamp(v, 0.0, 0.9));
    if (profile_.outer_deadzone == f) return;
    profile_.outer_deadzone = f;
    emit profileChanged();
}

QVariantList StickCalibration::boundary(bool left) const {
    const std::array<float, stickcal::kSamples>* radii = nullptr;
    std::array<float, stickcal::kSamples> filled{};
    const auto& session = left ? left_ : right_;
    if (session.covered() > 0) {
        // The live sweep: only the sectors it has reached, so the polygon grows as the
        // user rotates the stick.
        radii = &session.stick().radius;
    } else if (profile_.stick(left).calibrated) {
        // The stored profile: fill the sectors it never reached from its neighbours so
        // the preview shows the boundary run time will actually reshape against.
        if (!stickcal::resolve_radius(profile_.stick(left), filled)) return {};
        radii = &filled;
    }
    if (!radii) return {};
    QVariantList out;
    for (int i = 0; i < stickcal::kSamples; ++i) {
        const float r = (*radii)[i];
        if (!(r > 0.0f)) continue;
        const float a = static_cast<float>(i) * stickcal::kTau / stickcal::kSamples;
        QVariantMap pt;
        pt.insert(QLatin1String("x"), r * std::cos(a));
        pt.insert(QLatin1String("y"), r * std::sin(a));
        out.append(pt);
    }
    return out;
}

qreal StickCalibration::deadzoneRadius(bool inner) const {
    return inner ? profile_.inner_deadzone : profile_.outer_deadzone;
}
