#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <numeric>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStorageInfo>

#include "ContentDocuments.h"
#include "ContentIndex.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "FileManager.h"
#include "SqliteHelpers.h"

namespace {
using foradeck::SqliteStatement;
using connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
constexpr int vector_bytes = ContentWorker::dimensions * sizeof(float);
QString cache_path(const QString &database) {
    return QFileInfo(database).dir().filePath("content-index.sqlite");
}

connection open_cache(const QString &database, bool write) {
    sqlite3 *raw = nullptr;
    const auto flags = write ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
    const auto result = sqlite3_open_v2(cache_path(database).toUtf8().constData(), &raw, flags, nullptr);
    connection db(raw, sqlite3_close);
    if (result != SQLITE_OK)
        throw std::runtime_error("Cannot open content index");
    sqlite3_busy_timeout(raw, 2000);
    if (write) {
        foradeck::sqlite_execute(
            raw,
            "PRAGMA journal_mode=WAL;"
            "CREATE TABLE IF NOT EXISTS items(id INTEGER PRIMARY KEY,path TEXT UNIQUE NOT NULL,device TEXT NOT NULL,"
            "bytes INTEGER NOT NULL,modified INTEGER NOT NULL,created INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS siglip2_v1(item INTEGER NOT NULL,ms INTEGER NOT NULL,embedding BLOB NOT NULL,"
            "PRIMARY KEY(item,ms)) WITHOUT ROWID;"
            "CREATE VIRTUAL TABLE IF NOT EXISTS documents USING fts5(body);"
            "CREATE TRIGGER IF NOT EXISTS discard_content AFTER DELETE ON items BEGIN "
            "DELETE FROM siglip2_v1 WHERE item=old.id; DELETE FROM documents WHERE rowid=old.id; END;");
    }
    SqliteStatement attach(raw, "ATTACH DATABASE ? AS catalog");
    attach.bind(1, database);
    attach.next();
    return db;
}

struct source_file {
    QString path;
    QString root;
    QString device;
    qint64 size;
    qint64 modified;
    qint64 created;
    bool valid(const content_scope &area) const {
        return !root.isEmpty() && !device.isEmpty() && area.allows(path) && FileManager::can_open(path, root, device);
    }
    bool unchanged(const QFileInfo &info) const {
        return info.size() == size && info.lastModified().toMSecsSinceEpoch() == modified &&
               info.birthTime().toMSecsSinceEpoch() == created;
    }
};

bool valid_vector(const QVector<float> &vector) {
    if (vector.size() != ContentWorker::dimensions)
        return false;
    const auto norm = std::inner_product(vector.cbegin(), vector.cend(), vector.cbegin(), 0.0);
    return std::isfinite(norm) && std::abs(norm - 1) < 0.001;
}

void store(sqlite3 *db, const source_file &item, const QVector<content_index::frame> &frames, const QString &text,
           const content_index::cancellation &cancelled) {
    // Decoding is already finished. Readers see either the entire previous version or the replacement.
    foradeck::sqlite_execute(db, "BEGIN");
    try {
        SqliteStatement remove(db, "DELETE FROM items WHERE path=?");
        remove.bind(1, item.path);
        remove.next();
        SqliteStatement save(db, "INSERT INTO items(path,device,bytes,modified,created) VALUES(?,?,?,?,?)");
        save.bind(1, item.path);
        save.bind(2, item.device);
        save.bind(3, item.size);
        save.bind(4, item.modified);
        save.bind(5, item.created);
        save.next();
        const auto id = sqlite3_last_insert_rowid(db);
        if (!text.isEmpty()) {
            SqliteStatement insert(db, "INSERT INTO documents(rowid,body) VALUES(?,?)");
            insert.bind(1, id);
            insert.bind(2, text);
            insert.next();
        } else {
            SqliteStatement insert(db, "INSERT INTO siglip2_v1(item,ms,embedding) VALUES(?,?,?)");
            for (const auto &frame : frames) {
                insert.bind(1, id);
                insert.bind(2, frame.milliseconds);
                insert.bind_blob(
                    3, QByteArray::fromRawData(reinterpret_cast<const char *>(frame.vector.constData()), vector_bytes));
                insert.next();
                insert.reset();
            }
        }
        foradeck::sqlite_execute(db, cancelled() ? "ROLLBACK" : "COMMIT");
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

QString text_query(const QString &phrase) {
    // Treat input as words, never as an FTS expression or a column selector.
    static const QRegularExpression word(R"([\p{L}\p{M}\p{N}]+)");
    auto matches = word.globalMatch(phrase.left(512));
    QStringList terms;
    const bool literal = phrase.size() >= 2 && phrase.front() == '"' && phrase.back() == '"';
    while (matches.hasNext() && terms.size() < 32) {
        const auto term = matches.next().captured();
        terms.append(literal ? term : '"' + term + (term.size() >= 3 ? "\"*" : "\""));
    }
    if (literal && !terms.isEmpty())
        return '"' + terms.join(' ') + '"';
    return terms.join(' ');
}
}

bool content_index::supported(const QString &path) {
    const QFileInfo file(path);
    const auto suffix = file.suffix().toLower();
    if (!ContentWorker::supports_image(suffix) && !content_video::supported(suffix) &&
        !content_documents::supported(suffix))
        return false;
    const auto lower = QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
    // Exclude OS roots, while allowing a user's own folders such as Documents/Windows.
    const auto relative = lower.size() > 2 && lower[1] == ':' ? lower.mid(2) : lower;
    for (const auto *root :
         {"/windows/", "/windows.old/", "/usr/", "/opt/", "/etc/", "/bin/", "/sbin/", "/lib/", "/lib64/", "/boot/",
          "/proc/", "/sys/", "/dev/", "/run/", "/var/lib/", "/var/cache/", "/var/log/", "/snap/"})
        if (relative.startsWith(QLatin1String(root)))
            return false;
    for (const auto *folder : {"/.git/", "/.svn/", "/.venv/", "/node_modules/", "/cmakefiles/", "/__pycache__/",
                               "/.config/", "/.cache/", "/.local/share/", "/site-packages/", "/dist-packages/",
                               "/appdata/", "/windowsapps/", "/system volume information/", "/$recycle.bin/",
                               "/program files/", "/program files (x86)/", "/programdata/", "/system/library/"})
        if (lower.contains(QLatin1String(folder)))
            return false;
    const auto name = file.fileName().toLower();
    return name != "cmakelists.txt" && name != "cmakecache.txt" && name != "requirements.txt" && name != "desktop.ini";
}

bool content_index::exists(const QString &database) {
    return QFileInfo::exists(cache_path(database));
}

bool content_index::has_visuals(const QString &database) {
    auto db = open_cache(database, false);
    SqliteStatement rows(db.get(), "SELECT 1 FROM siglip2_v1 LIMIT 1");
    return rows.next();
}

bool content_index::clear(const QString &database) {
    const auto path = cache_path(database);
    for (const auto *suffix : {"", "-wal", "-shm", "-journal"}) {
        QFile file(path + suffix);
        if (file.exists() && !file.remove())
            return false;
    }
    return true;
}

content_progress content_index::refresh(const content_scope &area, const encoder &encode, const cancellation &cancelled,
                                        const progress_callback &progress) {
    content_progress status;
    if (area.roots.isEmpty() || cancelled())
        return status;
    auto db = open_cache(area.database, true);
    {
        SqliteStatement prune(db.get(), "DELETE FROM items WHERE NOT EXISTS (SELECT 1 FROM catalog.files f "
                                        "WHERE f.scope=? AND f.path=items.path AND f.volume_device=items.device)");
        prune.bind(1, area.key);
        prune.next();
    }
    // Read a bounded page, then release the catalog snapshot before decoding or running the model.
    constexpr auto candidates = " FROM catalog.files f WHERE f.scope=? AND f.path>=? AND f.path<?";
    QVector<QPair<QString, QString>> ranges;
    for (const auto &root : area.roots) {
        const auto start = root.endsWith('/') ? root : root + '/';
        // Lexicographic upper bound of a UTF-8 prefix ending in '/'.
        const auto end = start.chopped(1) + '0';
        if (std::ranges::any_of(ranges, [&](const auto &range) { return start.startsWith(range.first); }))
            continue;
        ranges.append({start, end});
        SqliteStatement count(db.get(), (QByteArray("SELECT f.path") + candidates).constData());
        count.bind(1, area.key);
        count.bind(2, start);
        count.bind(3, end);
        while (count.next()) {
            if (cancelled())
                return status;
            if (supported(count.qtext(0)))
                ++status.total;
        }
    }
    progress(status);
    QElapsedTimer timer;
    timer.start();
    for (const auto &[start, end] : std::as_const(ranges)) {
        auto after = start;
        while (!cancelled()) {
            QVector<source_file> batch;
            {
                const auto sql = QByteArray("SELECT f.path,f.volume_root,f.volume_device") + candidates +
                                 " ORDER BY f.path LIMIT 64";
                SqliteStatement rows(db.get(), sql.constData());
                rows.bind(1, area.key);
                rows.bind(2, after);
                rows.bind(3, end);
                while (rows.next())
                    batch.append({rows.qtext(0), rows.qtext(1), rows.qtext(2), 0, 0, 0});
            }
            if (batch.isEmpty())
                break;
            after = batch.last().path + QChar(1);
            for (auto &item : batch) {
                if (cancelled())
                    return status;
                if (!supported(item.path))
                    continue;
                const bool document = content_documents::supported(QFileInfo(item.path).suffix().toLower());
                if (!area.allows(item.path)) {
                    ++status.skipped;
                    continue;
                }
                const QFileInfo info(item.path);
                item.size = info.size();
                item.modified = info.lastModified().toMSecsSinceEpoch();
                item.created = info.birthTime().toMSecsSinceEpoch();
                bool cached = false;
                {
                    SqliteStatement check(db.get(), "SELECT bytes,modified,created FROM items "
                                                    "WHERE path=? AND device=?");
                    check.bind(1, item.path);
                    check.bind(2, item.device);
                    cached = check.next() && check.number(0) == item.size && check.number(1) == item.modified &&
                             check.number(2) == item.created;
                }
                if (cached) {
                    ++status.reused;
                } else {
                    if ((!document && !encode) || !item.valid(area)) {
                        ++status.skipped;
                        continue;
                    }
                    if (QStorageInfo(area.database).bytesAvailable() < 32 * 1024 * 1024)
                        throw std::runtime_error("Not enough disk space");
                    QString text;
                    QVector<frame> frames;
                    if (document)
                        text = content_documents::extract(item.path, cancelled);
                    else
                        frames = encode(item.path);
                    if (cancelled())
                        return status;
                    if ((frames.isEmpty() && text.isEmpty()) ||
                        !std::ranges::all_of(frames, [](const auto &f) { return valid_vector(f.vector); }) ||
                        !item.unchanged(QFileInfo(item.path)) || !item.valid(area)) {
                        ++status.skipped;
                        continue;
                    }
                    store(db.get(), item, frames, text, cancelled);
                }
                ++status.ready;
                if (timer.elapsed() >= 500) {
                    progress(status);
                    timer.restart();
                }
            }
        }
    }
    return status;
}

QVector<file_match> content_index::find(const content_scope &area, const QVector<float> &query, float threshold,
                                        int limit, const std::function<bool(file_match &)> &filter,
                                        const cancellation &cancelled, const QString &phrase) {
    QVector<file_match> hits;
    if (area.roots.isEmpty() || limit < 1 || cancelled() || !exists(area.database))
        return hits;
    auto db = open_cache(area.database, false);
    // A literal text hit comes before visual approximations. Both use the current catalog and scope.
    constexpr auto columns = "SELECT i.path,f.volume_root,i.device,i.bytes,i.modified,i.created,f.name,f.added,"
                             "EXISTS(SELECT 1 FROM catalog.saved s WHERE s.path=f.path),";
    constexpr auto join = " JOIN catalog.files f ON f.path=i.path AND f.volume_device=i.device WHERE f.scope=? ";
    const auto candidate = [&](const SqliteStatement &row) -> std::optional<file_match> {
        const source_file item{row.qtext(0), row.qtext(1), row.qtext(2), row.number(3), row.number(4), row.number(5)};
        file_match match;
        match.path = item.path;
        match.name = row.qtext(6);
        match.added = row.number(7);
        match.saved = row.number(8) != 0;
        match.volume_root = item.root;
        match.volume_device = item.device;
        match.size = item.size;
        match.modified = item.modified;
        match.extension = QFileInfo(match.name).suffix().toCaseFolded();
        if (!filter(match) || !item.unchanged(QFileInfo(item.path)) || !item.valid(area))
            return std::nullopt;
        return match;
    };
    const auto terms = text_query(phrase);
    if (!terms.isEmpty()) {
        const auto sql = QByteArray(columns) +
                         "snippet(documents,0,'','',' … ',16) FROM documents "
                         "JOIN items i ON i.id=documents.rowid" +
                         join + " AND documents MATCH ? ORDER BY rank,i.path";
        SqliteStatement rows(db.get(), sql.constData());
        rows.bind(1, area.key);
        rows.bind(2, terms);
        while (hits.size() < limit && rows.next()) {
            if (cancelled())
                return {};
            if (auto match = candidate(rows)) {
                match->excerpt = rows.qtext(9).simplified().left(200);
                if (!match->excerpt.isEmpty())
                    hits.append(std::move(*match));
            }
        }
    }
    const auto capacity = limit - hits.size();
    if (!capacity || !valid_vector(query))
        return hits;
    const auto sql = QByteArray(columns) + "v.item,v.ms,v.embedding FROM siglip2_v1 v JOIN items i ON i.id=v.item" +
                     join + "AND length(v.embedding)=? ORDER BY v.item,v.ms";
    SqliteStatement rows(db.get(), sql.constData());
    rows.bind(1, area.key);
    rows.bind(2, vector_bytes);
    const auto better = [](const file_match &a, const file_match &b) {
        if (a.image_score != b.image_score)
            return a.image_score > b.image_score;
        if (a.use_count != b.use_count)
            return a.use_count > b.use_count;
        return a.path < b.path;
    };
    QVector<file_match> visual;
    std::optional<file_match> best;
    const auto append = [&] {
        if (!best || (visual.size() == capacity && !better(*best, visual.front())))
            return;
        if (visual.size() == capacity) {
            std::pop_heap(visual.begin(), visual.end(), better);
            visual.removeLast();
        }
        visual.append(std::move(*best));
        std::push_heap(visual.begin(), visual.end(), better);
    };
    qint64 previous = -1;
    QVector<float> vector(ContentWorker::dimensions);
    while (rows.next()) {
        if (cancelled())
            return {};
        if (previous != rows.number(9)) {
            append();
            best.reset();
            previous = rows.number(9);
        }
        const auto blob = rows.blob(11);
        if (blob.size() != vector_bytes)
            continue;
        std::memcpy(vector.data(), blob.constData(), vector_bytes);
        const auto score = std::inner_product(vector.cbegin(), vector.cend(), query.cbegin(), 0.0f);
        if (!std::isfinite(score) || score < threshold || (best && score <= best->image_score) ||
            (visual.size() == capacity && score < visual.front().image_score) || !valid_vector(vector))
            continue;
        if (!best)
            best = candidate(rows);
        if (best) {
            best->image_score = score;
            best->moment_ms = rows.number(10);
        }
    }
    append();
    std::sort_heap(visual.begin(), visual.end(), better);
    hits += visual;
    return hits;
}
