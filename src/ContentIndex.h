#ifndef FORADECK_CONTENT_INDEX_H
#define FORADECK_CONTENT_INDEX_H

#include <functional>
#include <QString>
#include <QVector>

struct content_scope;
struct file_match;

struct content_progress {
    qint64 ready = 0;
    qint64 skipped = 0;
    qint64 total = 0;
    qint64 reused = 0;
};

// A rebuildable cache. The ordinary file index remains authoritative for every read.
namespace content_index {
using cancellation = std::function<bool()>;
struct frame {
    qint64 milliseconds = -1;
    QVector<float> vector;
};
using encoder = std::function<QVector<frame>(const QString &)>;
bool supported(const QString &path);
using progress_callback = std::function<void(const content_progress &)>;
bool exists(const QString &database);
bool has_visuals(const QString &database);
bool clear(const QString &database);
content_progress refresh(const content_scope &area, const encoder &encode, const cancellation &cancelled,
                         const progress_callback &progress);
QVector<file_match> find(const content_scope &area, const QVector<float> &query, float threshold, int limit,
                         const std::function<bool(file_match &)> &filter, const cancellation &cancelled,
                         const QString &phrase = {});
}
#endif
