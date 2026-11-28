// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "translator.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

bool LauncherTranslator::loadCatalog(const QString& code) {
    table_.clear();
    code_ = code;
    QFile f(QStringLiteral(":/inkypaint/i18n/%1.json").arg(code));
    if (!f.exists()) return true; // English, or a language with no catalog yet: the source text
    if (!f.open(QIODevice::ReadOnly)) return false;
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        if (it.value().isString() && !it.value().toString().isEmpty()) table_.insert(it.key(), it.value().toString());
    return true;
}

QString LauncherTranslator::translate(const char*, const char* sourceText, const char*, int) const {
    if (!sourceText || table_.isEmpty()) return QString();
    return table_.value(QString::fromUtf8(sourceText)); // null when there is none
}
