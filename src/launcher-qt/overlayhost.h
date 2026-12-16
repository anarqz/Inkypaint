// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

#include "overlayinput.h"
#include <QFile>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QTimer>

class OverlayModel;
class QQmlEngine;
class QQuickItem;
class QQuickRenderControl;
class QQuickWindow;
class QRhiRenderBuffer;
class QRhiRenderPassDescriptor;
class QRhiTexture;
class QRhiTextureRenderTarget;
namespace inky_overlay { struct Header; struct InputEvent; }

// The launcher's half of the in-game overlay (dm/pc/overlay/overlay_shm.h).
// It creates the shared memory file the game maps, renders OverlayPanel.qml
// offscreen (QQuickRenderControl, in the main window's QML engine) at the
// game's view size whenever the overlay is open or a toast shows, publishes
// RGBA frames into the triple buffer, and feeds the game's input back into
// the offscreen window. While the overlay is closed and no toast shows it
// renders nothing.
class OverlayHost : public QObject {
    Q_OBJECT
public:
    OverlayHost(QQmlEngine* engine, OverlayModel* model, QObject* parent = nullptr);
    ~OverlayHost() override;

    // Creates and maps the shm file (a fresh name when `path` is empty) and
    // returns its path, or an empty string on failure.
    QString start(const QString& path = {});
    // Unmaps and deletes the file and frees the renderer.
    void stop();
    bool running() const { return header_ != nullptr; }
    QString path() const { return file_.fileName(); }

    // For the self-test.
    QQuickWindow* window() const { return window_; }
    QQuickItem* panel() const { return panel_; }
    quint64 framesPublished() const { return published_; }

private:
    void tick();
    bool ensureWindow();
    void destroyWindow();
    bool resizeTarget(const OverlayInput::FrameSize& fs);
    void renderAndPublish();
    void dispatch(const inky_overlay::InputEvent& e);
    void focusWindow();
    bool editing() const;

    QQmlEngine* engine_;
    OverlayModel* model_;
    QFile file_;
    uchar* map_ = nullptr;
    inky_overlay::Header* header_ = nullptr;
    QTimer timer_;

    QQuickRenderControl* control_ = nullptr;
    QQuickWindow* window_ = nullptr;
    QPointer<QQuickItem> panel_;
    bool software_ = false;
    bool broken_ = false; // the renderer failed; not retried until the next game
    QImage softImage_;
    QRhiTexture* tex_ = nullptr;
    QRhiRenderBuffer* ds_ = nullptr;
    QRhiTextureRenderTarget* rt_ = nullptr;
    QRhiRenderPassDescriptor* rp_ = nullptr;
    OverlayInput::FrameSize size_;

    bool dirty_ = true;
    bool wasShowing_ = false;
    Qt::MouseButtons buttons_;
    Qt::KeyboardModifiers mods_;
    QPointF pointer_;
    double wheelRest_ = 0.0;  // the part of a wheel notch not sent yet
    quint64 published_ = 0;
    qint64 lastRenderMs_ = 0;
};
