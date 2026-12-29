#ifndef FORADECK_INDEX_STORAGE_H
#define FORADECK_INDEX_STORAGE_H

#include <QString>

namespace index_storage {
struct footprint {
    qint64 names = 0;
    qint64 content = 0;
    qint64 temporary = 0;
    qint64 models = 0;
    qint64 history = 0;
    qint64 reusable = 0;
};

bool fits(qint64 available, const footprint &indexes);

struct result {
    QString database;
    QString error;
};

QString pointer(const QString &profile);
QString location(const QString &profile);
bool available(const QString &database);
QString content_path(const QString &database);
footprint measure(const QString &profile, const QString &database);
result move(const QString &profile, const QString &database, const QString &parent, bool rebuild = false);
}
#endif
