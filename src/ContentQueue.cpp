#include <algorithm>
#include <memory>
#include <utility>

#include "ContentQueue.h"
#include "FileManager.h"
#include "FileWatch.h"
#include "IndexStorage.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"

namespace content_queue {
using foradeck::sqlite_execute;
using foradeck::SqliteStatement;
void Requests::prioritize(const QString &path) {
    QMutexLocker lock(&mutex);
    if (paths.size() < 1024)
        paths.insert(path);
}
void Requests::append(const QStringList &items) {
    QMutexLocker lock(&mutex);
    for (const auto &item : items) {
        if (incoming.size() >= 1024)
            break;
        incoming.insert(item);
    }
}
QSet<QString> Requests::arrivals() {
    QMutexLocker lock(&mutex);
    return std::exchange(incoming, {});
}
QSet<QString> Requests::take() {
    QMutexLocker lock(&mutex);
    return std::exchange(paths, {});
}
void promote(sqlite3 *db, const QSet<QString> &paths) {
    if (paths.isEmpty())
        return;
    SqliteStatement bump(db, "UPDATE dispatch SET priority=2 WHERE path=?");
    SqliteStatement save(db, "UPDATE jobs SET priority=2,attempts=0 WHERE path=?");
    for (const auto &path : paths) {
        for (auto *statement : {&bump, &save}) {
            statement->bind(1, path);
            statement->next();
            statement->reset();
        }
    }
}

void initialize(sqlite3 *db) {
    sqlite_execute(
        db, "CREATE TABLE IF NOT EXISTS jobs(path TEXT NOT NULL,kind INTEGER NOT NULL,scope TEXT NOT NULL,"
            "device TEXT NOT NULL,revision INTEGER NOT NULL,bytes INTEGER NOT NULL,modified INTEGER NOT NULL,"
            "engine TEXT NOT NULL,queued INTEGER NOT NULL,priority INTEGER NOT NULL,state INTEGER NOT NULL,"
            "reason INTEGER NOT NULL DEFAULT 0,done INTEGER NOT NULL DEFAULT 0,total INTEGER NOT NULL DEFAULT -1,"
            "attempts INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(path,kind)) WITHOUT ROWID;"
            "CREATE INDEX IF NOT EXISTS jobs_exhausted ON jobs(scope,path) WHERE attempts>=3;"
            "CREATE INDEX IF NOT EXISTS jobs_by_activity ON jobs(scope,"
            "CASE state WHEN 1 THEN 0 WHEN 2 THEN 1 WHEN 6 THEN 2 WHEN 0 THEN 3 WHEN 3 THEN 5 ELSE 4 END,"
            "priority DESC,queued DESC,path)");
}
void start(sqlite3 *db, const QString &scope) {
    initialize(db);
    SqliteStatement stale(db, "DELETE FROM jobs WHERE scope<>? OR NOT EXISTS(SELECT 1 FROM catalog.files f "
                              "WHERE f.path=jobs.path AND f.scope=jobs.scope AND f.volume_device=jobs.device AND "
                              "f.revision=jobs.revision AND f.size=jobs.bytes AND f.modified=jobs.modified)");
    stale.bind(1, scope);
    stale.next();
    // Only the ordering for this pass is transient. A crash leaves the work
    // and decoder checkpoints recoverable, without holding open a catalog reader.
    sqlite_execute(db,
                   "CREATE TEMP TABLE IF NOT EXISTS dispatch(path TEXT PRIMARY KEY,root TEXT,device TEXT,bytes INTEGER,"
                   "modified INTEGER,revision INTEGER,recording INTEGER,priority INTEGER,queued INTEGER) WITHOUT ROWID;"
                   "DELETE FROM dispatch;"
                   "CREATE INDEX IF NOT EXISTS temp.dispatch_order ON dispatch(recording,priority DESC,queued,path)");
}
bool enqueue(sqlite3 *db, const QString &scope, const candidate &file, task kind, const QString &engine, qint64 now,
             bool retry) {
    SqliteStatement add(
        db,
        "INSERT INTO jobs(path,kind,scope,device,revision,bytes,modified,engine,queued,priority,state) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(path,kind) DO UPDATE SET scope=excluded.scope,"
        "device=excluded.device,revision=excluded.revision,bytes=excluded.bytes,modified=excluded.modified,"
        "engine=excluded.engine,queued=excluded.queued,priority=excluded.priority,state=excluded.state,"
        "reason=0,attempts=0,done=0,total=-1 WHERE ? OR jobs.engine<>excluded.engine OR jobs.scope<>excluded.scope OR "
        "jobs.device<>excluded.device OR jobs.revision<>excluded.revision OR jobs.bytes<>excluded.bytes OR "
        "jobs.modified<>excluded.modified");
    add.bind(1, file.path);
    add.bind(2, static_cast<int>(kind));
    add.bind(3, scope);
    add.bind(4, file.device);
    add.bind(5, file.revision);
    add.bind(6, file.bytes);
    add.bind(7, file.modified);
    add.bind(8, engine);
    add.bind(9, now);
    add.bind(10, retry ? 2 : file.priority ? 1 : 0);
    add.bind(11, static_cast<int>(state::queued));
    add.bind(12, retry);
    add.next();
    SqliteStatement dispatch(db, "INSERT OR IGNORE INTO dispatch SELECT path,?,device,bytes,modified,revision,?,"
                                 "max(priority,?),queued FROM jobs WHERE path=? AND kind=? AND attempts<3");
    dispatch.bind(1, file.root);
    dispatch.bind(2, file.recording);
    dispatch.bind(3, file.priority);
    dispatch.bind(4, file.path);
    dispatch.bind(5, static_cast<int>(kind));
    dispatch.next();
    return sqlite3_changes(db) > 0;
}
QVector<candidate> take(sqlite3 *db, bool recording, int count) {
    QVector<candidate> result;
    SqliteStatement rows(db, "SELECT path,root,device,bytes,modified,revision,recording,priority FROM dispatch "
                             "WHERE recording=? ORDER BY priority DESC,queued,path LIMIT ?");
    rows.bind(1, recording);
    rows.bind(2, count);
    while (rows.next())
        result.append({rows.qtext(0), rows.qtext(1), rows.qtext(2), rows.number(3), rows.number(4), rows.number(5),
                       rows.number(6) != 0, rows.number(7) != 0});
    SqliteStatement pop(db, "DELETE FROM dispatch WHERE path=?");
    for (const auto &item : std::as_const(result)) {
        pop.bind(1, item.path);
        pop.next();
        pop.reset();
    }
    return result;
}
void set_state(sqlite3 *db, const QString &path, state value, reason cause, qint64 done, qint64 total) {
    SqliteStatement change(db, "UPDATE jobs SET state=?,reason=?,done=?,total=?,attempts=attempts+? WHERE path=?");
    change.bind(1, static_cast<int>(value));
    change.bind(2, static_cast<int>(cause));
    change.bind(3, done);
    change.bind(4, total);
    change.bind(5, value == state::failed);
    change.bind(6, path);
    change.next();
}
void finish(sqlite3 *db, const QString &path, bool text, bool visual, bool reused, reason unavailable) {
    SqliteStatement update(
        db, "UPDATE jobs SET state=?1, reason=?2, priority=0,attempts=CASE WHEN ?3 THEN 0 ELSE attempts+?4 END "
            "WHERE path=?5 AND (kind IN (?6,?7))=?8 AND (state<>?1 OR reason<>?2 OR priority<>0 OR ?4)");
    for (bool pixels : {true, false}) {
        const auto ready = pixels ? visual : text;
        const auto status = ready ? state::ready : unavailable == reason::unreadable ? state::failed : state::skipped;
        update.bind(1, static_cast<int>(status));
        update.bind(2, static_cast<int>(ready ? reason::none : unavailable));
        update.bind(3, ready);
        update.bind(4, !reused && status == state::failed);
        update.bind(5, path);
        update.bind(6, static_cast<int>(task::image));
        update.bind(7, static_cast<int>(task::video));
        update.bind(8, pixels);
        update.next();
        update.reset();
    }
}
QVector<job> read(const content_scope &area, int offset, int limit, counts *summary) {
    QVector<job> result;
    if (area.roots.isEmpty() || !index_storage::available(area.database))
        return result;
    sqlite3 *raw = nullptr;
    auto status = sqlite3_open_v2(index_storage::content_path(area.database).toUtf8().constData(), &raw,
                                  SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    if (status != SQLITE_OK)
        return {};
    try {
        SqliteStatement attach(raw, "ATTACH DATABASE ? AS catalog");
        attach.bind(1, area.database);
        attach.next();
        const auto &features = area.features;
        const auto mask = (features.documents ? 1 : 0) | (features.photos ? 2 : 0) | (features.ocr ? 4 : 0) |
                          (features.video ? 8 : 0) | (features.speech_model.isEmpty() ? 0 : 16);
        const QByteArray current = " FROM jobs WHERE scope=?1 AND ((1<<kind)&?2)<>0 AND EXISTS("
                                   "SELECT 1 FROM catalog.files f WHERE f.path=jobs.path AND f.scope=jobs.scope AND "
                                   "f.volume_device=jobs.device AND f.revision=jobs.revision AND f.size=jobs.bytes AND "
                                   "f.modified=jobs.modified)";
        // A paused profile has no live progress after restart. Count files across all pages, without
        // probing the disk per job. Only the displayed page needs to resolve and verify current paths.
        if (summary) {
            const auto group =
                "SELECT path,device,max(CASE WHEN state IN (5,6) THEN 0 WHEN state=3 THEN 1 ELSE 2 END)" + current +
                " GROUP BY path";
            SqliteStatement totals(raw, group.constData());
            totals.bind(1, area.key);
            totals.bind(2, mask);
            counts result;
            while (totals.next()) {
                const auto path = totals.qtext(0);
                if (area.fresh.contains(path) || file_index::excluded_path(area.exclusions, path))
                    continue;
                const auto device = totals.qtext(1);
                const auto parent = normalized_path(QFileInfo(path).absolutePath());
                if (device.isEmpty() || !std::ranges::any_of(area.roots, [&](const auto &root) {
                        return area.volumes.value(root).toString() == device &&
                               file_index::depth_permits(root, parent, area.depths.value(root, -1));
                    }))
                    continue;
                if (totals.number(2) == 2)
                    ++result.pending;
                else if (totals.number(2) == 1)
                    ++result.ready;
                else
                    ++result.skipped;
            }
            *summary = result;
        }
        const auto page =
            "SELECT path,kind,state,reason,revision,done,total,priority" + current +
            " ORDER BY CASE state WHEN 1 THEN 0 WHEN 2 THEN 1 WHEN 6 THEN 2 WHEN 0 THEN 3 WHEN 3 THEN 5 ELSE 4 END,"
            "priority DESC,queued DESC,path LIMIT ?3 OFFSET ?4";
        SqliteStatement rows(raw, page.constData());
        rows.bind(1, area.key);
        rows.bind(2, mask);
        rows.bind(3, std::clamp(limit, 1, 200));
        rows.bind(4, std::max(offset, 0));
        while (rows.next()) {
            const auto path = rows.qtext(0);
            if (!area.allows(path) || FileManager::file_revision(path) != rows.number(4))
                continue;
            result.append({path, static_cast<task>(rows.number(1)), static_cast<state>(rows.number(2)),
                           static_cast<reason>(rows.number(3)), rows.number(4), rows.number(5), rows.number(6),
                           rows.number(7)});
        }
    } catch (const std::exception &) { /* The first indexing pass may not have created the table yet. */
    }
    return result;
}
}
