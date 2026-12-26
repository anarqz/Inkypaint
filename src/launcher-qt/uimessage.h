// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <utility>

// Retain launcher messages and their arguments so open status panels follow a locale change.
// QStrings supplied by subprocesses, the OS or servers may also be shown verbatim.
class UiMessage {
public:
    UiMessage() = default;
    UiMessage(QString verbatim) : source_(std::move(verbatim)) {}

    QString text() const {
        if (!translatable_ || source_.isEmpty()) return source_;
        const QString localized = QCoreApplication::translate("Launcher", source_.toUtf8().constData());
        if (arguments_.size() == 3) return localized.arg(arguments_[0], arguments_[1], arguments_[2]);
        if (arguments_.size() == 2) return localized.arg(arguments_[0], arguments_[1]);
        if (arguments_.size() == 1) return localized.arg(arguments_[0]);
        return localized;
    }

    bool isEmpty() const { return source_.isEmpty(); }
    void clear() { *this = UiMessage(); }

    // The stage and progress protocol uses the English source string as its key.
    static UiMessage source(QString source, QStringList arguments = {}) {
        UiMessage message(std::move(source));
        message.translatable_ = true;
        message.arguments_ = std::move(arguments);
        return message;
    }

private:
    QString source_;
    QStringList arguments_;
    bool translatable_ = false;
};

inline UiMessage uiMessage(const char* source) {
    return UiMessage::source(QString::fromUtf8(source));
}

inline UiMessage uiMessage(const char* source, QString first) {
    return UiMessage::source(QString::fromUtf8(source), {std::move(first)});
}

inline UiMessage uiMessage(const char* source, QString first, QString second) {
    return UiMessage::source(QString::fromUtf8(source), {std::move(first), std::move(second)});
}

inline UiMessage uiMessage(const char* source, QString first, QString second, QString third) {
    return UiMessage::source(QString::fromUtf8(source), {std::move(first), std::move(second), std::move(third)});
}
