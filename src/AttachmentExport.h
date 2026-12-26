#ifndef FORADECK_ATTACHMENT_EXPORT_H
#define FORADECK_ATTACHMENT_EXPORT_H

#include "Archive.h"

namespace attachment_export {
inline constexpr qsizetype max_files = 256;
inline constexpr qint64 max_zip_bytes = 64 * 1024 * 1024;

struct selection {
    QString path;
    archive::revision stamp;
    QString volume;
};

struct plan {
    QVector<selection> files;
    QStringList names;
    archive::folder parent;
    QString name;
    bool zip = false;
    qint64 total = 0;
    QString error;
    QString destination() const;
};

struct outcome {
    QString path;
    QString error;
    qsizetype copied = 0;
    bool complete = false;
};

bool zip_available();
bool current(const selection &file);
plan prepare(const QVector<selection> &files, const QString &parent, const QString &name, bool zip);
outcome write(const plan &selected, const archive::control &job = {});
}
#endif
