#ifndef FORADECK_CONTENT_OCR_H
#define FORADECK_CONTENT_OCR_H

#include <functional>
#include <QString>
#include <QStringList>

namespace content_ocr {
bool available();
bool engine_present();
QStringList languages();
QString engine();
// A null string indicates failure or cancellation. A blank image yields a non-null empty string.
QString extract(const QString &path, const std::function<bool()> &cancelled);
}
#endif
