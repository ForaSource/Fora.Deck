#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <numeric>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStorageInfo>

#include "ContentDocuments.h"
#include "ContentIndex.h"
#include "ContentOcr.h"
#include "ContentSpeech.h"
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
    int version = 0;
    {
        SqliteStatement schema(raw, "PRAGMA user_version");
        if (schema.next())
            version = static_cast<int>(schema.number(0));
    }
    if (version > 1)
        throw std::runtime_error("Unsupported content index version");
    if (write) {
        foradeck::sqlite_execute(
            raw,
            "PRAGMA journal_mode=WAL;"
            "CREATE TABLE IF NOT EXISTS items(id INTEGER PRIMARY KEY,path TEXT UNIQUE NOT NULL,device TEXT NOT NULL,"
            "bytes INTEGER NOT NULL,modified INTEGER NOT NULL,created INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS siglip2_v1(item INTEGER NOT NULL,ms INTEGER NOT NULL,embedding BLOB NOT NULL,"
            "PRIMARY KEY(item,ms)) WITHOUT ROWID;"
            "CREATE VIRTUAL TABLE IF NOT EXISTS documents USING fts5(body);"
            "CREATE TABLE IF NOT EXISTS recognition(item INTEGER PRIMARY KEY,engine TEXT NOT NULL,times BLOB);"
            "CREATE TABLE IF NOT EXISTS resume(path TEXT PRIMARY KEY,device TEXT,bytes INTEGER,modified INTEGER,"
            "created INTEGER,frames BLOB);"
            "CREATE TRIGGER IF NOT EXISTS discard_recognition AFTER DELETE ON items BEGIN "
            "DELETE FROM recognition WHERE item=old.id; END;"
            "CREATE TRIGGER IF NOT EXISTS discard_content AFTER DELETE ON items BEGIN "
            "DELETE FROM siglip2_v1 WHERE item=old.id; DELETE FROM documents WHERE rowid=old.id; END;");
        // The original FTS cache flattened all line and page breaks. Retain the visual index on upgrade.
        if (!version)
            foradeck::sqlite_execute(raw, "BEGIN; DELETE FROM items WHERE id IN (SELECT rowid FROM documents);"
                                          "PRAGMA user_version=1; COMMIT;");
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

struct recognized_text {
    QString body;
    QString engine;
    QByteArray times;
};

QString speech_version(const QString &model) {
    const QFileInfo file(model);
    const auto identity = model.toUtf8() + '\0' + QByteArray::number(file.size()) + '\0' +
                          QByteArray::number(file.lastModified().toMSecsSinceEpoch());
    return "speech:" + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

void store(sqlite3 *db, const source_file &item, qint64 id, const QVector<content_index::frame> &frames,
           const recognized_text &text, const content_index::cancellation &cancelled) {
    // Decoding is already finished. Readers see either the entire previous version or the replacement.
    foradeck::sqlite_execute(db, "BEGIN");
    try {
        if (!id) {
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
            id = sqlite3_last_insert_rowid(db);
        }
        if (!text.engine.isEmpty()) {
            SqliteStatement erase(db, "DELETE FROM documents WHERE rowid=?");
            erase.bind(1, id);
            erase.next();
            SqliteStatement source(db, "INSERT OR REPLACE INTO recognition(item,engine,times) VALUES(?,?,?)");
            source.bind(1, id);
            source.bind(2, text.engine);
            source.bind_blob(3, text.times);
            source.next();
        }
        if (!text.body.isEmpty()) {
            SqliteStatement insert(db, "INSERT OR REPLACE INTO documents(rowid,body) VALUES(?,?)");
            insert.bind(1, id);
            insert.bind(2, text.body);
            insert.next();
        }
        if (!frames.isEmpty()) {
            SqliteStatement insert(db, "INSERT INTO siglip2_v1(item,ms,embedding) VALUES(?,?,?)");
            for (const auto &frame : frames) {
                insert.bind(1, id);
                insert.bind(2, frame.milliseconds);
                insert.bind_blob(
                    3, QByteArray::fromRawData(reinterpret_cast<const char *>(frame.vector.constData()), vector_bytes));
                insert.next();
                insert.reset();
            }
            SqliteStatement erase(db, "DELETE FROM resume WHERE path=?");
            erase.bind(1, item.path);
            erase.next();
        }
        foradeck::sqlite_execute(db, cancelled() ? "ROLLBACK" : "COMMIT");
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

QVector<content_index::frame> read_checkpoint(sqlite3 *db, const source_file &item) {
    SqliteStatement checkpoint(db, "SELECT frames FROM resume WHERE path=? AND device=? AND bytes=? AND modified=? "
                                   "AND created=? AND length(frames)<=?");
    checkpoint.bind(1, item.path);
    checkpoint.bind(2, item.device);
    checkpoint.bind(3, item.size);
    checkpoint.bind(4, item.modified);
    checkpoint.bind(5, item.created);
    checkpoint.bind(6, (vector_bytes + 8) * 1440);
    if (!checkpoint.next())
        return {};
    QVector<content_index::frame> frames;
    QDataStream input(checkpoint.blob(0));
    while (!input.atEnd()) {
        content_index::frame frame;
        input >> frame.milliseconds;
        frame.vector.resize(ContentWorker::dimensions);
        if (input.readRawData(reinterpret_cast<char *>(frame.vector.data()), vector_bytes) != vector_bytes ||
            !valid_vector(frame.vector) || frame.milliseconds < 0 ||
            (!frames.isEmpty() && frames.last().milliseconds >= frame.milliseconds))
            return {};
        frames.append(std::move(frame));
    }
    return frames;
}

void save_checkpoint(sqlite3 *db, const source_file &item, const QVector<content_index::frame> &frames) {
    if (frames.isEmpty() || frames.size() > 1440 || !item.unchanged(QFileInfo(item.path)))
        return;
    QByteArray data;
    QDataStream output(&data, QIODevice::WriteOnly);
    for (const auto &frame : frames) {
        if (!valid_vector(frame.vector))
            return;
        output << frame.milliseconds;
        output.writeRawData(reinterpret_cast<const char *>(frame.vector.constData()), vector_bytes);
    }
    SqliteStatement checkpoint(db, "INSERT OR REPLACE INTO resume VALUES(?,?,?,?,?,?)");
    checkpoint.bind(1, item.path);
    checkpoint.bind(2, item.device);
    checkpoint.bind(3, item.size);
    checkpoint.bind(4, item.modified);
    checkpoint.bind(5, item.created);
    checkpoint.bind_blob(6, data);
    checkpoint.next();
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
        !content_documents::supported(suffix) && !content_speech::supported(suffix))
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

qint64 content_index::bytes_used(const QString &database) {
    const auto path = cache_path(database);
    return QFileInfo(path).size() + QFileInfo(path + "-wal").size() + QFileInfo(path + "-shm").size();
}

QVector<float> content_index::sample_vector(const content_scope &area, const image_sample &sample) {
    if (sample.external || !area.features.photos || !area.allows(sample.path))
        return {};
    auto db = open_cache(area.database, false);
    SqliteStatement row(db.get(),
                        "SELECT v.embedding,i.created,f.volume_root,f.volume_device FROM items i "
                        "JOIN siglip2_v1 v ON v.item=i.id JOIN catalog.files f ON f.path=i.path "
                        "WHERE f.scope=? AND i.path=? AND i.bytes=? AND i.modified=? AND f.volume_device=i.device "
                        "AND v.ms=-1 AND length(v.embedding)=?");
    row.bind(1, area.key);
    row.bind(2, sample.path);
    row.bind(3, sample.size);
    row.bind(4, sample.modified);
    row.bind(5, vector_bytes);
    if (!row.next())
        return {};
    const source_file item{sample.path, row.qtext(2), row.qtext(3), sample.size, sample.modified, row.number(1)};
    if (!item.valid(area) || !item.unchanged(QFileInfo(item.path)))
        return {};
    QVector<float> result(ContentWorker::dimensions);
    const auto bytes = row.blob(0);
    if (bytes.size() != vector_bytes)
        return {};
    std::memcpy(result.data(), bytes.constData(), vector_bytes);
    return valid_vector(result) ? result : QVector<float>{};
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
                                        const progress_callback &progress, const video_encoder &encode_video) {
    content_progress status;
    if (area.roots.isEmpty() || cancelled())
        return status;
    auto db = open_cache(area.database, true);
    {
        SqliteStatement prune(db.get(), "DELETE FROM items WHERE NOT EXISTS (SELECT 1 FROM catalog.files f "
                                        "WHERE f.scope=? AND f.path=items.path AND f.volume_device=items.device)");
        prune.bind(1, area.key);
        prune.next();
        SqliteStatement stale(db.get(), "DELETE FROM resume WHERE NOT EXISTS (SELECT 1 FROM catalog.files f "
                                        "WHERE f.scope=? AND f.path=resume.path AND f.volume_device=resume.device)");
        stale.bind(1, area.key);
        stale.next();
    }
    const auto &features = area.features;
    const auto ocr = features.ocr && content_ocr::available() ? "ocr:" + content_ocr::engine() : QString{};
    const auto speech = features.speech_model.isEmpty() ? QString{} : speech_version(features.speech_model);
    const bool speech_ready = !speech.isEmpty() && content_speech::available(features.speech_model);
    // Drop disabled recognition data without invalidating the visual vectors for those files.
    for (const auto &kind : {QStringLiteral("ocr:"), QStringLiteral("speech:")}) {
        if (kind == "ocr:" ? features.ocr : !speech.isEmpty())
            continue;
        const auto pattern = kind + '%';
        SqliteStatement discard(
            db.get(), "DELETE FROM documents WHERE rowid IN (SELECT item FROM recognition WHERE engine LIKE ?)");
        discard.bind(1, pattern);
        discard.next();
        SqliteStatement forget(db.get(), "DELETE FROM recognition WHERE engine LIKE ?");
        forget.bind(1, pattern);
        forget.next();
    }
    const auto included = [&](const QString &path) {
        if (!supported(path))
            return false;
        const auto ext = QFileInfo(path).suffix().toLower();
        if (content_documents::supported(ext))
            return features.documents;
        if (ContentWorker::supports_image(ext))
            return features.photos || features.ocr;
        return (features.video && content_video::supported(ext)) || !speech.isEmpty();
    };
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
            if (included(count.qtext(0)))
                ++status.total;
        }
    }
    progress(status);
    QElapsedTimer timer;
    timer.start();
    // A long recording must not hold up the first searchable photos or documents.
    for (bool recordings : {false, true}) {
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
                    if (!included(item.path))
                        continue;
                    const auto ext = QFileInfo(item.path).suffix().toLower();
                    const bool document = content_documents::supported(ext);
                    const bool photo = ContentWorker::supports_image(ext);
                    if (recordings != (!document && !photo))
                        continue;
                    const bool video = content_video::supported(ext);
                    const bool visual = (photo && features.photos) || (video && features.video);
                    const auto engine = photo ? ocr : recordings ? speech : QString{};
                    if (!area.allows(item.path)) {
                        ++status.skipped;
                        continue;
                    }
                    const QFileInfo info(item.path);
                    item.size = info.size();
                    item.modified = info.lastModified().toMSecsSinceEpoch();
                    item.created = info.birthTime().toMSecsSinceEpoch();
                    qint64 id = 0;
                    bool has_frames = false;
                    bool has_text = false;
                    {
                        SqliteStatement check(db.get(),
                                              "SELECT id,bytes,modified,created,EXISTS(SELECT 1 FROM siglip2_v1 "
                                              "WHERE item=i.id), (SELECT engine FROM recognition WHERE item=i.id) "
                                              "FROM items i WHERE path=? AND device=?");
                        check.bind(1, item.path);
                        check.bind(2, item.device);
                        if (check.next() && check.number(1) == item.size && check.number(2) == item.modified &&
                            check.number(3) == item.created) {
                            id = check.number(0);
                            has_frames = check.number(4) != 0;
                            has_text = document || (!engine.isEmpty() && check.qtext(5) == engine);
                        }
                    }
                    const bool prepare_frames = visual && !has_frames && (video ? bool(encode_video) : bool(encode));
                    const bool prepare_text =
                        !has_text && (document || (photo && !ocr.isEmpty()) || (recordings && speech_ready));
                    if (!prepare_text && !prepare_frames) {
                        if (!has_text && !(visual && has_frames)) {
                            ++status.skipped;
                            continue;
                        }
                        ++status.reused;
                    } else {
                        if (!item.valid(area)) {
                            ++status.skipped;
                            continue;
                        }
                        if (bytes_used(area.database) >= features.quota_bytes) {
                            status.quota_reached = true;
                            return status;
                        }
                        if (QStorageInfo(area.database).bytesAvailable() < 64 * 1024 * 1024)
                            throw std::runtime_error("Not enough disk space");
                        recognized_text text;
                        QVector<frame> frames;
                        if (prepare_frames) {
                            if (video) {
                                auto partial = read_checkpoint(db.get(), item);
                                frames = encode_video(item.path, partial);
                                if (cancelled()) {
                                    save_checkpoint(db.get(), item, partial);
                                    return status;
                                }
                            } else
                                frames = encode(item.path);
                            if (!std::ranges::all_of(frames, [](const auto &f) { return valid_vector(f.vector); }))
                                frames.clear();
                        }
                        if (prepare_text && !cancelled()) {
                            if (document)
                                text.body = content_documents::extract(item.path, cancelled);
                            else if (photo) {
                                text.body = content_ocr::extract(item.path, cancelled);
                                if (!text.body.isNull())
                                    text.engine = engine;
                            } else {
                                QVector<content_speech::segment> segments;
                                if (content_speech::extract(item.path, features.speech_model, cancelled, segments)) {
                                    text.engine = engine;
                                    QDataStream times(&text.times, QIODevice::WriteOnly);
                                    for (const auto &segment : segments) {
                                        times << segment.start_ms;
                                        text.body += segment.text.simplified() + '\n';
                                    }
                                }
                            }
                        }
                        if (cancelled())
                            return status;
                        if ((frames.isEmpty() && text.body.trimmed().isEmpty() && text.engine.isEmpty()) ||
                            !item.unchanged(QFileInfo(item.path)) || !item.valid(area)) {
                            ++status.skipped;
                            continue;
                        }
                        store(db.get(), item, id, frames, text, cancelled);
                    }
                    ++status.ready;
                    if (timer.elapsed() >= 500) {
                        progress(status);
                        timer.restart();
                    }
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
    const auto &features = area.features;
    if (!terms.isEmpty() && (features.documents || features.ocr || !features.speech_model.isEmpty())) {
        const auto speech = features.speech_model.isEmpty() ? QString{} : speech_version(features.speech_model);
        const auto literal = phrase.size() >= 2 && phrase.front() == '"' && phrase.back() == '"';
        const auto needle = literal ? phrase.mid(1, phrase.size() - 2) : phrase;
        const bool punctuation =
            needle.contains('+') || needle.contains('_') || needle.contains('.') || needle.contains('-');
        const auto sql = QByteArray(columns) +
                         "highlight(documents,0,char(1),''),r.engine,r.times FROM documents "
                         "JOIN items i ON i.id=documents.rowid LEFT JOIN recognition r ON r.item=i.id" +
                         join + " AND documents MATCH ? ORDER BY rank,i.path";
        SqliteStatement rows(db.get(), sql.constData());
        rows.bind(1, area.key);
        rows.bind(2, terms);
        while (hits.size() < limit && rows.next()) {
            if (cancelled())
                return {};
            if (auto match = candidate(rows)) {
                const auto engine = rows.qtext(10);
                if (engine.isEmpty()            ? !features.documents
                    : engine.startsWith("ocr:") ? !features.ocr
                                                : speech.isEmpty() || engine != speech)
                    continue;
                auto body = rows.qtext(9);
                auto at = body.indexOf(QChar(1));
                body.remove(QChar(1));
                if (literal || punctuation) {
                    at = body.indexOf(needle, 0, Qt::CaseInsensitive);
                    if (at < 0 && literal && needle.contains(' ')) {
                        // Phrases can cross a wrapped line or two adjacent speech segments.
                        auto normalized = body;
                        normalized.replace('\n', ' ').replace('\r', ' ').replace('\f', ' ').replace('\t', ' ');
                        at = normalized.indexOf(needle, 0, Qt::CaseInsensitive);
                    }
                }
                if (at < 0)
                    continue;
                const auto boundary = match->extension == "pdf" ? '\f' : '\n';
                match->text_position = 1 + static_cast<int>(QStringView(body).first(at).count(boundary));
                if (engine.startsWith("speech:")) {
                    const auto times = rows.blob(11);
                    const auto offset = (match->text_position - 1) * 8;
                    if (offset + 8 > times.size())
                        continue;
                    QDataStream reader(times.mid(offset, 8));
                    reader >> match->speech_ms;
                }
                const auto start = qMax<qsizetype>(0, at - 68);
                match->excerpt = body.mid(start, 198).simplified();
                if (start)
                    match->excerpt.prepend(QChar(0x2026));
                if (start + 198 < body.size())
                    match->excerpt.append(QChar(0x2026));
                if (!match->excerpt.isEmpty())
                    hits.append(std::move(*match));
            }
        }
    }
    const auto capacity = limit;
    if (!valid_vector(query) || (!features.photos && !features.video))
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
    QVector<QPair<qint64, float>> scenes;
    qint64 last_frame = -1;
    const auto append = [&] {
        if (!best || (visual.size() == capacity && !better(*best, visual.front())))
            return;
        std::stable_sort(scenes.begin(), scenes.end(),
                         [](const auto &a, const auto &b) { return a.second > b.second; });
        for (const auto &scene : std::as_const(scenes)) {
            if (best->moments.size() == 3)
                break;
            best->moments.append(scene.first);
        }
        std::sort(best->moments.begin(), best->moments.end());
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
            scenes.clear();
            last_frame = -1;
            previous = rows.number(9);
        }
        const auto time = rows.number(10);
        if (time >= 0 ? !features.video : !features.photos)
            continue;
        const auto blob = rows.blob(11);
        if (blob.size() != vector_bytes)
            continue;
        std::memcpy(vector.data(), blob.constData(), vector_bytes);
        const auto score = std::inner_product(vector.cbegin(), vector.cend(), query.cbegin(), 0.0f);
        if (!std::isfinite(score) || score < threshold || !valid_vector(vector))
            continue;
        if (time >= 0) {
            if (last_frame < 0 || time - last_frame > 5000)
                scenes.append({time, score});
            else if (score > scenes.last().second)
                scenes.last() = {time, score};
            last_frame = time;
        }
        if ((best && score <= best->image_score) || (visual.size() == capacity && score < visual.front().image_score))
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
    QHash<QString, qsizetype> by_path;
    for (qsizetype i = 0; i < hits.size(); ++i)
        by_path.insert(hits[i].path, i);
    for (auto &row : visual) {
        auto found = by_path.constFind(row.path);
        if (found != by_path.cend()) {
            auto &existing = hits[*found];
            existing.image_score = row.image_score;
            existing.moment_ms = row.moment_ms;
            existing.moments = std::move(row.moments);
        } else if (hits.size() < limit)
            hits.append(std::move(row));
    }
    return hits;
}
