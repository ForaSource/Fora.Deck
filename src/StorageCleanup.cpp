#include <algorithm>
#include <limits>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QStorageInfo>

#include "ArchiveStorage.h"
#include "FileManager.h"
#include "PathHelpers.h"
#include "StorageCleanup.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>

#include <shobjidl.h>
#else
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace storage_cleanup {
bool detail::installer_executable(const QString &name) {
    static const QRegularExpression remove(R"(un[-_ .]*ins(?:t(?:all)?)?|un[-_ .]*setup|remove|деинстал|удален|удалён)",
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression setup(
        R"((?:^|[^\p{L}]|(?<=\p{Ll})(?=\p{Lu}))(?i:setup|installer|install|установщик|установка)(?=[^\p{L}]|$))",
        QRegularExpression::UseUnicodePropertiesOption);
    return !remove.match(name).hasMatch() && setup.match(name).hasMatch();
}

bool detail::different_volume(const archive::folder &saved, const archive::folder &measured) {
    if (!saved.valid() || !measured.valid() || saved.volume == measured.volume)
        return false;
#ifdef Q_OS_LINUX
    // A boot change or the appearance of a UUID can give the same filesystem a new ID.
    // Compare session IDs only within one boot, and never rely on a device name alone.
    if (archive::supports_reminders(saved) && archive::supports_reminders(measured))
        return saved.volume.section(':', 1, 1).compare(measured.volume.section(':', 1, 1), Qt::CaseInsensitive) != 0;
    const auto a = saved.volume.split(':');
    const auto b = measured.volume.split(':');
    return a.size() == 5 && b.size() == 5 && a[0] == "session" && b[0] == "session" && !a[1].isEmpty() &&
           a[1] == b[1] && !a[2].isEmpty() && !b[2].isEmpty() && a[2] != b[2] && !a[3].isEmpty() && !b[3].isEmpty() &&
           a[3] != b[3];
#else
    return true;
#endif
}

#ifdef Q_OS_LINUX
bool detail::user_media_root(const QString &account, const QString &mount, const QString &reference,
                             const QByteArray &subvolume) {
    if (account.isEmpty() || account.contains('/') || account.startsWith('.') ||
        (!subvolume.isEmpty() && subvolume != "/"))
        return false;
    const auto base = "/run/media/" + account + '/';
    const auto label = mount.mid(base.size());
    return mount.startsWith(base) && !label.isEmpty() && !label.startsWith('.') && !label.startsWith('~') &&
           !label.contains('/') && reference == QDir::cleanPath(reference) &&
           (reference == mount || reference.startsWith(mount + '/'));
}
#endif

namespace {
using archive::storage::inspect_space;

bool inside(const QString &folder, const QString &path) {
    if (folder.isEmpty())
        return false;
    const auto key = normalized_path(folder);
    return normalized_path(path).startsWith(key.endsWith('/') ? key : key + '/');
}
}

issue detail::copy_location(const review &list, const item &row, const QString &reference_mount,
                            const QString &file_mount, archive::placement drives) {
    const auto &root = list.root;
    const auto &reference = list.rules.reference;
    if (!inside(root.path, row.file.path) || !inside(reference.path, row.archived.path) ||
        inside(reference.path, row.file.path))
        return issue::outside_archive;
    if (!archive::storage::separate(root, reference)) {
        // A whole-drive survey may have stopped at /media/disk or an ancestor such as /run.
        // The archive and the selected copy must still be on that excluded branch.
        if (!root.valid() || !reference.valid() || root.identity == reference.identity ||
            root.volume == reference.volume || !inside(root.path, reference_mount) || reference_mount != file_mount ||
            (reference_mount != reference.path && !inside(reference_mount, reference.path)) ||
            !std::ranges::any_of(list.excluded_mounts, [&](const QString &mount) {
                return inside(root.path, mount) && (mount == reference_mount || inside(mount, reference_mount));
            }))
            return issue::outside_archive;
    }
    return drives == archive::placement::different_drives ? issue::none : issue::unconfirmed_drives;
}

namespace {

bool settings_current(const protections &rules, QVariantMap &locations) {
    if (rules.settings_file.isEmpty())
        return true;
    QSettings settings(rules.settings_file, QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    settings.sync();
    // A favorite or saved link added after the dialog opened can also
    // originate from another view before the GUI has processed its signal.
    for (const auto &path : settings.value("files/saved").toStringList())
        if (!rules.linked.contains(normalized_path(path)))
            return false;
    const auto metadata = settings.value("files/metadata").toMap();
    for (auto it = metadata.cbegin(); it != metadata.cend(); ++it)
        if (it.value().toMap().value("favorite").toBool() && !rules.linked.contains(normalized_path(it.key())))
            return false;
    locations = settings.value("archive/cleanupLocations").toMap();
    return archive::reference_location(settings) == rules.reference &&
           archive::cleanup_exclusions(settings) + settings.value("files/exclusions").toStringList() ==
               rules.exclusions &&
           settings.status() == QSettings::NoError;
}

bool missing_on_volume(QString path, const QString &volume) {
    // Older path-only settings and search exclusions do not record a drive. Use the
    // nearest accessible parent, so an unplugged drive need not block an unrelated one.
    while (!QFileInfo::exists(path)) {
        const auto parent = QFileInfo(path).path();
        if (parent == path)
            return false;
        path = parent;
    }
    return FileManager::content_volume(path) == volume;
}

issue check_protections(const review &list, QHash<QString, QByteArray> &ids, const archive::control &job) {
    const auto &rules = list.rules;
    QVariantMap locations;
    if (!settings_current(rules, locations))
        return issue::protections_changed;
    // A rename keeps the protected data on the same filesystem but invalidates a
    // path-only exclusion. A replacement at the old path must not silently take over.
    const auto &reference = rules.reference;
    if (reference.valid() && !detail::different_volume(reference, list.root) && !archive::available(reference))
        return issue::protected_location;
    for (const auto &path : rules.exclusions) {
        if (job.stopped())
            return issue::cancelled;
        const auto key = normalized_path(path);
        const auto saved = locations.value(key).toMap();
        if (!saved.isEmpty()) {
            const archive::folder binding{path, saved.value("volume").toString(), saved.value("identity").toByteArray(),
                                          saved.value("created").toLongLong()};
            if (detail::different_volume(binding, list.root))
                continue;
            const auto now = inspect_space(path, true);
            if (!binding.valid() || !now.revision.valid() || now.revision.identity != binding.identity ||
                now.created != binding.created_ns || FileManager::content_volume(path) != binding.volume)
                return issue::protected_location;
            ids.insert(key, now.revision.identity);
        } else if ((!reference.valid() || key != normalized_path(reference.path)) && QDir::isAbsolutePath(key) &&
                   !key.startsWith("//")) {
            const QFileInfo info(path);
            const auto target = info.canonicalFilePath();
            if (target.isEmpty()) {
                if (missing_on_volume(key, list.root.volume))
                    return issue::protected_location;
            } else if (FileManager::content_volume(target) == list.root.volume) {
                const auto now = inspect_space(target, info.isDir());
                if (!now.revision.valid())
                    return issue::protected_location;
                ids.insert(key, now.revision.identity);
            }
        }
    }
    return issue::none;
}

QSet<QString> protected_paths(const protections &rules, const archive::control &job) {
    QSet<QString> result;
    const auto add = [&](const QString &path) {
        if (path.isEmpty() || !QDir::isAbsolutePath(path))
            return;
        const auto key = normalized_path(path);
        if (result.contains(key))
            return;
        result.insert(key);
        // A protected workspace or favorite can point into the measured
        // directory through an alias even when the file itself is ordinary.
        if (!key.startsWith("//")) {
            const auto resolved = QFileInfo(path).canonicalFilePath();
            if (!resolved.isEmpty())
                result.insert(normalized_path(resolved));
        }
    };
    add(rules.reference.path);
    for (const auto &path : rules.exclusions) {
        if (job.stopped())
            return {};
        add(path);
    }
    for (const auto &path : rules.linked) {
        if (job.stopped())
            return {};
        add(path);
    }
    return result;
}

bool protected_path(const QSet<QString> &protected_entries, const QString &path) {
    auto part = normalized_path(path);
    for (;;) {
        if (protected_entries.contains(part))
            return true;
        const auto slash = part.lastIndexOf('/');
        if (slash < 0 || slash == part.size() - 1)
            break;
        part.truncate(slash == 0 || (slash == 2 && part.at(1) == ':') ? slash + 1 : slash);
    }
    return false;
}

#ifdef Q_OS_LINUX
bool mounted_archive(const QString &root, const QString &path) {
    if (!root.startsWith("/run/media/"))
        return false;
    const QStorageInfo volume(root);
    const QStorageInfo file(path);
    if (!volume.isValid() || !volume.isReady() || !file.isValid() || !file.isReady() ||
        volume.rootPath() != file.rootPath() || volume.device() != file.device() ||
        !volume.device().startsWith("/dev/"))
        return false;
    struct passwd entry {};
    struct passwd *account = nullptr;
    char buffer[16384];
    if (::getpwuid_r(::geteuid(), &entry, buffer, sizeof(buffer), &account) != 0 || !account ||
        !detail::user_media_root(QFile::decodeName(account->pw_name), volume.rootPath(), root, volume.subvolume()))
        return false;
    // A name under /run/media alone does not establish a mounted drive. Check
    // the actual block device, the selected directory and the file on it.
    struct stat device {};
    struct stat directory {};
    struct stat peer {};
    return ::stat(volume.device().constData(), &device) == 0 && S_ISBLK(device.st_mode) &&
           ::lstat(QFile::encodeName(root).constData(), &directory) == 0 && S_ISDIR(directory.st_mode) &&
           ::lstat(QFile::encodeName(path).constData(), &peer) == 0 && S_ISREG(peer.st_mode) &&
           device.st_rdev == directory.st_dev && device.st_rdev == peer.st_dev;
}
#endif

enum class purpose { cleanup, archive_read };

bool ordinary_name(const QString &root, const QString &path, [[maybe_unused]] purpose use) {
    if (!QDir::isAbsolutePath(path) || path != QDir::cleanPath(QDir::fromNativeSeparators(path)) ||
        !inside(root, path) || !archive::storage::safe_relative(QDir(root).relativeFilePath(path)))
        return false;
    // Keep hidden ancestors and invisible controls out of confirmations too.
    if (path.contains("/.") || path.contains("/~") || path.endsWith('~') || std::ranges::any_of(path, [](QChar c) {
            return c.category() == QChar::Other_Control || c.category() == QChar::Other_Format ||
                   c.category() == QChar::Separator_Line || c.category() == QChar::Separator_Paragraph;
        }))
        return false;
    static const QRegularExpression system(
        QStringLiteral(
            R"((?:^|/)(?:windows|windowsapps|winsxs|system32|program files(?: \(x86\))?|programdata|)"
            R"(appdata|recovery|system volume information|\$recycle\.bin|\$windows[^/]*|boot|lost\+found)(?:/|$))"),
        QRegularExpression::CaseInsensitiveOption);
    if (system.match(path).hasMatch())
        return false;
#ifndef Q_OS_WIN
    static const QRegularExpression reserved(
        R"(^/(?:bin|dev|etc|lib(?:32|64)?|nix|opt|proc|run|sbin|snap|sys|usr|var)(?:/|$))");
    if (reserved.match(path).hasMatch()) {
#ifdef Q_OS_LINUX
        return use == purpose::archive_read && mounted_archive(root, path);
#else
        return false;
#endif
    }
#endif
    return true;
}

bool can_list(const QString &path) {
#ifdef Q_OS_WIN
    // QFileInfo does not check Windows ACLs by default.
    const auto directory =
        CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (directory == INVALID_HANDLE_VALUE)
        return false;
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    const bool ordinary =
        GetFileInformationByHandleEx(directory, FileAttributeTagInfo, &attributes, sizeof(attributes)) &&
        (attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    CloseHandle(directory);
    return ordinary;
#else
    const QFileInfo directory(path);
    return directory.isDir() && !directory.isSymLink() && directory.isReadable() && directory.isExecutable();
#endif
}

bool readable_ancestors(const QString &root, const QString &path, QSet<QString> *known = nullptr) {
    // An exact filename can still be opened when an ancestor allows traversal
    // but no longer permits enumerating the files that were measured.
    if (!path.startsWith(root.endsWith('/') ? root : root + '/', path_case_sensitivity))
        return false;
    auto directory = root;
    auto start = root.size() + (root.endsWith('/') ? 0 : 1);
    for (;;) {
        if (!known || !known->contains(directory)) {
            if (!can_list(directory))
                return false;
            if (known && known->size() < 4096)
                known->insert(directory);
        }
        const auto slash = path.indexOf('/', start);
        if (slash < 0)
            return true;
        directory = path.left(slash);
        start = slash + 1;
    }
}

bool suitable_file(const QString &path) {
#ifdef Q_OS_WIN
    auto part = path;
    bool file = true;
    for (;;) {
        const auto native = QDir::toNativeSeparators(part).toStdWString();
        const auto flags = GetFileAttributesW(native.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES ||
            (flags & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT |
                      FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_ENCRYPTED)) ||
            (file && (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY))))
            return false;
        const auto separator = part.lastIndexOf('/');
        if (separator <= 2)
            break;
        part.truncate(separator);
        file = false;
    }
#else
    const QFileInfo file(path);
    if (file.ownerId() != geteuid() || !file.permission(QFile::ReadOwner | QFile::WriteOwner))
        return false;
#endif
    const QFileInfo info(path);
    return info.isFile() && !info.isSymLink() && info.isReadable() && info.isWritable() &&
           QFileInfo(info.absolutePath()).isWritable();
}

bool sensitive(const QString &path, const QString &suffix) {
    static const QSet<QString> protected_types = [] {
        const auto types =
            QStringLiteral(
                "jpg jpeg jfif jpe png bmp gif avif heic heif webp svg svgz tif tiff raw dng nef arw cr2 cr3 "
                "raf orf rw2 psd xcf ai eps ico jxl mov mp4 m4v mkv avi mpg mpeg webm wmv flv ogv 3gp "
                "mts m2ts ts vob wav mp3 aac flac m4a ogg opus wma aiff amr oga mid mka "
                "db db3 sqlite sqlite3 ini config reg dll sys drv so dylib lnk desktop url appimage "
                "kdbx key pfx p12 pem asc gpg pgp crt cer ovpn wallet vhd vhdx vdi qcow2 img "
                "bak backup lock tmp temp part partial download crdownload filepart")
                .split(' ');
        return QSet<QString>(types.cbegin(), types.cend());
    }();
    if (protected_types.contains(suffix))
        return true;
    static const QRegularExpression words(
        QStringLiteral(R"((?:^|[^\p{L}])(?:final|signed|contract|agreement|legal|confidential|payroll|personnel|)"
                       R"(invoice|tax|bank|payment|receipt|salary|accounting|finance|financial|passport|family|backup|)"
                       R"(финал|итог|подпис|договор|контракт|кадров|конфиденц|плат[её]ж|сч[её]т|финанс|налог|)"
                       R"(зарплат|бухгалт|банк|квитанц|накладн|паспорт|семейн|свидетельств|пенси|акт(?:[^\p{L}]|$)|)"
                       R"(резервн|трудов|расч[её]т|оригинал)|\.(?:tmp|part|crdownload|download|filepart|partial)\.)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return words.match(path).hasMatch();
}

std::optional<reasons> classify(const archive::folder &root, const storage_survey::file &file, const protections &rules,
                                const QSet<QString> &excluded, qint64 old_before, bool preview = false) {
    const bool pending = preview && file.listed && !file.links;
    if (!file.counted || (!pending && (file.listed || file.links != 1)) || !file.revision.valid() ||
        file.revision.times.isEmpty() || file.allocated < 0 || !ordinary_name(root.path, file.path, purpose::cleanup) ||
        protected_path(excluded, file.path))
        return {};
    const QFileInfo info(file.path);
    const auto suffix = info.suffix().toLower();
    if (sensitive(file.path, suffix))
        return {};
    static const QSet<QString> installers{"msi", "msix", "appx", "msixbundle", "deb", "rpm", "dmg", "pkg", "apk"};
    static const QSet<QString> office_macros{"docm", "dotm", "xlsm", "xltm", "pptm", "ppsm"};
    const bool installer =
        installers.contains(suffix) || (suffix == "exe" && detail::installer_executable(info.fileName()));
    if (suffix == "exe" && !installer)
        return {};
    reasons why{inside(rules.downloads, file.path), installer, file.allocated >= large_bytes,
                file.modified > 0 && file.modified <= old_before};
    if (!why.download && !why.installer && !why.large && !why.old)
        return {};
    // Keep every supported document and project format protected even when the file is in Downloads.
    // Checking a suffix is independent of the search index and does not read the file.
    why.needs_copy = FileManager::supports_file_extension(suffix) || office_macros.contains(suffix) ||
                     (why.old && !why.download && !why.installer && !why.large);
    if (!suitable_file(file.path))
        return {};
    return why;
}

bool current_file(const storage_survey::file &file, const archive::folder &root) {
    const auto current = inspect_space(file.path, false);
    const auto directory = inspect_space(root.path, true);
    return file.counted && file.links == 1 && current.links == 1 && current.revision.valid() &&
           current.revision == file.revision && current.allocated == file.allocated &&
           current.modified == file.modified && current.created == file.created && current.allocated >= 0 &&
           directory.revision.identity == root.identity && !current.device.isEmpty() &&
           current.device == directory.device && FileManager::content_volume(file.path) == root.volume &&
           QStorageInfo(file.path).rootPath() == QStorageInfo(root.path).rootPath() && archive::available(root);
}

issue validate_copy(const item &row, const review &list, const archive::control &job, bool read) {
    const auto &reference = list.rules.reference;
    const auto &peer = row.archived;
    const auto &source = row.file;
    if (!peer.verified())
        return row.why.needs_copy ? issue::needs_copy : issue::none;
    if (!ordinary_name(reference.path, peer.path, purpose::archive_read))
        return issue::outside_archive;
    const auto location = [&] {
        return detail::copy_location(list, row, QStorageInfo(reference.path).rootPath(),
                                     QStorageInfo(peer.path).rootPath(),
                                     archive::drive_placement(source.path, peer.path));
    };
    const auto safe = [&]() {
        const auto checked = inspect_space(peer.path, false);
        return archive::available(reference) && checked.links == 1 && checked.revision == peer.revision &&
               checked.revision.identity != source.revision.identity && checked.revision.size == source.revision.size &&
               FileManager::content_volume(peer.path) == reference.volume && current_file(source, list.root);
    };
    if (!safe())
        return issue::stale;
    if (const auto error = location(); error != issue::none)
        return error;
    if (!read)
        return issue::none;
    if (!archive::storage::identical(source.path, source.revision, peer.path, peer.revision, job))
        return job.stopped() ? issue::cancelled : issue::different_contents;
    return safe() && location() == issue::none ? issue::none : issue::stale;
}

issue valid_group(const review &list, const protections &current, const archive::control &job) {
    if (job.stopped())
        return issue::cancelled;
    if (!list.ready() || !storage_survey::current_scope(list.root, list.root_created))
        return issue::unavailable;
    if (list.rules != current)
        return issue::protections_changed;
    QHash<QString, QByteArray> ids;
    const auto result = check_protections(list, ids, job);
    return result == issue::none && ids != list.exclusion_ids ? issue::protected_location : result;
}

issue valid_item(const review &list, const item &row, const QSet<QString> &excluded, const archive::control &job,
                 bool require_copy) {
    if (job.stopped())
        return issue::cancelled;
    const auto why =
        classify(list.root, row.file, list.rules, excluded, list.measured.addDays(-unchanged_days).toMSecsSinceEpoch());
    if (!why || *why != row.why || !readable_ancestors(list.root.path, row.file.path) ||
        row.opened_seconds != list.rules.opened_seconds.value(normalized_path(row.file.path)))
        return issue::unsafe;
    if (!current_file(row.file, list.root))
        return issue::stale;
    return require_copy ? validate_copy(row, list, job, false) : issue::none;
}

bool add(qint64 &total, qint64 value) {
    if (value < 0 || total > std::numeric_limits<qint64>::max() - value)
        return false;
    total += value;
    return true;
}

std::optional<qint64> free_space(const review &list) {
    if (!storage_survey::current_scope(list.root, list.root_created))
        return {};
    QStorageInfo volume(list.root.path);
    volume.refresh();
    if (!volume.isValid() || !volume.isReady() || volume.bytesFree() < 0 || volume.bytesFree() > volume.bytesTotal() ||
        !storage_survey::current_scope(list.root, list.root_created))
        return {};
    return volume.bytesFree();
}

bool system_trash(const item &row);
}

review inspect(const storage_survey::snapshot &measurement, const protections &rules, const archive::control &job) {
    review list{measurement.root, measurement.measured, rules, {}};
    list.root_created = measurement.root_created;
    list.excluded_mounts = measurement.excluded_mounts;
    if (!measurement.ready() || !storage_survey::current_scope(list.root, list.root_created)) {
        list.error = issue::unavailable;
        return list;
    }
    list.error = check_protections(list, list.exclusion_ids, job);
    if (list.error != issue::none)
        return list;
    if (measurement.limited || measurement.compact) {
        list.skipped = measurement.file_count();
        return list;
    }
    auto excluded = protected_paths(rules, job);
    for (const auto &path : measurement.incomplete_directories)
        excluded.insert(normalized_path(path));
    for (const auto &path : measurement.skipped)
        excluded.insert(normalized_path(path));
    if (job.stopped()) {
        list.error = issue::cancelled;
        return list;
    }
    QSet<QByteArray> ambiguous;
    for (const auto &file : measurement.files)
        if (!file.counted || (!file.listed && file.links != 1))
            ambiguous.insert(file.revision.identity);
    const auto cutoff = measurement.measured.addDays(-unchanged_days).toMSecsSinceEpoch();
    QSet<QString> readable;
    for (const auto &file : measurement.files) {
        if (job.stopped()) {
            list.error = issue::cancelled;
            break;
        }
        const auto why = classify(list.root, file, rules, excluded, cutoff, true);
        if (!why || ambiguous.contains(file.revision.identity) ||
            !readable_ancestors(list.root.path, file.path, &readable) || !file.single_link()) {
            ++list.skipped;
            continue;
        }
        auto checked = file;
        checked.links = 1;
        checked.listed = false;
        list.files.append({std::move(checked), *why, rules.opened_seconds.value(normalized_path(file.path))});
    }
    if (list.error == issue::none)
        list.error = valid_group(list, rules, job);
    if (list.error != issue::none)
        list.files.clear();
    std::sort(list.files.begin(), list.files.end(), [](const item &left, const item &right) {
        return left.file.allocated == right.file.allocated ? left.file.path < right.file.path
                                                           : left.file.allocated > right.file.allocated;
    });
    return list;
}

copy verify_copy(const review &list, int row, const QString &path, const protections &current,
                 const archive::control &job) {
    copy checked;
    checked.error = valid_group(list, current, job);
    if (checked.error != issue::none)
        return checked;
    if (row < 0 || row >= list.files.size() || !ordinary_name(current.reference.path, path, purpose::archive_read)) {
        checked.error = issue::outside_archive;
        return checked;
    }
    auto selected = list.files[row];
    checked.error = valid_item(list, selected, protected_paths(current, job), job, false);
    if (checked.error != issue::none)
        return checked;
    checked.path = path;
    checked.revision = archive::storage::inspect_file(path);
    if (!checked.revision.valid()) {
        checked.error = issue::stale;
        return checked;
    }
    selected.archived = checked;
    checked.error = validate_copy(selected, list, job, true);
    return checked;
}

selection prepare(const review &list, const QSet<int> &rows, const protections &current, const archive::control &job) {
    selection result;
    result.approved = {list.root, list.measured, list.rules, {}};
    auto &approved = result.approved;
    approved.root_created = list.root_created;
    approved.exclusion_ids = list.exclusion_ids;
    approved.excluded_mounts = list.excluded_mounts;
    approved.error = valid_group(list, current, job);
    if (approved.error != issue::none)
        return result;
    if (rows.isEmpty()) {
        approved.error = issue::no_selection;
        return result;
    }
    const auto excluded = protected_paths(current, job);
    QSet<QByteArray> identities;
    auto order = rows.values();
    std::ranges::sort(order);
    for (const auto index : order) {
        if (index < 0 || index >= list.files.size()) {
            approved.error = issue::unsafe;
            break;
        }
        const auto &row = list.files[index];
        approved.error = valid_item(list, row, excluded, job, true);
        if (approved.error != issue::none)
            break;
        if (identities.contains(row.file.revision.identity)) {
            approved.error = issue::unsafe;
            break;
        }
        if (!add(result.allocated, row.file.allocated)) {
            approved.error = issue::overflow;
            break;
        }
        identities.insert(row.file.revision.identity);
        approved.files.append(row);
    }
    if (approved.error != issue::none) {
        approved.files.clear();
        result.allocated = 0;
    }
    return result;
}

outcome detail::dispatch(const selection &confirmed, const protections &current, const archive::control &job,
                         const recycle &move) {
    outcome result;
    const auto &list = confirmed.approved;
    if (!confirmed.ready() || !move) {
        result.error = issue::no_selection;
        return result;
    }
    // Validate the entire selection before touching the first file. Then
    // validate each object again at its own turn, including archive evidence.
    QSet<int> rows;
    for (int i = 0; i < list.files.size(); ++i)
        rows.insert(i);
    const auto checked = prepare(list, rows, current, job);
    if (!checked.ready() || checked.allocated != confirmed.allocated) {
        result.error = checked.ready() ? issue::stale : checked.approved.error;
        return result;
    }
    result.free_before = free_space(list);
    if (!result.free_before) {
        result.error = issue::unavailable;
        return result;
    }
    for (const auto &row : list.files) {
        result.stopped_at = row.file.path;
        if (job.progress)
            job.progress(row.file.path, result.moved_bytes);
        result.error = valid_group(list, current, job);
        // A favorite or a workspace alias can be retargeted while another item is being processed,
        // without changing either the configured path or the selected file's identity.
        if (result.error == issue::none)
            result.error = valid_item(list, row, protected_paths(current, job), job, true);
        if (result.error == issue::none && row.archived.verified())
            result.error = validate_copy(row, list, job, true);
        if (result.error == issue::none && row.archived.verified() &&
            protected_path(protected_paths(current, job), row.file.path))
            result.error = issue::protections_changed;
        if (result.error == issue::none)
            result.error = valid_group(list, current, job);
        if (result.error != issue::none)
            break;
        if (job.stopped()) {
            result.error = issue::cancelled;
            break;
        }
        if (!current_file(row.file, list.root) || !readable_ancestors(list.root.path, row.file.path)) {
            result.error = issue::stale;
            break;
        }
        if (!move(row) || QFileInfo::exists(row.file.path)) {
            result.error = issue::trash_unavailable;
            break;
        }
        result.moved.append(row.file.path);
        result.moved_bytes += row.file.allocated;
        result.stopped_at.clear();
    }
    result.free_after = free_space(list);
    return result;
}

outcome move_to_trash(const selection &confirmed, const protections &current, const archive::control &job) {
    return detail::dispatch(confirmed, current, job, system_trash);
}

#ifndef Q_OS_WIN
bool detail::confirmed_destination(const item &row, const QString &path) {
    if (path.isEmpty())
        return false;
    const auto moved = inspect_space(path, false);
    return moved.links == 1 && moved.revision.identity == row.file.revision.identity &&
           moved.revision.size == row.file.revision.size && moved.modified == row.file.modified;
}
#endif

namespace {
#ifdef Q_OS_WIN
// FOF_ALLOWUNDO by itself permits permanent deletion when the source cannot
// be recycled. Require the modern shell's recycle-only flag and veto any item
// for which the shell does not advertise recycling immediately before dispatch.
class RecycleOnly final : public IFileOperationProgressSink {
    LONG references = 1;
    const storage_survey::file expected;

public:
    bool recycled = false;

    explicit RecycleOnly(const storage_survey::file &file) : expected(file) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IFileOperationProgressSink)
            return E_NOINTERFACE;
        *out = static_cast<IFileOperationProgressSink *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = InterlockedDecrement(&references);
        if (!count)
            delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem *object) override {
        if (!(flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) || !object)
            return E_ABORT;
        PWSTR raw = nullptr;
        if (FAILED(object->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw)
            return E_ABORT;
        const auto release = qScopeGuard([&] { CoTaskMemFree(raw); });
        const auto path = QDir::fromNativeSeparators(QString::fromWCharArray(raw));
        const auto file = inspect_space(path, false);
        return normalized_path(path) == normalized_path(expected.path) && file.links == 1 &&
                       file.revision == expected.revision && file.allocated == expected.allocated
                   ? S_OK
                   : E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD flags, IShellItem *, HRESULT result,
                                             IShellItem *destination) override {
        recycled = (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) && result == S_OK && destination;
        return recycled ? S_OK : E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT result) override { return result; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem *, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override {
        return E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override {
        return E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override {
        return E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem *, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem *, LPCWSTR, LPCWSTR, DWORD, HRESULT,
                                          IShellItem *) override {
        return E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};
#endif

bool system_trash(const item &row) {
    const auto &path = row.file.path;
#ifdef Q_OS_WIN
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return false;
    const auto uninitialize = qScopeGuard([] { CoUninitialize(); });
    const auto root = QDir::toNativeSeparators(QStorageInfo(path).rootPath()).toStdWString();
    SHQUERYRBINFO bin{};
    bin.cbSize = sizeof(bin);
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED || FAILED(SHQueryRecycleBinW(root.c_str(), &bin)))
        return false;
    IShellItem *source = nullptr;
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    if (FAILED(SHCreateItemFromParsingName(native.c_str(), nullptr, IID_PPV_ARGS(&source))) || !source)
        return false;
    const auto release_source = qScopeGuard([&] { source->Release(); });
    auto *guard = new RecycleOnly(row.file);
    const auto release_guard = qScopeGuard([&] { guard->Release(); });
    IFileOperation *operation = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation))) ||
        !operation)
        return false;
    const auto release_operation = qScopeGuard([&] { operation->Release(); });
    BOOL aborted = TRUE;
    return SUCCEEDED(operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE | FOF_ALLOWUNDO |
                                                  FOF_NOERRORUI | FOF_SILENT)) &&
           SUCCEEDED(operation->DeleteItem(source, guard)) && SUCCEEDED(operation->PerformOperations()) &&
           SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted && guard->recycled;
#else
    // The trash backend takes a pathname and a concurrent rename is possible.
    // Confirm which object was moved before continuing with the rest of the batch.
    QString destination;
    return QFile::moveToTrash(path, &destination) && detail::confirmed_destination(row, destination);
#endif
}
}
}
