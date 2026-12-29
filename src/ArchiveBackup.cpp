#include <algorithm>
#include <limits>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStorageInfo>

#include "ArchiveStorage.h"
#include "FileManager.h"
#include "PathHelpers.h"

namespace archive {
namespace {
constexpr auto manifest_name = "Fora.Deck.json";
constexpr qsizetype max_manifest_bytes = 32 * 1024 * 1024;

QString data_path(const QString &relative) {
    return "Files/" + relative;
}

QString portable_key(const QString &relative) {
    return relative.normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool empty_target(report &plan) {
    std::error_code error;
    const auto files = std::filesystem::directory_iterator(filesystem_path(plan.target.path), error);
    if (error || files != std::filesystem::directory_iterator{}) {
        plan.error = QCoreApplication::translate("Fora.Deck",
                                                 "Select an empty destination folder, or resume a previous backup.");
        return false;
    }
    return true;
}

QStringList selected_directories(const report &plan, const QSet<int> &rows) {
    if (plan.operation == task::resume || rows.size() == plan.entries.size())
        return plan.directories;
    // Do not disclose unselected branches in a transfer.
    QSet<QString> selected;
    for (int row : rows) {
        auto relative = plan.entries.at(row).relative;
        while (relative.contains('/')) {
            relative.truncate(relative.lastIndexOf('/'));
            if (selected.contains(relative))
                break;
            selected.insert(relative);
        }
    }
    auto ordered = selected.values();
    ordered.sort();
    return ordered;
}

QByteArray description(const report &plan, const QSet<int> &rows, const QStringList &folders) {
    QJsonArray files;
    for (int i = 0; i < plan.entries.size(); ++i) {
        if (!rows.contains(i))
            continue;
        const auto &item = plan.entries.at(i);
        files.append(QJsonObject{{"path", item.relative},
                                 {"bytes", QString::number(item.original.size)},
                                 {"sha256", QString::fromLatin1(item.digest.toHex())}});
    }
    const QJsonObject manifest{
        {"format", "Fora.Deck folder backup"},
        {"version", 1},
        {"description", plan.description},
        {"createdUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"restore", "Open Files with your file manager. Verify each listed file's byte count and SHA-256, then copy "
                    "the contents of Files into a new empty folder. Alternatively, use Restore in Fora.Deck and "
                    "select the folder containing this document. Missing or changed files are not verified."},
        {"selection", rows.size() != plan.entries.size()},
        {"incompleteScan", plan.partial},
        {"folders", QJsonArray::fromStringList(folders)},
        {"files", files}};
    return QJsonDocument(manifest).toJson(QJsonDocument::Indented);
}

bool parse_manifest(const QByteArray &bytes, report &plan) {
    const auto manifest = QJsonDocument::fromJson(bytes).object();
    if (manifest.value("format").toString() != "Fora.Deck folder backup" || manifest.value("version").toInt() != 1 ||
        !manifest.value("files").isArray() || !manifest.value("folders").isArray() ||
        !manifest.value("selection").isBool() || !manifest.value("incompleteScan").isBool() ||
        !manifest.value("description").isString() || manifest.value("description").toString().size() > 256)
        return false;
    const auto directories = manifest.value("folders").toArray();
    const auto files = manifest.value("files").toArray();
    if (directories.size() + files.size() > storage::max_entries)
        return false;
    QSet<QString> claimed;
    const auto valid_name = [&](const QString &name) {
        if (!storage::safe_relative(name))
            return false;
        const auto key = portable_key(name);
        if (claimed.contains(key))
            return false;
        claimed.insert(key);
        return true;
    };
    for (const auto &directory : directories) {
        const auto name = directory.toString();
        if (!valid_name(name))
            return false;
        plan.directories.append(name);
    }
    plan.directories.sort();
    const QSet<QString> parents(plan.directories.cbegin(), plan.directories.cend());
    const auto has_parent = [&](const QString &name) {
        const auto position = name.lastIndexOf('/');
        return position < 0 || parents.contains(name.left(position));
    };
    for (const auto &directory : std::as_const(plan.directories))
        if (!has_parent(directory))
            return false;
    for (const auto &file : files) {
        const auto object = file.toObject();
        entry item;
        item.relative = object.value("path").toString();
        const auto size = object.value("bytes").toString();
        bool parsed = false;
        item.original.size = size.toLongLong(&parsed);
        const auto digest = object.value("sha256").toString().toLatin1();
        item.digest = QByteArray::fromHex(digest);
        if (!valid_name(item.relative) || !has_parent(item.relative) || !parsed || item.original.size < 0 ||
            QString::number(item.original.size) != size || item.digest.size() != 32 || item.digest.toHex() != digest)
            return false;
        plan.entries.append(std::move(item));
    }
    plan.manifest_digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    plan.description = manifest.value("description").toString();
    plan.selection = manifest.value("selection").toBool();
    plan.partial = manifest.value("incompleteScan").toBool();
    return true;
}

bool load_manifest(const folder &backup, report &plan) {
    const auto path = QDir(backup.path).filePath(manifest_name);
    const auto stamp = storage::inspect_file(path);
    QFile file(path);
    if (!stamp.valid() || stamp.size > max_manifest_bytes || FileManager::content_volume(path) != backup.volume ||
        !storage::open_current(file, stamp))
        return false;
    const auto bytes = file.read(max_manifest_bytes + 1);
    return bytes.size() == stamp.size && storage::unchanged(file, path, stamp) && parse_manifest(bytes, plan);
}

bool same_manifest(const folder &backup, const report &plan, const control &job) {
    const auto path = QDir(backup.path).filePath(manifest_name);
    const auto stamp = storage::inspect_file(path);
    return stamp.valid() && stamp.size <= max_manifest_bytes && plan.manifest_digest.size() == 32 &&
           storage::digest(path, stamp, job) == plan.manifest_digest;
}

bool matches(entry &item, const folder &root, const control &job) {
    const auto stamp = storage::inspect_file(item.path);
    if (!stamp.valid() || stamp.size != item.original.size || FileManager::content_volume(item.path) != root.volume ||
        storage::digest(item.path, stamp, job) != item.digest)
        return false;
    item.original = stamp;
    return true;
}

report inspect_backup(task kind, const folder &backup, const folder &other, const control &job) {
    report plan;
    plan.operation = kind;
    plan.source = kind == task::resume ? other : backup;
    plan.target = kind == task::resume ? backup : other;
    if (!storage::validate(plan) || (kind == task::restore && !empty_target(plan)))
        return plan;
    if (!load_manifest(backup, plan)) {
        plan.entries.clear();
        plan.error = QCoreApplication::translate(
            "Fora.Deck", "Choose a folder containing a readable, valid Fora.Deck.json backup description.");
        return plan;
    }
    for (auto &item : plan.entries) {
        if (job.stopped())
            break;
        item.path = QDir(backup.path).filePath(data_path(item.relative));
        if (job.progress)
            job.progress(item.path, 0);
        if (matches(item, backup, job)) {
            item.state = status::verified;
            if (kind == task::restore) {
                item.state = status::planned;
                item.destination = QDir(other.path).filePath(item.relative);
            }
            continue;
        }
        if (QFileInfo::exists(item.path) || QFileInfo(item.path).isSymbolicLink()) {
            item.state = status::damaged;
            item.reason = QCoreApplication::translate(
                "Fora.Deck", "The listed file is unreadable or its size or SHA-256 differs. It will not be replaced.");
        } else {
            item.state = status::incomplete;
            item.reason = QCoreApplication::translate("Fora.Deck", "The listed file is missing from this backup.");
            if (kind == task::resume && storage::free_path(backup, data_path(item.relative))) {
                item.destination = item.path;
                item.path = QDir(other.path).filePath(item.relative);
                if (matches(item, other, job)) {
                    item.state = status::planned;
                    continue;
                }
                item.reason =
                    QCoreApplication::translate("Fora.Deck", "No unchanged original was found to resume this file.");
            }
        }
        plan.partial = true;
    }
    storage::finish(plan, job);
    return plan;
}

bool enough_space(const report &plan, const QSet<int> &rows, qint64 overhead) {
    const auto free = QStorageInfo(plan.target.path).bytesAvailable();
    qint64 needed = overhead;
    for (int i : rows) {
        const auto size = plan.entries.at(i).original.size;
        if (size < 0 || size > std::numeric_limits<qint64>::max() - needed)
            return false;
        needed += size;
    }
    return free < 0 || needed <= free;
}
}

report plan_backup(const folder &source, const folder &target, const control &job) {
    report plan;
    plan.operation = task::backup;
    plan.source = source;
    plan.target = target;
    if (!storage::validate(plan))
        return plan;
    if (!empty_target(plan)) {
        // Recognize a backup only after the user requested a check. A new task must
        // revalidate both folders and the manifest before resuming any writes.
        report existing;
        if (!job.stopped() && load_manifest(target, existing)) {
            plan.existing_backup = true;
            plan.error = QCoreApplication::translate(
                "Fora.Deck", "This folder already contains a backup. Choose an empty folder for a new backup or "
                             "check what remains to be copied.");
        }
        return plan;
    }
    auto all = storage::scan(source, job);
    plan.entries = std::move(all.files);
    plan.directories = std::move(all.directories);
    plan.partial = all.partial;
    plan.warnings = std::move(all.issues);
    QSet<QString> claimed;
    const auto unique_name = [&](const QString &name) {
        const auto key = portable_key(name);
        if (claimed.contains(key)) {
            plan.error = QCoreApplication::translate(
                "Fora.Deck", "Some paths collide on a case-insensitive drive. Choose a smaller source folder.");
            return false;
        }
        claimed.insert(key);
        return true;
    };
    for (const auto &directory : std::as_const(plan.directories))
        if (!unique_name(directory))
            return plan;
    for (auto &item : plan.entries) {
        if (job.stopped())
            break;
        if (!item.original.valid())
            continue;
        if (!unique_name(item.relative))
            return plan;
        if (job.progress)
            job.progress(item.path, 0);
        item.destination = QDir(target.path).filePath(data_path(item.relative));
        item.digest = storage::digest(item.path, item.original, job);
        if (item.digest.isEmpty()) {
            plan.partial = true;
            item.reason = QCoreApplication::translate("Fora.Deck", "The file changed or could not be read.");
        } else {
            item.state = status::planned;
        }
    }
    storage::finish(plan, job);
    return plan;
}

report verify_backup(const folder &backup, const control &job) {
    return inspect_backup(task::verify, backup, {}, job);
}

report plan_restore(const folder &backup, const folder &target, const control &job) {
    return inspect_backup(task::restore, backup, target, job);
}

report plan_resume(const folder &source, const folder &backup, const control &job) {
    return inspect_backup(task::resume, backup, source, job);
}

bool storage::verify_manifest(report &plan, const control &job) {
    if (plan.operation == task::compare || plan.operation == task::duplicates ||
        (plan.operation == task::backup && !plan.transferred))
        return true;
    const auto &backup = plan.operation == task::resume || plan.operation == task::backup ? plan.target : plan.source;
    if (same_manifest(backup, plan, job))
        return true;
    if (job.stopped()) {
        plan.cancelled = true;
        return false;
    }
    plan.error = QCoreApplication::translate("Fora.Deck", "The backup description changed. Check again.");
    for (auto &item : plan.entries) {
        item.state = status::unchecked;
        item.reason = plan.error;
    }
    return false;
}

void storage::inspect_layout(report &plan, const control &job) {
    if (plan.operation == task::compare || plan.operation == task::duplicates ||
        (plan.operation == task::backup && !plan.transferred))
        return;
    // Check after all file and manifest reads. No file revision can tell us
    // that an empty folder disappeared during a long transfer or verification.
    const auto &backup = plan.operation == task::resume || plan.operation == task::backup ? plan.target : plan.source;
    const auto inspect = [&](const folder &root, const QString &relative) {
        const auto path = QDir(root.path).filePath(relative);
        const auto existing = inspect_folder(path);
        if (existing.valid() && existing.volume == root.volume)
            return;
        if ((plan.operation == task::resume || plan.operation == task::verify) && !plan.transferred &&
            !QFileInfo::exists(path) && !QFileInfo(path).isSymbolicLink() && free_path(root, relative)) {
            plan.recreate_folders = true;
            if (plan.operation == task::resume)
                return;
        }
        plan.partial = true;
        if (plan.warnings.size() < 32)
            plan.warnings.append(path);
    };
    inspect(backup, QStringLiteral("Files"));
    for (const auto &name : std::as_const(plan.directories)) {
        if (job.stopped()) {
            plan.cancelled = true;
            return;
        }
        inspect(backup, data_path(name));
        if (plan.operation == task::restore && plan.transferred)
            inspect(plan.target, name);
    }
}

bool storage::prepare_transfer(report &plan, const QSet<int> &rows, const control &job) {
    if ((plan.operation == task::backup || plan.operation == task::restore) && !empty_target(plan))
        return false;
    if (!verify_manifest(plan, job))
        return false;
    const auto directories = selected_directories(plan, rows);
    const auto manifest = plan.operation == task::backup ? description(plan, rows, directories) : QByteArray();
    if (manifest.size() > max_manifest_bytes || plan.description.size() > 256) {
        plan.error =
            QCoreApplication::translate("Fora.Deck", "This selection is too large for one backup description.");
        return false;
    }
    if (!enough_space(plan, rows, manifest.size())) {
        plan.error = QCoreApplication::translate("Fora.Deck", "Not enough free space. The original is unchanged.");
        return false;
    }
    if (job.stopped()) {
        plan.cancelled = true;
        return false;
    }
    // Write the expected checksums before any file. An interrupted copy remains inspectable without this profile.
    if (plan.operation == task::backup) {
        if (!store_bytes(plan.target, manifest_name, manifest, job)) {
            if (job.stopped())
                plan.cancelled = true;
            else
                plan.error =
                    QCoreApplication::translate("Fora.Deck", "Could not write and verify the backup description.");
            return false;
        }
        plan.manifest_digest = QCryptographicHash::hash(manifest, QCryptographicHash::Sha256);
    }
    auto folders = directories;
    if (plan.operation != task::restore) {
        for (auto &name : folders)
            name = data_path(name);
        folders.prepend("Files");
    }
    for (const auto &name : std::as_const(folders)) {
        if (job.stopped()) {
            plan.cancelled = true;
            return false;
        }
        if (!create_directory(plan.target, name)) {
            plan.error =
                QCoreApplication::translate("Fora.Deck", "Could not create the destination folder %1.").arg(name);
            return false;
        }
    }
    if (plan.operation != task::resume) {
        plan.directories = directories;
        plan.selection = plan.selection || rows.size() != plan.entries.size();
    }
    return true;
}
}
