#ifndef FORADECK_CONTENT_VIDEO_H
#define FORADECK_CONTENT_VIDEO_H

#include "ContentIndex.h"

class ContentWorker;
namespace content_video {
bool supported(const QString &extension);
bool available();
QVector<content_index::frame> extract(const QString &path, ContentWorker &encoder,
                                      const content_index::cancellation &cancelled);
}
#endif
