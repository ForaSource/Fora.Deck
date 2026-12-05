#ifndef FORADECK_PLUGIN_PACKAGE_H
#define FORADECK_PLUGIN_PACKAGE_H

#include <QByteArray>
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
};

inline constexpr int plugin_api_version = 1;
plugin_package read_plugin_package(const QString &manifest_path);
QVector<plugin_package> scan_plugin_packages(const QString &profile_directory,
                                             const QStringList &external_manifests = {});
QByteArray verified_plugin_entry(const plugin_package &package);
QString plugin_entry_name(plugin_kind kind);
}

#endif
