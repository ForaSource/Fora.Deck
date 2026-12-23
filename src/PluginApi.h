#ifndef FORADECK_PLUGIN_API_H
#define FORADECK_PLUGIN_API_H

#include <QColor>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QStringList>

namespace foradeck::plugin_api {
const QHash<QString, QStringList> &region_items();
double luminance(const QColor &color);
double contrast(const QColor &first, const QColor &second);
QJsonObject describe();

// An empty result means the entire publication is valid. No profile or widget access.
QJsonObject validate_ui(const QJsonObject &changes, const QStringList &active_pages = {},
                        QHash<QString, QImage> *page_icons = nullptr);
}

#endif
