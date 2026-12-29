#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QStringTokenizer>

#include "ContentDocuments.h"
#include "ContentIndex.h"
#include "ContentOcr.h"
#include "ContentQueue.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "FileManager.h"
#include "FileWatch.h"
#include "IndexStorage.h"
#include "ProcessingBudget.h"
#include "SqliteHelpers.h"

namespace {
using foradeck::SqliteStatement;
using connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
constexpr int vector_bytes = ContentWorker::dimensions * sizeof(float);
QString cache_path(const QString &database) {
    return index_storage::content_path(database);
}

auto cache_paths(const QString &database) {
    const auto path = cache_path(database);
    return std::array{path, path + "-wal", path + "-shm", path + "-journal"};
}

const content_index::detail::cache_access cache{
    [](const QString &path) {
        const QFileInfo file(path);
        return file.exists() ? file.size() : qint64{-1};
    },
    [](const QString &path) { return QFile::remove(path) || !QFileInfo::exists(path); }};

bool quota_reached(sqlite3 *db, const QString &database, qint64 quota) {
    const auto physical = content_index::bytes_used(database);
    if (physical < quota)
        return false;
    // DELETE leaves reusable pages in the main database. Keep reporting the actual disk
    // footprint in Settings, but charge only occupied pages and the sidecars against the quota.
    qint64 reusable = 0;
    {
        SqliteStatement pages(db, "SELECT page_size * freelist_count FROM pragma_page_size, pragma_freelist_count");
        if (pages.next())
            reusable = pages.number(0);
    }
    if (physical - reusable < quota)
        return false;
    // A prune can itself fill the WAL. SQLite keeps it intact if a reader still needs it.
    sqlite3_wal_checkpoint_v2(db, "main", SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
    return content_index::bytes_used(database) - reusable >= quota;
}

connection open_cache(const QString &database, bool write) {
    if (!index_storage::available(database))
        throw std::runtime_error("Search drive unavailable");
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
    if (version > 2)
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
            "CREATE TABLE IF NOT EXISTS document_parsers(item INTEGER PRIMARY KEY,version INTEGER NOT NULL);"
            "CREATE TRIGGER IF NOT EXISTS discard_document_parser AFTER DELETE ON items BEGIN "
            "DELETE FROM document_parsers WHERE item=old.id; END;"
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
        if (version < 2)
            foradeck::sqlite_execute(raw, "BEGIN; ALTER TABLE items ADD COLUMN revision INTEGER NOT NULL DEFAULT 0;"
                                          "ALTER TABLE resume ADD COLUMN revision INTEGER NOT NULL DEFAULT 0;"
                                          "PRAGMA user_version=2; COMMIT;");
    } else {
        // A paused cache may predate revisions or parser versions. Never change its persistent schema on a read.
        QByteArray view = "CREATE TEMP VIEW items AS SELECT i.*,";
        if (version < 2)
            view += "0 AS revision,";
        {
            SqliteStatement parsers(raw,
                                    "SELECT 1 FROM main.sqlite_master WHERE type='table' AND name='document_parsers'");
            view += parsers.next() ? "(SELECT version FROM main.document_parsers p WHERE p.item=i.id)" : "0";
        }
        view += " AS parser_version FROM main.items i";
        foradeck::sqlite_execute(raw, view.constData());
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
    qint64 revision = 0;
    bool valid(const content_scope &area) const {
        return !root.isEmpty() && !device.isEmpty() && area.allows(path) && FileManager::can_open(path, root, device);
    }
    bool unchanged(const QFileInfo &info) const {
        return info.size() == size && info.lastModified().toMSecsSinceEpoch() == modified &&
               info.birthTime().toMSecsSinceEpoch() == created && FileManager::file_revision(path) == revision;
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
    int parser_version = 0;
};

// Older caches indexed unused spreadsheet strings and dropped visible whitespace or RTF text.
// Only a successful refresh of an authorized document advances its parser version.
int document_parser_version(const QString &extension) {
    return extension == "xlsx" || extension == "docx" || extension == "epub" || extension == "rtf" ? 1 : 0;
}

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
            SqliteStatement save(db,
                                 "INSERT INTO items(path,device,bytes,modified,created,revision) VALUES(?,?,?,?,?,?)");
            save.bind(1, item.path);
            save.bind(2, item.device);
            save.bind(3, item.size);
            save.bind(4, item.modified);
            save.bind(5, item.created);
            save.bind(6, item.revision);
            save.next();
            id = sqlite3_last_insert_rowid(db);
        }
        if (!text.engine.isEmpty() || (text.parser_version && text.body.isEmpty())) {
            SqliteStatement erase(db, "DELETE FROM documents WHERE rowid=?");
            erase.bind(1, id);
            erase.next();
        }
        if (!text.engine.isEmpty()) {
            SqliteStatement source(db, "INSERT OR REPLACE INTO recognition(item,engine,times) VALUES(?,?,?)");
            source.bind(1, id);
            source.bind(2, text.engine);
            source.bind_blob(3, text.times);
            source.next();
        }
        if (!text.body.isEmpty()) {
            SqliteStatement insert(db, "INSERT OR REPLACE INTO documents(rowid,body) VALUES(?,?)");
            insert.bind(1, id);
            // These controls delimit FTS hits when excerpts and highlight ranges are read.
            insert.bind(2, QString(text.body).replace(QChar(1), ' ').replace(QChar(2), ' '));
            insert.next();
        }
        if (text.parser_version) {
            SqliteStatement mark(db, "INSERT OR REPLACE INTO document_parsers(item,version) VALUES(?,?)");
            mark.bind(1, id);
            mark.bind(2, text.parser_version);
            mark.next();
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

struct video_checkpoint {
    QVector<content_index::frame> frames;
    bool complete = false;
};

// Existing checkpoints start with a nonnegative timestamp. A negative marker distinguishes
// a fully decoded recording waiting for speech without invalidating older partial checkpoints.
constexpr qint64 video_complete = -1;

video_checkpoint read_checkpoint(sqlite3 *db, const source_file &item) {
    SqliteStatement checkpoint(db, "SELECT frames FROM resume WHERE path=? AND device=? AND bytes=? AND modified=? "
                                   "AND created=? AND revision=? AND length(frames)<=?");
    checkpoint.bind(1, item.path);
    checkpoint.bind(2, item.device);
    checkpoint.bind(3, item.size);
    checkpoint.bind(4, item.modified);
    checkpoint.bind(5, item.created);
    checkpoint.bind(6, item.revision);
    checkpoint.bind(7, (vector_bytes + 8) * content_video::frame_limit + 8);
    if (!checkpoint.next())
        return {};
    video_checkpoint result;
    auto &frames = result.frames;
    QDataStream input(checkpoint.blob(0));
    while (!input.atEnd()) {
        content_index::frame frame;
        input >> frame.milliseconds;
        if (input.status() != QDataStream::Ok)
            return {};
        if (frame.milliseconds == video_complete && frames.isEmpty() && !result.complete) {
            result.complete = true;
            continue;
        }
        frame.vector.resize(ContentWorker::dimensions);
        if (input.readRawData(reinterpret_cast<char *>(frame.vector.data()), vector_bytes) != vector_bytes ||
            !valid_vector(frame.vector) || frame.milliseconds < 0 ||
            (!frames.isEmpty() && frames.last().milliseconds >= frame.milliseconds))
            return {};
        frames.append(std::move(frame));
    }
    if (frames.isEmpty() || frames.size() > content_video::frame_limit)
        return {};
    result.complete |= frames.size() == content_video::frame_limit;
    return result;
}

void save_checkpoint(sqlite3 *db, const source_file &item, const QVector<content_index::frame> &frames, bool complete) {
    if (frames.isEmpty() || frames.size() > content_video::frame_limit || !item.unchanged(QFileInfo(item.path)))
        return;
    QByteArray data;
    QDataStream output(&data, QIODevice::WriteOnly);
    if (complete)
        output << video_complete;
    for (const auto &frame : frames) {
        if (!valid_vector(frame.vector))
            return;
        output << frame.milliseconds;
        output.writeRawData(reinterpret_cast<const char *>(frame.vector.constData()), vector_bytes);
    }
    SqliteStatement checkpoint(db, "INSERT OR REPLACE INTO resume VALUES(?,?,?,?,?,?,?)");
    checkpoint.bind(1, item.path);
    checkpoint.bind(2, item.device);
    checkpoint.bind(3, item.size);
    checkpoint.bind(4, item.modified);
    checkpoint.bind(5, item.created);
    checkpoint.bind_blob(6, data);
    checkpoint.bind(7, item.revision);
    checkpoint.next();
}

QString text_query(const QString &phrase) {
    // Treat input as words, never as an FTS expression or a column selector.
    static const QRegularExpression word(R"([\p{L}\p{M}\p{N}]+)");
    auto matches = word.globalMatch(phrase);
    QStringList terms;
    const bool literal = phrase.size() >= 2 && phrase.front() == '"' && phrase.back() == '"';
    while (matches.hasNext()) {
        const auto term = matches.next().captured();
        terms.append(literal ? term : '"' + term + (term.size() >= 3 ? "\"*" : "\""));
    }
    if (literal && !terms.isEmpty())
        return '"' + terms.join(' ') + '"';
    return terms.join(' ');
}

std::optional<source_file> current_source(SqliteStatement &rows, const content_scope &area, const QString &path) {
    const source_file item{rows.qtext(0),  rows.qtext(1),  rows.qtext(2), rows.number(3),
                           rows.number(4), rows.number(5), rows.number(6)};
    if (item.path != path || !item.valid(area) || !item.unchanged(QFileInfo(item.path)))
        return std::nullopt;
    return item;
}

// Only an up-to-date authorized document may supply a quote or PDF positions. An indexed
// transcript does not grant document access, even if a stale database still has the row.
QString checked_document(const content_scope &area, const file_match &match, int limit, const QString &terms) {
    if (!area.features.documents || !match.available || limit <= 0 ||
        !content_documents::supported(QFileInfo(match.path).suffix().toLower()) || !area.allows(match.path) ||
        !content_index::exists(area.database))
        return {};
    try {
        auto db = open_cache(area.database, false);
        const auto sql = QByteArray("SELECT i.path,f.volume_root,i.device,i.bytes,i.modified,i.created,i.revision,") +
                         (terms.isEmpty() ? "substr(documents.body,1,?)" : "highlight(documents,0,char(1),char(2))") +
                         ",i.parser_version FROM documents JOIN items i ON i.id=documents.rowid "
                         "JOIN catalog.files f ON f.path=i.path AND f.volume_device=i.device "
                         "WHERE f.scope=? AND i.path=? AND NOT EXISTS(SELECT 1 FROM recognition WHERE item=i.id)" +
                         (terms.isEmpty() ? "" : " AND documents MATCH ?");
        SqliteStatement rows(db.get(), sql.constData());
        int index = 1;
        if (terms.isEmpty())
            rows.bind(index++, limit);
        rows.bind(index++, area.key);
        rows.bind(index++, match.path);
        if (!terms.isEmpty())
            rows.bind(index, terms);
        if (!rows.next() || rows.number(8) < document_parser_version(QFileInfo(match.path).suffix().toLower()))
            return {};
        const auto item = current_source(rows, area, match.path);
        if (!item || item->root != match.volume_root || item->device != match.volume_device ||
            item->size != match.size || item->modified != match.modified ||
            (match.revision && match.revision != FileManager::file_revision(match.path)))
            return {};
        auto result = rows.qtext(7);
        if (terms.isEmpty() && result.size() > limit) {
            if (result.at(limit).isLowSurrogate())
                --limit;
            result.truncate(limit);
        }
        return result;
    } catch (const std::exception &) {
        return {};
    }
}

struct passage_pattern {
    QRegularExpression expression;
    bool required = false;
};

struct query_progress {
    const content_index::cancellation &cancelled;
    bool interrupted = false;

    static int poll(void *context) noexcept {
        auto &progress = *static_cast<query_progress *>(context);
        try {
            progress.interrupted |= progress.cancelled();
        } catch (...) {
            // Never unwind through SQLite's C callback.
            progress.interrupted = true;
        }
        return progress.interrupted;
    }

    bool next(SqliteStatement &statement) const {
        try {
            return statement.next();
        } catch (const std::runtime_error &) {
            if (!interrupted)
                throw;
            return false;
        }
    }
};

passage_pattern text_pattern(const QString &phrase) {
    const bool quoted = phrase.size() >= 2 && phrase.front() == '"' && phrase.back() == '"';
    const auto needle = quoted ? phrase.mid(1, phrase.size() - 2) : phrase;
    const bool required =
        quoted || needle.contains('+') || needle.contains('_') || needle.contains('.') || needle.contains('-');
    auto words = needle.split(' ', Qt::SkipEmptyParts);
    if (!required && (words.size() < 2 || words.size() > 32 || needle.size() > 512))
        return {};
    for (auto &word : words)
        word = QRegularExpression::escape(word);
    auto pattern = words.join("\\s+");
    // An earlier hit on just one word can lead to the wrong page. Prefer all words together
    // when possible, but keep the index's prefix and scattered matches for an ordinary query.
    if (!required || quoted)
        pattern = R"((?<![\p{L}\p{M}\p{N}]))" + pattern + R"((?![\p{L}\p{M}\p{N}]))";
    return {QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption), required};
}

// Keep a bounded, selectable quote. FTS has already found the words, including prefixes and
// diacritic-insensitive matches. Preserve those ranges instead of guessing again in the painter.
void match_context(file_match &match, const QString &body, const qsizetype at, const QString &marked,
                   const qsizetype literal_length) {
    auto begin = qMax<qsizetype>(0, at - 192);
    auto end = qMin(body.size(), at + 576);
    if (match.extension == "pdf") {
        const auto before = QStringView(body).sliced(begin, at - begin);
        begin += before.lastIndexOf('\f') + 1;
        const auto after = QStringView(body).sliced(at, end - at).indexOf('\f');
        if (after >= 0)
            end = at + after;
    }
    if (begin && body.at(begin).isLowSurrogate())
        --begin;
    if (end < body.size() && body.at(end).isLowSurrogate())
        ++end;
    match.context = body.mid(begin, end - begin).replace('\f', '\n').replace('\r', ' ');
    const auto offset = static_cast<int>(at - begin);
    if (literal_length > 0) {
        match.highlights.append({offset, static_cast<int>(qMin(literal_length, end - at))});
        return;
    }
    // The first marker is at the same offset in the plain and highlighted strings.
    int start = -1;
    int position = offset;
    for (const auto ch : marked) {
        if (ch == QChar(1))
            start = position;
        else if (ch == QChar(2)) {
            if (start >= 0 && start < position)
                match.highlights.append({start, position - start});
            start = -1;
        } else if (++position == match.context.size())
            break;
    }
    if (start >= 0 && start < position)
        match.highlights.append({start, position - start});
}
}

QString content_index::document_text(const content_scope &area, const file_match &match, int max_characters) {
    return checked_document(area, match, qMin(max_characters, 2 * 1024 * 1024), {});
}

QHash<QString, QString> content_index::image_stamp_text(const content_scope &area, const QStringList &paths,
                                                        const cancellation &cancelled) {
    if (!area.features.ocr || area.roots.isEmpty() || paths.isEmpty() || !exists(area.database))
        return {};
    QHash<QString, QString> excerpts;
    try {
        auto db = open_cache(area.database, false);
        SqliteStatement rows(
            db.get(),
            "SELECT "
            "i.path,f.volume_root,i.device,i.bytes,i.modified,i.created,i.revision,substr(documents.body,1,4096) "
            "FROM items i JOIN documents ON documents.rowid=i.id JOIN recognition r ON r.item=i.id "
            "JOIN catalog.files f ON f.path=i.path AND f.volume_device=i.device "
            "WHERE f.scope=? AND i.path=? AND i.revision<>0 AND r.engine GLOB 'ocr:*'");
        rows.bind(1, area.key);
        for (const auto &path : paths) {
            if (cancelled && cancelled())
                return {};
            if (!ContentWorker::supports_image(QFileInfo(path).suffix().toLower()) || !area.allows(path))
                continue;
            rows.bind(2, path);
            if (rows.next() && current_source(rows, area, path))
                excerpts.insert(path, rows.qtext(7));
            rows.reset();
        }
    } catch (const std::exception &) {
        return {};
    }
    return excerpts;
}

QVector<content_documents::pdf_match> content_index::pdf_matches(const content_scope &area, const file_match &match,
                                                                 const cancellation &cancelled) {
    using namespace content_documents;
    const auto terms = text_query(match.phrase);
    if (terms.isEmpty() || match.extension != "pdf" || cancelled())
        return {};
    auto body = checked_document(area, match, 1, terms);
    if (body.isEmpty() || cancelled())
        return {};
    const auto [expression, required] = text_pattern(match.phrase);
    // A phrase can cross a page break. Locate it in the complete text and expose its
    // visible part on each page. Keep the original markers if only separate words match.
    QRegularExpressionMatchIterator spans;
    if (!expression.pattern().isEmpty()) {
        auto plain = required ? std::move(body) : body;
        plain.remove(QChar(1)).remove(QChar(2));
        spans = expression.globalMatch(plain);
        if (spans.hasNext())
            body = std::move(plain);
        else if (required)
            return {};
    }
    const bool literal = spans.hasNext();
    const auto advance = [&] { return spans.hasNext() ? spans.next() : QRegularExpressionMatch{}; };
    auto span = advance();
    QVector<pdf_match> matches;
    int number = 0;
    qsizetype offset = 0;
    for (const auto page : QStringTokenizer{QStringView(body), QChar('\f')}) {
        ++number;
        if (cancelled())
            return {};
        if (matches.size() > pdf_match_limit)
            break;
        if (literal) {
            const auto page_end = offset + page.size();
            while (matches.size() <= pdf_match_limit && span.hasMatch() && span.capturedStart() < page_end) {
                auto start = qMax<qsizetype>(0, span.capturedStart() - offset);
                auto end = qMin(page.size(), span.capturedEnd() - offset);
                while (start < end && page.at(start).isSpace())
                    ++start;
                while (start < end && page.at(end - 1).isSpace())
                    --end;
                if (start < end)
                    matches.append({number, static_cast<int>(start), static_cast<int>(end - start)});
                if (span.capturedEnd() > page_end)
                    break;
                span = advance();
            }
            if (!span.hasMatch())
                break;
            offset = page_end + 1;
        } else {
            int position = 0;
            int start = -1;
            for (const auto ch : page) {
                if (ch == QChar(1))
                    start = position;
                else if (ch == QChar(2)) {
                    if (start >= 0 && position > start)
                        matches.append({number, start, position - start});
                    if (matches.size() > pdf_match_limit)
                        break;
                    start = -1;
                } else
                    ++position;
            }
        }
    }
    return matches;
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
    return index_storage::available(database) && QFileInfo::exists(cache_path(database));
}

bool content_index::detail::cache_access::has_files(const QString &database) const {
    return std::ranges::any_of(cache_paths(database), [&](const auto &path) { return file_size(path) >= 0; });
}

qint64 content_index::detail::cache_access::bytes_used(const QString &database) const {
    qint64 total = 0;
    for (const auto &path : cache_paths(database)) {
        const auto size = file_size(path);
        if (size > 0)
            total += qMin(size, std::numeric_limits<qint64>::max() - total);
    }
    return total;
}

bool content_index::detail::cache_access::clear(const QString &database) const {
    bool cleared = true;
    for (const auto &path : cache_paths(database))
        if (file_size(path) >= 0 && !remove(path))
            cleared = false;
    return cleared;
}

bool content_index::has_files(const QString &database) {
    return index_storage::available(database) && cache.has_files(database);
}

qint64 content_index::bytes_used(const QString &database) {
    return index_storage::available(database) ? cache.bytes_used(database) : 0;
}

QVector<float> content_index::sample_vector(const content_scope &area, const image_sample &sample) {
    if (sample.external || !area.features.photos || !area.allows(sample.path) ||
        (sample.revision && FileManager::file_revision(sample.path) != sample.revision))
        return {};
    auto db = open_cache(area.database, false);
    SqliteStatement row(db.get(),
                        "SELECT v.embedding,i.created,f.volume_root,f.volume_device,i.revision FROM items i "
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
    const source_file item{sample.path,     row.qtext(2),  row.qtext(3), sample.size,
                           sample.modified, row.number(1), row.number(4)};
    if ((sample.revision && item.revision != sample.revision) || !item.valid(area))
        return {};
    QVector<float> result(ContentWorker::dimensions);
    const auto bytes = row.blob(0);
    if (bytes.size() != vector_bytes)
        return {};
    std::memcpy(result.data(), bytes.constData(), vector_bytes);
    return valid_vector(result) && item.unchanged(QFileInfo(item.path)) ? result : QVector<float>{};
}

bool content_index::has_visuals(const QString &database) {
    auto db = open_cache(database, false);
    SqliteStatement rows(db.get(), "SELECT 1 FROM siglip2_v1 LIMIT 1");
    return rows.next();
}

bool content_index::clear(const QString &database) {
    return index_storage::available(database) && cache.clear(database);
}

content_progress content_index::refresh(const content_scope &area, const encoder &encode, const cancellation &cancelled,
                                        const progress_callback &progress, const video_encoder &encode_video,
                                        const QStringList &watched_roots) {
    if (area.roots.isEmpty() || cancelled())
        return {};
    const auto &model = area.features.speech_model;
    const auto transcribe = !model.isEmpty() && content_speech::available(model) ? content_speech::extract : nullptr;
    return detail::refresh_with_speech(area, encode, cancelled, progress, encode_video, watched_roots, transcribe);
}

content_progress content_index::detail::refresh_with_speech(
    const content_scope &area, const encoder &encode, const cancellation &cancelled, const progress_callback &progress,
    const video_encoder &encode_video, const QStringList &watched_roots, const transcriber &transcribe) {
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
    const bool speech_ready = !speech.isEmpty() && transcribe;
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
    namespace queue = content_queue;
    queue::start(db.get(), area.key);
    {
        SqliteStatement disabled(db.get(), "DELETE FROM jobs WHERE kind=?");
        const auto discard = [&](queue::task kind, bool enabled) {
            if (enabled)
                return;
            disabled.bind(1, static_cast<int>(kind));
            disabled.next();
            disabled.reset();
        };
        discard(queue::task::document, features.documents);
        discard(queue::task::image, features.photos);
        discard(queue::task::video, features.video);
        discard(queue::task::ocr, features.ocr);
        discard(queue::task::speech, !speech.isEmpty());
    }
    if (quota_reached(db.get(), area.database, features.quota_bytes)) {
        status.quota_reached = true;
        return status;
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    QElapsedTimer timer;
    timer.start();
    // Read bounded pages. The scope and the revision are checked again at
    // dispatch and publication, not just when the work is collected.
    const auto schedule_ranges = [&](const QStringList &range_roots, bool exact_paths, const QSet<QString> &retries) {
        for (const auto &root : range_roots) {
            auto after = exact_paths || root.endsWith('/') ? root : root + '/';
            const auto end = exact_paths ? root + QChar(1) : after.chopped(1) + '0';
            while (after < end && processing_budget::ready(cancelled)) {
                QVector<queue::candidate> page;
                {
                    SqliteStatement rows(
                        db.get(),
                        "SELECT path,volume_root,volume_device,size,modified,revision FROM catalog.files "
                        "WHERE scope=? AND path>=? AND path<? AND directory=0 AND size>=0 ORDER BY path LIMIT ?");
                    rows.bind(1, area.key);
                    rows.bind(2, after);
                    rows.bind(3, end);
                    rows.bind(4, processing_budget::io_batch(256));
                    while (rows.next())
                        page.append({rows.qtext(0), rows.qtext(1), rows.qtext(2), rows.number(3), rows.number(4),
                                     rows.number(5)});
                }
                if (page.isEmpty())
                    break;
                after = page.back().path + QChar(1);
                page.removeIf(
                    [&](const auto &file) { return cancelled() || !included(file.path) || !area.allows(file.path); });
                if (cancelled())
                    return false;
                foradeck::sqlite_execute(db.get(), "BEGIN");
                auto rollback = qScopeGuard([&] { sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr); });
                for (auto &file : page) {
                    const auto ext = QFileInfo(file.path).suffix().toLower();
                    const bool document = content_documents::supported(ext);
                    const bool image = ContentWorker::supports_image(ext);
                    file.recording = !document && !image;
                    file.priority = exact_paths || area.fresh.contains(file.path);
                    if (exact_paths) {
                        SqliteStatement stale(db.get(), "DELETE FROM dispatch WHERE path=? AND "
                                                        "(device<>? OR bytes<>? OR modified<>? OR revision<>?)");
                        stale.bind(1, file.path);
                        stale.bind(2, file.device);
                        stale.bind(3, file.bytes);
                        stale.bind(4, file.modified);
                        stale.bind(5, file.revision);
                        stale.next();
                        if (sqlite3_changes(db.get()))
                            --status.total;
                    }
                    bool added = false;
                    const auto schedule = [&](queue::task kind, const QString &engine) {
                        added |=
                            queue::enqueue(db.get(), area.key, file, kind, engine, now, retries.contains(file.path));
                    };
                    if (document)
                        schedule(queue::task::document, QString::number(document_parser_version(ext)));
                    if (image && features.ocr)
                        schedule(queue::task::ocr, ocr);
                    if (image && features.photos)
                        schedule(queue::task::image, "siglip2_v1");
                    if (features.video && content_video::supported(ext))
                        schedule(queue::task::video, "siglip2_v1");
                    if (file.recording && !speech.isEmpty())
                        schedule(queue::task::speech, speech);
                    if (added)
                        ++status.total;
                }
                foradeck::sqlite_execute(db.get(), "COMMIT");
                rollback.dismiss();
                if (quota_reached(db.get(), area.database, features.quota_bytes)) {
                    status.quota_reached = true;
                    return false;
                }
                if (timer.elapsed() >= 500) {
                    progress(status);
                    timer.restart();
                }
            }
        }
        return !cancelled();
    };
    if (!schedule_ranges(area.changed_only ? QStringList(area.fresh.values()) : area.roots, area.changed_only,
                         area.retry))
        return status;
    if (!area.changed_only) {
        // Retired failures still belong in the visible totals even when this pass
        // does not run their decoders. Count a multi-task file just once.
        SqliteStatement failed(db.get(), "SELECT count(DISTINCT path) FROM jobs j WHERE scope=? AND attempts>=3 "
                                         "AND NOT EXISTS(SELECT 1 FROM dispatch d WHERE d.path=j.path)");
        failed.bind(1, area.key);
        if (failed.next()) {
            status.skipped = failed.number(0);
            status.total += status.skipped;
        }
    } else {
        // Summarize the unchanged part from the durable queue, without opening
        // every old recording or asking its decoder to confirm the same version.
        SqliteStatement summary(db.get(), "SELECT COUNT(*),coalesce(SUM(ready),0) FROM "
                                          "(SELECT path,max(state=?) AS ready FROM jobs j WHERE scope=? AND "
                                          "NOT EXISTS(SELECT 1 FROM dispatch d WHERE d.path=j.path) GROUP BY path)");
        summary.bind(1, static_cast<int>(queue::state::ready));
        summary.bind(2, area.key);
        if (summary.next()) {
            status.total += summary.number(0);
            status.ready = status.reused = summary.number(1);
            status.skipped += summary.number(0) - status.ready;
        }
    }
    progress(status);
    // Rotate long recordings into a stream of short jobs so neither can starve.
    int short_jobs = 0;
    while (processing_budget::ready(cancelled)) {
        auto promoted = area.requests ? area.requests->take() : QSet<QString>{};
        if (area.requests) {
            auto incoming = area.requests->arrivals();
            incoming.unite(promoted);
            if (!incoming.isEmpty() && !schedule_ranges(incoming.values(), true, promoted))
                return status;
        }
        queue::promote(db.get(), promoted);
        const auto long_next = short_jobs >= 8 || std::ranges::any_of(promoted, [](const auto &path) {
                                   const auto ext = QFileInfo(path).suffix().toLower();
                                   return content_video::supported(ext) || content_speech::supported(ext);
                               });
        auto pending = queue::take(db.get(), long_next, 1);
        if (pending.isEmpty())
            pending = queue::take(db.get(), !long_next, 1);
        if (pending.isEmpty())
            break;
        for (const auto &job : std::as_const(pending)) {
            short_jobs = job.recording ? 0 : qMin(8, short_jobs + 1);
            if (cancelled())
                return status;
            source_file item{job.path, job.root, job.device, job.bytes, job.modified, 0, job.revision};
            const bool recordings = job.recording;
            const bool priority = job.priority;
            const auto update = [&](queue::state state, queue::reason reason = queue::reason::none) {
                queue::set_state(db.get(), item.path, state, reason);
            };
            const auto ext = QFileInfo(item.path).suffix().toLower();
            const bool document = content_documents::supported(ext);
            const auto parser_version = document ? document_parser_version(ext) : 0;
            const bool photo = ContentWorker::supports_image(ext);
            const bool video = content_video::supported(ext);
            const bool visual = (photo && features.photos) || (video && features.video);
            const auto engine = photo ? ocr : recordings ? speech : QString{};
            if (!area.allows(item.path)) {
                update(queue::state::skipped, queue::reason::access);
                ++status.skipped;
                continue;
            }
            const QFileInfo info(item.path);
            const auto size = info.size();
            const auto modified = info.lastModified().toMSecsSinceEpoch();
            const auto revision = FileManager::file_revision(item.path);
            // A change to a sibling can start a pass while this file is still
            // being saved. Let the watcher publish the stable version first.
            const auto age = QDateTime::currentMSecsSinceEpoch() - modified;
            const bool settling =
                recordings && !area.fresh.contains(item.path) &&
                ((age >= 0 && age < file_index::recording_settle_ms) || file_index::being_written(item.path));
            if ((settling || item.size != size || item.modified != modified || item.revision != revision) &&
                std::ranges::any_of(watched_roots,
                                    [&](const auto &root) { return file_index::contains_path(root, item.path); })) {
                update(queue::state::waiting, queue::reason::writer);
                ++status.skipped;
                continue;
            }
            item.size = size;
            item.modified = modified;
            item.created = info.birthTime().toMSecsSinceEpoch();
            item.revision = revision;
            qint64 id = 0;
            bool has_frames = false;
            bool has_text = false;
            {
                SqliteStatement check(db.get(),
                                      "SELECT id,bytes,modified,created,EXISTS(SELECT 1 FROM siglip2_v1 "
                                      "WHERE item=i.id), (SELECT engine FROM recognition WHERE item=i.id),revision,"
                                      "(SELECT version FROM document_parsers WHERE item=i.id) "
                                      "FROM items i WHERE path=? AND device=?");
                check.bind(1, item.path);
                check.bind(2, item.device);
                if (check.next() && check.number(1) == item.size && check.number(2) == item.modified &&
                    check.number(3) == item.created && check.number(6) == item.revision) {
                    id = check.number(0);
                    has_frames = check.number(4) != 0;
                    has_text =
                        document ? check.number(7) >= parser_version : !engine.isEmpty() && check.qtext(5) == engine;
                }
            }
            QElapsedTimer checked;
            checked.start();
            bool changed = false;
            const cancellation interrupted = [&] {
                if (cancelled() || changed)
                    return true;
                if (checked.elapsed() >= 500) {
                    checked.restart();
                    changed = !item.unchanged(QFileInfo(item.path));
                }
                return changed;
            };
            // The visual and speech jobs can have different retry histories for one video.
            // A successful sibling must not keep restarting a damaged track.
            bool retry_text = true, retry_frames = true;
            if (!has_frames || !has_text) {
                SqliteStatement limit(db.get(), "SELECT kind FROM jobs WHERE path=? AND attempts>=3");
                limit.bind(1, item.path);
                while (limit.next()) {
                    const auto kind = static_cast<queue::task>(limit.number(0));
                    if (kind == queue::task::image || kind == queue::task::video)
                        retry_frames = false;
                    else
                        retry_text = false;
                }
            }
            const bool speech_requested = recordings && !speech.isEmpty();
            const bool prepare_frames =
                visual && retry_frames && !has_frames && (video ? bool(encode_video) : bool(encode));
            const bool prepare_text = retry_text && !has_text &&
                                      (document || (photo && !ocr.isEmpty()) || (speech_requested && speech_ready));
            const auto blocked = speech_requested && !speech_ready                        ? queue::reason::decoder
                                 : visual && !(video ? bool(encode_video) : bool(encode)) ? queue::reason::model
                                 : photo && features.ocr && ocr.isEmpty()                 ? queue::reason::decoder
                                                                                          : queue::reason::unreadable;
            if (!prepare_text && !prepare_frames) {
                queue::finish(db.get(), item.path, has_text, has_frames, true, blocked);
                if (!has_text && (speech_requested || !(visual && has_frames))) {
                    ++status.skipped;
                    continue;
                }
                ++status.reused;
            } else {
                if (!item.valid(area)) {
                    update(queue::state::skipped, queue::reason::access);
                    ++status.skipped;
                    continue;
                }
                if (quota_reached(db.get(), area.database, features.quota_bytes)) {
                    update(queue::state::paused, queue::reason::quota);
                    status.quota_reached = true;
                    return status;
                }
                if (QStorageInfo(area.database).bytesAvailable() < 64 * 1024 * 1024)
                    throw std::runtime_error("Not enough disk space");
                update(queue::state::running);
                recognized_text text;
                QVector<frame> frames;
                if (prepare_frames) {
                    if (video) {
                        auto checkpoint = read_checkpoint(db.get(), item);
                        if (checkpoint.complete) {
                            frames = std::move(checkpoint.frames);
                        } else {
                            frames = encode_video(item.path, checkpoint.frames);
                            if (cancelled()) {
                                if (frames.isEmpty())
                                    save_checkpoint(db.get(), item, checkpoint.frames, false);
                                else
                                    save_checkpoint(db.get(), item, frames, true);
                                update(queue::state::paused);
                                return status;
                            }
                            if (prepare_text)
                                save_checkpoint(db.get(), item, frames, true);
                        }
                    } else
                        frames = encode(item.path);
                    if (!std::ranges::all_of(frames, [](const auto &f) { return valid_vector(f.vector); }))
                        frames.clear();
                }
                if (prepare_text && !cancelled()) {
                    if (document) {
                        text.body = content_documents::extract(item.path, interrupted);
                        // Null means the decoder failed. An empty successful extraction supersedes stale text.
                        if (parser_version && !text.body.isNull()) {
                            text.parser_version = parser_version;
                            if (text.body.trimmed().isEmpty())
                                text.body.clear();
                        }
                    } else if (photo) {
                        text.body = content_ocr::extract(item.path, interrupted);
                        if (!text.body.isNull())
                            text.engine = engine;
                    } else {
                        QVector<content_speech::segment> segments;
                        if (transcribe(item.path, features.speech_model, interrupted, segments)) {
                            text.engine = engine;
                            QDataStream times(&text.times, QIODevice::WriteOnly);
                            for (const auto &segment : segments) {
                                times << segment.start_ms;
                                text.body += segment.text.simplified() + '\n';
                            }
                        }
                    }
                }
                if (cancelled()) {
                    update(queue::state::paused);
                    return status;
                }
                if (!item.unchanged(QFileInfo(item.path)) || !item.valid(area)) {
                    update(queue::state::waiting, queue::reason::changed);
                    ++status.skipped;
                    continue;
                }
                if (frames.isEmpty() && text.body.trimmed().isEmpty() && text.engine.isEmpty() &&
                    !text.parser_version) {
                    const auto cause =
                        video && prepare_frames && !content_video::available() ? queue::reason::decoder : blocked;
                    queue::finish(db.get(), item.path, has_text, has_frames, false, cause);
                    ++status.skipped;
                    continue;
                }
                store(db.get(), item, id, frames, text, cancelled);
                if (cancelled())
                    return status;
                queue::finish(db.get(), item.path,
                              has_text || !text.body.isEmpty() || !text.engine.isEmpty() || text.parser_version,
                              has_frames || !frames.isEmpty(), false, blocked);
                if (speech_requested && !has_text && text.engine.isEmpty()) {
                    ++status.skipped;
                    continue;
                }
            }
            ++status.ready;
            if ((priority && status.ready == status.reused + 1) || timer.elapsed() >= 500) {
                progress(status);
                timer.restart();
            }
        }
    }
    return status;
}

QVector<file_match> content_index::find(const content_scope &area, const QVector<float> &query, float threshold,
                                        int limit, const std::function<bool(file_match &)> &filter,
                                        const cancellation &cancelled, const QString &phrase, text_filter *check) {
    QVector<file_match> hits;
    if (area.roots.isEmpty() || limit < 1 || cancelled() || !exists(area.database))
        return hits;
    auto db = open_cache(area.database, false);
    // A literal text hit comes before visual approximations. Both use the current catalog and scope.
    constexpr auto columns = "SELECT i.path,f.volume_root,i.device,i.bytes,i.modified,i.created,f.name,f.added,"
                             "EXISTS(SELECT 1 FROM catalog.saved s WHERE s.path=f.path),";
    constexpr auto join = " JOIN catalog.files f ON f.path=i.path AND f.volume_device=i.device WHERE f.scope=? ";
    const auto candidate = [&](const SqliteStatement &row) -> std::optional<file_match> {
        const source_file item{row.qtext(0),  row.qtext(1),  row.qtext(2),  row.number(3),
                               row.number(4), row.number(5), row.number(12)};
        file_match match;
        match.path = item.path;
        match.name = row.qtext(6);
        match.added = row.number(7);
        match.saved = row.number(8) != 0;
        match.volume_root = item.root;
        match.volume_device = item.device;
        match.size = item.size;
        match.modified = item.modified;
        match.revision = item.revision;
        match.extension = QFileInfo(match.name).suffix().toCaseFolded();
        if (!filter(match))
            return std::nullopt;
        const QFileInfo original(item.path);
        if (row.number(13) < document_parser_version(original.suffix().toLower()) || !item.unchanged(original) ||
            !item.valid(area)) {
            if (check && area.allows(item.path))
                check->incomplete = true;
            return std::nullopt;
        }
        return match;
    };
    const auto terms = text_query(phrase);
    const auto &features = area.features;
    const auto speech = features.speech_model.isEmpty() ? QString{} : speech_version(features.speech_model);
    const auto allowed_text = [&](const QString &engine) {
        if (engine.isEmpty())
            return features.documents;
        if (engine.startsWith("ocr:"))
            return features.ocr;
        return !speech.isEmpty() && engine == speech;
    };
    if (query.isEmpty() && phrase.isEmpty()) {
        // Source-only filters use existing rows, without loading the text or starting a model.
        const auto sql =
            QByteArray(columns) +
            "EXISTS(SELECT 1 FROM documents d WHERE d.rowid=i.id),r.engine,"
            "COALESCE((SELECT v.ms FROM siglip2_v1 v WHERE v.item=i.id AND length(v.embedding)=? "
            "LIMIT 1),-2),i.revision,i.parser_version FROM items i LEFT JOIN recognition r ON r.item=i.id" +
            join + " ORDER BY i.id DESC";
        SqliteStatement rows(db.get(), sql.constData());
        rows.bind(1, vector_bytes);
        rows.bind(2, area.key);
        while (hits.size() < limit && rows.next()) {
            if (cancelled())
                return {};
            const auto time = rows.number(11);
            if (!(features.photos && time == -1) && !(features.video && time >= 0) &&
                !(rows.number(9) && allowed_text(rows.qtext(10))))
                continue;
            if (auto match = candidate(rows))
                hits.append(std::move(*match));
        }
        return hits;
    }
    if (!terms.isEmpty() && (features.documents || features.ocr || !features.speech_model.isEmpty())) {
        const auto [expression, required] =
            check ? passage_pattern{check->literal, !check->literal.pattern().isEmpty()} : text_pattern(phrase);
        // Sort only identifiers and metadata. Fetch the highlighted body and speech offsets
        // from the same read snapshot after the candidate passes the scope and file checks.
        const auto sql = QByteArray(columns) +
                         "documents.rowid,r.engine,rank,i.revision,i.parser_version FROM documents "
                         "JOIN items i ON i.id=documents.rowid LEFT JOIN recognition r ON r.item=i.id" +
                         join + " AND documents MATCH ? ORDER BY rank,i.path";
        SqliteStatement rows(db.get(), sql.constData());
        rows.bind(1, area.key);
        rows.bind(2, terms);
        SqliteStatement passage(db.get(), "SELECT highlight(documents,0,char(1),char(2)),r.times FROM documents "
                                          "LEFT JOIN recognition r ON r.item=documents.rowid "
                                          "WHERE documents.rowid=? AND documents MATCH ?");
        passage.bind(2, terms);
        query_progress progress{cancelled};
        sqlite3_progress_handler(db.get(), 1000, query_progress::poll, &progress);
        const auto reset = qScopeGuard([&] { sqlite3_progress_handler(db.get(), 0, nullptr, nullptr); });
        while (hits.size() < limit && progress.next(rows)) {
            if (cancelled())
                return {};
            // Disabled text sources must not affect coverage warnings for an authorized lookup.
            const auto engine = rows.qtext(10);
            if (!allowed_text(engine))
                continue;
            if (auto match = candidate(rows)) {
                passage.reset();
                passage.bind(1, rows.number(9));
                if (!progress.next(passage)) {
                    if (progress.interrupted)
                        return {};
                    continue;
                }
                auto body = passage.qtext(0);
                auto at = body.indexOf(QChar(1));
                const auto marked = at < 0 || required ? QString{} : body.mid(at, 3 * 576);
                body.remove(QChar(1)).remove(QChar(2));
                qsizetype literal_length = 0;
                if (!expression.pattern().isEmpty()) {
                    const auto span = expression.match(body);
                    if (required || span.hasMatch()) {
                        at = span.capturedStart();
                        literal_length = span.capturedLength();
                        if (check && at >= 0)
                            match->phrase = '"' + span.captured() + '"';
                    }
                }
                if (at < 0)
                    continue;
                const auto boundary = match->extension == "pdf" ? '\f' : '\n';
                match->text_position = 1 + static_cast<int>(QStringView(body).first(at).count(boundary));
                if (engine.startsWith("speech:")) {
                    const auto times = passage.blob(1);
                    const auto offset = (match->text_position - 1) * 8;
                    if (offset + 8 > times.size())
                        continue;
                    QDataStream reader(times.mid(offset, 8));
                    reader >> match->speech_ms;
                }
                auto start = qMax<qsizetype>(0, at - 68);
                if (match->extension == "pdf")
                    start += QStringView(body).sliced(start, at - start).lastIndexOf('\f') + 1;
                if (start && body.at(start).isLowSurrogate())
                    --start;
                auto end = qMin(body.size(), start + 198);
                if (match->extension == "pdf") {
                    const auto boundary = QStringView(body).sliced(at, end - at).indexOf('\f');
                    if (boundary >= 0)
                        end = at + boundary;
                }
                if (end < body.size() && body.at(end).isLowSurrogate())
                    ++end;
                match->excerpt = body.mid(start, end - start).simplified();
                if (start)
                    match->excerpt.prepend(QChar(0x2026));
                if (end < body.size())
                    match->excerpt.append(QChar(0x2026));
                if (!match->excerpt.isEmpty()) {
                    match_context(*match, body, at, marked, literal_length);
                    if (check && check->inspect)
                        check->inspect(*match, body);
                    hits.append(std::move(*match));
                }
            }
        }
        if (progress.interrupted || cancelled())
            return {};
    }
    const auto capacity = limit;
    if (!valid_vector(query) || (!features.photos && !features.video))
        return hits;
    const auto sql = QByteArray(columns) +
                     "v.item,v.ms,v.embedding,i.revision,0 FROM siglip2_v1 v JOIN items i ON i.id=v.item" + join +
                     "AND length(v.embedding)=? ORDER BY v.item,v.ms";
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
