#pragma once

#include <QJsonObject>
#include <QString>

class QVBoxLayout;

namespace ai_review {
QString escape_format_controls(const QString &text);
QString action(const QString &tool_name);
QString outcome(const QString &state);
QString summary(const QJsonObject &details);
QString catalog_summary(const QJsonObject &preview);
void add_summary(QVBoxLayout *layout, const QString &summary, const QJsonObject &details, const QString &details_title);
}
