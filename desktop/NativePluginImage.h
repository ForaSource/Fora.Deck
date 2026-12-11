#ifndef FORADECK_NATIVE_PLUGIN_IMAGE_H
#define FORADECK_NATIVE_PLUGIN_IMAGE_H

#include <memory>

class QByteArray;
class QPluginLoader;
class QString;

std::unique_ptr<QPluginLoader> load_native_plugin(const QByteArray &entry, QString &error);

#endif
