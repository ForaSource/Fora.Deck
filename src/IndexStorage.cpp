#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QUuid>

#include "ArchiveStorage.h"
#include "FileWatch.h"
#include "IndexStorage.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"

namespace {
constexpr auto prefix = ".foradeck-index-";
constexpr auto names = "file-index.sqlite";
constexpr auto content = "content-index.sqlite";
QString tr(const char *text) {
    return QCoreApplication::translate("IndexStorage", text);
}
QString digest(const QByteArray &key) {
    return QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex());
}
QString owner(const QString &profile) {
    return digest(normalized_path(QFileInfo(profile).absoluteFilePath()).toUtf8());
}
QByteArray read_record(const QString &path) {
    QFile input(path);
    if (!regular_update_target(path) || !input.open(QIODevice::ReadOnly) || input.size() > 16384)
        return {};
    return input.readAll();
}
bool commit(const QString &path, const QByteArray &data) {
    QSaveFile output(path);
    return output.open(QIODevice::WriteOnly) && output.write(data) == data.size() && output.commit();
}
bool valid_record(const QDir &folder, const QByteArray &bytes) {
    if (bytes.isEmpty() || folder.dirName() != prefix + digest(bytes))
        return false;
    const auto data = QJsonDocument::fromJson(bytes).object();
    const auto volume = file_index::volume_identity(folder.absolutePath(), true);
    return volume.size() == 2 && !volume.last().startsWith("session:") &&
           volume.last() == data.value("volume").toString() &&
           normalized_path(folder.canonicalPath()) == normalized_path(folder.absolutePath()) &&
           normalized_path(folder.absolutePath()) ==
               normalized_path(QDir(data.value("parent").toString()).filePath(folder.dirName()));
}

file_index::connection open(const QString &path, int flags) {
    sqlite3 *raw = nullptr;
    auto status = sqlite3_open_v2(path.toUtf8().constData(), &raw, flags, nullptr);
    file_index::connection db(raw, sqlite3_close);
    if (status != SQLITE_OK)
        throw std::runtime_error("Index unavailable");
    sqlite3_busy_timeout(raw, 2000);
    return db;
}

void copy_database(const QString &from, const QString &to, bool catalog) {
    if (!regular_update_target(from))
        throw std::runtime_error("Invalid source");
    QFile output(to);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        throw std::runtime_error("File already exists");
    output.close();
    // A read-only connection can create -shm and leave it behind after
    // the last writer has closed. Let SQLite retire its own sidecars.
    auto source = open(from, SQLITE_OPEN_READWRITE);
    auto destination = open(to, SQLITE_OPEN_READWRITE);
    auto *backup = sqlite3_backup_init(destination.get(), "main", source.get(), "main");
    if (!backup)
        throw std::runtime_error("Cannot copy index");
    int status;
    do {
        status = sqlite3_backup_step(backup, 512);
    } while (status == SQLITE_OK);
    if (sqlite3_backup_finish(backup) != SQLITE_OK || status != SQLITE_DONE)
        throw std::runtime_error("Incomplete copy");
    foradeck::SqliteStatement verify(destination.get(), "PRAGMA quick_check");
    if (!verify.next() || verify.qtext(0) != "ok")
        throw std::runtime_error("Invalid copy");
    foradeck::SqliteStatement check(
        destination.get(),
        catalog ? "SELECT f.path,f.normalized,f.revision,s.path FROM files f LEFT JOIN saved s ON f.path=s.path LIMIT 1"
                : "SELECT path,device,bytes FROM items LIMIT 1");
    check.next();
}
qint64 bytes(const QString &path) {
    QFileInfo file(path);
    return file.isFile() && !file.isSymLink() ? file.size() : 0;
}
qint64 temporary(const QString &path) {
    return bytes(path + "-wal") + bytes(path + "-shm") + bytes(path + "-journal");
}
bool single_file(const QString &path) {
    if (!regular_update_target(path))
        return false;
    std::error_code error;
    return std::filesystem::hard_link_count(filesystem_path(path), error) == 1 && !error;
}

// Finish SQLite's own journal cleanup while the old location is still authoritative.
// Never delete a journal or auxiliary file by guessing ownership from its name.
void settle_database(const QString &path) {
    if (!single_file(path))
        throw std::runtime_error("Index has another owner");
    auto db = open(path, SQLITE_OPEN_READWRITE);
    foradeck::SqliteStatement check(db.get(), "SELECT count(*) FROM sqlite_schema");
    if (!check.next())
        throw std::runtime_error("Database is unreadable");
    check.reset();
    if (sqlite3_wal_checkpoint_v2(db.get(), "main", SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("Database is busy");
}

bool discard(const QDir &dir, bool copied_content) {
    bool removed = true;
    for (const auto *name : {names, content}) {
        if (name == content && !copied_content)
            continue;
        const auto path = dir.filePath(name);
        if (!single_file(path) || !QFile::remove(path))
            removed = false;
    }
    return removed;
}
}

bool index_storage::fits(qint64 available, const footprint &indexes) {
    // Both database copies and SQLite sidecars may coexist. Models and drive
    // history stay in the profile. Subtract instead of adding untrusted file sizes.
    for (const auto amount : {indexes.names, indexes.content, indexes.temporary}) {
        if (amount < 0 || amount > available)
            return false;
        available -= amount;
    }
    return available >= 16LL * 1024 * 1024;
}

QString index_storage::pointer(const QString &profile) {
    return QDir(profile).filePath("search-location.json");
}

QString index_storage::location(const QString &profile) {
    const auto path = pointer(profile);
    if (!QFileInfo::exists(path))
        return QDir(profile).filePath(names);
    const auto record = read_record(path);
    const auto data = QJsonDocument::fromJson(record).object();
    const auto parent = data.value("parent").toString();
    if (data.value("profile").toString() != owner(profile) || !QDir::isAbsolutePath(parent))
        return {};
    return QDir(parent).filePath(prefix + digest(record) + '/' + names);
}

bool index_storage::available(const QString &database) {
    if (database.isEmpty())
        return false;
    const auto dir = QFileInfo(database).dir();
    if (!dir.dirName().startsWith(prefix))
        return true;
    if (!valid_record(dir, read_record(dir.filePath("owner.json"))) || !regular_update_target(database))
        return false;
    for (const auto *name : {names, content}) {
        for (const auto *suffix : {"", "-wal", "-shm", "-journal"}) {
            const QFileInfo part(dir.filePath(name) + QLatin1String(suffix));
            if (part.isSymLink() ||
                (part.exists() && !single_file(part.absoluteFilePath()) && QFileInfo::exists(part.absoluteFilePath())))
                return false;
        }
    }
    return true;
}

QString index_storage::content_path(const QString &database) {
    return database.isEmpty() ? QString{} : QFileInfo(database).dir().filePath(content);
}

index_storage::footprint index_storage::measure(const QString &profile, const QString &database) {
    footprint result;
    result.history = bytes(QDir(profile).filePath("storage-history.sqlite"));
    QDirIterator models(QDir(profile).filePath("smart-search"), QDir::Files | QDir::NoSymLinks,
                        QDirIterator::Subdirectories);
    while (models.hasNext())
        result.models += models.nextFileInfo().size();
    if (!available(database))
        return result;
    const auto cache = content_path(database);
    result.names = bytes(database);
    result.content = bytes(cache);
    result.temporary = temporary(database) + temporary(cache);
    if (result.content) {
        try {
            auto db = open(cache, SQLITE_OPEN_READONLY);
            foradeck::SqliteStatement pages(
                db.get(), "SELECT page_size*freelist_count FROM pragma_page_size,pragma_freelist_count");
            if (pages.next())
                result.reusable = pages.number(0);
        } catch (const std::exception &) { /* A busy cache may not expose free pages yet. */
        }
    }
    return result;
}

index_storage::result index_storage::move(const QString &profile, const QString &database, const QString &parent,
                                          bool rebuild) {
    const auto volume = file_index::volume_identity(parent, true);
    const QDir origin = QFileInfo(database).dir();
    if (database != location(profile) || (rebuild ? available(database) || parent != profile : !available(database)))
        return {{}, tr("Reconnect the drive with the search index and try again.")};
    if (volume.size() != 2 || volume.last().startsWith("session:") || !QFileInfo(parent).isDir() ||
        normalized_path(QDir(parent).canonicalPath()) != normalized_path(parent) ||
        (!rebuild && origin.dirName().startsWith(prefix) &&
         file_index::contains_path(normalized_path(origin.path()), normalized_path(parent))))
        return {{}, tr("Choose a local folder outside the current index with a stable drive identity.")};
    const auto cache = content_path(database);
    const auto sizes =
        rebuild ? footprint{} : footprint{bytes(database), bytes(cache), temporary(database) + temporary(cache)};
    if (!fits(QStorageInfo(parent).bytesAvailable(), sizes))
        return {{}, tr("There is not enough space for both search indexes on this drive.")};
    const bool copy_content = !rebuild && QFileInfo::exists(cache);
    if (!rebuild) {
        try {
            settle_database(database);
            if (copy_content)
                settle_database(cache);
        } catch (const std::exception &) {
            return {{}, tr("The search indexes are busy or unavailable. Try again.")};
        }
    }
    const auto record = QJsonDocument(QJsonObject{{"profile", owner(profile)},
                                                  {"parent", parent},
                                                  {"volume", volume.last()},
                                                  {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}})
                            .toJson(QJsonDocument::Compact);
    const QDir destination(QDir(parent).filePath(prefix + digest(record)));
    const auto marker = destination.filePath("owner.json");
    if (!QDir().mkdir(destination.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) ||
        !commit(marker, record))
        return {{}, tr("Cannot create a private search folder here.")};
    const auto path = destination.filePath(names);
    const auto source_name = rebuild ? archive::revision{} : archive::storage::inspect_file(database);
    const auto source_content = copy_content ? archive::storage::inspect_file(cache) : archive::revision{};
    auto rollback = qScopeGuard([&] {
        if (valid_record(destination, record) && read_record(marker) == record) {
            discard(destination, copy_content);
            QFile::remove(marker);
            QDir().rmdir(destination.path());
        }
    });
    try {
        if (!valid_record(destination, record))
            throw std::runtime_error("Drive changed");
        if (rebuild) {
            QFile output(path);
            if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                throw std::runtime_error("Index collision");
            output.close();
            auto fresh = open(path, SQLITE_OPEN_READWRITE);
            file_index::prepare_catalog(fresh.get());
        } else {
            if (!source_name.valid() || (copy_content && !source_content.valid()))
                throw std::runtime_error("Invalid source");
            copy_database(database, path, true);
        }
        if (copy_content) {
            const auto copy = content_path(path);
            copy_database(cache, copy, false);
            auto db = open(copy, SQLITE_OPEN_READWRITE);
            foradeck::SqliteStatement attach(db.get(), "ATTACH DATABASE ? AS catalog");
            attach.bind(1, path);
            attach.next();
            foradeck::SqliteStatement probe(db.get(), "SELECT i.path FROM items i JOIN catalog.files f ON "
                                                      "f.path=i.path AND i.device=f.volume_device LIMIT 1");
            probe.next();
        }
        if (!rebuild) {
            // External previews may still own a read transaction. Never unlink
            // their main database while a sidecar still belongs to it.
            for (const auto &file : {database, cache}) {
                if (file == cache && !copy_content)
                    continue;
                for (const auto *suffix : {"-wal", "-shm", "-journal"})
                    if (QFileInfo::exists(file + QLatin1String(suffix)))
                        throw std::runtime_error("Readers still active");
            }
        }
        if (!available(path) || database != location(profile) ||
            (rebuild ? available(database)
                     : !available(database) || source_name != archive::storage::inspect_file(database) ||
                           (copy_content && source_content != archive::storage::inspect_file(cache))) ||
            !commit(pointer(profile), record))
            throw std::runtime_error("Cannot switch search location");
    } catch (const std::exception &) {
        return {{}, tr("Could not verify the new indexes. The original location is still in use.")};
    }
    rollback.dismiss();
    if (!rebuild && available(database) && source_name == archive::storage::inspect_file(database) &&
        (!copy_content || source_content == archive::storage::inspect_file(cache)) && discard(origin, copy_content)) {
        if (origin.dirName().startsWith(prefix)) {
            QFile::remove(origin.filePath("owner.json"));
            QDir().rmdir(origin.path());
        }
    }
    return {path, {}};
}
