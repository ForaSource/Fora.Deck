#pragma once

#include <QJsonObject>
#include <QString>

class QVBoxLayout;

namespace ai_review {
QString action(const QString &tool_name);
QString outcome(const QString &state);
QString summary(const QJsonObject &details);
QString catalog_summary(const QJsonObject &preview);
void add_summary(QVBoxLayout *layout, const QString &summary, const QString &details, const QString &details_title);
}
