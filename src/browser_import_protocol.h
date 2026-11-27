#pragma once

#include <QCryptographicHash>
#include <QDir>
#include <QRegularExpression>
#include <QString>

namespace browser_import {
inline const QString host_name = QStringLiteral("io.github.forasource.foradeck");
inline const QString chromium_origin = QStringLiteral("chrome-extension://idlclcanhadonoiknonajdljgffmpcbl/");
inline const QString firefox_id = QStringLiteral("workspace-import@forasource.github.io");
inline constexpr int message_limit = 512 * 1024;
inline constexpr int result_limit = 256;
inline constexpr int window_limit = 64;

inline QString capture_server_name() {
    auto home = QDir::cleanPath(QDir::homePath());
#ifdef Q_OS_WIN
    home = home.toCaseFolded();
#endif
    return QStringLiteral("foradeck-browser-capture-") +
           QString::fromLatin1(QCryptographicHash::hash(home.toUtf8(), QCryptographicHash::Sha256).toHex().left(32));
}

inline QString server_name(const QString &code) {
    static const QRegularExpression valid(QStringLiteral("\\A[0-9a-f]{16}\\z"));
    return valid.match(code).hasMatch() ? QStringLiteral("foradeck-browser-import-") + code : QString{};
}
}
