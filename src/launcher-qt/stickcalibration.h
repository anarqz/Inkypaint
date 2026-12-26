// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "stick_calibration.h"
#include <QObject>
#include <QTimer>
#include <QVariantList>

class ControllerInput;

/// The joystick calibration card's model: it collects each stick's travel boundary from
/// the pad the launcher has open, previews the boundary and the deadzones live, and
/// stores the result in <titleId>.stickcal beside the settings file, where the runtime's
/// input poll applies it. The math and the file format are the runtime's own
/// dm/pc/aot/runtime/stick_calibration.{h,cpp}, compiled in here unchanged, so what is
/// collected here is exactly what run time applies there (Dolphin-style ReshapableInput
/// calibration: a 32-sector boundary per stick, reshaped onto the circular gate).
class StickCalibration : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString settingsPath READ settingsPath WRITE setSettingsPath NOTIFY settingsPathChanged)
    Q_PROPERTY(QVariantList controllers READ controllers NOTIFY controllersChanged)
    Q_PROPERTY(int controllerIndex READ controllerIndex NOTIFY controllerChanged)
    Q_PROPERTY(QString controllerName READ controllerName NOTIFY controllerChanged)
    // "idle" (nothing collected yet), "left" / "right" (collecting that stick) and
    // "review" (collected, ready to save or discard).
    Q_PROPERTY(QString phase READ phase NOTIFY stateChanged)
    Q_PROPERTY(bool collecting READ collecting NOTIFY stateChanged)
    Q_PROPERTY(int covered READ covered NOTIFY stateChanged)
    Q_PROPERTY(bool savable READ savable NOTIFY stateChanged)
    Q_PROPERTY(bool canSave READ canSave NOTIFY stateChanged)
    // Per stick, so the review state can say what a sweep reached before saving.
    Q_PROPERTY(int leftCovered READ leftCovered NOTIFY stateChanged)
    Q_PROPERTY(int rightCovered READ rightCovered NOTIFY stateChanged)
    Q_PROPERTY(bool leftSavable READ leftSavable NOTIFY stateChanged)
    Q_PROPERTY(bool rightSavable READ rightSavable NOTIFY stateChanged)
    Q_PROPERTY(int sampleCount READ sampleCount CONSTANT)
    Q_PROPERTY(bool hasProfile READ hasProfile NOTIFY profileChanged)
    Q_PROPERTY(bool leftEnabled READ leftEnabled NOTIFY profileChanged)
    Q_PROPERTY(bool rightEnabled READ rightEnabled NOTIFY profileChanged)
    Q_PROPERTY(qreal innerDeadzone READ innerDeadzone NOTIFY profileChanged)
    Q_PROPERTY(qreal outerDeadzone READ outerDeadzone NOTIFY profileChanged)
    // The raw position of the stick being collected, y up, in the unit square; visible
    // only while collecting, so the card can show where the stick actually is.
    Q_PROPERTY(qreal rawX READ rawX NOTIFY rawChanged)
    Q_PROPERTY(qreal rawY READ rawY NOTIFY rawChanged)
    Q_PROPERTY(bool rawVisible READ rawVisible NOTIFY rawChanged)
public:
    explicit StickCalibration(QObject* parent = nullptr);

    /// Late-bound: main.cpp creates the pad owner after the QML engine is up. Null until
    /// then; every method is safe to call before it arrives (the card just sees no pads).
    void setPads(ControllerInput* pads);

    QString settingsPath() const { return settings_path_; }
    void setSettingsPath(const QString& path);
    QVariantList controllers() const { return controllers_; }
    int controllerIndex() const { return index_; }
    QString controllerName() const;
    QString phase() const { return phase_; }
    bool collecting() const { return phase_ == QLatin1String("left") || phase_ == QLatin1String("right"); }
    int covered() const;
    bool savable() const;
    bool canSave() const;
    int leftCovered() const { return left_.covered(); }
    int rightCovered() const { return right_.covered(); }
    bool leftSavable() const { return left_.savable(); }
    bool rightSavable() const { return right_.savable(); }
    int sampleCount() const { return pc_aot::stickcal::kSamples; }
    bool hasProfile() const { return profile_.left.calibrated || profile_.right.calibrated; }
    bool leftEnabled() const { return profile_.left_enabled; }
    bool rightEnabled() const { return profile_.right_enabled; }
    qreal innerDeadzone() const { return profile_.inner_deadzone; }
    qreal outerDeadzone() const { return profile_.outer_deadzone; }
    qreal rawX() const { return raw_x_; }
    qreal rawY() const { return raw_y_; }
    bool rawVisible() const { return raw_visible_; }

    /// Rescan the pads the launcher has open; keeps the selection when it is still there.
    Q_INVOKABLE void refreshPads();
    Q_INVOKABLE void selectController(int index);
    /// Start a fresh sweep of the left stick, then next() advances left to right to the
    /// review state; retry() restarts the stick being collected, cancel() discards the
    /// sweep and any unsaved edits.
    Q_INVOKABLE void start();
    Q_INVOKABLE void next();
    Q_INVOKABLE void retry();
    Q_INVOKABLE void cancel();
    /// Store the profile for the selected controller. False when there is nothing worth
    /// storing (no sweep reached the save bar and the file has no profile for this pad).
    Q_INVOKABLE bool save();
    /// Drop this controller's profile from the file (the other controllers' stay).
    Q_INVOKABLE void resetProfile();
    Q_INVOKABLE void setLeftEnabled(bool on);
    Q_INVOKABLE void setRightEnabled(bool on);
    Q_INVOKABLE void setInnerDeadzone(qreal v);
    Q_INVOKABLE void setOuterDeadzone(qreal v);

    /// The boundary to draw as {x, y} pairs in the unit circle's frame (y up): the
    /// session's while that stick is being collected, the stored profile's otherwise.
    /// Sectors a sweep never reached are left out (the profile's are interpolated).
    Q_INVOKABLE QVariantList boundary(bool left) const;
    /// The inner and outer deadzone radii to draw (the outer is 0 when it is off).
    Q_INVOKABLE qreal deadzoneRadius(bool inner) const;

signals:
    void settingsPathChanged();
    void controllersChanged();
    void controllerChanged();
    void stateChanged();
    void profileChanged();
    void rawChanged();

private:
    void tick();
    // Stop the sweep timer without touching the sessions: review and save still read them.
    void stopCollecting();
    // Throw the sweep away entirely and go back to the idle state.
    void abandonSweep();
    void loadProfile();
    /// The profile written by save(): the sweeps that reached the save bar replace their
    /// stick's stored boundary, everything else is kept as it is in the file.
    bool buildProfile(pc_aot::stickcal::ControllerCalibration& out) const;
    QString stickcalPath() const;
    QString controllerId() const;

    ControllerInput* pads_ = nullptr;
    QTimer timer_;
    QString settings_path_;
    QVariantList controllers_; // entries: name, guid, serial, sdlId (the SDL joystick id)
    int index_ = -1;
    QString phase_ = QStringLiteral("idle");
    pc_aot::stickcal::ControllerCalibration profile_{};
    pc_aot::stickcal::CalibrationSession left_;
    pc_aot::stickcal::CalibrationSession right_;
    qreal raw_x_ = 0.0;
    qreal raw_y_ = 0.0;
    bool raw_visible_ = false;
};
