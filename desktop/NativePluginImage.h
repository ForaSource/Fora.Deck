#ifndef FORADECK_NATIVE_PLUGIN_IMAGE_H
#define FORADECK_NATIVE_PLUGIN_IMAGE_H

#include <functional>
#include <memory>
#include <QVariantMap>

class QByteArray;
class QPluginLoader;
class QSettings;
class QString;

namespace native_plugin_image {
using cleanup = std::function<bool(const QString &, const QByteArray &, const QByteArray &)>;
QString cleanup_key(const QSettings &store);
void retry_pending(QSettings &store, const cleanup &remove = {});
QVariantMap retry_cleanup(const QVariantMap &pending, const QString &session, const cleanup &remove);
}

std::unique_ptr<QPluginLoader> load_native_plugin(const QByteArray &entry, QString &error, QSettings *store = nullptr);

#endif
