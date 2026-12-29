#ifndef FORADECK_CONTENT_VIDEO_H
#define FORADECK_CONTENT_VIDEO_H

#include "ContentIndex.h"

class ContentWorker;
class QImage;
class QProcess;
namespace content_video {
inline constexpr int frame_limit = 1440;
QString demuxer(const QString &extension);
QString media_demuxer(const QString &extension);
QString local_file(const QString &path);
QString executable(const QString &name);
void configure_process(QProcess &process);
bool supported(const QString &extension);
bool available();
bool can_seek();
bool play_from(const QString &path, qint64 milliseconds);
QImage preview_frame(const QString &path, qint64 milliseconds, const content_index::cancellation &cancelled);
// The caller must discard the checkpoint if the file, model or indexing scope changes.
QVector<content_index::frame> extract(const QString &path, ContentWorker &encoder,
                                      const content_index::cancellation &cancelled,
                                      QVector<content_index::frame> *checkpoint = nullptr);
}
#endif
