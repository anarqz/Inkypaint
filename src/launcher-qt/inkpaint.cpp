// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "inkpaint.h"

#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSGTexture>
#include <QThreadPool>
#include <algorithm>
#include <cmath>

namespace {

QColor colorFromId(const QString& text) {
    QColor color = QColor::fromString(QLatin1Char('#') + text);
    return color.isValid() ? color : QColor(Qt::transparent);
}

} // namespace

// The plate is drawn the way HudPlate's Canvas drew it: a 1 px edge on the
// half-pixel grid, fill inside, corners cut at the top left and bottom right.
// The image is 2 * (cut + 2) + 1 px square; BorderImage keeps the corners and
// stretches the uniform edges and middle.
QImage InkPlateProvider::requestImage(const QString& id, QSize* size, const QSize&) {
    const QStringList parts = id.split(QLatin1Char('/'));
    if (parts.size() < 4) return {};
    const QColor fill = colorFromId(parts[0]);
    const QColor edge = colorFromId(parts[1]);
    const int cut = std::clamp(parts[2].toInt(), 0, 64);
    const qreal scale = std::clamp(parts[3].toDouble(), 1.0, 4.0);
    const int border = cut + 2;
    const int side = 2 * border + 1;

    QImage image(QSize(side, side) * scale, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(scale, scale);
    const qreal right = side - 0.5, bottom = side - 0.5;
    QPainterPath path;
    path.moveTo(0.5 + cut, 0.5);
    path.lineTo(right, 0.5);
    path.lineTo(right, bottom - cut);
    path.lineTo(right - cut, bottom);
    path.lineTo(0.5, bottom);
    path.lineTo(0.5, 0.5 + cut);
    path.closeSubpath();
    p.fillPath(path, fill);
    QPen pen(edge, 1);
    pen.setJoinStyle(Qt::BevelJoin);
    p.strokePath(path, pen);
    p.end();
    image.setDevicePixelRatio(scale);
    if (size) *size = image.size();
    return image;
}

// The masks are white ink with alpha. Tinting keeps their alpha and takes the
// color's, as the Canvas's "source-in" fill did.
QImage InkMaskProvider::requestImage(const QString& id, QSize* size, const QSize&) {
    const QString splat = id.section(QLatin1Char('/'), 0, 0);
    if (splat != QLatin1String("burst") && splat != QLatin1String("drip") && splat != QLatin1String("streak"))
        return {};
    QImage image(QStringLiteral(":/inkypaint/assets/splat-%1.png").arg(splat));
    if (image.isNull()) return {};
    image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QColor color = colorFromId(id.section(QLatin1Char('/'), 1));
    QPainter p(&image);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(image.rect(), color);
    p.end();
    if (size) *size = image.size();
    return image;
}

void registerInkPaint(QQmlEngine* engine) {
    engine->addImageProvider(QStringLiteral("inkplate"), new InkPlateProvider);
    engine->addImageProvider(QStringLiteral("inkmask"), new InkMaskProvider);
}

Halftone::Halftone(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents);
}

void Halftone::setColor(const QColor& color) {
    if (color_ == color) return;
    color_ = color;
    emit colorChanged();
    schedule();
}

// The dots of InkBackdrop's Canvas: a 9 px grid whose radius follows a
// diagonal wave and grows toward the bottom right. Drawn as separate ellipses:
// one path holding all of them fills in quadratic time.
QImage Halftone::render(QSize logical, qreal scale, QColor color) {
    const int w = logical.width(), h = logical.height();
    if (w <= 0 || h <= 0) return {};
    QImage image(QSize(w, h) * scale, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.scale(scale, scale);
    for (int y = 8; y < h; y += 9) {
        for (int x = 8; x < w; x += 9) {
            const double wave = 0.5 + 0.5 * std::cos(x / 190.0 - y / 105.0);
            const double fade = std::min(double(x) / w + double(y) / h, 1.0);
            const double radius = 0.45 + 1.75 * wave * fade;
            p.drawEllipse(QPointF(x, y), radius, radius);
        }
    }
    p.end();
    image.setDevicePixelRatio(scale);
    return image;
}

void Halftone::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size().toSize() != oldGeometry.size().toSize()) schedule();
    update();
}

void Halftone::itemChange(ItemChange change, const ItemChangeData& value) {
    QQuickItem::itemChange(change, value);
    if (change == ItemSceneChange || change == ItemDevicePixelRatioHasChanged) schedule();
}

// One render at a time. A size that changes meanwhile renders once the
// current one lands, so a drag renders as often as the worker keeps up.
void Halftone::schedule() {
    if (!window() || width() < 1 || height() < 1) return;
    if (rendering_) {
        again_ = true;
        return;
    }
    rendering_ = true;
    again_ = false;
    const quint64 generation = ++generation_;
    const QSize logical = size().toSize();
    const qreal scale = window()->effectiveDevicePixelRatio();
    const QColor color = color_;
    QPointer<Halftone> self(this);
    QThreadPool::globalInstance()->start([self, generation, logical, scale, color] {
        QImage image = Halftone::render(logical, scale, color);
        QMetaObject::invokeMethod(
            qApp, [self, generation, image = std::move(image)]() mutable {
                if (self) self->landed(generation, std::move(image));
            },
            Qt::QueuedConnection);
    });
}

void Halftone::landed(quint64 generation, QImage image) {
    rendering_ = false;
    if (generation == generation_ && !image.isNull()) {
        pending_ = std::move(image);
        newImage_ = true;
        update();
    }
    if (again_) schedule();
}

QSGNode* Halftone::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* node = static_cast<QSGImageNode*>(old);
    if (newImage_ && window()) {
        if (!node) {
            node = window()->createImageNode();
            node->setOwnsTexture(true);
            node->setFiltering(QSGTexture::Linear);
        }
        node->setTexture(window()->createTextureFromImage(pending_, QQuickWindow::TextureHasAlphaChannel));
        pending_ = QImage();
        newImage_ = false;
    }
    if (!node) return nullptr;
    node->setRect(boundingRect());
    return node;
}

void Halftone::releaseResources() {
    // The scene graph drops the node and its texture with the window; render
    // again when the item is shown in one.
    newImage_ = false;
}
