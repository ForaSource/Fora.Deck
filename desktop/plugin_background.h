#ifndef FORADECK_PLUGIN_BACKGROUND_H
#define FORADECK_PLUGIN_BACKGROUND_H

#include <QImage>
#include <QJsonObject>

class QWidget;

namespace plugin_background {
// The path is derived by the host from the approved package. It never crosses the script boundary.
QString copy_path(const QString &profile, const QString &id, bool create = false);
QImage read_image(const QString &path, const QByteArray &expected_digest = {});
bool save_image(const QString &path, QImage image, const QByteArray &digest);
bool remove_copy(const QString &path);
void paint(QWidget &target, const QJsonObject &wallpaper, const QJsonObject &colors, const QImage &image,
           bool navigation);
}

#endif
