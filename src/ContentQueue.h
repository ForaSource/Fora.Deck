#ifndef FORADECK_CONTENT_QUEUE_H
#define FORADECK_CONTENT_QUEUE_H

#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

struct sqlite3;
struct content_scope;
namespace content_queue {
// Stored as integers in jobs. Append values when extending these lists.
enum class task { document, image, ocr, video, speech };
enum class state { queued, running, partial, ready, paused, skipped, failed, waiting };
enum class reason { none, writer, access, decoder, model, quota, changed, unreadable, unsupported };
struct job {
    QString path;
    task kind = task::document;
    state status = state::queued;
    reason cause = reason::none;
    qint64 revision = 0;
    qint64 done = 0;
    qint64 total = -1;
    qint64 priority = 0;
};
struct candidate {
    QString path, root, device;
    qint64 bytes = 0, modified = 0, revision = 0;
    bool recording = false;
    bool priority = false;
};
// Shared by the UI and one writer for one pass. Workers consult it between
// files, never while a decoder owns an in-progress block.
class Requests {
    QMutex mutex;
    QSet<QString> paths;
    QSet<QString> incoming;

public:
    void prioritize(const QString &path);
    void append(const QStringList &items);
    QSet<QString> arrivals();
    QSet<QString> take();
};
void promote(sqlite3 *db, const QSet<QString> &paths);
void initialize(sqlite3 *db);
void start(sqlite3 *db, const QString &scope);
bool enqueue(sqlite3 *db, const QString &scope, const candidate &file, task kind, const QString &engine, qint64 now,
             bool retry);
QVector<candidate> take(sqlite3 *db, bool recording, int count);
void set_state(sqlite3 *db, const QString &path, state value, reason cause = reason::none, qint64 done = 0,
               qint64 total = -1);
void finish(sqlite3 *db, const QString &path, bool text, bool visual, bool reused, reason unavailable);
struct counts {
    qint64 ready = 0;
    qint64 skipped = 0;
    qint64 pending = 0;
};
QVector<job> read(const content_scope &area, int offset = 0, int limit = 100, counts *summary = nullptr);
}
#endif
