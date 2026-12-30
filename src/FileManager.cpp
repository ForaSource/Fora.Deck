#ifndef _WIN32
#include <sys/stat.h>
#include <sys/vfs.h>
#endif
#include <algorithm>
#include <deque>
#include <functional>
#include <limits>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QMap>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QtConcurrent/QtConcurrentRun>

#include "ArchiveStorage.h"
#include "ContentModels.h"
#include "ContentQueue.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "FileManager.h"
#include "FileQuery.h"
#include "FileWatch.h"
#include "IndexStorage.h"
#include "MetadataService.h"
#include "PathHelpers.h"
#include "SearchQuery.h"
#include "SqliteHelpers.h"
#include "VolumeIndex.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
using file_index::contains_path;
using file_index::excluded_path;
using file_index::open_index;
using file_index::traversable_directory;
using file_index::volume_identity;
QString normalized_name(const QString &name) {
    return name.normalized(QString::NormalizationForm_C).toCaseFolded().simplified();
}
constexpr int refresh_interval_ms = 6 * 60 * 60 * 1000;
}
file_index::connection file_index::open_index(const QString &path, bool create) {
    if (!index_storage::available(path))
        throw std::runtime_error("Search drive unavailable");
    sqlite3 *raw = nullptr;
    const auto code =
        sqlite3_open_v2(path.toUtf8().constData(), &raw,
                        SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0) | SQLITE_OPEN_FULLMUTEX, nullptr);
    connection db(raw, sqlite3_close);
    if (code != SQLITE_OK)
        throw std::runtime_error(raw ? sqlite3_errmsg(raw) : "Cannot open file index");
    sqlite3_busy_timeout(raw, 3000);
    return db;
}
void file_index::prepare_names(sqlite3 *db) {
    // Old rows remain searchable until the background scan fills their metadata.
    // Triggers update the external-content postings in the same commit as the path.
    foradeck::sqlite_execute(
        db, "SAVEPOINT name_search;"
            "CREATE INDEX IF NOT EXISTS files_name ON files(normalized);"
            "CREATE VIRTUAL TABLE IF NOT EXISTS name_parts USING fts5(normalized,content='files',"
            "content_rowid='rowid',tokenize='trigram case_sensitive 1',detail=none,columnsize=0);"
            "CREATE TRIGGER IF NOT EXISTS name_insert AFTER INSERT ON files BEGIN "
            "INSERT INTO name_parts(rowid,normalized) VALUES(new.rowid,new.normalized); END;"
            "CREATE TRIGGER IF NOT EXISTS name_delete AFTER DELETE ON files BEGIN "
            "INSERT INTO name_parts(name_parts,rowid,normalized) VALUES('delete',old.rowid,old.normalized); END;"
            "CREATE TRIGGER IF NOT EXISTS name_change AFTER UPDATE OF normalized ON files "
            "WHEN old.normalized<>new.normalized BEGIN "
            "INSERT INTO name_parts(name_parts,rowid,normalized) VALUES('delete',old.rowid,old.normalized);"
            "INSERT INTO name_parts(rowid,normalized) VALUES(new.rowid,new.normalized); END;"
            "RELEASE name_search");
}
void file_index::write_entries(sqlite3 *db, const QString &scope, const QVector<entry> &entries, const qint64 seen,
                               const bool live, const std::function<bool()> &cancelled) {
    if (cancelled && cancelled())
        return;
    foradeck::sqlite_execute(db, "BEGIN IMMEDIATE");
    auto rollback = qScopeGuard([&] { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); });
    foradeck::SqliteStatement insert(
        db,
        "INSERT INTO files(path,name,scope,seen,added,volume_root,volume_device,size,modified,revision,observed,"
        "normalized,parent,created,directory,empty_directory) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(path) "
        "DO UPDATE SET name=excluded.name,scope=excluded.scope,seen=excluded.seen,"
        "volume_root=excluded.volume_root,volume_device=excluded.volume_device,"
        "normalized=excluded.normalized,parent=excluded.parent,created=excluded.created,directory=excluded.directory,"
        "empty_directory=excluded.empty_directory,"
        "size=excluded.size,modified=excluded.modified,revision=excluded.revision,"
        "observed=CASE WHEN files.size=excluded.size AND files.modified=excluded.modified AND "
        "files.revision=excluded.revision THEN files.observed ELSE excluded.observed END,"
        "added=CASE WHEN files.added=0 THEN excluded.added ELSE files.added END "
        "WHERE ? OR files.seen<excluded.seen OR (files.seen=excluded.seen AND files.revision=excluded.revision)");
    for (const auto &file : entries) {
        insert.bind(1, file.path);
        insert.bind(2, file.name);
        insert.bind(3, scope);
        insert.bind(4, seen);
        insert.bind(5, seen);
        insert.bind(6, file.volume_root);
        insert.bind(7, file.volume_device);
        insert.bind(8, file.size);
        insert.bind(9, file.modified);
        insert.bind(10, file.revision);
        // Initial discovery of an old collection is not a new edit to every file.
        insert.bind(11, live ? seen : qMin(seen, file.modified));
        insert.bind(12, normalized_name(file.name));
        insert.bind(13, normalized_path(QFileInfo(file.path).absolutePath()));
        insert.bind(14, file.created);
        insert.bind(15, file.directory);
        insert.bind(16, file.empty_directory);
        insert.bind(17, live);
        insert.next();
        insert.reset();
    }
    // A watch can be retired while waiting for a scan batch to release SQLite.
    if (cancelled && cancelled())
        return;
    foradeck::sqlite_execute(db, "COMMIT");
    rollback.dismiss();
}
namespace {
QStringList saved_paths(sqlite3 *db) {
    foradeck::SqliteStatement rows(db, "SELECT path FROM saved ORDER BY path");
    QStringList paths;
    while (rows.next())
        paths.append(rows.qtext(0));
    return paths;
}
bool local_volume(const QStorageInfo &volume) {
    const auto type = volume.fileSystemType().toLower();
    static const QSet<QByteArray> excluded = {
        "proc", "sysfs", "tmpfs",      "devtmpfs",    "squashfs", "cgroup", "cgroup2", "autofs", "nfs",      "nfs4",
        "cifs", "smbfs", "fuse.sshfs", "fuse.rclone", "davfs",    "davfs2", "afs",     "ceph",   "glusterfs"};
    if (excluded.contains(type))
        return false;
#ifdef Q_OS_WIN
    const auto root = QDir::toNativeSeparators(volume.rootPath());
    const auto kind = GetDriveTypeW(reinterpret_cast<LPCWSTR>(root.utf16()));
    if (kind == DRIVE_REMOTE || kind == DRIVE_NO_ROOT_DIR || kind == DRIVE_UNKNOWN)
        return false;
#endif
    return true;
}
QString identity(const QString &path) {
    auto result = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
#ifdef Q_OS_WIN
    result = result.toCaseFolded();
#endif
    return result;
}
QStringList normalized_exclusions(const QStringList &paths) {
    QStringList result;
    for (const auto &path : paths) {
        const QFileInfo info(path);
        if (!info.isAbsolute())
            continue;
        // Protect the saved spelling even if the folder currently points elsewhere.
        result.append(identity(path));
        const auto canonical = info.canonicalFilePath();
        if (!canonical.isEmpty())
            result.append(identity(canonical));
    }
    result.removeDuplicates();
    result.sort();
    return result;
}

using search_query::document_extensions;

const QSet<QString> &extensions() {
    static const QSet<QString> allowed = [] {
        auto result = document_extensions();
        for (const auto &value :
             QStringLiteral("png jpg jpeg jpe gif webp bmp tif tiff heic heif avif svg psd kra ora xcf "
                            "ai eps indd afdesign afphoto sketch fig dwg dxf blend stl obj 3mf step stp "
                            "mp3 wav flac ogg opus m4a aac mp4 mkv mov avi webm m4v wmv mpg mpeg m2ts flv ogv 3gp")
                 .split(' '))
            result.insert(value);
        return result;
    }();
    return allowed;
}
// Only metadata is used for these formats. Opening, importing or sharing a file
// still requires a supported decoder and the existing content checks.
bool searchable_extension(const QString &extension) {
    static const auto additional =
        QStringLiteral("c cc cpp cxx h hh hpp hxx inl m mm rs go py java kt kts js jsx ts tsx vue html htm css scss "
                       "cs php rb swift sql lua sh ps1 cmake xml json jsonl yaml yml toml ini conf log ipynb "
                       "zip tar gz gzip tgz rar 7z bz2 xz zst cab iso jar apk")
            .split(' ');
    return extensions().contains(extension) || additional.contains(extension);
}
QPair<QString, QString> split_file_query(const QString &text) {
    QStringList tag_terms;
    const auto phrase = search_query::without_tags(text, &tag_terms);
    return {phrase.simplified(), tag_terms.join(' ')};
}

enum class media_kind { any, photo, video, document };

bool matches_media(media_kind kind, const QString &extension) {
    return kind == media_kind::any || (kind == media_kind::photo && ContentWorker::supports_image(extension)) ||
           (kind == media_kind::video && content_video::supported(extension)) ||
           (kind == media_kind::document && document_extensions().contains(extension));
}

media_kind take_media_hint(QString &phrase, bool dated = false) {
    // Keep a single word ("photo") and literal phrases searchable as typed.
    const auto kind = [dated](const QString &word) {
        using namespace search_query;
        const auto field = file_type_word(word, dated ? type_context::dated : type_context::visual);
        return field == file_field::picture    ? media_kind::photo
               : field == file_field::video    ? media_kind::video
               : field == file_field::document ? media_kind::document
                                               : media_kind::any;
    };
    auto words = phrase.split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty() || (!dated && (words.size() < 2 || phrase.contains('"'))))
        return media_kind::any;
    const bool prefix = kind(words.front()) != media_kind::any;
    const auto hint = kind(prefix ? words.front() : words.back());
    if (hint == media_kind::any)
        return hint;
    words.removeAt(prefix ? 0 : words.size() - 1);
    if (prefix && words.size() > 1 && words.front().compare("of", Qt::CaseInsensitive) == 0)
        words.removeFirst();
    phrase = words.join(' ');
    return hint;
}

// Keep established shortcuts such as PDF. Short source extensions like c, h and go
// are common name prefixes in either layout and need an explicit dot.
QString extension_token(const QString &token, bool switched = false) {
    if (extensions().contains(token))
        return token;
    if (!token.startsWith('.'))
        return {};
    const auto suffix = token.mid(1);
    if (switched)
        return extensions().contains(suffix) ? suffix : QString{};
    if (searchable_extension(suffix))
        return suffix;
    const auto alternate = search_query::switch_layout(suffix);
    return searchable_extension(alternate) ? alternate : QString{};
}

QString file_query_text(const QString &text, QString &extension, QString &content_reference) {
    const auto parts = split_file_query(text);
    auto query_text = parts.first;
    const auto token = query_text.section(' ', -1).toLower();
    const auto alternate = search_query::switch_layout(token).toLower();
    for (const auto &candidate : {token, alternate}) {
        const bool switched = candidate != token;
        // A Cyrillic ю in an ordinary word also switches to a dot. It cannot
        // introduce a new source-code filter (for example, плюс becomes gk.c).
        extension = extension_token(candidate, switched);
        if (!extension.isEmpty()) {
            query_text.chop(token.size());
            break;
        }
        const auto dot = candidate.lastIndexOf('.');
        if (dot > 0)
            extension = extension_token(candidate.mid(dot), switched);
        if (!extension.isEmpty()) {
            // A name-only suffix in "main.cpp" filters filenames but is part of a reference in document text.
            // A standalone ".cpp" above still restricts both searches.
            if (!extensions().contains(extension))
                content_reference = query_text;
            query_text.chop(candidate.size() - dot);
            break;
        }
    }
    return (query_text.trimmed() + ' ' + parts.second).trimmed();
}

// No user input becomes SQL or FTS syntax. With detail=none every
// quoted term must contain exactly three Unicode code points.
QString trigrams(const QString &term) {
    // Cutting a UTF-16 surrogate pair would introduce a replacement character
    // that does not occur in the indexed name.
    auto length = qMin<qsizetype>(96, term.size());
    if (length && term.at(length - 1).isHighSurrogate())
        --length;
    const auto points = term.left(length).toStdU32String();
    QStringList parts;
    for (size_t i = 0; i + 3 <= points.size(); ++i) {
        auto part = QString::fromUcs4(points.data() + i, 3);
        parts.append('"' + part.replace('"', "\"\"") + '"');
    }
    parts.removeDuplicates();
    return parts.join(" AND ");
}
}

file_index::name_lookup::name_lookup(const QString &text, const QString &mask, const std::optional<QString> &exact) {
    if (exact) {
        predicate = "f.normalized=?2";
        parameters.append(normalized_name(*exact));
    } else if (!mask.isEmpty()) {
        const auto prefix = normalized_name(mask.split(QRegularExpression("[*?]")).first());
        if (!prefix.isEmpty() && !prefix.contains('[')) {
            predicate = "f.normalized GLOB ?2";
            parameters.append(prefix + '*');
        }
    } else {
        auto words = search_query::without_tags(normalized_name(text)).split(' ', Qt::SkipEmptyParts);
        if (words.isEmpty())
            return;
        const auto word = *std::ranges::max_element(words, {}, &QString::size);
        const auto alternate = search_query::switch_layout(word);
        const auto literal_grams = trigrams(word);
        const auto alternate_grams = trigrams(alternate);
        if (literal_grams.isEmpty() || alternate_grams.isEmpty()) {
            predicate = "instr(f.normalized,?2)>0 OR instr(f.normalized,?3)>0";
            parameters = {word, alternate};
        } else {
            predicate = "f.rowid IN (SELECT rowid FROM name_parts WHERE name_parts MATCH ?2)";
            parameters.append(literal_grams == alternate_grams
                                  ? literal_grams
                                  : '(' + literal_grams + ") OR (" + alternate_grams + ')');
        }
    }
    // Saved-only rows and pre-upgrade rows may not yet have a prepared name.
    if (!predicate.isEmpty())
        predicate = " AND (" + predicate + " OR f.normalized='')";
}

namespace {
struct file_terms {
    QString text;
    QString extension;
    QString content_reference;
    std::optional<QRegularExpression> pattern;
    media_kind media = media_kind::any;
    search_query::file_clause clause;
    SearchQuery query;
    QString literal;

    explicit file_terms(const search_query::file_clause &branch) : clause(branch) {
        auto parts = split_file_query(clause.text);
        pattern = search_query::file_pattern(parts.first);
        if ((clause.uses(search_query::file_field::period) || clause.uses(search_query::file_field::created)) &&
            !pattern) {
            if (clause.original_syntax)
                media = take_media_hint(parts.first, true);
            // Both "PDF вчера invoice" and "invoice PDF вчера" restrict the
            // same query. Never split an extension off a literal or a mask.
            auto words = parts.first.split(' ', Qt::SkipEmptyParts);
            if (words.size() > 1) {
                const auto first = words.front().toLower();
                if (!extension_token(first).isEmpty() ||
                    !extension_token(search_query::switch_layout(first), true).isEmpty()) {
                    words.move(0, words.size() - 1);
                    parts.first = words.join(' ');
                }
            }
        }
        text = pattern ? parts.second : file_query_text(parts.first + ' ' + parts.second, extension, content_reference);
        if (!clause.original_syntax && text.size() >= 2 && text.startsWith('"') && text.endsWith('"'))
            literal = text.mid(1, text.size() - 2).replace("\\\"", "\"");
        query = SearchQuery(text);
    }
    bool accepts(const QString &suffix) const {
        return (extension.isEmpty() || extension == suffix) && matches_media(media, suffix);
    }
    bool accepts_directories() const {
        return (pattern || !text.isEmpty() || clause.uses(search_query::file_field::empty) ||
                clause.uses(search_query::file_field::path)) &&
               extension.isEmpty() && media == media_kind::any;
    }
    struct content_query {
        QString phrase;
        SearchQuery tags;
        media_kind hint = media_kind::any;
        search_query::file_clause clause;
        QString extension;
        std::optional<QRegularExpression> pattern;
    };
    content_query for_content(bool similar = false) const {
        auto [phrase, tags] = split_file_query(text);
        auto filter = extension;
        if (!similar && !content_reference.isEmpty()) {
            phrase = content_reference;
            filter.clear();
        }
        const auto hint = similar                                         ? media_kind::photo
                          : media != media_kind::any || clause.has_type() ? media
                                                                          : take_media_hint(phrase);
        return {std::move(phrase), SearchQuery(tags), hint, clause, std::move(filter), pattern};
    }
};

using name_cache = QCache<QString, SearchQuery::SearchableData>;

int name_rank(const QVector<file_terms> &branches, const file_match &match, bool suggestions,
              name_cache *cache = nullptr, std::optional<bool> duplicate = {}) {
    int best = -1;
    SearchQuery::SearchableData *prepared = nullptr;
    std::optional<SearchQuery::SearchableData> uncached;
    for (const auto &terms : branches) {
        if ((match.directory && !terms.accepts_directories()) || !terms.accepts(match.extension) ||
            !terms.clause.accepts(match, duplicate))
            continue;
        if (terms.pattern && !terms.pattern->match(match.name.normalized(QString::NormalizationForm_C)).hasMatch())
            continue;
        if (terms.text.isEmpty())
            return 0;
        if (!terms.literal.isEmpty()) {
            if (match.name.contains(terms.literal, Qt::CaseInsensitive))
                return 0;
            continue;
        }
        if (!prepared) {
            if (cache && match.tags.isEmpty())
                prepared = cache->object(match.name);
            if (!prepared) {
                auto data = SearchQuery::prepare(match.name, {}, match.tags);
                // Keep the warm prefix rather than thrashing on indexes larger than the cache.
                if (cache && match.tags.isEmpty() && cache->totalCost() < cache->maxCost()) {
                    prepared = new SearchQuery::SearchableData(std::move(data));
                    cache->insert(match.name, prepared);
                } else {
                    uncached = std::move(data);
                    prepared = &*uncached;
                }
            }
        }
        const auto rank = terms.query.rank(*prepared, suggestions);
        if (rank >= 0 && (best < 0 || rank < best))
            best = rank;
    }
    return best;
}

QVector<file_terms> name_branches(const search_query::file_expression &expression) {
    QVector<file_terms> branches;
    for (const auto &clause : expression.branches)
        branches.emplaceBack(clause);
    return branches;
}

// A duplicate check is a separate, explicit grant. Its evidence is valid only for
// the same two independent files, both still present in the current search scope.
QSet<QString> verified_duplicates(sqlite3 *db, const QString &scope, const QStringList &exclusions,
                                  const file_collection &collection, const archive::report &report,
                                  const std::function<bool()> &cancelled) {
    QSet<QString> result;
    if (!report.ready() || !archive::available(report.source))
        return result;
    foradeck::SqliteStatement row(db, "SELECT volume_root,volume_device FROM files WHERE scope=? AND path=?");
    row.bind(1, scope);
    const auto current = [&](const QString &key, const archive::revision &expected) {
        if (!expected.valid() || !collection.accepts(key) || excluded_path(exclusions, key))
            return false;
        row.reset();
        row.bind(2, key);
        if (!row.next() || volume_identity(key) != QStringList{row.qtext(0), row.qtext(1)})
            return false;
        const QFileInfo file(key);
        return file.isFile() && file.isReadable() && normalized_path(file.canonicalFilePath()) == key &&
               archive::storage::inspect_file(key) == expected;
    };
    for (const auto &item : report.entries) {
        if (cancelled())
            return {};
        if (item.state != archive::status::exact || item.original.identity == item.other.identity)
            continue;
        const auto path = normalized_path(item.path);
        const auto peer = normalized_path(item.peer);
        if (current(path, item.original) && (result.contains(peer) || current(peer, item.other))) {
            result.insert(path);
            result.insert(peer);
        }
    }
    return result;
}

std::optional<bool> duplicate_state(const QSet<QString> &verified, const QString &path) {
    return !verified.isEmpty() && verified.contains(path) ? std::optional<bool>{true} : std::nullopt;
}

// Scores from different phrases are local to each result list. Merge by position so
// a full first branch cannot starve the next one, keeping at most one hit per path.
void merge_branches(QVector<file_match> &current, QVector<file_match> next, QHash<QString, qsizetype> &positions,
                    int limit) {
    QVector<file_match> merged;
    QHash<QString, qsizetype> ranks;
    qsizetype i = 0, j = 0;
    while (merged.size() < limit && (i < current.size() || j < next.size())) {
        const bool old = i < current.size() && (j >= next.size() || positions.value(current.at(i).path) <= j);
        auto &hit = old ? current[i++] : next[j++];
        if (ranks.contains(hit.path))
            continue;
        ranks.insert(hit.path, old ? positions.value(hit.path) : j - 1);
        merged.append(std::move(hit));
    }
    positions = std::move(ranks);
    current = std::move(merged);
}
}

void FileManager::remember_duplicates(const archive::report &report) {
    if (report.operation != archive::task::duplicates || !is_enabled())
        return;
    ++*query_generation;
    duplicate_check = report.ready() ? std::make_shared<const archive::report>(report) : nullptr;
    emit changed();
}

QString FileManager::content_phrase(const QString &query) {
    const auto expression = search_query::parse_file_expression(query);
    QStringList phrases;
    for (const auto &branch : expression.branches) {
        const auto text = file_terms(branch).for_content().phrase;
        if (!text.isEmpty() && !phrases.contains(text))
            phrases.append(text);
    }
    return phrases.join(' ');
}

bool file_index::contains_path(const QString &root, const QString &path) {
    return path.startsWith(root) && (path.size() == root.size() || root.endsWith('/') || path.at(root.size()) == '/');
}
bool file_index::excluded_path(const QStringList &exclusions, const QString &path) {
    if (exclusions.isEmpty())
        return false;
    const auto key = identity(path);
    return std::ranges::any_of(exclusions, [&](const auto &root) { return contains_path(root, key); });
}
bool FileManager::excludes_path(const QString &path, const QStringList &exclusions) {
    const auto blocked = normalized_exclusions(exclusions);
    if (excluded_path(blocked, path))
        return true;
    const auto canonical = QFileInfo(path).canonicalFilePath();
    return !canonical.isEmpty() && excluded_path(blocked, canonical);
}
bool file_index::traversable_directory(const QFileInfo &info) {
    if (!info.isDir() || info.isSymLink() || info.fileName().startsWith(".foradeck-index-", path_case_sensitivity))
        return false;
#ifdef Q_OS_WIN
    const auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(info.absoluteFilePath().utf16()));
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
#endif
    return true;
}
namespace {
bool hidden_ancestor(const QFileInfo &file, const QStringList &roots) {
#ifndef Q_OS_WIN
    if (!file.filePath().contains("/."))
        return false;
#endif
    auto directory = file.absoluteDir();
    while (!directory.isRoot()) {
        const auto path = normalized_path(directory.absolutePath());
        if (roots.contains(path))
            break;
        if (directory.dirName().startsWith('.') || QFileInfo(path).isHidden())
            return true;
        if (!directory.cdUp())
            break;
    }
    return false;
}

bool ordered_file(const file_match &a, const file_match &b, int sort_mode, bool rank_results) {
    if (rank_results && a.rank != b.rank)
        return a.rank < b.rank;
    if (const auto comparison = FileManager::compare_file_order(a.extension, a.added, b.extension, b.added, sort_mode))
        return comparison < 0;
    if (sort_mode == 1) {
        const auto comparison = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        if (comparison != 0)
            return comparison < 0;
    }
    if (sort_mode == 2 && a.last_used != b.last_used)
        return a.last_used > b.last_used;
    if (sort_mode == 4) {
        const auto comparison = QString::compare(a.tags.join(','), b.tags.join(','), Qt::CaseInsensitive);
        if (comparison != 0)
            return comparison < 0;
    }
    if (a.favorite != b.favorite)
        return a.favorite;
    if (a.saved != b.saved)
        return a.saved;
    if (a.use_count != b.use_count)
        return a.use_count > b.use_count;
    if (a.last_used != b.last_used)
        return a.last_used > b.last_used;
    if (a.location != b.location)
        return a.location < b.location;
    if (a.depth != b.depth)
        return a.depth < b.depth;
    return a.path < b.path;
}

}
QStringList file_index::volume_identity(const QString &path, [[maybe_unused]] bool cache_location) {
    const QStorageInfo volume(path);
    if (!volume.isValid() || !volume.isReady() || !local_volume(volume))
        return {};
#ifdef Q_OS_WIN
    return {identity(volume.rootPath()), QString::fromLatin1(volume.device().toHex())};
#else
    // Unix device names can be reused for another drive. Prefer the filesystem UUID and subvolume.
    const auto device = QFileInfo(QString::fromUtf8(volume.device())).canonicalFilePath();
    const auto subvolume = QString::fromLatin1(volume.subvolume().toHex());
    if (!device.isEmpty())
        for (const auto &entry : QDir("/dev/disk/by-uuid").entryInfoList(QDir::Files | QDir::System))
            if (entry.canonicalFilePath() == device)
                return {identity(volume.rootPath()), "uuid:" + entry.fileName() + ':' + subvolume};
    // Filesystems without an exposed UUID remain usable, but never justify destructive cache pruning.
    struct statfs filesystem {};
    QFile boot_id("/proc/sys/kernel/random/boot_id");
    if (::statfs(QFile::encodeName(path).constData(), &filesystem) != 0 || !boot_id.open(QIODevice::ReadOnly))
        return {};
    const auto filesystem_id =
        QByteArray(reinterpret_cast<const char *>(&filesystem.f_fsid), sizeof(filesystem.f_fsid)).toHex();
    // A movable cache additionally requires its random ownership marker. Keep it
    // usable across reboots on Linux hosts without /dev/disk/by-uuid (e.g. WSL).
    // This identity is never used to authorize reads or to prune user files.
    if (cache_location && filesystem_id.count('0') != filesystem_id.size())
        return {identity(volume.rootPath()), "fsid:" + QString::fromLatin1(filesystem_id) + ':' + subvolume};
    return {identity(volume.rootPath()), "session:" + QString::fromUtf8(boot_id.readAll().trimmed()) + ':' +
                                             QString::fromLatin1(volume.device().toHex()) + ':' +
                                             QString::fromLatin1(filesystem_id) + ':' + subvolume};
#endif
}

bool FileManager::supports_file_extension(const QString &extension) {
    return extensions().contains(extension.toLower());
}

qint64 FileManager::file_revision(const QString &path) {
    // Saving a replacement can preserve size and mtime. The OS change stamp also
    // changes for in-place edits and is not reset when a downloader restores mtime.
#ifdef Q_OS_WIN
    const auto native = QDir::toNativeSeparators(path);
    const auto file = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    const auto close = qScopeGuard([&] { CloseHandle(file); });
    FILE_BASIC_INFO info{};
    return GetFileInformationByHandleEx(file, FileBasicInfo, &info, sizeof(info)) ? info.ChangeTime.QuadPart : 0;
#else
    struct stat status {};
    if (::lstat(QFile::encodeName(path).constData(), &status) || !S_ISREG(status.st_mode))
        return 0;
    const auto stamp = status.st_ctim;
    constexpr qint64 billion = 1000000000;
    if (stamp.tv_sec < 0 || stamp.tv_sec > (std::numeric_limits<qint64>::max() - stamp.tv_nsec) / billion)
        return 0;
    return stamp.tv_sec * billion + stamp.tv_nsec;
#endif
}

namespace {
bool eligible_name(const QFileInfo &info) {
    const auto name = info.fileName();
    if (name == "plugin-authorizations.ini" || name == "settings.ini" || name == "search-location.json" ||
        info.absolutePath().contains("/.foradeck-index-", path_case_sensitivity) ||
        !searchable_extension(info.suffix().toLower()) || name.startsWith('.') || name.startsWith('~') ||
        name.endsWith('~'))
        return false;
    const auto lower = name.toLower();
    for (const auto &part : {".tmp.", ".temp.", ".bak.", ".backup.", ".lock.", ".part.", ".download.", ".partial.",
                             ".crdownload.", ".filepart."})
        if (lower.contains(QLatin1String(part)))
            return false;
    return true;
}
}
bool file_index::eligible_file(const QFileInfo &info) {
    if (!eligible_name(info) || info.isHidden() || info.isSymLink() || !info.isFile() || !info.isReadable())
        return false;
#ifdef Q_OS_WIN
    const auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(info.absoluteFilePath().utf16()));
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_TEMPORARY |
                                                      FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
        return false;
#endif
    return true;
}

file_index::availability file_index::probe_file(const QFileInfo &info) {
    if (!FileManager::supports_file_extension(info.suffix()) || !eligible_file(info))
        return availability::rejected;
    QFile contents(info.filePath());
    if (!contents.open(QIODevice::ReadOnly))
        return availability::busy;
    const auto header = contents.read(512);
    if (contents.error() != QFileDevice::NoError)
        return availability::busy;
    if (header.startsWith("MZ") || header.startsWith(QByteArray::fromHex("7f454c46")) ||
        header.startsWith("SQLite format 3"))
        return availability::rejected;
    static const QSet<QString> text_types = {"txt", "md", "markdown", "csv", "tsv", "tex", "srt", "vtt"};
    if (text_types.contains(info.suffix().toLower()) && header.contains('\0') &&
        !header.startsWith(QByteArray::fromHex("fffe")) && !header.startsWith(QByteArray::fromHex("feff")))
        return availability::rejected;
    return availability::accepted;
}

bool FileManager::accepts_file(const QString &path) {
    return file_index::probe_file(QFileInfo(path)) == file_index::availability::accepted;
}

thread_local FileManager::scan_provider FileManager::scan_sources;

QStringList FileManager::volume_roots() {
    if (scan_sources)
        return scan_sources().first;
    QStringList roots;
    for (const auto &volume : QStorageInfo::mountedVolumes()) {
        if (!volume.isValid() || !volume.isReady() || !local_volume(volume))
            continue;
        roots.append(identity(volume.rootPath()));
    }
    if (roots.isEmpty())
        roots.append(QDir::rootPath());
    roots.removeDuplicates();
    return roots;
}

bool FileManager::can_open(const QString &path, const QString &volume_root, const QString &volume_device) {
    return (volume_root.isEmpty() || volume_identity(path) == QStringList{volume_root, volume_device}) &&
           accepts_file(path);
}

bool FileManager::confirm_saved_volume(const QString &path, const std::function<bool(bool)> &confirm) {
    const auto key = saved_path_identity(path);
    if (!saved_keys.contains(key) || is_saving())
        return false;
    const auto known = saved_volumes.value(key).toStringList();
    if (!known.isEmpty())
        return can_open(path, known.first(), known.last());
    const auto candidate = volume_identity(path);
    const auto revision = file_revision(path);
    if (!revision || !accepts_file(path) || !confirm)
        return false;
    const bool identifiable = candidate.size() == 2 && !candidate.last().isEmpty();
    const QPointer<FileManager> owner(this);
    // The confirmation may run a nested event loop. Never approve a different file or a replaced drive.
    if (!confirm(identifiable) || !owner || is_saving() || !saved_keys.contains(key) || saved_volumes.contains(key) ||
        volume_identity(path) != candidate || file_revision(path) != revision || !accepts_file(path))
        return false;
    if (!identifiable)
        return true; // One explicit use only. No durable identity is available.

    // No writes are pending. Serialize this change before any later query or save on the single query worker.
    saved_volumes.insert(key, candidate);
    query_pool.start([this, key, candidate] { query_volumes.insert(key, candidate); });
    auto paths = saved_keys.values();
    paths.sort();
    emit saved_paths_changed(paths);
    return true;
}

bool FileManager::can_open_match(const QString &path, const QString &root, const QString &device, bool content_match,
                                 qint64 size, qint64 modified, qint64 revision) const {
    const auto binding = saved_volumes.value(saved_path_identity(path)).toStringList();
    if (!binding.isEmpty() && !root.isEmpty() && binding != QStringList{root, device})
        return false;
    if (revision && revision != file_revision(path))
        return false;
    if (content_match) {
        const QFileInfo file(path);
        if (!content_available() || !analysis_scope().allows(path) || file.size() != size ||
            file.lastModified().toMSecsSinceEpoch() != modified)
            return false;
    }
    return binding.isEmpty() ? can_open(path, root, device) : can_open(path, binding.first(), binding.last());
}

void FileManager::synchronize_saved(sqlite3 *db) {
    // The profile is authoritative. A failed initialization may leave the index from a different backup.
    // After construction only the serial query worker retries this transaction.
    if (saved_synchronized.load())
        return;
    foradeck::sqlite_execute(db, "BEGIN IMMEDIATE; DELETE FROM saved;");
    foradeck::SqliteStatement insert(db, "INSERT INTO saved(path) VALUES(?)");
    for (const auto &path : std::as_const(initial_paths)) {
        insert.bind(1, path);
        insert.next();
        insert.reset();
    }
    foradeck::sqlite_execute(db, "COMMIT");
    saved_synchronized.store(true);
}

FileManager::FileManager(const QString &directory, const QStringList &saved_paths, QObject *parent,
                         const QVariantMap &volumes)
    : QObject(parent) {
    profile_directory = directory;
    database_path = index_storage::location(directory);
    for (const auto &path : saved_paths) {
        if (!QFileInfo(path).isAbsolute())
            continue;
        const auto key = identity(path);
        saved_keys.insert(key);
        const auto binding = volumes.value(key).toStringList();
        if (binding.size() == 2 && !binding.first().isEmpty() && !binding.last().isEmpty())
            saved_volumes.insert(key, binding);
    }
    initial_paths = saved_keys.values();
    initial_paths.sort();
    query_volumes = saved_volumes;
    scan_pool.setMaxThreadCount(1);
    query_pool.setMaxThreadCount(1);
    recent_pool.setMaxThreadCount(1);
    content_pool.setMaxThreadCount(1);
    text_pool.setMaxThreadCount(1);
    session_idle.setSingleShot(true);
    session_idle.setInterval(180000);
    connect(&session_idle, &QTimer::timeout, this, &FileManager::release_sessions);
    budget->apply(governor.current());
    model_files = new ContentModels(directory, this);
    model_files->set_release_handler([this](std::function<void()> resume) {
        ++*query_generation;
        reset_content(false);
        // Both queues are serial. A barrier behind each in-flight worker releases ONNX and the
        // recognizer before the manager unlinks files, without waiting on the window thread.
        auto pending = std::make_shared<std::atomic_int>(2);
        const auto drained = [this, pending, resume = std::move(resume)] {
            if (pending->fetch_sub(1) == 1)
                QMetaObject::invokeMethod(this, resume, Qt::QueuedConnection);
        };
        text_pool.start(drained);
        content_pool.start(drained);
    });
    connect(model_files, &ContentModels::changed, this, [this] {
        if (content.features.managed_speech)
            content.features.speech_model = model_files->speech_model();
        ++*query_generation;
        reset_content(false);
        emit configuration_changed();
        emit changed();
    });
    connect(this, &FileManager::index_refreshed, this, &FileManager::refresh_content);
    refresh.setSingleShot(true);
    connect(&refresh, &QTimer::timeout, this, [this] {
        if (is_enabled() && !scanning)
            start_scan();
    });
    source_poll.setInterval(30000);
    connect(&source_poll, &QTimer::timeout, this, &FileManager::check_sources);
    progress_timer.setInterval(1000);
    connect(&progress_timer, &QTimer::timeout, this, [this] {
        state = QCoreApplication::translate("Fora.Deck", "Indexing files: %1").arg(indexed->load());
        emit status_changed();
    });
    initialize_index();
}
void file_index::prepare_catalog(sqlite3 *db) {
    foradeck::sqlite_execute(
        db, "PRAGMA journal_mode=WAL; BEGIN IMMEDIATE;"
            "CREATE TABLE IF NOT EXISTS files(path TEXT PRIMARY KEY,name TEXT NOT "
            "NULL,scope TEXT NOT NULL,seen INTEGER NOT NULL,added INTEGER NOT NULL DEFAULT 0);"
            "CREATE TABLE IF NOT EXISTS saved(path TEXT PRIMARY KEY);"
            // The active scope covers almost every row. An index on scope alone
            // makes SQLite rescan the entire catalog for each watched directory
            // instead of using the primary key's bounded path range.
            "DROP INDEX IF EXISTS files_scope;"
            "CREATE TABLE IF NOT EXISTS scan_state(scope TEXT PRIMARY KEY,completed INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS index_journals(scope TEXT NOT NULL,root TEXT NOT NULL,"
            "position BLOB NOT NULL,PRIMARY KEY(scope,root));"
            "CREATE TABLE IF NOT EXISTS index_sources(scope TEXT NOT NULL,root TEXT NOT NULL,depth INTEGER NOT NULL,"
            "volume_root TEXT NOT NULL,volume_device TEXT NOT NULL,attempted INTEGER NOT NULL,"
            "completed INTEGER NOT NULL,state TEXT NOT NULL,issues TEXT NOT NULL,PRIMARY KEY(scope,root));");
    QSet<QString> fields;
    {
        foradeck::SqliteStatement columns(db, "PRAGMA table_info(files)");
        while (columns.next())
            fields.insert(columns.qtext(1));
    }
    if (!fields.contains("added")) {
        // Older indexes retained only their last scan time, the earliest available approximation.
        foradeck::sqlite_execute(db, "ALTER TABLE files ADD COLUMN added INTEGER NOT NULL DEFAULT 0;"
                                     "UPDATE files SET added=seen");
    }
    for (const auto *column : {"volume_root", "volume_device", "size", "modified", "revision", "observed", "normalized",
                               "parent", "created", "directory", "empty_directory"}) {
        const auto name = QString::fromLatin1(column);
        if (fields.contains(name))
            continue;
        const auto type = name.startsWith("volume") || name == "normalized" || name == "parent"
                              ? " TEXT NOT NULL DEFAULT ''"
                          : name == "size" || name == "empty_directory" ? " INTEGER NOT NULL DEFAULT -1"
                                                                        : " INTEGER NOT NULL DEFAULT 0";
        const auto sql = QByteArray("ALTER TABLE files ADD COLUMN ") + column + type;
        foradeck::sqlite_execute(db, sql.constData());
    }
    foradeck::sqlite_execute(db, "CREATE INDEX IF NOT EXISTS files_parent ON files(parent)");
    file_index::prepare_names(db);
    if (!fields.contains("normalized"))
        foradeck::sqlite_execute(db, "DELETE FROM scan_state");
    foradeck::sqlite_execute(db, "COMMIT");
}
void FileManager::initialize_index() {
    storage_offline = !index_storage::available(database_path);
    if (!storage_offline)
        offline_reported = false;
    if (storage_offline) {
        state = tr("Reconnect the search drive, then choose Retry in Local data.");
        return;
    }
    // Create the small schema before workers are started; all enumeration and queries run off the GUI thread.
    try {
        QDir().mkpath(profile_directory);
        auto db = open_index(database_path, true);
        file_index::prepare_catalog(db.get());
        synchronize_saved(db.get());
    } catch (const std::exception &e) {
        state = QString::fromUtf8(e.what());
    }
}
FileManager::~FileManager() {
    shutdown();
}
void FileManager::shutdown() {
    migration_pool.waitForDone();
    mode = file_search_mode::off;
    stop_watching();
    if (watch) {
        watch_thread.quit();
        watch_thread.wait();
        watch = nullptr;
    }
    model_files->cancel();
    ++content_generation;
    refresh.stop();
    source_poll.stop();
    progress_timer.stop();
    rescan_pending = false;
    pending_volume_change = false;
    ++*scan_generation;
    ++*query_generation;
    text_pool.waitForDone();
    content_pool.waitForDone();
    scan_pool.clear();
    scan_pool.waitForDone();
    recent_pool.waitForDone();
    // Mutation tasks must drain even when their GUI completion callbacks cannot run during shutdown.
    query_pool.waitForDone();
    while (!pending_writes.isEmpty()) {
        auto *watcher = pending_writes.takeFirst();
        const auto result = watcher->result();
        delete watcher;
        --pending_saves;
        publish_save(result, true);
    }
}
QStringList FileManager::persisted_saved_paths() const {
    if (!saved_synchronized.load())
        return initial_paths;
    if (moving || !index_storage::available(database_path)) {
        auto paths = saved_keys.values();
        paths.sort();
        return paths;
    }
    auto db = open_index(database_path);
    return saved_paths(db.get());
}
file_search_mode FileManager::mode_from_setting(const QString &value) {
    if (value == "selected")
        return file_search_mode::selected;
    if (value == "basic")
        return file_search_mode::basic;
    if (value == "full")
        return file_search_mode::full;
    return file_search_mode::off;
}

void FileManager::set_recent_filter(const QStringList &hidden_folders, const qint64 cleared_at_ms) {
    auto folders = normalized_exclusions(hidden_folders);
    const auto cutoff = qMax<qint64>(0, cleared_at_ms);
    if (folders == hidden_recent && cutoff == recent_cutoff)
        return;
    hidden_recent = std::move(folders);
    recent_cutoff = cutoff;
    ++*query_generation;
    emit changed();
}

void FileManager::stop_watching() {
    ++*watch_generation;
    fresh_paths.clear();
    waiting_files.clear();
    watch_limit = false;
    writing_files = 0;
    if (watch)
        QMetaObject::invokeMethod(watch, &FileWatch::stop, Qt::QueuedConnection);
}

namespace {
QStringList personal_folders(const std::function<QPair<QStringList, QStringList>()> &provider) {
    if (provider)
        return provider().second;
    QStringList folders;
    for (const auto type :
         {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation}) {
        const auto directory = QStandardPaths::writableLocation(type);
        if (!directory.isEmpty())
            folders.append(identity(directory));
    }
    return folders;
}

QHash<QString, QStringList> live_sources(file_search_mode mode, QStringList selected,
                                         const QVector<file_index_source> &sources,
                                         const std::function<QPair<QStringList, QStringList>()> &provider) {
    // Limit live monitoring to explicitly selected folders and the standard
    // personal folders in Basic. Full-disk scans keep their own schedule.
    if (mode == file_search_mode::basic)
        selected += personal_folders(provider);
    QHash<QString, QStringList> approved;
    for (const auto &source : sources)
        if (selected.contains(source.root) && source.depth < 0 && source.state != "unavailable" &&
            !source.volume_root.isEmpty() && !source.volume_device.isEmpty())
            approved.insert(source.root, {source.volume_root, source.volume_device});
    return approved;
}
}

void FileManager::watch_folders() {
    auto approved = live_sources(mode, custom_roots, source_states, source_provider);
    QHash<QString, int> journal_roots;
#ifdef Q_OS_WIN
    // A drive cursor can add a metadata watch, never a content grant.
    if (!source_provider && metadata_service::enabled())
        for (const auto &source : source_states) {
            if (!source.journaled || source.state == "unavailable" || source.volume_device.isEmpty())
                continue;
            if (approved.contains(source.root) ||
                (mode != file_search_mode::selected && source.root == source.volume_root)) {
                approved.insert(source.root, {source.volume_root, source.volume_device});
                journal_roots.insert(source.root, source.depth);
            }
        }
#endif
    if (approved.isEmpty())
        return;
    if (!watch) {
        watch = new FileWatch(watch_generation, budget);
        watch->moveToThread(&watch_thread);
        connect(&watch_thread, &QThread::finished, watch, &QObject::deleteLater);
        connect(watch, &FileWatch::updated, this, [this](quint64 revision, const QStringList &paths) {
            if (revision != watch_generation->load())
                return;
            if (analyzing && requests && !paths.isEmpty())
                requests->append(paths);
            if (paths.isEmpty() || fresh_paths.size() + paths.size() > 1024)
                full_refresh = true;
            for (const auto &path : paths)
                if (fresh_paths.size() < 1024)
                    fresh_paths.insert(path);
            emit index_refreshed();
        });
        connect(watch, &FileWatch::folders_updated, this, [this](quint64 revision) {
            if (revision == watch_generation->load())
                emit changed();
        });
        connect(watch, &FileWatch::coverage, this,
                [this](quint64 revision, int count, const QStringList &paths, bool limited) {
                    if (revision != watch_generation->load())
                        return;
                    waiting_files = paths;
                    writing_files = count;
                    watch_limit = limited;
                    emit status_changed();
                });
        connect(watch, &FileWatch::failed, this, [this](quint64 revision, const QString &failure) {
            if (revision != watch_generation->load())
                return;
            state = QCoreApplication::translate("Fora.Deck", "File index error: %1").arg(failure);
            emit status_changed();
        });
        connect(watch, &FileWatch::reconcile_required, this, [this](quint64 revision, const QStringList &roots) {
            // A failed journal read must not immediately try the same failing provider.
            if (revision == watch_generation->load() && is_enabled() && !scanning && !roots.isEmpty())
                start_scan(roots, false, false);
        });
        watch_thread.start();
    }
    QMetaObject::invokeMethod(
        watch,
        [watch = watch, revision = watch_generation->load(), path = database_path, key = scope,
         approved = std::move(approved), excluded = excluded_paths,
         journal_roots = std::move(journal_roots)]() mutable {
            watch->start(revision, path, key, std::move(approved), excluded, journal_roots);
        },
        Qt::QueuedConnection);
}

void FileManager::load_source_states() {
    source_states.clear();
    auto db = open_index(database_path);
    foradeck::SqliteStatement rows(db.get(),
                                   "SELECT s.root,s.depth,s.volume_root,s.volume_device,s.attempted,s.completed,"
                                   "s.state,s.issues,j.position IS NOT NULL "
                                   "FROM index_sources s LEFT JOIN index_journals j ON j.root=s.root AND "
                                   "j.scope=s.scope WHERE s.scope=? ORDER BY s.root");
    rows.bind(1, scope);
    while (rows.next()) {
        file_index_source source{rows.qtext(0),      static_cast<int>(rows.number(1)),
                                 rows.qtext(2),      rows.qtext(3),
                                 rows.number(4),     rows.number(5),
                                 rows.qtext(6),      {},
                                 rows.number(8) != 0};
        for (const auto &entry : QJsonDocument::fromJson(rows.qtext(7).toUtf8()).array())
            source.unavailable_directories.append(entry.toString());
        source_states.append(std::move(source));
    }
}

QString FileManager::diagnostics_text() const {
    QStringList lines{status()};
    if (!is_enabled())
        return lines.join('\n');
    if (source_states.isEmpty())
        lines.append(QCoreApplication::translate("Fora.Deck", "No completed source scan. Refresh required."));
    const auto date = [](const qint64 value) {
        return value ? QLocale{}.toString(QDateTime::fromMSecsSinceEpoch(value), QLocale::ShortFormat)
                     : QCoreApplication::translate("Fora.Deck", "Never");
    };
    for (const auto &source : source_states) {
        const bool stale =
            !source.completed || QDateTime::currentMSecsSinceEpoch() - source.completed >= refresh_interval_ms;
        const auto description =
            source.state == "unavailable"
                ? QCoreApplication::translate("Fora.Deck", "Source unavailable; cached results retained")
            : source.state != "complete" || stale
                ? QCoreApplication::translate("Fora.Deck", "Refresh required; search may be incomplete")
                : QCoreApplication::translate("Fora.Deck", "Last scan complete");
        lines.append('\n' + QDir::toNativeSeparators(source.root) + " — " + description);
        if (source.journaled && source.state != "unavailable")
            lines.append(tr("NTFS changes recorded for this folder."));
        lines.append(QCoreApplication::translate("Fora.Deck", "Last attempt: %1. Last complete scan: %2.")
                         .arg(date(source.attempted), date(source.completed)));
        if (!source.unavailable_directories.isEmpty()) {
            lines.append(QCoreApplication::translate("Fora.Deck", "Unavailable folders: %1")
                             .arg(source.unavailable_directories.size()));
            for (const auto &directory : source.unavailable_directories.mid(0, 200))
                lines.append("  " + QDir::toNativeSeparators(directory));
            if (source.unavailable_directories.size() > 200)
                lines.append(QCoreApplication::translate("Fora.Deck", "Only the first 200 folders are shown."));
        }
    }
    return lines.join('\n');
}

bool content_scope::allows(const QString &path) const {
    if (roots.isEmpty() || !QFileInfo(path).isAbsolute())
        return false;
    const auto key_path = identity(path);
    if (!std::ranges::any_of(roots, [&](const auto &root) { return contains_path(root, key_path); }) ||
        excluded_path(exclusions, key_path))
        return false;
    const QFileInfo file(path);
    if (!content_index::supported(path))
        return false;
    const auto canonical = file.canonicalFilePath();
    if (canonical.isEmpty() || identity(canonical) != key_path || file.isSymLink() || file.isHidden())
        return false;
    auto directory = file.absoluteDir();
    int depth = 0;
    for (;;) {
        const QFileInfo info(directory.absolutePath());
        if (!traversable_directory(info) || info.isHidden())
            return false;
        const auto root = identity(info.absoluteFilePath());
        const auto maximum = depths.value(root, -1);
        if (roots.contains(root) && (maximum < 0 || depth <= maximum)) {
            const auto approved = volumes.value(root).toString();
            return !approved.isEmpty() && FileManager::content_volume(path) == approved;
        }
        if (!directory.cdUp())
            return false;
        ++depth;
    }
}

content_scope FileManager::analysis_scope() const {
    content_scope area{database_path, scope, {}, excluded_paths};
    area.features = content.features;
    if (content_paused() || background_paused())
        area.fresh = fresh_paths;
    if (!is_enabled() || !content.enabled)
        return area;
    if (!content.follow_files) {
        area.roots = content.roots;
        area.volumes = content.volumes;
        return area;
    }
    // Reuse the scanner's actual boundaries. Basic includes both recursive folders
    // and shallow drive roots, which must never silently become recursive grants.
    for (const auto &source : source_states) {
        if (source.state == "unavailable" || source.volume_device.isEmpty() || source.root.isEmpty() ||
            excluded_path(excluded_paths, source.root))
            continue;
        area.roots.append(source.root);
        area.volumes.insert(source.root, source.volume_device);
        area.depths.insert(source.root, source.depth);
    }
    return area;
}

QString FileManager::content_volume(const QString &path) {
    const auto volume = volume_identity(path);
    return volume.size() == 2 ? volume.last() : QString{};
}

void FileManager::configure(const file_search_mode selected_mode, const QStringList &roots,
                            const QStringList &exclusions, content_settings analysis) {
    // Disabling search keeps the cache. A narrower grant on re-enable must
    // still revoke prior access, even if indexing had been switched off.
    if (moving)
        return;
    const auto approved_roots = [](const QStringList &paths) {
        QStringList result;
        for (const auto &path : paths) {
            if (path.trimmed().isEmpty() || !QFileInfo(path).isAbsolute())
                continue;
            const auto canonical = QFileInfo(path).canonicalFilePath();
            // A previously approved folder can be replaced by a link while the application is closed.
            if (!canonical.isEmpty() &&
                (identity(canonical) != identity(path) || !traversable_directory(QFileInfo(path))))
                continue;
            result.append(identity(canonical.isEmpty() ? path : canonical));
        }
        result.removeDuplicates();
        result.sort();
        return result;
    };
    analysis.roots = approved_roots(analysis.roots);
    // Keep an analysis approval independent of later filename scans on a replacement volume.
    if (analysis.volumes.isEmpty())
        for (const auto &root : std::as_const(analysis.roots))
            analysis.volumes.insert(root, content_volume(root));
    auto next_roots = approved_roots(roots + analysis.roots);
    auto next_exclusions =
        normalized_exclusions(exclusions + QStringList{QDir(profile_directory).filePath("smart-search")});
    // Saving only a budget or a list of games must not discard an active manual pass.
    if (analyzing && selected_mode == mode && next_roots == custom_roots && next_exclusions == excluded_paths &&
        analysis == content) {
        emit configuration_changed();
        return;
    }
    retry_paths.clear();
    const bool following = content.follow_files;
    stop_watching();
    mode = selected_mode;
    pending_volume_change = false;
    const auto old_roots = content.roots;
    const auto old_scope = scope;
    const auto old_exclusions = excluded_paths;
    duplicate_check.reset();
    content = std::move(analysis);
    manual_pending = content.manual;
    // Pausing or disabling analysis must not remove filename matches from an approved folder.
    custom_roots = std::move(next_roots);
    excluded_paths = std::move(next_exclusions);
    ++*scan_generation;
    ++*query_generation;
    progress_timer.stop();
    const auto scope_data = QString::number(static_cast<int>(mode)) + '\n' + custom_roots.join('\n') +
                            "\n--exclusions--\n" + excluded_paths.join('\n');
    scope = QString::fromLatin1(QCryptographicHash::hash(scope_data.toUtf8(), QCryptographicHash::Sha256).toHex());
    refresh.stop();
    source_poll.stop();
    last_refresh = 0;
    checking_links = false;
    bool cached_scan = false;
    source_states.clear();
    if (is_enabled()) {
        try {
            auto db = open_index(database_path);
            foradeck::SqliteStatement completed(db.get(), "SELECT completed FROM scan_state WHERE scope=?");
            completed.bind(1, scope);
            if (completed.next()) {
                last_refresh = completed.number(0);
                cached_scan = true;
            }
            load_source_states();
            if (!source_states.isEmpty() &&
                std::ranges::any_of(source_states, [](const auto &source) { return source.state != "complete"; })) {
                // A failed full attempt is also a retry boundary. A partial return of one drive
                // must not postpone enumeration of the other sources.
                const auto oldest = std::ranges::min_element(source_states, {}, &file_index_source::attempted);
                last_refresh = qMax(last_refresh, oldest->attempted);
            }
        } catch (const std::exception &e) {
            emit error(QString::fromUtf8(e.what()));
        }
    }
    const bool overdue = last_refresh <= QDateTime::currentMSecsSinceEpoch() - refresh_interval_ms;
    rescan_pending = is_enabled() && (scanning || !cached_scan || source_states.isEmpty() || overdue);
    checking_links = is_enabled() && !rescan_pending;
    if (storage_offline) {
        state = tr("Reconnect the search drive, then choose Retry in Local data.");
        source_poll.start();
        emit status_changed();
        if (mode != file_search_mode::off && !offline_reported) {
            offline_reported = true;
            QTimer::singleShot(0, this, [this] {
                if (storage_offline)
                    emit error(state);
            });
        }
    } else if (!is_enabled()) {
        state = QCoreApplication::translate("Fora.Deck", "File search is off");
        emit status_changed();
    }
    const auto revoked =
        is_enabled() &&
        ((following && !content.follow_files) ||
         (!content.follow_files && !old_roots.isEmpty() &&
          std::ranges::any_of(old_roots, [&](const auto &root) { return !content.roots.contains(root); })) ||
         ((!old_roots.isEmpty() || following) && old_scope != scope &&
          std::ranges::any_of(excluded_paths, [&](const auto &path) { return !old_exclusions.contains(path); })));
    reset_content(revoked && (clearing || analyzing || content_pool.activeThreadCount() ||
                              content_index::has_files(database_path)));
    emit configuration_changed();
    emit changed();
    if (is_enabled()) {
        source_poll.start();
        QTimer::singleShot(0, this, &FileManager::check_sources);
    }
    if (rescan_pending && !scanning)
        start_scan();
    else if (checking_links)
        verify_cached_links();
}

void FileManager::verify_cached_links() {
    state = tr("Checking indexed files…");
    emit status_changed();
    const auto expected = scan_generation->load();
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, expected] {
        const auto failure = watcher->result();
        watcher->deleteLater();
        if (expected != scan_generation->load())
            return;
        checking_links = false;
        if (scanning)
            return;
        state = failure.isEmpty() ? tr("Indexed files checked.")
                                  : QCoreApplication::translate("Fora.Deck", "File index error: %1").arg(failure);
        emit status_changed();
        emit changed();
        watch_folders();
        refresh_content();
        schedule_refresh();
    });
    const auto watched = content_available() && !content_paused() && !background_paused()
                             ? live_sources(mode, custom_roots, source_states, source_provider).keys()
                             : QStringList{};
    QStringList covered;
#ifdef Q_OS_WIN
    if (!source_provider && metadata_service::enabled())
        for (const auto &source : source_states)
            if (source.journaled && source.state == "complete" && !source.volume_device.isEmpty())
                covered.append(source.root);
#endif
    watcher->setFuture(QtConcurrent::run(
        &scan_pool,
        [path = database_path, key = scope, expected, generation = scan_generation, watched, covered,
         all_covered = !covered.isEmpty() && covered.size() == source_states.size(),
         area = analysis_scope()]() -> QString {
            // The first journal poll is immediate and falls back to a scan on any gap.
            if (all_covered)
                return {};
            try {
                auto db = open_index(path);
                QStringList missing;
                QVector<file_index::entry> edited;
                QElapsedTimer observed;
                QHash<QString, QStringList> checked_parents;
                {
                    foradeck::SqliteStatement rows(
                        db.get(),
                        "SELECT path,volume_root,volume_device,revision FROM files WHERE scope=? ORDER BY path");
                    rows.bind(1, key);
                    while (rows.next()) {
                        if (generation->load() != expected)
                            return {};
                        const auto file = rows.qtext(0);
                        // Journal catch-up validates only changed folders. Losing the cursor
                        // schedules an ordinary scan before the subscription resumes.
                        if (std::ranges::any_of(covered,
                                                [&](const QString &root) { return contains_path(root, file); }))
                            continue;
                        // Recover edits made while closed as part of this link check.
                        // A valid change stamp also confirms the path exists. Leave
                        // larger imports to the ordinary background reconciliation.
                        if (!watched.isEmpty() && edited.size() < 1024 && rows.number(3) &&
                            std::ranges::any_of(watched, [&](const auto &root) { return contains_path(root, file); })) {
                            const auto revision = file_revision(file);
                            if (revision) {
                                if (revision != rows.number(3) && area.allows(file)) {
                                    const QFileInfo info(file);
                                    edited.append({file,
                                                   {},
                                                   rows.qtext(1),
                                                   rows.qtext(2),
                                                   info.size(),
                                                   info.lastModified().toMSecsSinceEpoch(),
                                                   revision});
                                    observed.start();
                                }
                                continue;
                            }
                        }
                        std::error_code error;
                        const auto status = std::filesystem::symlink_status(filesystem_path(file), error);
                        if (status.type() != std::filesystem::file_type::not_found ||
                            (error && error != std::errc::no_such_file_or_directory))
                            continue;
                        const QStringList recorded{rows.qtext(1), rows.qtext(2)};
                        if (recorded.front().isEmpty() || recorded.back().isEmpty())
                            continue;
                        // A missing mount, a new disk or denied access cannot prove a deletion.
                        // Only enumerate parents with a missing entry, never a healthy subtree.
                        const auto parent = QFileInfo(file).absolutePath();
                        if (!checked_parents.contains(parent)) {
                            checked_parents.insert(parent, {});
                            if (!traversable_directory(QFileInfo(parent)) || volume_identity(parent) != recorded)
                                continue;
                            std::filesystem::directory_iterator entries(filesystem_path(parent), error);
                            for (; !error && entries != std::filesystem::directory_iterator{}; entries.increment(error))
                                if (generation->load() != expected)
                                    return {};
                            if (!error && volume_identity(parent) == recorded)
                                checked_parents[parent] = recorded;
                        }
                        if (checked_parents.value(parent) == recorded)
                            missing.append(file);
                    }
                }
                if (!edited.isEmpty()) {
                    // No transaction is held while a save can still be in progress.
                    while (observed.elapsed() < file_index::settle_ms) {
                        if (generation->load() != expected)
                            return {};
                        QThread::msleep(20);
                    }
                    edited.removeIf([&](const auto &item) {
                        if (generation->load() != expected || !area.allows(item.path) ||
                            !can_open(item.path, item.volume_root, item.volume_device))
                            return true;
                        const QFileInfo info(item.path);
                        return info.size() != item.size || info.lastModified().toMSecsSinceEpoch() != item.modified ||
                               file_revision(item.path) != item.revision;
                    });
                }
                if (!missing.isEmpty() || !edited.isEmpty()) {
                    foradeck::sqlite_execute(db.get(), "BEGIN IMMEDIATE");
                    foradeck::SqliteStatement update(db.get(),
                                                     "UPDATE files SET size=?,modified=?,revision=?,observed=? "
                                                     "WHERE scope=? AND path=? AND volume_root=? AND volume_device=?");
                    const auto now = QDateTime::currentMSecsSinceEpoch();
                    for (const auto &item : std::as_const(edited)) {
                        if (generation->load() != expected)
                            return {};
                        update.bind(1, item.size);
                        update.bind(2, item.modified);
                        update.bind(3, item.revision);
                        update.bind(4, now);
                        update.bind(5, key);
                        update.bind(6, item.path);
                        update.bind(7, item.volume_root);
                        update.bind(8, item.volume_device);
                        update.next();
                        update.reset();
                    }
                    foradeck::SqliteStatement erase(db.get(), "DELETE FROM files WHERE scope=? AND path=? "
                                                              "AND NOT EXISTS(SELECT 1 FROM saved WHERE path=?)");
                    for (const auto &file : std::as_const(missing)) {
                        if (generation->load() != expected)
                            return {};
                        if (QFileInfo::exists(file))
                            continue;
                        erase.bind(1, key);
                        erase.bind(2, file);
                        erase.bind(3, file);
                        erase.next();
                        erase.reset();
                    }
                    foradeck::sqlite_execute(db.get(), "COMMIT");
                }
            } catch (const std::exception &error) {
                return QString::fromUtf8(error.what());
            }
            return {};
        }));
}
bool FileManager::content_available() const {
    return content.enabled && is_enabled() && (content.follow_files || !content.roots.isEmpty()) && !clearing &&
           !model_files->releasing();
}

QString FileManager::content_status() const {
    if (model_files->releasing())
        return model_files->status();
    if (clearing)
        return tr("Clearing the content index…");
    if (!analysis_error.isEmpty())
        return analysis_error;
    if (!content.enabled)
        return tr("Smart search is off. The index stays on disk until you clear it.");
    if (!content.follow_files && content.roots.isEmpty())
        return tr("Choose folders and save your settings.");
    if (!is_enabled())
        return QCoreApplication::translate("Fora.Deck", "Enable file search to index these folders.");
    if (content.paused)
        return tr("Paused. You can still search indexed files.");
    if (manual_pending)
        return tr("Manual mode. Resume indexing for one pass.");
    if (game_running)
        return tr("Waiting for the selected applications to close.");
    if (waiting_for_idle)
        return tr("Waiting for five minutes of inactivity.");
    if (governor.current().suspended) {
        using enum processing_budget::constraint;
        if (governor.current().reason == memory || governor.current().reason == graphics_memory)
            return tr("Waiting for more free memory.");
        return tr("Waiting for system load to fall.");
    }
    if (checking_links)
        return tr("Checking indexed files…");
    if (progress.quota_reached)
        return tr("Index size limit reached. Raise the limit or clear the index.");
    if (scanning || rescan_pending)
        return tr("Waiting for the file index…");
    if (!analyzing && !progress.total)
        return tr("No supported files found. Check folder access and exclusions.");
    return (analyzing ? tr("Indexing files. %1 of %2 ready, %3 skipped.")
                      : tr("Files indexed. %1 of %2 ready, %3 skipped."))
               .arg(progress.ready)
               .arg(progress.total)
               .arg(progress.skipped) +
           (progress.reused ? tr(" Reused from disk: %1.").arg(progress.reused) : QString{});
}

void FileManager::release_sessions() {
    session_idle.stop();
    if (language)
        text_pool.start([old = std::move(language)]() mutable { old.reset(); });
}

bool FileManager::needs_sample() const {
    return is_enabled() && (analyzing || indexing_names() || governor.current().suspended || language ||
                            receivers(SIGNAL(processing_changed())) > 0);
}

void FileManager::sample_processing(processing_budget::reading sample) {
    load = std::move(sample);
    update_budget(background_paused(), true);
}

void FileManager::set_processing_limits(const processing_budget::preferences &value) {
    if (limits != value) {
        limits = value;
        update_budget(background_paused());
    }
}

void FileManager::accelerate(bool enabled) {
    if (enabled && (!analyzing || content_paused() || background_paused() || progress.quota_reached))
        return;
    if (boosted != enabled) {
        boosted = enabled;
        update_budget(background_paused());
    }
}

void FileManager::set_background_pause(const bool game, const bool waiting, const bool other_game) {
    if (game == game_running && waiting == waiting_for_idle && other_game == game_detected)
        return;
    const auto was_paused = background_paused();
    game_running = game;
    waiting_for_idle = waiting;
    game_detected = other_game;
    update_budget(was_paused);
    if (was_paused && background_paused())
        emit content_status_changed();
}

void FileManager::update_budget(bool was_paused, bool new_sample) {
    // All current background engines run on the CPU, including Whisper with -ng.
    governor.update(limits, load, game_detected || game_running, boosted, false, new_sample);
    budget->apply(governor.current());
    if (governor.current().release_sessions)
        release_sessions();
    if (was_paused != background_paused()) {
        if (background_paused()) {
            ++content_generation;
            analyzing = false;
            refresh_pending = false;
            full_refresh = true;
            requests.reset();
        }
        if (!progress.quota_reached)
            refresh_content();
        else
            emit content_status_changed();
    }
    emit processing_changed();
}

void FileManager::pause_content(const bool paused) {
    if (content_paused() == paused)
        return;
    manual_pending = false;
    content.paused = paused;
    if (paused) {
        accelerate(false);
        ++content_generation;
        analyzing = false;
        refresh_pending = false;
        full_refresh = true;
        requests.reset();
    }
    emit content_pause_changed(paused);
    refresh_content();
    emit content_index_changed();
}

void FileManager::reconnect_indexes() {
    if (is_saving())
        return;
    if (!storage_offline) {
        if (!index_storage::available(database_path))
            check_sources();
        else
            emit configuration_changed();
        return;
    }
    database_path = index_storage::location(profile_directory);
    initialize_index();
    if (storage_offline) {
        emit error(state);
        return;
    }
    configure(mode, custom_roots, excluded_paths, content);
}

void FileManager::move_indexes(const QString &folder) {
    if (storage_offline || folder.isEmpty())
        return;
    change_location(folder, false);
}

void FileManager::rebuild_indexes() {
    if (index_storage::available(database_path)) {
        reconnect_indexes();
        return;
    }
    change_location(profile_directory, true);
}

void FileManager::change_location(const QString &folder, bool rebuild) {
    if (is_saving() || clearing)
        return;
    moving = true;
    stop_watching();
    ++*scan_generation;
    ++*query_generation;
    refresh.stop();
    source_poll.stop();
    progress_timer.stop();
    checking_links = false;
    rescan_pending = false;
    reset_content(false);
    state = tr("Moving search indexes…");
    emit busy_changed();
    emit status_changed();
    emit configuration_changed();
    auto *transfer = new QFutureWatcher<index_storage::result>(this);
    connect(transfer, &QFutureWatcherBase::finished, this, [this, transfer, rebuild] {
        auto result = transfer->result();
        transfer->deleteLater();
        if (!result.database.isEmpty()) {
            database_path = result.database;
            if (rebuild) {
                initial_paths = saved_keys.values();
                initial_paths.sort();
                query_volumes = saved_volumes;
                saved_synchronized.store(false);
                initialize_index();
            }
        }
        moving = false;
        const bool pending = manual_pending;
        configure(mode, custom_roots, excluded_paths, content);
        manual_pending = pending;
        emit busy_changed();
        if (!result.error.isEmpty())
            emit error(result.error);
    });
    transfer->setFuture(QtConcurrent::run(&migration_pool, [this, folder, rebuild] {
        if (watch)
            QMetaObject::invokeMethod(watch, &FileWatch::stop, Qt::BlockingQueuedConnection);
        scan_pool.waitForDone();
        text_pool.waitForDone();
        content_pool.waitForDone();
        query_pool.waitForDone();
        recent_pool.waitForDone();
        return index_storage::move(profile_directory, database_path, folder, rebuild);
    }));
}

void FileManager::clear_content_index() {
    if (moving || storage_offline)
        return;
    if (!content.paused) {
        content.paused = true;
        emit content_pause_changed(true);
    }
    ++*query_generation;
    reset_content(true);
    emit configuration_changed();
    emit changed();
}

void FileManager::reset_content(const bool clear) {
    accelerate(false);
    ++content_generation;
    analyzing = false;
    refresh_pending = false;
    full_refresh = true;
    requests.reset();
    progress = {};
    analysis_error.clear();
    release_sessions();
    if (clearing)
        return;
    if (!clear) {
        refresh_content();
        return;
    }
    clearing = true;
    emit content_status_changed();
    // An in-flight decoder must finish and all readers must close before removing SQLite's sidecars.
    content_pool.start([this] {
        text_pool.waitForDone();
        const auto cleared = content_index::clear(database_path);
        QMetaObject::invokeMethod(
            this,
            [this, cleared] {
                clearing = false;
                if (cleared)
                    refresh_content();
                else {
                    analysis_error = tr("Could not clear the content index. Try again.");
                    emit content_status_changed();
                }
                emit configuration_changed();
                emit changed();
            },
            Qt::QueuedConnection);
    });
}

void FileManager::refresh_content() {
    // A watcher update appends work. Only a permission change, pause or
    // shutdown may invalidate a decoder working on an unrelated revision.
    if (analyzing) {
        refresh_pending = true;
        return;
    }
    const auto revision = content_generation.load();
    analyzing = content_available() && !content_paused() && !background_paused() && !scanning && !checking_links &&
                !rescan_pending;
    emit content_status_changed();
    if (!analyzing)
        return;
    analysis_error.clear();
    auto area = analysis_scope();
    area.fresh = std::exchange(fresh_paths, {});
    area.retry = std::exchange(retry_paths, {});
    area.fresh.unite(area.retry);
    area.changed_only =
        !std::exchange(full_refresh, false) && !area.fresh.isEmpty() && !content.manual && !progress.quota_reached;
    requests = std::make_shared<content_queue::Requests>();
    area.requests = requests;
    // Automatic analysis can wait for the watcher's next notification. A manual
    // one-off pass has no such follow-up and reads the current version directly.
    const auto watched = watch && !content.manual
                             ? live_sources(mode, custom_roots, source_states, source_provider).keys()
                             : QStringList{};
    std::optional<QString> speech_pack;
    if (area.features.managed_speech && !area.features.speech_model.isEmpty() &&
        model_files->external_speech().isEmpty())
        speech_pack = model_files->selected(model_task::speech);
    content_pool.start([this, area = std::move(area), folder = model_files->directory(), revision, speech_pack,
                        visual = ContentWorker::available() && model_files->installed(), watched] {
        const processing_budget::Scope workload(budget);
        const auto cancelled = [this, revision] { return content_generation.load() != revision; };
        if (cancelled())
            return;
        if (speech_pack && !ContentModels::verify_speech(*speech_pack, area.features.speech_model, cancelled)) {
            QMetaObject::invokeMethod(
                this,
                [this, revision] {
                    if (content_generation.load() != revision)
                        return;
                    model_files->report_invalid(model_task::speech);
                    content.features.speech_model.clear();
                    ++*query_generation;
                    reset_content(false);
                    emit configuration_changed();
                    emit changed();
                },
                Qt::QueuedConnection);
            return;
        }
        QElapsedTimer updates;
        updates.start();
        bool fresh_pending = !area.fresh.isEmpty();
        const auto report = [this, revision, &updates,
                             &fresh_pending](const content_progress &value, bool finished = false,
                                             const QString &failure = {}, bool model_failed = false) {
            const bool fresh_ready = fresh_pending && value.ready > value.reused;
            if (fresh_ready)
                fresh_pending = false;
            const bool update_results = updates.elapsed() >= 2500;
            if (update_results)
                updates.restart();
            QMetaObject::invokeMethod(
                this,
                [this, revision, value, update_results, fresh_ready, finished, failure, model_failed] {
                    if (revision != content_generation.load())
                        return;
                    const bool first = progress.ready == 0 && value.ready > 0;
                    const bool added = value.ready - value.reused > progress.ready - progress.reused;
                    progress = value;
                    analyzing = !finished;
                    const bool again =
                        finished && std::exchange(refresh_pending, false) && !value.quota_reached && failure.isEmpty();
                    if (finished && !again && content.manual && !value.quota_reached)
                        manual_pending = true;
                    if (finished) {
                        if (!again)
                            accelerate(false);
                        requests.reset();
                        if (!failure.isEmpty() || value.quota_reached)
                            full_refresh = true;
                    }
                    analysis_error = failure;
                    if (model_failed)
                        model_files->report_invalid();
                    emit content_status_changed();
                    if (first || finished || fresh_ready || (added && update_results))
                        emit content_index_changed();
                    if (again && revision == content_generation.load())
                        refresh_content();
                },
                Qt::QueuedConnection);
        };
        try {
            ContentWorker encoder(folder);
            content_index::encoder analyze;
            content_index::video_encoder analyze_video;
            bool failed = false;
            if (visual) {
                analyze = [&](const QString &file) -> QVector<content_index::frame> {
                    if (failed || cancelled())
                        return {};
                    try {
                        return {{-1, encoder.image(file)}};
                    } catch (const std::exception &) {
                        failed = true;
                        return {};
                    }
                };
                analyze_video = [&](const QString &file,
                                    QVector<content_index::frame> &checkpoint) -> QVector<content_index::frame> {
                    if (failed || cancelled())
                        return {};
                    try {
                        const auto initial = file_revision(file);
                        QElapsedTimer clock;
                        clock.start();
                        const auto obsolete = [&] {
                            if (cancelled())
                                return true;
                            if (clock.elapsed() < 500)
                                return false;
                            clock.restart();
                            return initial != file_revision(file);
                        };
                        return content_video::extract(file, encoder, obsolete, &checkpoint);
                    } catch (const std::exception &) {
                        failed = true;
                        return {};
                    }
                };
            }
            const auto stats = content_index::refresh(area, analyze, cancelled, report, analyze_video, watched);
            if (!cancelled())
                report(stats, true, {}, failed);
        } catch (const std::exception &) {
            report({}, true,
                   QStorageInfo(area.database).bytesAvailable() < 64 * 1024 * 1024
                       ? tr("Not enough disk space for the content index.")
                       : tr("Content indexing failed. Check the model and folder access."));
        }
    });
}

void FileManager::schedule_refresh() {
    if (!is_enabled())
        return;
    const auto elapsed = QDateTime::currentMSecsSinceEpoch() - qMax<qint64>(0, last_refresh);
    refresh.start(static_cast<int>(last_refresh && elapsed > 0 ? qMax<qint64>(1, refresh_interval_ms - elapsed)
                                                               : refresh_interval_ms));
}
void FileManager::rescan_source(const QString &path) {
    if (!is_enabled() || scanning || checking_sources || checking_links)
        return;
    const auto selected = std::ranges::find(source_states, identity(path), &file_index_source::root);
    if (selected == source_states.end() || excluded_path(excluded_paths, selected->root) ||
        volume_identity(selected->root) != QStringList{selected->volume_root, selected->volume_device})
        return;
    start_scan({selected->root});
}
void FileManager::prioritize(const QString &path) {
    if (!content_available() || !analysis_scope().allows(path))
        return;
    const auto key = identity(path);
    if (analyzing && requests)
        requests->prioritize(key);
    retry_paths.insert(key);
    refresh_content();
}

void FileManager::rescan() {
    if (!is_enabled())
        return;
    if (scanning) {
        rescan_pending = true;
        pending_volume_change = true;
        return;
    }
    start_scan({}, true);
}

void FileManager::refresh_after_service_install() {
    if (!is_enabled())
        return;
    // Installation can finish during the first scan. Keep its writes and any explicit
    // refresh request, but never authorize a replacement drive on the user's behalf.
    if (scanning) {
        rescan_pending = true;
        return;
    }
    QStringList roots;
    for (const auto &source : source_states)
        if (!source.journaled && source.state != "unavailable" && !source.volume_device.isEmpty())
            roots.append(source.root);
    if (!roots.isEmpty())
        start_scan(roots);
}

void FileManager::check_sources() {
    if (moving)
        return;
    if (!index_storage::available(database_path)) {
        if (!storage_offline) {
            storage_offline = true;
            offline_reported = true;
            stop_watching();
            refresh.stop();
            ++*scan_generation;
            ++*query_generation;
            rescan_pending = false;
            checking_links = false;
            reset_content(false);
            state = tr("Reconnect the search drive, then choose Retry in Local data.");
            emit configuration_changed();
            emit status_changed();
            emit error(state);
        }
        return;
    }
    if (storage_offline) {
        reconnect_indexes();
        return;
    }
    if (!is_enabled() || scanning || checking_sources)
        return;
    checking_sources = true;
    struct probe_result {
        QVector<file_index_source> sources;
        QStringList returned;
        QString error;
    };
    const auto expected = scan_generation->load();
    auto *watcher = new QFutureWatcher<probe_result>(this);
    connect(watcher, &QFutureWatcher<probe_result>::finished, this, [this, watcher, expected] {
        const auto result = watcher->result();
        watcher->deleteLater();
        checking_sources = false;
        if (expected != scan_generation->load() || !is_enabled())
            return;
        if (!result.error.isEmpty()) {
            state = QCoreApplication::translate("Fora.Deck", "File index error: %1").arg(result.error);
            emit status_changed();
            return;
        }
        source_states = result.sources;
        emit status_changed();
        // A manual full scan or configuration change takes precedence over this probe.
        if (!scanning && !result.returned.isEmpty())
            start_scan(result.returned);
    });
    watcher->setFuture(QtConcurrent::run(
        &scan_pool,
        [path = database_path, scope = scope, sources = source_states, exclusions = excluded_paths,
         include_mounts = mode != file_search_mode::selected, generation = scan_generation, provider = source_provider,
         expected]() mutable -> probe_result {
            probe_result result;
            try {
                auto db = open_index(path);
                for (auto &source : sources) {
                    if (generation->load() != expected)
                        return result;
                    const auto volume = volume_identity(source.root);
                    const bool available = volume.size() == 2 && traversable_directory(QFileInfo(source.root)) &&
                                           QFileInfo(source.root).isReadable() &&
                                           (source.volume_root.isEmpty() ||
                                            volume == QStringList{source.volume_root, source.volume_device});
                    if (available && source.state == "unavailable")
                        result.returned.append(source.root);
                    else if (!available)
                        source.state = "unavailable";
                    foradeck::SqliteStatement update(db.get(),
                                                     "UPDATE index_sources SET state=? WHERE scope=? AND root=?");
                    update.bind(1, source.state);
                    update.bind(2, scope);
                    update.bind(3, source.root);
                    update.next();
                }
                // Newly mounted local volumes are also part of Basic/Full scope.
                if (include_mounts)
                    for (const auto &root : provider ? provider().first : volume_roots())
                        if (!excluded_path(exclusions, root) &&
                            std::none_of(sources.cbegin(), sources.cend(),
                                         [&](const auto &source) { return source.root == root; }))
                            result.returned.append(root);
                result.sources = std::move(sources);
            } catch (const std::exception &error) {
                result.error = QString::fromUtf8(error.what());
            }
            return result;
        }));
}

namespace {
void prune_missing(sqlite3 *db, const QString &scope, qint64 seen, const QHash<QString, QStringList> &directories,
                   const std::function<bool()> &cancelled, const std::function<void(const QString &)> &inspect) {
    if (directories.isEmpty())
        return;
    struct stale_entry {
        QString path;
        QStringList volume;
        qint64 seen;
        qint64 revision;
        qint64 modified;
        qint64 size;
        qint64 observed;
    };
    QString cursor;
    while (!cancelled()) {
        QVector<stale_entry> obsolete;
        QHash<QString, QStringList> current_volumes;
        bool more = false;
        {
            // End the read snapshot before trying to write. FileWatch and confirmed saves can
            // change a row while this thread checks the filesystem, even within the same millisecond.
            foradeck::SqliteStatement rows(
                db, "SELECT path,volume_root,volume_device,seen,revision,modified,size,observed FROM files "
                    "WHERE path>? AND scope=? AND seen<>? AND NOT EXISTS(SELECT 1 FROM saved WHERE path=files.path) "
                    "ORDER BY path LIMIT 512");
            rows.bind(1, cursor);
            rows.bind(2, scope);
            rows.bind(3, seen);
            int count = 0;
            while (!cancelled() && rows.next()) {
                ++count;
                cursor = rows.qtext(0);
                const auto parent = identity(QFileInfo(cursor).absolutePath());
                const auto completed = directories.constFind(parent);
                if (completed == directories.cend())
                    continue;
                const QStringList previous{rows.qtext(1), rows.qtext(2)};
                if (previous != completed.value() || previous.first().isEmpty() || previous.last().isEmpty() ||
                    previous.last().startsWith("session:"))
                    continue;
#ifndef Q_OS_WIN
                if (!previous.last().startsWith("uuid:"))
                    continue;
#endif
                if (!current_volumes.contains(parent))
                    current_volumes.insert(parent, volume_identity(parent));
                if (current_volumes.value(parent) != previous)
                    continue;
                if (inspect)
                    inspect(cursor);
                std::error_code error;
                const auto status = std::filesystem::symlink_status(filesystem_path(cursor), error);
                if (status.type() == std::filesystem::file_type::not_found &&
                    (!error || error == std::errc::no_such_file_or_directory))
                    obsolete.append({cursor, previous, rows.number(3), rows.number(4), rows.number(5), rows.number(6),
                                     rows.number(7)});
            }
            more = count == 512;
        }
        if (!obsolete.isEmpty() && !cancelled()) {
            foradeck::sqlite_execute(db, "BEGIN IMMEDIATE");
            foradeck::SqliteStatement remove(
                db, "DELETE FROM files WHERE path=? AND scope=? AND volume_root=? AND volume_device=? AND seen=? "
                    "AND revision=? AND modified=? AND size=? AND observed=? "
                    "AND NOT EXISTS(SELECT 1 FROM saved WHERE path=files.path)");
            for (const auto &row : std::as_const(obsolete)) {
                remove.bind(1, row.path);
                remove.bind(2, scope);
                remove.bind(3, row.volume.first());
                remove.bind(4, row.volume.last());
                remove.bind(5, row.seen);
                remove.bind(6, row.revision);
                remove.bind(7, row.modified);
                remove.bind(8, row.size);
                remove.bind(9, row.observed);
                remove.next();
                remove.reset();
            }
            foradeck::sqlite_execute(db, cancelled() ? "ROLLBACK" : "COMMIT");
        }
        if (!more)
            break;
    }
}
}

void FileManager::start_scan(const QStringList &only_roots, const bool allow_volume_change, const bool use_service) {
    stop_watching();
    full_refresh = true;
    refresh.stop();
    rescan_pending = false;
    scanning = true;
    indexed->store(0);
    state = QCoreApplication::translate("Fora.Deck", "Indexing files: %1").arg(0);
    progress_timer.start();
    emit status_changed();
    using scan_result = QPair<QString, qint64>;
    const auto expected = scan_generation->load();
    auto *watcher = new QFutureWatcher<scan_result>(this);
    connect(watcher, &QFutureWatcher<scan_result>::finished, this,
            [this, watcher, expected, partial = !only_roots.isEmpty()] {
                const auto result = watcher->result();
                watcher->deleteLater();
                scanning = false;
                progress_timer.stop();
                if (expected == scan_generation->load()) {
                    state = result.first;
                    if (result.second && !partial)
                        last_refresh = result.second;
                    try {
                        load_source_states();
                    } catch (const std::exception &error) {
                        state = QCoreApplication::translate("Fora.Deck", "File index error: %1")
                                    .arg(QString::fromUtf8(error.what()));
                    }
                    emit status_changed();
                    if (!rescan_pending)
                        watch_folders();
                    if (result.second)
                        emit index_refreshed();
                }
                if (rescan_pending) {
                    const auto allow_change = pending_volume_change;
                    pending_volume_change = false;
                    start_scan({}, allow_change);
                } else if (expected == scan_generation->load() && !result.second && is_enabled())
                    refresh.start(refresh_interval_ms);
                else
                    schedule_refresh();
            });
    const auto requested_roots = custom_roots;
    const auto selected_mode = mode;
    const auto exclusions = excluded_paths;
    watcher->setFuture(QtConcurrent::run(
        &scan_pool,
        [path = database_path, scope = scope, requested_roots, selected_mode, exclusions, generation = scan_generation,
         expected, count = indexed, only_roots, allow_volume_change, use_service, provider = source_provider,
         inspect = inspect_index_path, budget = budget]() -> scan_result {
            const processing_budget::Scope workload(budget, processing_budget::activity::names);
#ifndef Q_OS_WIN
            Q_UNUSED(use_service)
#endif
            const auto roots = provider ? provider().first : volume_roots();
            QStringList blocked_mounts;
            if (!provider)
                for (const auto &volume : QStorageInfo::mountedVolumes())
                    if (!local_volume(volume))
                        blocked_mounts.append(identity(volume.rootPath()));
#ifndef Q_OS_WIN
            // Qt may omit virtual filesystems from mountedVolumes().
            blocked_mounts += QStringList{"/proc", "/sys", "/dev"};
#endif
            const auto cancelled = [&] { return generation->load() != expected; };
            try {
                auto db = open_index(path);
                // Each batch rewrites scope ownership, so other scope timestamps become invalid immediately.
                foradeck::SqliteStatement invalidate(db.get(), "DELETE FROM scan_state WHERE scope<>?");
                invalidate.bind(1, scope);
                invalidate.next();
                const auto seen = QDateTime::currentMSecsSinceEpoch();
                std::deque<QPair<QString, int>> pending;
                QHash<QString, int> visited;
                QHash<QString, QStringList> completed_directories;
                QSet<QString> unavailable_directories;
                quint64 skipped = 0;
                QStringList recursive_roots = requested_roots;
                if (selected_mode == file_search_mode::basic)
                    recursive_roots += personal_folders(provider);
                else if (selected_mode == file_search_mode::full)
                    recursive_roots += roots;
                recursive_roots.removeDuplicates();
                QMap<QString, int> source_roots;
                for (const auto &root : recursive_roots)
                    source_roots.insert(identity(root), -1);
                if (selected_mode == file_search_mode::basic)
                    for (const auto &root : roots)
                        if (!source_roots.contains(root))
                            source_roots.insert(root, 1);
                QHash<QString, QStringList> known_volumes;
                // A scope edit must not discard offline volumes that still belong to Basic/Full mode.
                // An explicit source provider defines the entire volume list, including offline sources.
                const bool retain_mounts = selected_mode != file_search_mode::selected && !provider;
                foradeck::SqliteStatement previous_sources(
                    db.get(),
                    "SELECT root,depth,volume_root,volume_device,scope FROM index_sources ORDER BY attempted DESC");
                while (previous_sources.next()) {
                    const auto root = previous_sources.qtext(0);
                    const QStringList volume{previous_sources.qtext(2), previous_sources.qtext(3)};
                    if (!volume[0].isEmpty()) {
                        if (!known_volumes.contains(root))
                            known_volumes.insert(root, volume);
                        if (!known_volumes.contains(volume[0]))
                            known_volumes.insert(volume[0], volume);
                        if (retain_mounts && !source_roots.contains(volume[0]))
                            source_roots.insert(volume[0], selected_mode == file_search_mode::basic ? 1 : -1);
                    }
                    if (retain_mounts && previous_sources.qtext(4) == scope && !source_roots.contains(root))
                        source_roots.insert(root, static_cast<int>(previous_sources.number(1)));
                }
                foradeck::SqliteStatement cached_volumes(
                    db.get(), "SELECT volume_root,volume_device FROM files "
                              "WHERE volume_root<>'' GROUP BY volume_root,volume_device ORDER BY MAX(seen) DESC");
                while (cached_volumes.next()) {
                    const auto root = cached_volumes.qtext(0);
                    if (!known_volumes.contains(root))
                        known_volumes.insert(root, QStringList{root, cached_volumes.qtext(1)});
                    if (retain_mounts && !source_roots.contains(root))
                        source_roots.insert(root, selected_mode == file_search_mode::basic ? 1 : -1);
                }
                for (auto it = source_roots.begin(); it != source_roots.end();) {
                    if (excluded_path(exclusions, it.key()) ||
                        (!only_roots.isEmpty() && !only_roots.contains(it.key())))
                        it = source_roots.erase(it);
                    else
                        ++it;
                }
                const auto in_scope = [&](const QString &file_path) {
                    if (excluded_path(exclusions, file_path))
                        return false;
                    for (auto it = source_roots.cbegin(); it != source_roots.cend(); ++it) {
                        if (!contains_path(it.key(), file_path))
                            continue;
                        const auto relative = file_path.mid(it.key().size() + (it.key().endsWith('/') ? 0 : 1));
                        if (it.value() < 0 || relative.count('/') <= it.value())
                            return true;
                    }
                    return false;
                };
                if (only_roots.isEmpty()) {
                    QStringList retained;
                    QStringList excluded;
                    foradeck::SqliteStatement old_files(db.get(), "SELECT path FROM files WHERE scope<>?");
                    old_files.bind(1, scope);
                    while (old_files.next() && !cancelled())
                        (in_scope(old_files.qtext(0)) ? retained : excluded).append(old_files.qtext(0));
                    foradeck::sqlite_execute(db.get(), "BEGIN IMMEDIATE");
                    for (const auto &file_path : retained) {
                        foradeck::SqliteStatement move(db.get(), "UPDATE files SET scope=? WHERE path=?");
                        move.bind(1, scope);
                        move.bind(2, file_path);
                        move.next();
                    }
                    for (const auto &file_path : excluded) {
                        foradeck::SqliteStatement remove(db.get(),
                                                         "DELETE FROM files WHERE path=? AND NOT EXISTS(SELECT 1 FROM "
                                                         "saved WHERE saved.path=files.path)");
                        remove.bind(1, file_path);
                        remove.next();
                    }
                    foradeck::sqlite_execute(db.get(), cancelled() ? "ROLLBACK" : "COMMIT");
                    if (cancelled())
                        return {QCoreApplication::translate("Fora.Deck", "File indexing cancelled"), 0};
                }
                QSet<QString> changed_volumes;
                const auto active_roots = source_roots.keys();
                volume_index::ScanGuard exclusive(active_roots, cancelled);
                if (cancelled())
                    return {QCoreApplication::translate("Fora.Deck", "File indexing cancelled"), 0};
                QHash<QString, QByteArray> next_positions;
                foradeck::SqliteStatement incomplete(db.get(), "DELETE FROM scan_state WHERE scope=? AND "
                                                               "EXISTS(SELECT 1 FROM index_journals WHERE scope=?)");
                incomplete.bind(1, scope);
                incomplete.bind(2, scope);
                incomplete.next();
                if (!allow_volume_change)
                    for (auto it = known_volumes.cbegin(); it != known_volumes.cend(); ++it)
                        if ((source_roots.contains(it.key()) ||
                             (!provider && std::ranges::any_of(active_roots,
                                                               [&](const auto &root) {
                                                                   return contains_path(root, it.key()) ||
                                                                          contains_path(it.key(), root);
                                                               }))) &&
                            volume_identity(it.key()) != it.value())
                            changed_volumes.insert(it.key());
                for (auto it = source_roots.cbegin(); it != source_roots.cend(); ++it) {
                    foradeck::SqliteStatement begin_source(
                        db.get(),
                        "INSERT INTO index_sources VALUES(?,?,?,?,?,?,0,'needs_refresh','[]') "
                        "ON CONFLICT(scope,root) DO UPDATE SET state='needs_refresh',attempted=excluded.attempted");
                    begin_source.bind(1, scope);
                    begin_source.bind(2, it.key());
                    begin_source.bind(3, it.value());
                    begin_source.bind(4, known_volumes.value(it.key()).value(0));
                    begin_source.bind(5, known_volumes.value(it.key()).value(1));
                    begin_source.bind(6, seen);
                    begin_source.next();
                    // If the process dies after a batch and before completion, the next pass starts
                    // with a fresh listing. A previous cursor must never certify a partial replacement.
                    foradeck::SqliteStatement invalidate_position(
                        db.get(), "DELETE FROM index_journals WHERE scope=? AND root=?");
                    invalidate_position.bind(1, scope);
                    invalidate_position.bind(2, it.key());
                    invalidate_position.next();
                }
                QHash<QString, QStringList> selected_volumes;
                const auto add_root = [&](const QString &root, const int depth) {
                    const QFileInfo info(root);
                    const auto canonical = info.canonicalFilePath();
                    if (!canonical.isEmpty() && identity(canonical) == root && traversable_directory(info) &&
                        !excluded_path(exclusions, root) && !excluded_path(exclusions, canonical)) {
                        if (selected_mode == file_search_mode::selected)
                            selected_volumes.insert(root, volume_identity(root));
                        pending.emplace_back(canonical, depth);
                    } else {
                        ++skipped;
                        unavailable_directories.insert(identity(root));
                    }
                };
                for (auto it = source_roots.cbegin(); it != source_roots.cend(); ++it)
                    add_root(it.key(), it.value());
                QVector<file_index::entry> batch;
                QElapsedTimer batch_age;
                batch_age.start();
                const auto flush = [&] {
                    if (batch.isEmpty())
                        return;
                    file_index::write_entries(db.get(), scope, batch, seen, false, cancelled);
                    count->fetch_add(batch.size());
                    batch.clear();
                    processing_budget::ready(cancelled);
                    batch_age.restart();
                };
                while (!pending.empty() && !cancelled()) {
                    const auto [directory, remaining_depth] = std::move(pending.front());
                    pending.pop_front();
                    const auto directory_path = identity(directory);
                    if (inspect)
                        inspect(directory_path);
                    if (std::any_of(changed_volumes.cbegin(), changed_volumes.cend(),
                                    [&](const auto &root) { return contains_path(root, directory_path); })) {
                        unavailable_directories.insert(directory_path);
                        ++skipped;
                        continue;
                    }
                    if (std::any_of(blocked_mounts.cbegin(), blocked_mounts.cend(), [&](const auto &mount) {
                            if (!contains_path(mount, directory_path))
                                return false;
                            // Local disks can be mounted below a virtual parent, e.g. /run/media.
                            return !std::any_of(roots.cbegin(), roots.cend(), [&](const auto &root) {
                                return root.size() > mount.size() && contains_path(mount, root) &&
                                       contains_path(root, directory_path);
                            });
                        })) {
                        continue;
                    }
                    if (batch_age.elapsed() > 100)
                        flush();
                    auto key = identity(directory);
#ifndef Q_OS_WIN
                    struct stat metadata {};
                    if (::stat(QFile::encodeName(directory).constData(), &metadata) != 0) {
                        ++skipped;
                        unavailable_directories.insert(directory_path);
                        continue;
                    }
                    key = QString::number(metadata.st_dev) + ':' + QString::number(metadata.st_ino);
#endif
                    const auto previous_depth = visited.constFind(key);
                    if (previous_depth != visited.cend() &&
                        (previous_depth.value() < 0 ||
                         (remaining_depth >= 0 && previous_depth.value() >= remaining_depth)))
                        continue;
                    visited.insert(key, remaining_depth);
                    if (!QFileInfo(directory).isReadable()) {
                        ++skipped;
                        unavailable_directories.insert(directory_path);
                        continue;
                    }
                    const auto directory_volume = volume_identity(directory);
                    if (selected_mode == file_search_mode::selected) {
                        const QFileInfo info(directory);
                        bool approved = false;
                        for (auto it = selected_volumes.cbegin(); it != selected_volumes.cend(); ++it)
                            if (contains_path(it.key(), directory_path) && it.value() == directory_volume)
                                approved = true;
                        if (!approved || directory_volume.size() != 2 || !traversable_directory(info) ||
                            normalized_path(info.canonicalFilePath()) != directory_path) {
                            ++skipped;
                            unavailable_directories.insert(directory_path);
                            continue;
                        }
                    }
#ifdef Q_OS_WIN
                    if (use_service && !provider && !inspect && directory_volume.size() == 2 &&
                        source_roots.contains(directory_path) && metadata_service::enabled()) {
                        volume_index::request request{
                            directory, volume_index::purpose::names, remaining_depth, exclusions, expected, cancelled};
                        request.binding = file_index::journal_binding(path, scope);
                        auto listing = volume_index::enumerate(request);
                        if (listing) {
                            if (volume_identity(directory) != directory_volume) {
                                unavailable_directories.insert(directory_path);
                                ++skipped;
                                continue;
                            }
                            for (auto it = listing->directories.begin();
                                 it != listing->directories.end() && !cancelled(); ++it) {
                                auto &folder = it.value();
                                if (excluded_path(exclusions, folder.path))
                                    continue;
                                const auto depth =
                                    remaining_depth < 0
                                        ? -1
                                        : remaining_depth -
                                              static_cast<int>(
                                                  QDir(directory).relativeFilePath(folder.path).count('/')) -
                                              (directory_path == it.key() ? 0 : 1);
                                visited.insert(it.key(), depth);
                                if (folder.skipped) {
                                    skipped += folder.skipped;
                                    unavailable_directories.insert(it.key());
                                }
                                completed_directories.insert(it.key(), directory_volume);
                                const QFileInfo info(folder.path);
                                if (!(folder.attributes & FILE_ATTRIBUTE_HIDDEN) && !info.fileName().startsWith('.') &&
                                    !active_roots.contains(it.key()) && !info.isRoot())
                                    batch.append({it.key(), info.fileName(), directory_volume[0], directory_volume[1],
                                                  -1, folder.modified, 0, folder.created, true,
                                                  folder.skipped ? -1
                                                  : folder.empty ? 1
                                                                 : 0});
                                const QDir parent(folder.path);
                                for (const auto &item : std::as_const(folder.files)) {
                                    if (cancelled())
                                        break;
                                    const auto child = parent.filePath(item.name);
                                    if (excluded_path(exclusions, identity(child)) ||
                                        !eligible_name(QFileInfo(child)) ||
                                        (item.attributes &
                                         (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT |
                                          FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_OFFLINE)))
                                        continue;
                                    batch.append({identity(child), item.name, directory_volume[0], directory_volume[1],
                                                  item.size, item.modified, item.revision, item.created});
                                    if (batch.size() >= processing_budget::io_batch(256) || batch_age.elapsed() > 100)
                                        flush();
                                }
                                folder.files.clear();
                                if (batch.size() >= processing_budget::io_batch(256) || batch_age.elapsed() > 100)
                                    flush();
                            }
                            if (!cancelled() && volume_identity(directory) == directory_volume)
                                next_positions.insert(directory_path, listing->completion.cursor);
                            else
                                unavailable_directories.insert(directory_path);
                            continue;
                        }
                    }
#endif
                    std::error_code enumeration_error;
                    std::filesystem::directory_iterator entries(filesystem_path(directory), enumeration_error);
                    const std::filesystem::directory_iterator end;
                    const bool empty = entries == end;
                    for (; !enumeration_error && entries != end && !cancelled(); entries.increment(enumeration_error)) {
                        const QFileInfo info(path_text(entries->path()));
                        if (excluded_path(exclusions, info.absoluteFilePath()))
                            continue;
                        if (inspect)
                            inspect(identity(info.absoluteFilePath()));
                        if (info.isDir()) {
                            if (remaining_depth != 0 && traversable_directory(info))
                                pending.emplace_back(info.absoluteFilePath(),
                                                     remaining_depth < 0 ? -1 : remaining_depth - 1);
                        } else if (file_index::eligible_file(info)) {
                            if (directory_volume.size() != 2)
                                continue;
                            batch.append({identity(info.absoluteFilePath()), info.fileName(), directory_volume[0],
                                          directory_volume[1], info.size(), info.lastModified().toMSecsSinceEpoch(),
                                          file_revision(info.absoluteFilePath()),
                                          info.birthTime().toMSecsSinceEpoch()});
                            if (batch.size() >= processing_budget::io_batch(256) || batch_age.elapsed() > 100)
                                flush();
                        }
                    }
                    if (!enumeration_error && directory_volume.size() == 2 &&
                        volume_identity(directory) == directory_volume) {
                        completed_directories.insert(directory_path, directory_volume);
                        const QFileInfo info(directory);
                        if (!cancelled() && !info.isRoot() && !info.isHidden() && !info.fileName().startsWith('.') &&
                            !active_roots.contains(directory_path) && traversable_directory(info)) {
                            batch.append({directory_path, info.fileName(), directory_volume[0], directory_volume[1], -1,
                                          info.lastModified().toMSecsSinceEpoch(), 0,
                                          info.birthTime().toMSecsSinceEpoch(), true, empty ? 1 : 0});
                            if (batch.size() >= processing_budget::io_batch(256))
                                flush();
                        }
                    } else {
                        ++skipped;
                        unavailable_directories.insert(directory_path);
                    }
                }
                flush();
                if (cancelled())
                    return {QCoreApplication::translate("Fora.Deck", "File indexing cancelled"), 0};
                prune_missing(db.get(), scope, seen, completed_directories, cancelled, inspect);
                QHash<QString, QStringList> current_volumes;
                for (const auto &root : active_roots) {
                    if (cancelled())
                        return {QCoreApplication::translate("Fora.Deck", "File indexing cancelled"), 0};
                    if (completed_directories.contains(root))
                        current_volumes.insert(root, volume_identity(root));
                }
                foradeck::sqlite_execute(db.get(), "BEGIN IMMEDIATE");
                foradeck::SqliteStatement forget(db.get(), "DELETE FROM scan_state WHERE scope<>?");
                forget.bind(1, scope);
                forget.next();
                foradeck::SqliteStatement old_cursors(db.get(), "DELETE FROM index_journals WHERE scope<>?");
                old_cursors.bind(1, scope);
                old_cursors.next();
                const auto completed = QDateTime::currentMSecsSinceEpoch();
                for (auto it = source_roots.cbegin(); it != source_roots.cend(); ++it) {
                    QJsonArray issues;
                    QStringList paths;
                    for (const auto &directory : unavailable_directories)
                        if (contains_path(it.key(), directory) &&
                            (it.value() < 0 ||
                             directory.mid(it.key().size() + (it.key().endsWith('/') ? 0 : 1)).count('/') <
                                 it.value() ||
                             directory == it.key()))
                            paths.append(directory);
                    paths.sort();
                    for (const auto &directory : paths)
                        issues.append(directory);
                    const auto volume = current_volumes.value(it.key());
                    const bool available = volume.size() == 2 && completed_directories.contains(it.key()) &&
                                           completed_directories.value(it.key()) == volume;
                    const bool complete = available && paths.isEmpty();
                    foradeck::SqliteStatement finish_source(
                        db.get(),
                        "UPDATE index_sources SET "
                        "volume_root=CASE WHEN ? THEN ? ELSE volume_root END,"
                        "volume_device=CASE WHEN ? THEN ? ELSE volume_device END,"
                        "completed=CASE WHEN ? THEN ? ELSE completed END,state=?,issues=? WHERE scope=? AND root=?");
                    finish_source.bind(1, available);
                    finish_source.bind(2, volume.value(0));
                    finish_source.bind(3, available);
                    finish_source.bind(4, volume.value(1));
                    finish_source.bind(5, complete);
                    finish_source.bind(6, completed);
                    finish_source.bind(7, !available ? "unavailable" : complete ? "complete" : "needs_refresh");
                    finish_source.bind(8, QString::fromUtf8(QJsonDocument(issues).toJson(QJsonDocument::Compact)));
                    finish_source.bind(9, scope);
                    finish_source.bind(10, it.key());
                    finish_source.next();
                    // A partial listing retains its gaps in index_sources. The cursor
                    // only covers the accessible portion and cannot certify a full scan.
                    if (available && next_positions.contains(it.key())) {
                        foradeck::SqliteStatement publish(
                            db.get(), "INSERT OR REPLACE INTO index_journals(scope,root,position) VALUES(?,?,?)");
                        publish.bind(1, scope);
                        publish.bind(2, it.key());
                        publish.bind_blob(3, next_positions.value(it.key()));
                        publish.next();
                    }
                }
                foradeck::SqliteStatement source_health(db.get(), "SELECT MIN(completed),SUM(state<>'complete') "
                                                                  "FROM index_sources WHERE scope=?");
                source_health.bind(1, scope);
                source_health.next();
                const auto full_completed = source_health.number(1) == 0 ? source_health.number(0) : 0;
                foradeck::SqliteStatement remember(db.get(), "INSERT INTO scan_state VALUES(?,?) ON CONFLICT(scope) "
                                                             "DO UPDATE SET completed=excluded.completed");
                remember.bind(1, scope);
                remember.bind(2, full_completed);
                remember.next();
                if (cancelled()) {
                    foradeck::sqlite_execute(db.get(), "ROLLBACK");
                    return {QCoreApplication::translate("Fora.Deck", "File indexing cancelled"), 0};
                }
                foradeck::sqlite_execute(db.get(), "COMMIT");
                return {QCoreApplication::translate("Fora.Deck", "Indexed %1 files; inaccessible folders: %2")
                            .arg(count->load())
                            .arg(skipped),
                        completed};
            } catch (const std::exception &e) {
                return {
                    QCoreApplication::translate("Fora.Deck", "File index error: %1").arg(QString::fromUtf8(e.what())),
                    0};
            }
        }));
}

QVector<file_match> FileManager::merge_content(QVector<file_match> names, QVector<file_match> contents, int limit,
                                               int sort_mode) {
    if (contents.isEmpty())
        return names;
    // The scores have different scales. Fuse positions, giving an exact filename first priority.
    std::ranges::stable_sort(names, {}, &file_match::rank);
    QHash<QString, qsizetype> positions;
    QHash<QString, double> weights;
    for (qsizetype i = 0; i < names.size(); ++i) {
        positions.insert(names[i].path, i);
        weights.insert(names[i].path, names[i].rank == 0 ? 1.0 : 1.0 / (61 + i));
    }
    for (qsizetype i = 0; i < contents.size(); ++i) {
        auto &hit = contents[i];
        const auto found = positions.constFind(hit.path);
        if (found == positions.cend()) {
            weights[hit.path] = 1.0 / (61 + i);
            names.append(std::move(hit));
        } else {
            auto &match = names[found.value()];
            if (!match.available || match.size != hit.size || match.modified != hit.modified ||
                match.revision != hit.revision || match.volume_root != hit.volume_root ||
                match.volume_device != hit.volume_device)
                continue;
            weights[hit.path] += 1.0 / (61 + i);
            match.image_score = hit.image_score;
            match.moment_ms = hit.moment_ms;
            match.excerpt = hit.excerpt;
            match.moments = hit.moments;
            match.speech_ms = hit.speech_ms;
            match.context = hit.context;
            match.highlights = hit.highlights;
            match.phrase = hit.phrase;
            match.text_position = hit.text_position;
        }
    }
    const auto &scores = std::as_const(weights);
    std::stable_sort(names.begin(), names.end(), [&](const auto &a, const auto &b) {
        const auto left = scores.value(a.path);
        const auto right = scores.value(b.path);
        if (left != right)
            return left > right;
        if (a.use_count != b.use_count)
            return a.use_count > b.use_count;
        return a.path < b.path;
    });
    if (names.size() > limit)
        names.resize(limit);
    if (sort_mode)
        std::sort(names.begin(), names.end(),
                  [sort_mode](const auto &a, const auto &b) { return ordered_file(a, b, sort_mode, false); });
    return names;
}

void FileManager::search(const QString &text, const quint64 request, QObject *receiver, file_search_callback completed,
                         std::shared_ptr<std::atomic<quint64>> field_generation,
                         const QHash<QString, usage_record> &usage, const QStringList &tags, bool favorites_only,
                         int limit, int sort_mode, file_search_target target, file_search_callback preview,
                         image_sample sample, const file_collection &collection) {
    budget->prioritize_search();
    limit = qBound(1, limit, max_result_limit);
    const auto expression =
        search_query::parse_file_expression(text, QDateTime::currentDateTime(), collection.expressions);
    if (!expression.valid()) {
        QTimer::singleShot(0, receiver, [request, completed = std::move(completed)] { completed(request, {}); });
        return;
    }
    const bool similar = !sample.path.isEmpty();
    const bool names_only = target == file_search_target::names || target == file_search_target::recent ||
                            target == file_search_target::quick_start;
    const bool source_only = target != file_search_target::everywhere && !names_only;
    QVector<file_terms::content_query> queries;
    if (!names_only && !search_query::calculate(text).recognized) {
        for (const auto &branch : expression.branches) {
            auto query = file_terms(branch).for_content(similar);
            // A date, tag, mask or blank smart-folder rule can still select a specific content source.
            if (similar || (query.phrase.isEmpty() ? source_only
                                                   : !query.phrase.startsWith('@') &&
                                                         !search_query::is_path(query.phrase) && !query.pattern))
                queries.append(std::move(query));
        }
    }
    if (queries.isEmpty() || !content_available() || !content_index::exists(database_path)) {
        if (similar || source_only) {
            QTimer::singleShot(0, receiver, [request, completed = std::move(completed)] { completed(request, {}); });
            return;
        }
        search_names(expression, request, receiver, std::move(completed), std::move(field_generation), usage, tags,
                     favorites_only, limit, sort_mode, collection, target);
        return;
    }
    struct response {
        std::optional<QVector<file_match>> names;
        std::optional<QVector<file_match>> content_matches;
        bool waited_for_names = false;
    };
    const auto pending = std::make_shared<response>();
    const auto cancelled = [generation = query_generation, expected = query_generation->load(), field_generation,
                            request] { return generation->load() != expected || field_generation->load() != request; };
    // The content reader can still see a previous profile's saved table after a failed restore.
    // Reconcile at delivery, including replies delayed by a filename search or a version check.
    const auto finish = [owner = QPointer<FileManager>(this),
                         completed = std::move(completed)](quint64 id, QVector<file_match> matches) {
        if (!owner)
            return;
        const auto &saved = owner->saved_path_keys();
        for (auto &match : matches)
            match.saved = saved.contains(saved_path_identity(match.path));
        completed(id, std::move(matches));
    };
    // Both completions run on the receiver thread. A cold text encoder must not delay name matches.
    const auto deliver = [this, receiver, pending, request, limit, sort_mode, cancelled, completed = finish,
                          preview = std::move(preview)] {
        if (cancelled() || !pending->names)
            return;
        if (pending->waited_for_names && !pending->content_matches->isEmpty()) {
            // A long filename search can outlive the file version the content worker inspected.
            auto *check = new QFutureWatcher<QVector<file_match>>(receiver);
            connect(check, &QFutureWatcher<QVector<file_match>>::finished, receiver,
                    [check, completed, cancelled, request] {
                        check->deleteLater();
                        if (!cancelled())
                            completed(request, check->result());
                    });
            check->setFuture(
                QtConcurrent::run(&text_pool, [area = analysis_scope(), pending, cancelled, limit, sort_mode] {
                    pending->content_matches->removeIf([&](const auto &hit) {
                        const QFileInfo file(hit.path);
                        return cancelled() || !area.allows(hit.path) || file.size() != hit.size ||
                               file.lastModified().toMSecsSinceEpoch() != hit.modified ||
                               (hit.revision && file_revision(hit.path) != hit.revision) ||
                               !FileManager::can_open(hit.path, hit.volume_root, hit.volume_device);
                    });
                    return merge_content(std::move(*pending->names), std::move(*pending->content_matches), limit,
                                         sort_mode);
                }));
        } else if (pending->content_matches)
            completed(request, merge_content(std::move(*pending->names), std::move(*pending->content_matches), limit,
                                             sort_mode));
        else if (preview && !pending->names->isEmpty())
            preview(request, *pending->names);
    };
    if (!similar && target == file_search_target::everywhere)
        search_names(
            expression, request, receiver,
            [pending, deliver](quint64, QVector<file_match> names) {
                pending->names = std::move(names);
                deliver();
            },
            field_generation, usage, tags, favorites_only, limit, sort_mode, collection, target);
    else
        pending->names.emplace();
    auto area = analysis_scope();
    auto &features = area.features;
    if (similar || target == file_search_target::photos || target == file_search_target::video ||
        target == file_search_target::documents || target == file_search_target::ocr ||
        target == file_search_target::speech) {
        features.photos &= similar || target == file_search_target::photos;
        features.video &= !similar && target == file_search_target::video;
        features.documents &= !similar && target == file_search_target::documents;
        features.ocr &= !similar && target == file_search_target::ocr;
        if (similar || target != file_search_target::speech)
            features.speech_model.clear();
    }
    const auto uses_visual = [similar](const file_terms::content_query &query) {
        return similar || (!query.phrase.isEmpty() && !query.phrase.contains('"') &&
                           (query.extension.isEmpty() || ContentWorker::supports_image(query.extension) ||
                            content_video::supported(query.extension)));
    };
    const bool visual = (features.photos || features.video) && ContentWorker::available() && model_files->installed() &&
                        std::ranges::any_of(queries, uses_visual);
    if (visual) {
        if (!language)
            language = std::make_shared<ContentWorker>(model_files->directory());
        session_idle.start();
    }
    struct content_reply {
        QVector<file_match> hits;
        bool model_failed = false;
        bool index_failed = false;
    };
    auto *watcher = new QFutureWatcher<content_reply>(receiver);
    connect(watcher, &QFutureWatcher<content_reply>::finished, receiver,
            [watcher, pending, deliver, cancelled, owner = QPointer<FileManager>(this)] {
                auto result = watcher->result();
                watcher->deleteLater();
                if (cancelled() || !owner)
                    return;
                if (result.model_failed)
                    owner->model_files->report_invalid();
                if (result.index_failed) {
                    owner->analysis_error = tr("Content search failed. Check the index and try again.");
                    emit owner->content_status_changed();
                }
                pending->waited_for_names = !pending->names.has_value();
                pending->content_matches = std::move(result.hits);
                deliver();
            });
    watcher->setFuture(QtConcurrent::run(
        &text_pool,
        [area, encoder = visual ? language : nullptr, queries, uses_visual, sample, similar, metadata = metadata, tags,
         usage, favorites_only, cancelled, limit, collection,
         check = expression.uses(search_query::file_field::duplicate) ? duplicate_check : nullptr]() -> content_reply {
            content_reply result;
            try {
                if (cancelled())
                    return result;
                const auto verified = check ? verified_duplicates(open_index(area.database).get(), area.key,
                                                                  area.exclusions, collection, *check, cancelled)
                                            : QSet<QString>{};
                QSet<QString> searched;
                QHash<QString, qsizetype> positions;
                for (const auto &query : queries) {
                    if (cancelled())
                        return {};
                    const auto &phrase = query.phrase;
                    if (searched.contains(phrase))
                        continue;
                    searched.insert(phrase);
                    // Common phrases in alternative metadata branches share one model and index pass.
                    QVector<const file_terms::content_query *> group;
                    for (const auto &candidate : queries)
                        if (candidate.phrase == phrase)
                            group.append(&candidate);
                    const auto visual =
                        std::ranges::any_of(group, [&](const auto *part) { return uses_visual(*part); });
                    QVector<float> vector;
                    if (similar) {
                        if (!area.features.photos)
                            return result;
                        const QFileInfo original(sample.path);
                        if (!ContentWorker::supports_image(original.suffix().toLower()) ||
                            original.size() != sample.size ||
                            original.lastModified().toMSecsSinceEpoch() != sample.modified)
                            return result;
                        if (sample.external) {
                            if (!sample.revision || file_revision(sample.path) != sample.revision)
                                return result;
                            auto one = area;
                            const auto parent = identity(original.absolutePath());
                            one.roots = {parent};
                            one.volumes = {{parent, content_volume(parent)}};
                            one.depths = {{parent, 0}};
                            if (!encoder || !one.allows(sample.path) || !accepts_file(sample.path))
                                return result;
                            vector = encoder->image(sample.path);
                            if (file_revision(sample.path) != sample.revision)
                                return result;
                        } else
                            vector = content_index::sample_vector(area, sample);
                        if (vector.isEmpty())
                            return result;
                    } else if (encoder && visual && content_index::has_visuals(area.database)) {
                        try {
                            vector = encoder->text(phrase);
                        } catch (const std::exception &) {
                            // A damaged visual model must not disable local document search.
                            result.model_failed = true;
                        }
                    }
                    if (cancelled())
                        return result;
                    const bool creation = std::ranges::any_of(
                        group, [](const auto *part) { return part->clause.uses(search_query::file_field::created); });
                    const auto accept = [&](file_match &match) {
                        if (!collection.accepts(match.path) || (similar && match.path == identity(sample.path)))
                            return false;
                        const auto properties = metadata.value(match.path).toMap();
                        match.tags = properties.value("tags").toStringList();
                        match.favorite = properties.value("favorite").toBool();
                        if ((favorites_only && !match.favorite) ||
                            !std::ranges::all_of(tags, [&](const auto &tag) { return has_tag(match.tags, tag); }))
                            return false;
                        const auto history = usage.value(match.path);
                        match.phrase = phrase;
                        match.use_count = history.count;
                        match.last_used = history.last_used;
                        if (creation && !match.created && area.allows(match.path))
                            match.created = QFileInfo(match.path).birthTime().toMSecsSinceEpoch();
                        return std::ranges::any_of(group, [&](const auto *part) {
                            return (part->extension.isEmpty() || match.extension == part->extension) &&
                                   (!part->pattern ||
                                    part->pattern->match(match.name.normalized(QString::NormalizationForm_C))
                                        .hasMatch()) &&
                                   matches_media(part->hint, match.extension) &&
                                   part->tags.rank({}, {}, match.tags) >= 0 &&
                                   part->clause.accepts(match, duplicate_state(verified, match.path));
                        });
                    };
                    const auto cyrillic =
                        std::ranges::any_of(phrase, [](QChar ch) { return ch.script() == QChar::Script_Cyrillic; });
                    // Strict thresholds calibrated for the two FP32 encoders, not probabilities.
                    auto hits = content_index::find(area, vector,
                                                    similar    ? 0.60f
                                                    : cyrillic ? 0.08103769f
                                                               : 0.10962532f,
                                                    limit, accept, cancelled, similar ? QString{} : phrase);
                    if (group.size() == queries.size()) {
                        result.hits = std::move(hits);
                        break;
                    }
                    merge_branches(result.hits, std::move(hits), positions, limit);
                }
            } catch (const std::exception &) {
                result.index_failed = true;
            }
            return result;
        }));
}

void FileManager::search_exact_name(const QString &name, quint64 request, QObject *receiver,
                                    file_search_callback completed,
                                    std::shared_ptr<std::atomic<quint64>> field_generation,
                                    const QHash<QString, usage_record> &usage, int limit) {
    // A name in a document checklist may itself contain tags, dates and repeated spaces.
    search_names(search_query::parse_file_expression({}), request, receiver, std::move(completed),
                 std::move(field_generation), usage, {}, false, limit, 0, {}, file_search_target::names, name);
}

void FileManager::search_names(const search_query::file_expression &expression, const quint64 request,
                               QObject *receiver, std::function<void(quint64, QVector<file_match>)> completed,
                               std::shared_ptr<std::atomic<quint64>> field_generation,
                               const QHash<QString, usage_record> &usage, const QStringList &tags,
                               const bool favorites_only, const int limit, const int sort_mode,
                               const file_collection &collection, const file_search_target target,
                               std::optional<QString> exact_name) {
    const auto expected = query_generation->load();
    auto *watcher = new QFutureWatcher<QVector<file_match>>(receiver);
    connect(watcher, &QFutureWatcher<QVector<file_match>>::finished, receiver,
            [watcher, request, generation = query_generation, expected, field_generation,
             completed = std::move(completed)] {
                watcher->deleteLater();
                // The worker may finish before a privacy change while delivery is still queued.
                const bool current = generation->load() == expected && field_generation->load() == request;
                completed(request, current ? watcher->result() : QVector<file_match>{});
            });
    const auto enabled = is_enabled();
    const bool quick_start = target == file_search_target::quick_start;
    const bool recent = quick_start || target == file_search_target::recent;
    // Let long recent queries yield the serial queue to saves. During initialization and queued edits
    // preserve query ordering until the profile's volume snapshot and the saved table agree.
    const bool independent = recent && !is_saving() && saved_synchronized.load();
    auto *pool = independent ? &recent_pool : &query_pool;
    watcher->setFuture(QtConcurrent::run(pool, [this, path = database_path, scope = scope, expression, usage, enabled,
                                                verified_report = expression.uses(search_query::file_field::duplicate)
                                                                      ? duplicate_check
                                                                      : nullptr,
                                                independent, snapshot = saved_volumes, inspect = inspect_index_path,
                                                recent, quick_start, hidden = hidden_recent, cutoff = recent_cutoff,
                                                exclusions = excluded_paths, cache = search_cache,
                                                selected = mode == file_search_mode::selected, roots = custom_roots,
                                                generation = query_generation, expected, field_generation, request,
                                                metadata = metadata, tags, favorites_only, collection,
                                                exact_name = std::move(exact_name),
                                                limit = qBound(1, limit, max_result_limit), sort_mode] {
        QVector<file_match> matches;
        const auto cancelled = [&] { return generation->load() != expected || field_generation->load() != request; };
        if (!enabled || cancelled() || (exact_name && exact_name->isEmpty()))
            return matches;
        try {
            auto db = open_index(path);
            if (!independent)
                synchronize_saved(db.get());
            const auto &bindings = independent ? snapshot : query_volumes;
            if (expression.branches.isEmpty())
                return matches;
            auto check = cancelled;
            sqlite3_progress_handler(
                db.get(), 2048, [](void *context) { return (*static_cast<decltype(check) *>(context))() ? 1 : 0; },
                &check);
            const auto reset_callback = qScopeGuard([&] { sqlite3_progress_handler(db.get(), 0, nullptr, nullptr); });
            const auto branches = name_branches(expression);
            const auto &terms = branches.front();
            const bool has_query = std::ranges::any_of(branches, [](const auto &branch) {
                return !branch.text.isEmpty() && !branch.pattern && branch.literal.isEmpty();
            });
            const bool creation = expression.uses(search_query::file_field::created);
            const bool dated = expression.uses(search_query::file_field::period);
            const bool needs_size =
                expression.uses(search_query::file_field::size) || expression.uses(search_query::file_field::empty);
            const bool recheck =
                dated || creation || needs_size || expression.uses(search_query::file_field::duplicate);
            const auto verified = verified_report ? verified_duplicates(db.get(), scope, exclusions, collection,
                                                                        *verified_report, cancelled)
                                                  : QSet<QString>{};

            const bool simple = !expression.complex() && terms.literal.isEmpty();
            const file_index::name_lookup lookup(
                simple ? terms.text : QString{},
                simple && terms.pattern ? split_file_query(terms.clause.text).first : QString{}, exact_name);
            const bool directories = !recent && !exact_name && !collection.pictures &&
                                     collection.extensions.isEmpty() &&
                                     std::ranges::any_of(branches, &file_terms::accepts_directories);
            QStringList preferred{QStandardPaths::writableLocation(QStandardPaths::DesktopLocation),
                                  QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)};
            for (auto &root : preferred)
                if (!root.isEmpty())
                    root = identity(root);
            const auto ordered = [sort_mode, recent, quick_start](const file_match &a, const file_match &b,
                                                                  bool rank_results) {
                if (recent) {
                    if (quick_start && a.favorite != b.favorite)
                        return a.favorite;
                    if (a.recent_ms != b.recent_ms)
                        return a.recent_ms > b.recent_ms;
                    if (a.modified != b.modified)
                        return a.modified > b.modified;
                    return a.path < b.path;
                }
                return ordered_file(a, b, sort_mode, rank_results);
            };
            const auto better = [&](const file_match &a, const file_match &b) { return ordered(a, b, true); };
            const auto probe = [&](file_match &entry, bool suggestions) {
                const QFileInfo info(entry.path);
                entry.available =
                    (entry.volume_root.isEmpty() ||
                     volume_identity(entry.path) == QStringList{entry.volume_root, entry.volume_device}) &&
                    (entry.directory ? traversable_directory(info) : info.isFile()) && info.isReadable();
                if (!entry.available && (entry.directory || !entry.saved))
                    return false;
                if (recent && (!entry.available || (!entry.saved && hidden_ancestor(info, roots))))
                    return false;
                if (entry.available) {
                    entry.modified = info.lastModified().toMSecsSinceEpoch();
                    entry.size = entry.directory ? -1 : info.size();
                    entry.created = info.birthTime().toMSecsSinceEpoch();
                    entry.revision = entry.directory ? 0 : file_revision(entry.path);
                    const auto canonical = info.canonicalFilePath();
                    if ((selected || recent || !entry.volume_root.isEmpty()) &&
                        normalized_path(canonical) != entry.path)
                        return false;
                    if (excluded_path(exclusions, canonical))
                        return false;
                    if (entry.directory) {
                        if (info.isHidden() || hidden_ancestor(info, roots))
                            return false;
                        if (entry.empty_directory) {
                            std::error_code error;
                            const std::filesystem::directory_iterator children(filesystem_path(entry.path), error);
                            if (error || (children == std::filesystem::directory_iterator{}) != *entry.empty_directory)
                                return false;
                        }
                    } else if (supports_file_extension(info.suffix())
                                   ? !accepts_file(entry.path)
                                   : (!file_index::eligible_file(info) || hidden_ancestor(info, roots)))
                        return false;
                }
                if (recheck)
                    entry.rank =
                        name_rank(branches, entry, suggestions, nullptr, duplicate_state(verified, entry.path));
                return entry.rank >= 0;
            };
            QCache<QString, QStringList> mounted(256);
            QCache<QString, SearchQuery::SearchableData> recent_cache(2000);
            auto *prepared_names = independent ? &recent_cache : cache.get();
            // Direct queries never pay for edit distance across the full disk index.
            // Only a query with no direct matches needs the abbreviation/typo pass.
            QSet<QString> inspected;
            for (const bool suggestions : {false, true}) {
                if (suggestions && (!matches.isEmpty() || !has_query || exact_name))
                    break;
                auto capacity = limit;
                for (;;) {
                    QVector<file_match> candidates;
                    candidates.reserve(capacity);
                    const auto sql =
                        QByteArray(
                            "SELECT f.path,f.name,EXISTS(SELECT 1 FROM saved s WHERE "
                            "s.path=f.path),f.added,f.volume_root,f.volume_device,f.modified,f.observed,"
                            "f.size,f.revision,f.created,f.directory,f.empty_directory "
                            "FROM files f WHERE (f.scope=?1 OR EXISTS(SELECT 1 FROM saved s WHERE s.path=f.path))") +
                        (suggestions ? QByteArray{} : lookup.predicate) +
                        " UNION ALL SELECT s.path,'',1,0,'','',0,0,-1,0,0,0,-1 FROM saved s WHERE NOT EXISTS(SELECT 1 "
                        "FROM "
                        "files f WHERE f.path=s.path)";
                    foradeck::SqliteStatement rows(db.get(), sql.constData());
                    rows.bind(1, scope);
                    if (!suggestions)
                        for (int i = 0; i < lookup.parameters.size(); ++i)
                            rows.bind(i + 2, lookup.parameters.at(i));
                    while (rows.next()) {
                        if (cancelled())
                            return QVector<file_match>{};
                        const bool directory = rows.number(11) != 0;
                        if (directory && !directories)
                            continue;
                        const auto file_path = rows.qtext(0);
                        if (inspect)
                            inspect(file_path);
                        if (excluded_path(exclusions, file_path) || inspected.contains(file_path) ||
                            !collection.accepts(file_path) ||
                            (selected && !std::ranges::any_of(
                                             roots, [&](const auto &root) { return contains_path(root, file_path); })))
                            continue;
                        if (recent && excluded_path(hidden, file_path))
                            continue;
                        const bool saved = rows.number(2) != 0;
                        const auto binding = saved ? bindings.value(file_path).toStringList() : QStringList{};
                        const auto root = binding.isEmpty() ? rows.qtext(4) : binding.first();
                        const auto device = binding.isEmpty() ? rows.qtext(5) : binding.last();
                        if (recent && !root.isEmpty()) {
                            auto *current = mounted.object(root);
                            if (!current) {
                                current = new QStringList(volume_identity(root));
                                mounted.insert(root, current);
                            }
                            if (current->size() != 2 || current->first() != root || current->last() != device)
                                continue;
                        }
                        const auto history = usage.value(file_path);
                        const auto added = rows.number(3);
                        auto modified = rows.number(6);
                        if (!modified && (recent || dated))
                            modified = QFileInfo(file_path).lastModified().toMSecsSinceEpoch();
                        const auto properties = metadata.value(file_path).toMap();
                        const bool favorite = properties.value("favorite").toBool();
                        qint64 observed = 0;
                        if (recent) {
                            observed = rows.number(7);
                            if (!observed)
                                observed = added ? added : modified;
                            if (history.last_used > 0 && history.last_used <= std::numeric_limits<qint64>::max() / 1000)
                                observed = qMax(observed, history.last_used * 1000);
                            // Clearing history must not remove pinned files. Folder exclusions still apply above.
                            if (!(quick_start && favorite) &&
                                (observed <= cutoff ||
                                 (candidates.size() == capacity && observed < candidates.front().recent_ms)))
                                continue;
                        }
                        const auto stored_name = rows.qtext(1);
                        const auto name = stored_name.isEmpty() ? QFileInfo(file_path).fileName() : stored_name;
                        if (exact_name && name.compare(*exact_name, path_case_sensitivity) != 0)
                            continue;
                        const auto file_tags = properties.value("tags").toStringList();
                        if ((favorites_only && !favorite) ||
                            !std::all_of(tags.cbegin(), tags.cend(),
                                         [&](const auto &tag) { return has_tag(file_tags, tag); }))
                            continue;
                        if (branches.size() == 1 && (!terms.extension.isEmpty() || terms.media != media_kind::any) &&
                            !terms.accepts(QFileInfo(name).suffix().toCaseFolded()))
                            continue;
                        file_match match{file_path, name, 0, saved, true, history.count, history.last_used};
                        match.created = rows.number(10);
                        match.directory = directory;
                        if (directory && rows.number(12) >= 0)
                            match.empty_directory = rows.number(12) != 0;
                        match.tags = file_tags;
                        match.favorite = favorite;
                        match.extension = directory ? QString{} : QFileInfo(name).suffix().toCaseFolded();
                        match.added = added;
                        match.modified = modified;
                        match.size = rows.number(8);
                        match.revision = rows.number(9);
                        if (saved && !directory && ((creation && !match.created) || (needs_size && match.size < 0))) {
                            const QFileInfo original(file_path);
                            if (creation && !match.created)
                                match.created = original.birthTime().toMSecsSinceEpoch();
                            if (match.size < 0 && original.isFile())
                                match.size = original.size();
                        }
                        match.rank = name_rank(branches, match, suggestions, prepared_names,
                                               duplicate_state(verified, match.path));
                        if (match.rank < 0)
                            continue;
                        match.recent_ms = observed;
                        match.volume_root = root;
                        match.volume_device = device;
                        match.depth = static_cast<int>(file_path.count('/'));
                        for (int location = 0; location < preferred.size(); ++location)
                            if (!preferred[location].isEmpty() && file_path.startsWith(preferred[location] + '/')) {
                                match.location = location;
                                match.depth =
                                    static_cast<int>(file_path.mid(preferred[location].size() + 1).count('/'));
                                break;
                            }
                        // Recent results must be available. Keep a bounded heap of verified entries so
                        // even a completely detached collection never requires a second pagination scan.
                        if (recent && ((candidates.size() == capacity && !better(match, candidates.front())) ||
                                       !probe(match, suggestions)))
                            continue;
                        // Keep the worst candidate at the top for logarithmic replacement.
                        if (candidates.size() == capacity) {
                            if (!better(match, candidates.front()))
                                continue;
                            std::pop_heap(candidates.begin(), candidates.end(), better);
                            candidates.removeLast();
                        }
                        candidates.append(std::move(match));
                        std::push_heap(candidates.begin(), candidates.end(), better);
                    }
                    if (recent) {
                        matches = std::move(candidates);
                        break;
                    }
                    // Only probe files that survived ranking. Availability does not affect their order.
                    if (candidates.size() > limit - matches.size())
                        std::sort_heap(candidates.begin(), candidates.end(), better);
                    for (auto &entry : candidates) {
                        if (matches.size() == limit)
                            break;
                        if (cancelled())
                            return QVector<file_match>{};
                        inspected.insert(entry.path);
                        if (probe(entry, suggestions))
                            matches.append(std::move(entry));
                    }
                    // Refill after rejected candidates without reading every matching file's contents.
                    if (matches.size() == limit || candidates.size() < capacity)
                        break;
                    // A detached disk can leave a long sequence of unavailable
                    // entries. Avoid a full pass per entry for small result limits.
                    capacity = qBound(64, capacity * 2, max_result_limit);
                }
            }
            if (!matches.isEmpty()) {
                // Relevance selects the bounded subset; the user's sort order applies across match ranks.
                const auto best = std::ranges::min_element(matches, {}, &file_match::rank)->rank;
                matches.removeIf([best](const auto &entry) { return !SearchQuery::accepts_rank(entry.rank, best); });
                std::sort(matches.begin(), matches.end(),
                          [&](const auto &a, const auto &b) { return ordered(a, b, false); });
            }
        } catch (const std::exception &) { /* Index status exposes persistent storage failures. */
        }
        return cancelled() ? QVector<file_match>{} : matches;
    }));
}
int FileManager::compare_file_order(const QString &left_extension, const qint64 left_added,
                                    const QString &right_extension, const qint64 right_added, const int sort_mode) {
    if (sort_mode == 0 || sort_mode == 5)
        if (const auto comparison = QString::compare(left_extension, right_extension, Qt::CaseInsensitive))
            return comparison;
    if ((sort_mode == 0 || sort_mode == 5 || sort_mode == 6) && left_added != right_added)
        return left_added > right_added ? -1 : 1;
    return 0;
}

auto FileManager::directory_name_reader() const -> std::function<QStringList(const QFileInfo &)> {
    // Direct browsing has an independent lifetime. Only expose extra name-only formats
    // within the same locations, exclusions, depth and volume as the current index.
    return [enabled = is_enabled(), generation = query_generation, expected = query_generation->load(),
            sources = source_states, exclusions = excluded_paths, roots = custom_roots, last = QString{},
            volume = QStringList{}](const QFileInfo &info) mutable -> QStringList {
        if (!enabled || generation->load() != expected)
            return {};
        const bool directory = info.isDir();
        if (directory ? (!traversable_directory(info) || !info.isReadable() || info.isHidden() ||
                         info.fileName().startsWith('.'))
                      : (supports_file_extension(info.suffix()) || !file_index::eligible_file(info)))
            return {};
        const auto key = normalized_path(info.absoluteFilePath());
        if (excluded_path(exclusions, key) || hidden_ancestor(info, roots) ||
            normalized_path(info.canonicalFilePath()) != key)
            return {};
        const auto parent = directory ? key : normalized_path(info.absolutePath());
        if (last != parent) {
            volume = volume_identity(parent);
            last = parent;
        }
        if (volume.size() != 2 || volume.front().isEmpty() || volume.back().isEmpty())
            return {};
        for (const auto &source : sources)
            if (source.state != "unavailable" && source.volume_root == volume.front() &&
                source.volume_device == volume.back() && file_index::depth_permits(source.root, parent, source.depth))
                return volume;
        return {};
    };
}

auto FileManager::directory_date_reader() const
    -> std::function<QHash<QString, qint64>(const QStringList &, const std::function<bool()> &)> {
    // The directory worker may outlive its initiating view. Capture only the path and read its bounded batch.
    return [database = database_path](const QStringList &paths, const std::function<bool()> &cancelled) {
        QHash<QString, qint64> result;
        if (paths.isEmpty() || (cancelled && cancelled()))
            return result;
        try {
            auto db = open_index(database);
            foradeck::SqliteStatement row(db.get(), "SELECT added FROM files WHERE path=?");
            for (const auto &path : paths) {
                if (cancelled && cancelled())
                    return QHash<QString, qint64>{};
                const auto key = identity(path);
                row.bind(1, key);
                if (row.next())
                    result.insert(key, row.number(0));
                row.reset();
            }
        } catch (const std::exception &) {
            // Dates are optional for a directory outside the index.
        }
        return result;
    };
}

void FileManager::directory_dates(const QString &request, QObject *const receiver,
                                  std::function<void(QHash<QString, qint64>)> completed) {
    auto *watcher = new QFutureWatcher<QHash<QString, qint64>>(receiver);
    connect(watcher, &QFutureWatcher<QHash<QString, qint64>>::finished, receiver,
            [watcher, completed = std::move(completed)] {
                completed(watcher->result());
                watcher->deleteLater();
            });
    watcher->setFuture(QtConcurrent::run(&query_pool, [database = database_path, request] {
        QHash<QString, qint64> result;
        const QFileInfo target(request);
        auto root = identity(target.isDir() ? target.absoluteFilePath() : target.absolutePath());
        if (!root.endsWith('/'))
            root += '/';
        auto pattern = root;
        pattern.replace('\\', "\\\\").replace('%', "\\%").replace('_', "\\_");
        pattern += '%';
        try {
            auto db = open_index(database);
            foradeck::SqliteStatement rows(db.get(), "SELECT path,added FROM files WHERE path LIKE ? ESCAPE '\\' "
                                                     "AND instr(substr(path,?),'/')=0");
            rows.bind(1, pattern);
            rows.bind(2, root.size() + 1);
            while (rows.next())
                result.insert(rows.qtext(0), rows.number(1));
        } catch (const std::exception &) {
        }
        return result;
    }));
}

QVector<file_match> FileManager::filter_matches(const QString &text, QVector<file_match> matches,
                                                const file_collection &collection) {
    // A name-only preview cannot validate a previous description or its opening action.
    const auto expression =
        search_query::parse_file_expression(text, QDateTime::currentDateTime(), collection.expressions);
    if (!expression.valid())
        return {};
    const auto branches = name_branches(expression);
    matches.removeIf([&](const auto &match) {
        return match.by_content() || (!match.available && (match.directory || !match.saved)) ||
               (match.directory && (collection.pictures || !collection.extensions.isEmpty())) ||
               !collection.accepts(match.path);
    });
    for (auto &match : matches)
        match.extension =
            match.directory
                ? QString{}
                : (match.extension.isEmpty() ? QFileInfo(match.name).suffix() : match.extension).toCaseFolded();
    // Abbreviations and typos are a second pass in search_names as well.
    for (const bool suggestions : {false, true}) {
        bool found = false;
        for (auto &match : matches) {
            match.rank = name_rank(branches, match, suggestions);
            found |= match.rank >= 0;
        }
        if (found)
            break;
    }
    matches.removeIf([](const auto &match) { return match.rank < 0; });
    if (!matches.isEmpty()) {
        const auto best = std::min_element(matches.begin(), matches.end(), [](const auto &a, const auto &b) {
                              return a.rank < b.rank;
                          })->rank;
        matches.removeIf([best](const auto &match) { return !SearchQuery::accepts_rank(match.rank, best); });
    }
    return matches;
}

QStringList FileManager::normalized_tags(const QStringList &tags) {
    QStringList result;
    for (const auto &tag : tags)
        if (valid_tag_name(tag) && !has_tag(result, tag) && result.size() < catalog_limits::tags_per_application)
            result.append(tag);
    return result;
}

void FileManager::restore_metadata(const QVariantMap &values) {
    metadata.clear();
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (!QFileInfo(it.key()).isAbsolute())
            continue;
        const auto properties = it.value().toMap();
        const auto tags = normalized_tags(properties.value("tags").toStringList());
        const auto favorite = properties.value("favorite").toBool();
        if (!tags.isEmpty() || favorite)
            metadata.insert(identity(it.key()), QVariantMap{{"tags", tags}, {"favorite", favorite}});
    }
}

QStringList FileManager::tags_for(const QString &path) const {
    return metadata.value(identity(path)).toMap().value("tags").toStringList();
}

bool FileManager::is_favorite(const QString &path) const {
    return metadata.value(identity(path)).toMap().value("favorite").toBool();
}

QStringList FileManager::tag_names() const {
    QStringList result;
    for (const auto &value : metadata)
        for (const auto &tag : value.toMap().value("tags").toStringList())
            if (!has_tag(result, tag))
                result.append(tag);
    result.sort(Qt::CaseInsensitive);
    return result;
}

void FileManager::rename_tag(const QString &old_name, const QString &new_name) {
    for (auto it = metadata.begin(); it != metadata.end();) {
        auto properties = it.value().toMap();
        auto tags = properties.value("tags").toStringList();
        if (!has_tag(tags, old_name)) {
            ++it;
            continue;
        }
        tags.removeIf([&](const auto &tag) { return tag_name_key(tag) == tag_name_key(old_name); });
        if (!new_name.isEmpty() && !has_tag(tags, new_name))
            tags.append(new_name);
        if (tags.isEmpty() && !properties.value("favorite").toBool()) {
            it = metadata.erase(it);
        } else {
            properties.insert("tags", tags);
            it.value() = properties;
            ++it;
        }
    }
    emit metadata_changed();
    emit changed();
}

void FileManager::update_metadata(const QString &path, const QStringList &tags, const bool favorite) {
    if (!QFileInfo(path).isAbsolute() || tags.size() > catalog_limits::tags_per_application ||
        std::any_of(tags.cbegin(), tags.cend(), [](const auto &tag) { return !valid_tag_name(tag); }))
        return;
    const auto key = identity(path);
    if (tags.isEmpty() && !favorite)
        metadata.remove(key);
    else
        metadata.insert(key, QVariantMap{{"tags", normalized_tags(tags)}, {"favorite", favorite}});
    emit metadata_changed();
    emit changed();
}

void FileManager::saved_files(QObject *receiver, std::function<void(QVector<file_match>)> completed,
                              const QHash<QString, usage_record> &usage) {
    auto *watcher = new QFutureWatcher<QVector<file_match>>(receiver);
    connect(watcher, &QFutureWatcher<QVector<file_match>>::finished, receiver,
            [watcher, completed = std::move(completed)] {
                completed(watcher->result());
                watcher->deleteLater();
            });
    watcher->setFuture(QtConcurrent::run(&query_pool, [this, path = database_path, usage] {
        QVector<file_match> entries;
        try {
            auto db = open_index(path);
            synchronize_saved(db.get());
            foradeck::SqliteStatement rows(db.get(), "SELECT path FROM saved ORDER BY path");
            while (rows.next()) {
                const auto file = rows.qtext(0);
                const auto history = usage.value(normalized_path(file));
                const auto binding = query_volumes.value(file).toStringList();
                file_match entry{file, QFileInfo(file).fileName(), 0, true, false, history.count, history.last_used};
                entry.volume_root = binding.value(0);
                entry.volume_device = binding.value(1);
                entry.available = can_open(file, entry.volume_root, entry.volume_device);
                if (entry.available) {
                    const QFileInfo info(file);
                    entry.size = info.size();
                    entry.modified = info.lastModified().toMSecsSinceEpoch();
                    entry.revision = file_revision(file);
                }
                entries.append(std::move(entry));
            }
            // Sort the immutable snapshot once on the query worker, not during tree insertion.
            if (!usage.isEmpty())
                std::sort(entries.begin(), entries.end(), [](const file_match &a, const file_match &b) {
                    if (a.use_count != b.use_count)
                        return a.use_count > b.use_count;
                    if (a.last_used != b.last_used)
                        return a.last_used > b.last_used;
                    return a.path < b.path;
                });
        } catch (const std::exception &) {
        }
        return entries;
    }));
}
QString FileManager::saved_path_identity(const QString &path) {
    return identity(path);
}

namespace {
void inspect_saved_path(const QString &path, const QSet<QString> &existing, file_save_result &result) {
    if (existing.contains(path))
        result.already_saved.append(path);
    else if (QFileInfo(path).isDir())
        result.rejected.insert(path, QCoreApplication::translate("Fora.Deck", "Choose a file inside the folder."));
    else if (!QFileInfo::exists(path))
        result.rejected.insert(
            path, QCoreApplication::translate("Fora.Deck", "The file no longer exists or is inaccessible."));
    else if (!FileManager::accepts_file(path))
        result.rejected.insert(
            path, QCoreApplication::translate("Fora.Deck", "The file is unavailable or its type is excluded."));
    else
        result.added.append(path);
}

void bind_saved_volume(QVariantMap &bindings, const QString &path) {
    const auto volume = volume_identity(path);
    if (volume.size() == 2 && !volume.last().isEmpty())
        bindings.insert(path, volume);
}

void remember_saved(sqlite3 *db, const QString &path, qint64 now) {
    foradeck::SqliteStatement insert(db, "INSERT OR IGNORE INTO saved VALUES(?)");
    insert.bind(1, path);
    insert.next();
    foradeck::SqliteStatement remember(db, "INSERT INTO files(path,name,scope,seen,added,observed,normalized,parent) "
                                           "VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(path) DO UPDATE SET "
                                           "observed=excluded.observed");
    remember.bind(1, path);
    remember.bind(2, QFileInfo(path).fileName());
    // A saved-only file must not claim membership in the current indexed scope.
    remember.bind(3, "");
    remember.bind(4, now);
    remember.bind(5, now);
    remember.bind(6, now);
    remember.bind(7, normalized_name(QFileInfo(path).fileName()));
    remember.bind(8, normalized_path(QFileInfo(path).absolutePath()));
    remember.next();
}

void normalize_saved_paths(QStringList &paths) {
    paths.removeAll(QString{});
    for (auto &path : paths)
        path = identity(path);
    paths.removeDuplicates();
}
}

void FileManager::inspect_saved_files(QStringList paths, QObject *receiver,
                                      std::function<void(file_save_result)> completed) {
    auto *watcher = new QFutureWatcher<file_save_result>(receiver);
    connect(watcher, &QFutureWatcher<file_save_result>::finished, receiver,
            [watcher, completed = std::move(completed)] {
                watcher->deleteLater();
                completed(watcher->result());
            });
    watcher->setFuture(
        QtConcurrent::run(&query_pool, [this, database = database_path, paths = std::move(paths)]() mutable {
            file_save_result result;
            try {
                normalize_saved_paths(paths);
                const auto db = open_index(database);
                synchronize_saved(db.get());
                const auto existing = saved_paths(db.get());
                const QSet<QString> keys(existing.cbegin(), existing.cend());
                for (const auto &path : paths)
                    inspect_saved_path(path, keys, result);
            } catch (const std::exception &error) {
                result.error = QString::fromUtf8(error.what());
            }
            return result;
        }));
}

void FileManager::set_saved(const QString &path, const bool saved) {
    update_saved_files({path}, saved, nullptr);
}

void FileManager::save_files(QStringList paths, QObject *receiver, std::function<void(file_save_result)> completed) {
    update_saved_files(std::move(paths), true, receiver, std::move(completed));
}

void FileManager::publish_save(const save_operation &result, const bool closing) {
    if (!result.outcome.error.isEmpty())
        return;
    saved_keys = QSet<QString>(result.paths.cbegin(), result.paths.cend());
    saved_volumes = result.volumes;
    bool copied_metadata = false;
    for (auto it = result.replacements.cbegin(); it != result.replacements.cend(); ++it) {
        if (metadata.contains(it.key()) && !metadata.contains(it.value())) {
            metadata.insert(it.value(), metadata.value(it.key()));
            copied_metadata = true;
        }
    }
    // The profile writer must see the path, its device and the transferred metadata together.
    emit saved_paths_changed(result.paths);
    if (copied_metadata && !closing)
        emit metadata_changed();
}

void FileManager::queue_save(QObject *receiver, std::function<void(file_save_result)> completed,
                             std::function<save_operation()> write) {
    if (moving || storage_offline) {
        file_save_result outcome;
        outcome.error = state;
        if (receiver && completed)
            completed(outcome);
        else
            emit error(state);
        return;
    }
    ++pending_saves;
    emit busy_changed();
    auto *watcher = new QFutureWatcher<save_operation>(this);
    pending_writes.append(watcher);
    connect(watcher, &QFutureWatcher<save_operation>::finished, this,
            [this, watcher, receiver = QPointer<QObject>(receiver), completed = std::move(completed)] {
                auto result = watcher->result();
                pending_writes.removeOne(watcher);
                watcher->deleteLater();
                publish_save(result);
                auto &outcome = result.outcome;
                if (!completed && !outcome.error.isEmpty())
                    emit error(outcome.error);
                else if (!completed && !outcome.rejected.isEmpty())
                    emit error(outcome.rejected.cbegin().value());
                --pending_saves;
                emit busy_changed();
                emit changed();
                if (receiver && completed)
                    completed(std::move(outcome));
            });
    watcher->setFuture(QtConcurrent::run(&query_pool, std::move(write)));
}

void FileManager::update_saved_files(QStringList paths, const bool saved, QObject *receiver,
                                     std::function<void(file_save_result)> completed,
                                     std::shared_ptr<std::atomic_bool> active) {
    queue_save(receiver, std::move(completed),
               [this, database = database_path, paths = std::move(paths), saved,
                active = std::move(active)]() mutable -> save_operation {
                   file_save_result result;
                   try {
                       if (active && !active->load())
                           throw DiscoveryCancelled();
                       normalize_saved_paths(paths);
                       auto db = open_index(database);
                       synchronize_saved(db.get());
                       auto volumes = query_volumes;
                       if (saved) {
                           const auto existing = saved_paths(db.get());
                           const QSet<QString> keys(existing.cbegin(), existing.cend());
                           for (const auto &path : std::as_const(paths))
                               inspect_saved_path(path, keys, result);
                           for (const auto &path : std::as_const(result.added))
                               bind_saved_volume(volumes, path);
                       }
                       foradeck::sqlite_execute(db.get(), "BEGIN IMMEDIATE");
                       if (saved) {
                           const auto now = QDateTime::currentMSecsSinceEpoch();
                           for (const auto &path : std::as_const(result.added))
                               remember_saved(db.get(), path, now);
                       } else {
                           foradeck::SqliteStatement remove(db.get(), "DELETE FROM saved WHERE path=?");
                           for (const auto &path : std::as_const(paths)) {
                               remove.bind(1, path);
                               remove.next();
                               remove.reset();
                               volumes.remove(path);
                           }
                       }
                       auto current = saved_paths(db.get());
                       if (active && !active->load())
                           throw DiscoveryCancelled();
                       foradeck::sqlite_execute(db.get(), "COMMIT");
                       query_volumes = volumes;
                       return {std::move(result), std::move(current), {}, std::move(volumes)};
                   } catch (const std::exception &error) {
                       // Closing the SQLite connection rolls back an uncommitted transaction.
                       result.added.clear();
                       result.error = QString::fromUtf8(error.what());
                       return {std::move(result), {}};
                   }
               });
}

void FileManager::replace_saved_paths(QHash<QString, QString> replacements,
                                      std::function<bool(const QString &)> verified, QObject *receiver,
                                      std::function<void(file_save_result)> completed) {
    queue_save(receiver, std::move(completed),
               [this, database = database_path, replacements = std::move(replacements),
                verified = std::move(verified)]() -> save_operation {
                   file_save_result result;
                   result.error = QCoreApplication::translate(
                       "Fora.Deck",
                       "A saved link or a checked file changed. Check the transfer again. No links were updated.");
                   if (replacements.isEmpty() || !verified)
                       return {result, {}};
                   try {
                       QHash<QString, QString> links;
                       QSet<QString> targets;
                       auto volumes = query_volumes;
                       for (auto it = replacements.cbegin(); it != replacements.cend(); ++it) {
                           if (!QFileInfo(it.key()).isAbsolute() || !QFileInfo(it.value()).isAbsolute())
                               return {result, {}};
                           const auto from = identity(it.key());
                           const auto to = identity(it.value());
                           if (from == to || links.contains(from) || targets.contains(to) || !verified(to) ||
                               identity(QFileInfo(to).canonicalFilePath()) != to || !accepts_file(to))
                               return {result, {}};
                           links.insert(from, to);
                           targets.insert(to);
                           volumes.remove(from);
                           bind_saved_volume(volumes, to);
                       }
                       // A queued save or removal can invalidate the preview. Commit the entire selection or none of it.
                       auto db = open_index(database);
                       synchronize_saved(db.get());
                       foradeck::sqlite_execute(db.get(), "BEGIN IMMEDIATE");
                       const auto paths = saved_paths(db.get());
                       const QSet<QString> existing(paths.cbegin(), paths.cend());
                       const auto now = QDateTime::currentMSecsSinceEpoch();
                       foradeck::SqliteStatement remove(db.get(), "DELETE FROM saved WHERE path=?");
                       for (auto it = links.cbegin(); it != links.cend(); ++it) {
                           if (!existing.contains(it.key()) || existing.contains(it.value()))
                               return {result, {}};
                           remove.bind(1, it.key());
                           remove.next();
                           remove.reset();
                           remember_saved(db.get(), it.value(), now);
                       }
                       auto current = saved_paths(db.get());
                       for (const auto &path : targets)
                           if (!verified(path))
                               return {result, {}};
                       foradeck::sqlite_execute(db.get(), "COMMIT");
                       query_volumes = volumes;
                       result.error.clear();
                       result.added = links.values();
                       return {std::move(result), std::move(current), std::move(links), std::move(volumes)};
                   } catch (const std::exception &error) {
                       result.error = QString::fromUtf8(error.what());
                       return {std::move(result), {}};
                   }
               });
}
