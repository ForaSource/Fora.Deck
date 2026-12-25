#ifndef FORADECK_CONTENT_DOCUMENTS_H
#define FORADECK_CONTENT_DOCUMENTS_H

#include <functional>
#include <QString>

namespace content_documents {
bool supported(const QString &extension);
QString extract(const QString &path, const std::function<bool()> &cancelled);
}
#endif
