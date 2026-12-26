// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

#include <QColor>
#include <QImage>
#include <QQuickImageProvider>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;

// The launcher's ink surfaces, drawn in C++ instead of QML Canvas.
//
// A QML Canvas rasterises in JavaScript on the GUI thread and has to repaint
// whenever its size changes. The halftone backdrop was one path of ~10,000
// arcs: about 0.2 s to fill at 900 px wide and 1.7 s at 1920. Every plate and
// splat repainted as well, so the first frame took about 3 s and each resize
// stalled. Here, plates and splats are images rendered once per look and
// scaled by the scene graph, and the halftone renders off the GUI thread.
// Images (not custom geometry) keep them working with Qt Quick's software
// backend, which the AppImage packager uses for its headless check.

// image://inkplate/<fill>/<edge>/<cut>/<scale>: a cut-corner plate as a
// nine-slice source for BorderImage, so resizing never repaints it.
class InkPlateProvider : public QQuickImageProvider {
public:
    InkPlateProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;
};

// image://inkmask/<burst|drip|streak>/<color>: a splat mask tinted with a
// color, rendered once per color at the mask's own size.
class InkMaskProvider : public QQuickImageProvider {
public:
    InkMaskProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;
};

void registerInkPaint(QQmlEngine* engine);

// The halftone dot field behind the pages. It renders on a worker thread;
// while a new size renders, the last image is stretched to fit.
class Halftone : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged)

public:
    explicit Halftone(QQuickItem* parent = nullptr);
    QColor color() const { return color_; }
    void setColor(const QColor& color);

    static QImage render(QSize logical, qreal scale, QColor color);

signals:
    void colorChanged();

protected:
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void releaseResources() override;

private:
    void schedule();
    void landed(quint64 generation, QImage image);

    QColor color_{0x87, 0x4f, 0x89};
    QImage pending_;
    bool newImage_ = false;
    bool rendering_ = false;
    bool again_ = false;
    quint64 generation_ = 0;
};
