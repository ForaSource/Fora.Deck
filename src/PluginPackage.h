#ifndef FORADECK_PLUGIN_PACKAGE_H
#define FORADECK_PLUGIN_PACKAGE_H

#include <QByteArray>
#include <QString>
#include <QVector>

namespace foradeck {
enum class plugin_kind { javascript, native };

struct plugin_package {
    QString id;
    QString name;
    QString version;
    QString directory;
    plugin_kind kind = plugin_kind::javascript;
    QByteArray digest;
    QString error;
};

inline constexpr int plugin_api_version = 1;
QVector<plugin_package> scan_plugin_packages(const QString &profile_directory);
QByteArray verified_plugin_entry(const plugin_package &package);
QString plugin_entry_name(plugin_kind kind);
}

#endif
