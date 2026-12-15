// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QHash>
#include <QTranslator>

/// The launcher's text in another language: a catalog of dist/launcher/i18n, embedded at :/inkypaint/i18n/<code>.json,
/// an object from the English text to its translation (tools/launcher_i18n.py). The English text is the key, so the
/// context is ignored. A missing catalog or string gives a null string: Qt then shows the English text
class LauncherTranslator : public QTranslator {
    Q_OBJECT
public:
    explicit LauncherTranslator(QObject* parent = nullptr) : QTranslator(parent) {}
    /// Replaces the table with the catalog of code ("en", or a code without a catalog, empties it). False when the
    /// code has a catalog that does not read as a JSON object
    bool loadCatalog(const QString& code);
    QString code() const { return code_; }
    QString translate(const char* context, const char* sourceText, const char* disambiguation = nullptr,
                      int n = -1) const override;
    bool isEmpty() const override { return table_.isEmpty(); }

private:
    QHash<QString, QString> table_;
    QString code_ = QStringLiteral("en");
};
