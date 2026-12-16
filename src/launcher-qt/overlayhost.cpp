// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "overlayhost.h"
#include "focusnav.h"
#include "overlay_shm.h"
#include "overlaymodel.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QWheelEvent>
#include <rhi/qrhi.h>
#include <chrono>
#include <cstring>

using namespace inky_overlay;

namespace {
uint64_t steadyMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
qint64 monoMs() {
    static QElapsedTimer t;
    if (!t.isValid()) t.start();
    return t.elapsed();
}
}

OverlayHost::OverlayHost(QQmlEngine* engine, OverlayModel* model, QObject* parent)
    : QObject(parent), engine_(engine), model_(model) {
    timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, &OverlayHost::tick);
    connect(model_, &OverlayModel::closeRequested, this, [this] {
        if (header_) header_->request_close.store(1, std::memory_order_release);
    });
    connect(model_, &OverlayModel::perfHudRequested, this, [this](bool on) {
        if (header_) header_->request_perf_hud.store(on ? 2 : 1, std::memory_order_release);
        model_->setPerfHud(on); // shown at once; the game's own state follows
    });
}

OverlayHost::~OverlayHost() { stop(); }

QString OverlayHost::start(const QString& wanted) {
    stop();
    QString path = wanted;
    if (path.isEmpty()) {
        QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (dir.isEmpty() || !QDir().mkpath(dir)) dir = QDir::tempPath();
        // A launcher that was killed mid-game leaves its file behind (44 MB, in RAM on Linux).
        // Only one launcher runs at a time, so another launcher's file is stale; Windows refuses
        // to delete one a running game still maps, and Linux keeps such a mapping valid.
        const QString mine = QStringLiteral("inkypaint-overlay-%1-").arg(QCoreApplication::applicationPid());
        for (const QString& name : QDir(dir).entryList({QStringLiteral("inkypaint-overlay-*")}, QDir::Files)) {
            if (!name.startsWith(mine)) QFile::remove(QDir(dir).filePath(name));
        }
        path = QDir(dir).filePath(QStringLiteral("inkypaint-overlay-%1-%2")
            .arg(QCoreApplication::applicationPid()).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0')));
    } else {
        QFile::remove(path);
    }
    file_.setFileName(path);
    // NewOnly: never map a file someone else put there first.
    if (!file_.open(QIODevice::ReadWrite | QIODevice::NewOnly)) {
        qWarning("[overlay] could not create %s: %s", qPrintable(path), qPrintable(file_.errorString()));
        return {};
    }
    file_.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!file_.resize(qint64(kFileSize)) || !(map_ = file_.map(0, qint64(kFileSize)))) {
        qWarning("[overlay] could not map %s: %s", qPrintable(path), qPrintable(file_.errorString()));
        file_.close();
        file_.remove();
        map_ = nullptr;
        return {};
    }
    std::memset(map_, 0, kBufferOffset);
    auto* h = reinterpret_cast<Header*>(map_);
    h->version = kVersion;
    h->buffer_offset = kBufferOffset;
    h->buffer_stride = kBufferStride;
    // A zeroed file would say buffer 0 is published.
    h->published.store(kNoBuffer, std::memory_order_relaxed);
    h->reading.store(kNoBuffer, std::memory_order_relaxed);
    h->launcher_heartbeat_ms.store(steadyMs(), std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    reinterpret_cast<std::atomic<uint32_t>*>(&h->magic)->store(kMagic, std::memory_order_release);
    header_ = h;
    wasShowing_ = false;
    broken_ = false;
    buttons_ = {};
    mods_ = {};
    model_->setGameRunning(true);
    timer_.start(33);
    return path;
}

void OverlayHost::stop() {
    timer_.stop();
    destroyWindow();
    if (model_) model_->setGameRunning(false);
    header_ = nullptr;
    if (map_) file_.unmap(map_); // Windows can't delete a mapped file
    map_ = nullptr;
    if (file_.isOpen()) {
        file_.close();
        file_.remove();
    }
}

void OverlayHost::tick() {
    if (!header_) return;
    Header* h = header_;
    h->launcher_heartbeat_ms.store(steadyMs(), std::memory_order_release);

    const bool open = h->visible.load(std::memory_order_acquire) != 0;
    model_->setPerfHud(h->perf_hud.load(std::memory_order_relaxed) != 0);
    if (open != model_->open()) {
        model_->setOpen(open);
        dirty_ = true;
        if (open) focusWindow();
    }

    // Input. Events that arrive while the overlay is closed are dropped.
    const uint32_t write = h->in_write.load(std::memory_order_acquire);
    uint32_t read = h->in_read.load(std::memory_order_relaxed);
    if (write - read > kInputRing) read = write - kInputRing;
    for (; read != write; ++read) {
        const InputEvent e = h->ring[read % kInputRing];
        if (open && window_) {
            if (!window_->activeFocusItem()) focusWindow();
            dispatch(e);
        }
    }
    h->in_read.store(read, std::memory_order_release);

    const bool toast = !open && !model_->toast().isEmpty();
    const bool showing = open || toast;
    if (!showing) {
        if (wasShowing_) {
            h->toast_active.store(0, std::memory_order_release);
            wasShowing_ = false;
        }
        timer_.setInterval(33); // input and heartbeat only
        return;
    }
    timer_.setInterval(16);
    if (!wasShowing_) dirty_ = true;
    wasShowing_ = true;

    const auto fs = OverlayInput::frameSize(h->view_width.load(std::memory_order_relaxed),
                                            h->view_height.load(std::memory_order_relaxed));
    if (fs.width == 0) return;
    if (!ensureWindow()) return;
    if (fs.width != size_.width || fs.height != size_.height || fs.scale != size_.scale) {
        if (!resizeTarget(fs)) return;
        dirty_ = true;
    }
    if (dirty_ && monoMs() - lastRenderMs_ >= 15) renderAndPublish();
    // Only once the published frame is the toast's, not the panel's.
    if (!toast || !dirty_) h->toast_active.store(toast ? 1 : 0, std::memory_order_release);
}

bool OverlayHost::ensureWindow() {
    if (window_) return panel_ != nullptr;
    if (broken_) return false;
    control_ = new QQuickRenderControl(this);
    window_ = new QQuickWindow(control_);
    window_->setColor(Qt::transparent);
    connect(control_, &QQuickRenderControl::renderRequested, this, [this] { dirty_ = true; });
    connect(control_, &QQuickRenderControl::sceneChanged, this, [this] { dirty_ = true; });

    QQmlComponent component(engine_);
    component.loadFromModule("Inkypaint", "OverlayPanel");
    QObject* object = component.create(engine_->rootContext());
    panel_ = qobject_cast<QQuickItem*>(object);
    if (!panel_) {
        qWarning("[overlay] OverlayPanel failed: %s", qPrintable(component.errorString()));
        broken_ = true;
        delete object;
        return false;
    }
    panel_->setParent(window_);
    panel_->setParentItem(window_->contentItem());
    panel_->setTransformOrigin(QQuickItem::TopLeft);

    software_ = QQuickWindow::graphicsApi() == QSGRendererInterface::Software
        || QQuickWindow::sceneGraphBackend() == QLatin1String("software");
    // The software adaptation renders into a QImage and has no QRhi to start.
    if (!software_ && !control_->initialize()) {
        qWarning("[overlay] the offscreen renderer did not start");
        broken_ = true;
        destroyWindow();
        return false;
    }
    focusWindow();
    return true;
}

void OverlayHost::destroyWindow() {
    size_ = {};
    delete rt_; rt_ = nullptr;
    delete rp_; rp_ = nullptr;
    delete ds_; ds_ = nullptr;
    delete tex_; tex_ = nullptr;
    softImage_ = {};
    delete panel_.data();
    delete window_; window_ = nullptr;
    delete control_; control_ = nullptr;
}

void OverlayHost::focusWindow() {
    if (!window_) return;
    // The offscreen window never gets a real activation; without one no
    // item has active focus and keys and controller input go nowhere. Qt
    // Quick takes this only while no other window of the launcher has the
    // app's focus (true while the game is in front); so it is sent again on
    // each open and whenever input finds nothing focused.
    QFocusEvent in(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(window_, &in);
}

bool OverlayHost::resizeTarget(const OverlayInput::FrameSize& fs) {
    const QSize px(fs.width, fs.height);
    // The window works in frame pixels, so input maps 1:1; the panel lays out
    // at a logical size near 1000 px tall and is scaled up (Qt Quick's
    // distance-field text stays sharp).
    window_->setGeometry(0, 0, px.width(), px.height());
    panel_->setSize(QSizeF(px.width() / fs.scale, px.height() / fs.scale));
    panel_->setScale(fs.scale);

    delete rt_; rt_ = nullptr;
    delete rp_; rp_ = nullptr;
    delete ds_; ds_ = nullptr;
    delete tex_; tex_ = nullptr;
    if (software_) {
        softImage_ = QImage(px, QImage::Format_ARGB32_Premultiplied);
        softImage_.fill(Qt::transparent);
        window_->setRenderTarget(QQuickRenderTarget::fromPaintDevice(&softImage_));
    } else {
        QRhi* rhi = control_->rhi();
        tex_ = rhi->newTexture(QRhiTexture::RGBA8, px, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource);
        ds_ = rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, px, 1);
        if (!tex_->create() || !ds_->create()) return false;
        QRhiTextureRenderTargetDescription desc{QRhiColorAttachment(tex_)};
        desc.setDepthStencilBuffer(ds_);
        rt_ = rhi->newTextureRenderTarget(desc);
        rp_ = rt_->newCompatibleRenderPassDescriptor();
        rt_->setRenderPassDescriptor(rp_);
        if (!rt_->create()) return false;
        window_->setRenderTarget(QQuickRenderTarget::fromRhiRenderTarget(rt_));
    }
    size_ = fs;
    return true;
}

void OverlayHost::renderAndPublish() {
    Header* h = header_;
    dirty_ = false;
    lastRenderMs_ = monoMs();

    control_->polishItems();
    if (!software_) control_->beginFrame(); // frames are a QRhi notion
    control_->sync();
    control_->render();
    QRhiReadbackResult readback;
    if (!software_) {
        QRhiResourceUpdateBatch* batch = control_->rhi()->nextResourceUpdateBatch();
        batch->readBackTexture(QRhiReadbackDescription(tex_), &readback);
        control_->commandBuffer()->resourceUpdate(batch);
    }
    // An offscreen frame ends synchronously, so the readback is done here.
    if (!software_) control_->endFrame();

    const int w = size_.width, hgt = size_.height;
    const uint32_t index = OverlayInput::pickBuffer(h->published.load(std::memory_order_acquire),
                                                    h->reading.load(std::memory_order_acquire));
    if (index == kNoBuffer) return;
    uint8_t* dst = buffer(map_, index);
    const size_t row = size_t(w) * 4;
    if (software_) {
        // ARGB32 premultiplied to RGBA8 premultiplied, as the game expects.
        const QImage rgba = softImage_.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        for (int y = 0; y < hgt; ++y) std::memcpy(dst + row * y, rgba.constScanLine(y), row);
    } else {
        if (readback.data.size() < qsizetype(row * hgt)) return;
        const bool flip = control_->rhi()->isYUpInFramebuffer();
        const auto* src = reinterpret_cast<const uint8_t*>(readback.data.constData());
        for (int y = 0; y < hgt; ++y) std::memcpy(dst + row * y, src + row * (flip ? hgt - 1 - y : y), row);
    }
    h->frame_width[index] = uint32_t(w);
    h->frame_height[index] = uint32_t(hgt);
    h->published.store(index, std::memory_order_release);
    h->frame_seq.fetch_add(1, std::memory_order_acq_rel);
    ++published_;
}

bool OverlayHost::editing() const {
    QQuickItem* item = window_ ? window_->activeFocusItem() : nullptr;
    return item && item->inherits("QQuickTextInput");
}

void OverlayHost::dispatch(const InputEvent& e) {
    switch (InputType(e.type)) {
    case InputType::MouseMove:
    case InputType::MouseButton: {
        pointer_ = QPointF(e.x, e.y);
        Qt::MouseButton button = Qt::NoButton;
        QEvent::Type type = QEvent::MouseMove;
        if (InputType(e.type) == InputType::MouseButton) {
            button = e.code == 1 ? Qt::RightButton : e.code == 2 ? Qt::MiddleButton : Qt::LeftButton;
            type = e.down ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease;
            buttons_.setFlag(button, e.down != 0);
        }
        QMouseEvent ev(type, pointer_, pointer_, button, buttons_, mods_);
        QCoreApplication::sendEvent(window_, &ev);
        break;
    }
    case InputType::Wheel: {
        const QPointF at(e.fx, e.fy);
        // High-resolution wheels and touchpads send fractions of a notch; keep the remainder so a
        // run of small steps still scrolls instead of each rounding to nothing.
        wheelRest_ += e.y * 120.0;
        const int delta = int(wheelRest_);
        wheelRest_ -= delta;
        if (!delta) break;
        QWheelEvent ev(at, at, QPoint(), QPoint(0, delta), buttons_, mods_, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window_, &ev);
        break;
    }
    case InputType::Key: {
        mods_ = OverlayInput::qtModifiers(e.mods);
        int key = OverlayInput::qtKey(int(e.code));
        if (!key) break;
        // Buttons activate on Space; Return does too, outside text fields.
        if ((key == Qt::Key_Return || key == Qt::Key_Enter) && !editing()) key = Qt::Key_Space;
        // Printable keys type through their Text events; these carry no text.
        QKeyEvent ev(e.down ? QEvent::KeyPress : QEvent::KeyRelease, key, mods_);
        QCoreApplication::sendEvent(window_, &ev);
        break;
    }
    case InputType::Text: {
        const char32_t cp = e.code;
        if (cp < 0x20 || cp == 0x7f) break;
        const QString text = QString::fromUcs4(&cp, 1);
        QKeyEvent press(QEvent::KeyPress, 0, mods_ & ~Qt::ShiftModifier, text);
        QKeyEvent release(QEvent::KeyRelease, 0, mods_ & ~Qt::ShiftModifier, text);
        QCoreApplication::sendEvent(window_, &press);
        QCoreApplication::sendEvent(window_, &release);
        break;
    }
    case InputType::Nav: {
        if (!e.down) break;
        // The same focus navigation the launcher window gets from SDL pads
        // (FocusNav); L/R and X switch tabs and refresh in the panel.
        static const FocusNav::Action actions[] = {FocusNav::Up, FocusNav::Down, FocusNav::Left, FocusNav::Right,
                                                   FocusNav::Accept, FocusNav::Back};
        if (e.code >= NavUp && e.code <= NavBack) FocusNav::send(window_, actions[e.code - NavUp]);
        else if (panel_) QMetaObject::invokeMethod(panel_, "navigate", Q_ARG(QVariant, QVariant(int(e.code))));
        break;
    }
    default:
        break;
    }
}
