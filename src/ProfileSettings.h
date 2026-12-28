#ifndef FORADECK_PROFILE_SETTINGS_H
#define FORADECK_PROFILE_SETTINGS_H

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVariant>

class QSettings;

namespace profile_settings {
using values = QMap<QString, QVariant>;
inline constexpr auto plugin_cleanup_pending = "profile/plugin_cleanup_pending";
inline constexpr auto token_marker = "updates/github_token_saved";
inline constexpr auto previous_token_profile = "updates/previous_credential_profile";
QString profile_identity(const QSettings &settings);
values read(const QString &path);
void write(const QString &path, const values &settings);
bool sync(QSettings &settings);
bool apply_changes(QSettings &settings, const values &changes);
QByteArray encode(const QVariant &value);
QVariant decode(const QByteArray &json);
void validate_keys(const values &settings);
}

#endif
