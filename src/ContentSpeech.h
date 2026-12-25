#ifndef FORADECK_CONTENT_SPEECH_H
#define FORADECK_CONTENT_SPEECH_H

#include <functional>
#include <QString>
#include <QVector>

namespace content_speech {
struct segment {
    qint64 start_ms = 0;
    qint64 end_ms = 0;
    QString text;
};

bool available(const QString &model);
bool supported(const QString &extension);
// Silence and a missing audio track are successful empty results. Never publish an incomplete transcript.
bool extract(const QString &path, const QString &model, const std::function<bool()> &cancelled, QVector<segment> &out);
}
#endif
