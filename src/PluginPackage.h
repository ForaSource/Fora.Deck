#ifndef FORADECK_PLUGIN_PACKAGE_H
#define FORADECK_PLUGIN_PACKAGE_H

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

namespace foradeck {
enum class plugin_kind { javascript, native };

struct plugin_package {
    QString id;
    QString name;
    QString version;
    QString manifest_path;
    plugin_kind kind = plugin_kind::javascript;
    QByteArray digest;
    QString error;
    QString name_ru;
    QString theme_name;
    QString theme_name_ru;
    QImage icon;

    QString display_name(const QString &language) const;
    QString theme_display_name(const QString &language) const;
};

inline constexpr int plugin_api_version = 1;
inline constexpr int plugin_icon_bytes = 32 * 1024;
inline constexpr int plugin_icon_size = 256;
QImage plugin_icon_image(const QString &source);
bool valid_plugin_id(const QString &id);
bool valid_plugin_text(const QString &text, qsizetype limit, bool multiline = false);
plugin_package parse_plugin_manifest(const QByteArray &manifest_bytes, bool source_template = false);
plugin_package read_plugin_package(const QString &manifest_path);
QVector<plugin_package> scan_plugin_packages(const QString &profile_directory,
                                             const QStringList &external_manifests = {});
QByteArray verified_plugin_entry(const plugin_package &package);
QString plugin_entry_name(plugin_kind kind);
}

#endif
