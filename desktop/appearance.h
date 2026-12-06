#ifndef FORADECK_APPEARANCE_H
#define FORADECK_APPEARANCE_H

#include <QIcon>
#include <QPalette>
#include <QSettings>

class QPainter;
class QJsonObject;

namespace appearance {
enum class icon_state { normal, navigation, navigation_selected };
QIcon icon(const QString &name, const QColor &color = {}, icon_state state = icon_state::normal);
bool set_icon_theme(const QJsonObject &icons);
QIcon logo();
QIcon themed_logo(const QJsonObject &branding);
void apply(const QSettings &settings, const QString &additional_style = {});
bool is_dark(const QSettings &settings);
int scaled(const QSettings &settings, int size);
void paint_selection(QPainter &painter, const QRectF &rect, const QPalette &palette, qreal radius = 8,
                     bool focused = false);
}

#endif
