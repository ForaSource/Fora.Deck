#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QtEndian>
#include <QUuid>
#include <shared_mutex>
#include <utility>

#include "ArchiveStorage.h"
#include "FileManager.h"
#include "NtfsRecords.h"
#include "PathHelpers.h"
#include "ProfileSettings.h"
#include "SqliteHelpers.h"
#include "StorageSurvey.h"
#include "VolumeIndex.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <csignal>
#endif

namespace storage_survey {
namespace {
constexpr int maximum_paths = 1000000;
constexpr int maximum_path_bytes = 256 * 1024 * 1024;
constexpr int maximum_skips = 256;

QString category(const QString &path) {
    // File extensions are sufficient for this estimate. A survey must never sniff file contents.
    static const QHash<QString, QString> groups = [] {
        QHash<QString, QString> result;
        const auto add = [&](const QString &name, const QString &extensions) {
            for (const auto &ext : extensions.split(' '))
                result.insert(ext, name);
        };
        add("images", "jpg jpeg png bmp webp heif heic avif tiff tif gif svg raw dng nef arw cr2 cr3 psd xcf");
        add("video", "mp4 mov mkv avi mpg mpeg webm m4v ts m2ts wmv flv ogv");
        add("audio", "mp3 wav flac aac m4a ogg opus wma aiff");
        add("documents", "pdf docx doc xlsx xls pptx ppt txt rtf csv md odt ods odp epub mobi");
        add("archives", "zip rar 7z tar gz bz2 zst xz tgz iso img vhd vhdx vdi qcow2");
        add("installers", "exe msi msix cab deb rpm pkg appimage apk dmg");
        return result;
    }();
    return groups.value(QFileInfo(path).suffix().toLower(), QStringLiteral("other"));
}

volume volume_info(const QString &path) {
    const QStorageInfo mounted(path);
    if (!mounted.isReady() || !mounted.isValid() || mounted.bytesTotal() <= 0 || mounted.bytesFree() < 0 ||
        mounted.bytesFree() > mounted.bytesTotal())
        return {};
    return {mounted.rootPath(),  FileManager::content_volume(path), mounted.displayName(), mounted.bytesTotal(),
            mounted.bytesFree(), mounted.bytesAvailable()};
}

bool inside(const QString &folder, const QString &path) {
    const auto key = normalized_path(folder);
    const auto target = normalized_path(path);
    return key == target || target.startsWith(key.endsWith('/') ? key : key + '/');
}

bool add(qint64 &total, qint64 bytes) {
    if (bytes < 0 || total > std::numeric_limits<qint64>::max() - bytes)
        return false;
    total += bytes;
    return true;
}

bool larger(const bucket &left, const bucket &right) {
    return left.allocated == right.allocated ? left.name < right.name : left.allocated > right.allocated;
}

QByteArray directory_id(const QByteArray &identity, qint64 created) {
    // Filesystems can recycle a directory's inode immediately after rmdir. A modification
    // timestamp would also invalidate the baseline every time a file was added.
    return created > 0 ? "born:" + QByteArray::number(created) + ':' + identity : identity;
}

void skip(snapshot &out, const QString &path) {
    ++out.skipped_count;
    if (out.skipped.size() < maximum_skips)
        out.skipped.append(path);
}

bool summarize(snapshot &out, const archive::control &job) {
    QHash<QString, qsizetype> parents;
    for (qsizetype i = 0; i < out.folders.size(); ++i)
        parents.insert(out.folders.at(i).name, i);
    out.allocated = out.directory_bytes;
    QHash<QString, bucket> types;
    types.insert("directories", {"directories", out.directory_bytes, 0});
    // A hard-linked file belongs to its first lexical path for breakdowns. Retain all names
    // and the on-disk link count so a reviewer can never mistake one name for a reclaimable file.
    std::sort(out.files.begin(), out.files.end(), [](const auto &a, const auto &b) { return a.path < b.path; });
    QSet<QByteArray> seen;
    for (auto &item : out.files) {
        if (job.stopped())
            return false;
        if (seen.contains(item.revision.identity)) {
            item.counted = false;
            ++out.linked;
            continue;
        }
        seen.insert(item.revision.identity);
        if (!add(out.allocated, item.allocated))
            return false;
        const auto folder = parents.value(QFileInfo(item.path).path(), -1);
        if (folder < 0)
            return false;
        auto &parent = out.folders[folder];
        ++parent.files;
        parent.allocated += item.allocated;
        const auto name = category(item.path);
        auto &group = types[name];
        group.name = name;
        ++group.files;
        group.allocated += item.allocated;
    }
    // Directories are discovered parent-first, so every directory is complete on the reverse pass.
    for (qsizetype i = out.folders.size() - 1; i > 0; --i) {
        const auto &child = out.folders.at(i);
        const auto parent = parents.value(QFileInfo(child.name).path(), -1);
        if (parent < 0 || parent >= i)
            return false;
        out.folders[parent].allocated += child.allocated;
        out.folders[parent].files += child.files;
    }
    out.categories = types.values();
    std::sort(out.folders.begin(), out.folders.end(), larger);
    std::sort(out.categories.begin(), out.categories.end(), larger);
    return true;
}
}

QVector<volume> volumes() {
    QVector<volume> result;
    QSet<QString> seen;
    for (const auto &root : FileManager::volume_roots()) {
        auto current = volume_info(root);
        if (current.device.isEmpty() || seen.contains(current.device))
            continue;
        seen.insert(current.device);
        result.append(std::move(current));
    }
    return result;
}

bool current_scope(const archive::folder &root, qint64 created) {
    if (!archive::available(root))
        return false;
    const auto now = archive::storage::inspect_listed_directory(root.path);
    return now.revision.identity == root.identity && now.created == created;
}

namespace {
// NTFS FileIdInfo uses an eight-byte volume serial followed by a 128-bit file ID.
// The service also returns the 64-bit NTFS object number observed in the listing.
bool matches_object(const QByteArray &identity, const QByteArray &device, quint64 number) {
    return number && device.size() == 8 && identity.size() == 24 && identity.startsWith(device) &&
           qFromLittleEndian<quint64>(identity.constData() + 8) == number;
}

bool direct_metadata(const volume_index::file &row) {
    constexpr quint32 sparse_or_compressed = 0x200 | 0x800;
    return !(row.attributes & sparse_or_compressed) && row.size >= 0 && row.allocated >= 0 && row.links > 0 &&
           row.created > 0 && row.modified > 0 && row.revision > 0 && row.write_time > 0 &&
           row.write_time / 10000 - 11644473600000LL == row.modified && !row.identity.isEmpty();
}
}

std::optional<snapshot> detail::index_snapshot(const archive::folder &root, const archive::storage::space_info &source,
                                               const QSet<QString> &mounts, volume_index::snapshot index,
                                               const archive::control &job, const metadata_reader &read) {
    const auto key = normalized_path(root.path);
    if (!read || job.stopped() || !root.valid() || source.revision.identity != root.identity ||
        !index.directories.contains(key) || index.completion.cursor.isEmpty())
        return {};
    snapshot result;
    result.root = root;
    result.root_created = source.created;
    result.indexed = true;
    result.cost = {index.completion.listing_ms, index.completion.access_ms, index.completion.refinement_ms, 0};
    qint64 path_bytes = 0;
    qsizetype examined = 0;
    quint64 refinement_ns = 0;
    QSet<QString> accepted, gaps;
    QSet<quint64> objects;
    QHash<QByteArray, qsizetype> multiple;
    // The parent is the last verified name we may expose. Keep all unsafe
    // branches independent of the diagnostic display limit.
    const auto gap = [&](const QString &parent, quint32 count = 1) {
        result.skipped_count += count;
        if (!gaps.contains(parent)) {
            gaps.insert(parent);
            result.incomplete_directories.append(parent);
            if (result.skipped.size() < maximum_skips)
                result.skipped.append(parent);
        }
    };
    const auto account = [&](const QString &path, const QString &parent) {
        path_bytes += path.size() * qint64(sizeof(QChar));
        if (++examined > maximum_paths || path_bytes > maximum_path_bytes) {
            result.limited = true;
            gap(root.path);
            return false;
        }
        if (job.progress && (examined == 1 || examined % 128 == 0))
            job.progress(parent, examined);
        return !job.stopped();
    };
    const auto inspect = [&](const QString &path, bool directory) {
        QElapsedTimer clock;
        clock.start();
        const auto info = read(path, directory);
        refinement_ns += static_cast<quint64>(clock.nsecsElapsed());
        if (!directory)
            ++result.cost.refined_files;
        return info;
    };
    // The completed service snapshot already includes its bounded catch-up.
    // Traverse the verified parent-first map, never replay the dirty list twice.
    const auto prefix = key.endsWith('/') ? key : key + '/';
    for (auto it = index.directories.begin(); it != index.directories.end(); ++it) {
        if (job.stopped())
            return {};
        auto &folder = it.value();
        // Keep parent identities, but release packet payloads as each folder
        // is converted instead of retaining two full sets of file metadata.
        const auto files = std::exchange(folder.files, {});
        const auto children = std::exchange(folder.children, {});
        const auto &path = folder.path;
        const bool at_root = it.key() == key;
        if (it.key() != normalized_path(path) || (!at_root && !it.key().startsWith(prefix)) ||
            !(folder.attributes & ntfs_records::directory) || (folder.attributes & ntfs_records::reparse) ||
            (folder.empty && (!files.isEmpty() || !children.isEmpty() || folder.skipped)))
            return {};
        const auto parent = at_root ? QString{} : QFileInfo(path).path();
        if (at_root) {
            if (path != root.path || !matches_object(root.identity, source.device, folder.object))
                return {};
        } else {
            const auto upper = index.directories.constFind(normalized_path(parent));
            if (upper == index.directories.cend() || upper->path != parent || upper->empty ||
                (folder.parent && upper->object != folder.parent))
                return {};
            if (!accepted.contains(parent))
                continue;
            if (!account(path, parent))
                break;
            if (mounts.contains(it.key())) {
                result.excluded_mounts.insert(it.key());
                gap(parent);
                continue;
            }
        }
        const auto stamp = inspect(path, true);
        if (!stamp.revision.valid() || stamp.device != source.device || stamp.allocated < 0 ||
            !matches_object(stamp.revision.identity, source.device, folder.object) ||
            (folder.created > 0 && stamp.created != folder.created) || objects.contains(folder.object)) {
            if (at_root)
                return {};
            gap(parent);
            continue;
        }
        if (at_root && (stamp.revision.identity != root.identity || stamp.created != source.created))
            return {};
        objects.insert(folder.object);
        accepted.insert(path);
        if (!add(result.directory_bytes, stamp.allocated))
            return {};
        result.folders.append({path, stamp.allocated, 0, directory_id(stamp.revision.identity, stamp.created)});
        if (folder.skipped)
            gap(path, folder.skipped);
        for (const auto &child : children) {
            if (job.stopped() || QFileInfo(child).path() != path)
                return {};
            if (!index.directories.contains(normalized_path(child)) && !folder.skipped)
                gap(path);
        }
        QSet<QString> names;
        names.reserve(files.size());
        for (const auto &row : files) {
            const QStringView name(row.name);
            if (job.stopped() || !row.object ||
                !ntfs_records::valid_name({name.utf16(), static_cast<std::size_t>(name.size())}) ||
                names.contains(row.name) || (row.attributes & (ntfs_records::directory | ntfs_records::reparse)))
                return {};
            names.insert(row.name);
            const auto child = QDir(path).filePath(row.name);
            if (!account(child, path))
                break;
            if (mounts.contains(normalized_path(child))) {
                gap(path);
                continue;
            }
            file item;
            item.path = child;
            if (direct_metadata(row)) {
                if (!matches_object(row.identity, source.device, row.object))
                    return {};
                item.revision = {row.identity,
                                 QByteArray::number(row.revision) + '/' + QByteArray::number(row.write_time), row.size};
                item.allocated = row.allocated;
                item.modified = row.modified;
                item.created = row.created;
                item.links = row.links;
            } else {
                // Allocation, link count and file time are not derivable from
                // the USN record. Use the same handle checks as a local walk.
                const auto verified = inspect(child, false);
                if (!verified.revision.valid() || verified.allocated < 0 || verified.links < 1 ||
                    verified.device != source.device ||
                    !matches_object(verified.revision.identity, source.device, row.object) ||
                    (row.created > 0 && row.created != verified.created)) {
                    gap(path);
                    continue;
                }
                item.revision = verified.revision;
                item.allocated = verified.allocated;
                item.modified = verified.modified;
                item.created = verified.created;
                item.links = verified.links;
            }
            if (item.links > 1) {
                if (const auto prior = multiple.constFind(item.revision.identity); prior != multiple.cend()) {
                    const auto &first = result.files.at(prior.value());
                    if (first.revision != item.revision || first.allocated != item.allocated ||
                        first.links != item.links)
                        return {};
                } else {
                    multiple.insert(item.revision.identity, result.files.size());
                }
            }
            result.files.append(std::move(item));
        }
        if (result.limited)
            break;
    }
    index.directories.clear();
    accepted.clear();
    objects.clear();
    multiple.clear();
    gaps.clear();
    if (job.stopped() || result.folders.isEmpty() || !summarize(result, job))
        return {};
    const auto milliseconds = refinement_ns / 1000000;
    result.cost.refinement_ms += qMin(milliseconds, std::numeric_limits<quint64>::max() - result.cost.refinement_ms);
    if (!result.limited && !result.skipped_count)
        result.journal_cursor = index.completion.cursor;
    return result;
}

snapshot measure(const archive::folder &root, const archive::control &job) {
    snapshot result;
    result.root = root;
    const auto fail = [&](const QString &message) {
        snapshot failure;
        failure.root = root;
        failure.cancelled = job.stopped();
        if (!failure.cancelled)
            failure.error = message;
        return failure;
    };
    const auto unavailable = QCoreApplication::translate(
        "Fora.Deck", "The selected folder or drive changed or is unavailable. Choose it again.");
    if (job.stopped() || !root.valid())
        return fail(unavailable);
    const volume_index::ScanGuard guard({root.path}, job.cancelled);
    if (!guard || job.stopped() || !archive::available(root))
        return fail(unavailable);
    using archive::storage::inspect_space;
    const auto source = archive::storage::inspect_listed_directory(root.path);
    if (source.device.isEmpty() || source.revision.identity != root.identity)
        return fail(unavailable);
    result.root_created = source.created;
    QSet<QString> mounts;
    for (const auto &mounted : QStorageInfo::mountedVolumes())
        mounts.insert(normalized_path(mounted.rootPath()));
    static std::atomic<quint64> next_generation{1};
    const volume_index::request scope{
        root.path,    volume_index::purpose::space, -1, {}, next_generation.fetch_add(1, std::memory_order_relaxed),
        job.cancelled};
    if (auto index = volume_index::enumerate(scope)) {
        auto prepared = detail::index_snapshot(root, source, mounts, std::move(*index), job,
                                               [](const QString &path, bool directory) {
                                                   return directory ? archive::storage::inspect_listed_directory(path)
                                                                    : archive::storage::inspect_space(path, false);
                                               });
        if (prepared)
            result = std::move(*prepared);
    }
    if (job.stopped() || !current_scope(root, source.created))
        return fail(unavailable);
    struct directory {
        QString path;
        QByteArray identity;
        qint64 created;
    };
    QVector<directory> pending;
    if (!result.indexed)
        pending.append({root.path, root.identity, source.created});
    QSet<QByteArray> visited;
    qsizetype examined = result.indexed ? result.files.size() + result.folders.size() - 1 : 0;
    qint64 path_bytes = 0;
    while (!pending.isEmpty() && !job.stopped() && !result.limited) {
        const auto location = pending.takeLast();
        const auto &path = location.path;
        const auto info = inspect_space(path, true);
        if (info.revision.identity != location.identity || info.created != location.created ||
            info.device != source.device || info.allocated < 0 || visited.contains(location.identity)) {
            skip(result, path);
            continue;
        }
        visited.insert(location.identity);
        const auto before_files = result.files.size();
        const auto before_pending = pending.size();
        std::error_code error;
        std::filesystem::directory_iterator next(filesystem_path(path), error);
        const std::filesystem::directory_iterator end;
        while (!error && next != end && !job.stopped()) {
            const auto native = next->path();
            std::error_code status_error;
            const auto status = next->symlink_status(status_error);
            next.increment(error);
#ifdef Q_OS_WIN
            // Keep the native name until validation. Converting malformed UTF-16 to UTF-8 can throw.
            const auto child = QDir::fromNativeSeparators(QString::fromStdWString(native.native()));
#else
            const auto child = path_text(native);
#endif
            path_bytes += child.size() * sizeof(QChar);
            if (++examined > maximum_paths || path_bytes > maximum_path_bytes) {
                result.limited = true;
                // Other pending subtrees were not examined either. Retain the full scope as uncertain.
                skip(result, root.path);
                break;
            }
            if (job.progress && (examined == 1 || examined % 128 == 0))
                job.progress(path, examined);
            const bool folder = std::filesystem::is_directory(status);
            if (status_error || !child.isValidUtf16() || (!folder && !std::filesystem::is_regular_file(status)) ||
                filesystem_path(child) != native) {
                skip(result, child);
                continue;
            }
            if (const auto key = normalized_path(child); mounts.contains(key)) {
                if (folder)
                    result.excluded_mounts.insert(key);
                skip(result, child);
                continue;
            }
            const auto properties = inspect_space(child, folder);
            if (!properties.revision.valid() || properties.device != source.device || properties.allocated < 0) {
                skip(result, child);
                continue;
            }
            if (folder) {
                pending.append({child, properties.revision.identity, properties.created});
                continue;
            }
            result.files.append({child, properties.revision, properties.modified, properties.allocated,
                                 properties.links, true, properties.created});
        }
        const auto after = inspect_space(path, true);
        if (after.revision.identity != location.identity || after.created != location.created ||
            after.device != source.device) {
            // Discard names from a directory which was replaced during enumeration.
            result.files.resize(before_files);
            pending.resize(before_pending);
            skip(result, path);
            continue;
        }
        if (error || after.revision != info.revision) {
            // The folder may already have contributed files before enumeration failed.
            // A long list of skipped links must not hide this gap from the cleanup review.
            result.incomplete_directories.append(path);
            skip(result, path);
        }
        if (!add(result.directory_bytes, after.allocated))
            return fail(unavailable);
        result.folders.append({path, after.allocated, 0, directory_id(location.identity, location.created)});
    }
    if (job.stopped() || !archive::available(root))
        return fail(unavailable);
    if (result.folders.isEmpty() || (!result.indexed && !summarize(result, job)))
        return fail(QCoreApplication::translate("Fora.Deck", "Could not total the checked space."));
    if (result.skipped_count && result.files.isEmpty() && !result.allocated)
        return fail(QCoreApplication::translate("Fora.Deck", "Could not total the checked space."));
    const auto capacity = volume_info(root.path);
    if (job.stopped() || capacity.device != root.volume || !current_scope(root, result.root_created))
        return fail(unavailable);
    result.total = capacity.total;
    result.free = capacity.free;
    result.available = capacity.available;
    result.measured = QDateTime::currentDateTimeUtc();
    if (job.progress)
        job.progress(root.path, examined);
    return result;
}

namespace {
// Check each unmatched path against its ancestors. A large measurement can have hundreds
// of skipped folders, and checking every prefix for each file would be quadratic.
class Gaps {
    bool incomplete;
    QSet<QString> prefixes;

public:
    Gaps(const snapshot &scope, const snapshot &other, const archive::control &job)
        : incomplete(scope.limited || scope.skipped_count > scope.skipped.size()) {
        if (incomplete || scope.skipped.isEmpty())
            return;
        for (const auto &path : scope.skipped) {
            auto key = normalized_path(path);
            if (key.endsWith('/'))
                key.chop(1);
            prefixes.insert(key);
        }
        // A directory can be stat'ed even if its entries cannot be read. Follow its
        // identity across a rename, in either direction, without treating its contents
        // as a new allocation or a removal.
        QSet<QByteArray> skipped_ids;
        for (const auto &folder : scope.folders) {
            if (job.stopped())
                return;
            if (!folder.directory_id.isEmpty() && prefixes.contains(normalized_path(folder.name)))
                skipped_ids.insert(folder.directory_id);
        }
        if (!skipped_ids.isEmpty())
            for (const auto &folder : other.folders) {
                if (job.stopped())
                    return;
                if (skipped_ids.contains(folder.directory_id))
                    prefixes.insert(normalized_path(folder.name));
            }
    }

    bool covers(const QString &path) const {
        if (incomplete || prefixes.isEmpty())
            return incomplete;
        auto key = normalized_path(path);
        while (!prefixes.contains(key)) {
            const auto separator = key.lastIndexOf('/');
            if (separator < 0)
                return false;
            key.truncate(separator);
        }
        return true;
    }
};

bool same_object(const file &a, const file &b) {
    if (a.revision.identity != b.revision.identity || a.revision.identity.isEmpty())
        return false;
    if (a.created > 0 && b.created > 0)
        return a.created == b.created;
    // Without a creation stamp, an inode that moved and changed cannot prove a rename.
    return a.path == b.path || (a.modified == b.modified && a.allocated == b.allocated);
}
}

comparison compare(const snapshot &previous, const snapshot &current, const archive::control &job) {
    comparison result;
    if (!previous.ready() || !current.ready() || previous.root != current.root ||
        previous.root_created != current.root_created || previous.measured >= current.measured || job.stopped())
        return result;
    result.previous = previous.measured;
    result.previous_skips = previous.skipped_count;
    result.allocated_change = current.allocated - previous.allocated;
    result.free_change = current.free - previous.free;
    QHash<QByteArray, const file *> before;
    before.reserve(previous.files.size());
    const Gaps prior_gaps(previous, current, job);
    const Gaps current_gaps(current, previous, job);
    for (const auto &item : previous.files) {
        if (job.stopped())
            return {};
        if (item.counted)
            before.insert(item.revision.identity, &item);
    }
    QHash<QString, qint64> growth;
    for (const auto &item : current.files) {
        if (job.stopped())
            return {};
        if (!item.counted)
            continue;
        const auto *old = before.value(item.revision.identity);
        if (old && same_object(*old, item)) {
            before.remove(item.revision.identity);
            if (old->path != item.path && old->links == 1 && item.links == 1) {
                ++result.moved;
                result.moved_bytes += qMin(old->allocated, item.allocated);
            }
            if (item.allocated != old->allocated)
                growth[QFileInfo(item.path).path()] += item.allocated - old->allocated;
        } else if (prior_gaps.covers(item.path))
            ++result.unchecked;
        else
            growth[QFileInfo(item.path).path()] += item.allocated;
    }
    QHash<QString, qint64> removed;
    for (const auto *old : std::as_const(before)) {
        if (job.stopped())
            return {};
        if (current_gaps.covers(old->path))
            ++result.unchecked;
        else if (!growth.isEmpty())
            removed[QFileInfo(old->path).path()] += old->allocated;
    }
    if (!removed.isEmpty()) {
        // An atomic save replaces the file ID. Offset the previous allocation
        // in the same directory even when it moved and its old name was reused.
        QHash<QByteArray, QString> previous_names;
        for (const auto &folder : previous.folders) {
            if (job.stopped())
                return {};
            if (!folder.directory_id.isEmpty() && removed.contains(folder.name))
                previous_names.insert(folder.directory_id, folder.name);
        }
        for (const auto &folder : current.folders) {
            if (job.stopped())
                return {};
            const auto prior = previous_names.constFind(folder.directory_id);
            if (prior != previous_names.cend())
                growth[folder.name] -= removed.take(*prior);
        }
        // Root-level files and older measurements without directory IDs use paths.
        for (auto it = removed.cbegin(); it != removed.cend(); ++it)
            growth[it.key()] -= it.value();
    }
    const auto larger_increase = [](const auto &a, const auto &b) {
        return a.second == b.second ? a.first < b.first : a.second > b.second;
    };
    for (auto it = growth.cbegin(); it != growth.cend(); ++it) {
        if (job.stopped())
            return {};
        if (it.value() <= 0)
            continue;
        const auto candidate = qMakePair(it.key(), it.value());
        if (result.growth.size() == 3 && !larger_increase(candidate, result.growth.constLast()))
            continue;
        result.growth.append(candidate);
        std::sort(result.growth.begin(), result.growth.end(), larger_increase);
        if (result.growth.size() > 3)
            result.growth.removeLast();
    }
    return result;
}

namespace {
using foradeck::sqlite_execute;
using foradeck::SqliteStatement;
using database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
constexpr int history_page_limit = 65536;
// Recovery must not rename a database still used by a measurement or an overview refresh.
std::shared_mutex history_access;

void require(bool ok) {
    if (!ok)
        throw std::runtime_error("Invalid storage history");
}

QString history_path(const QString &settings_file) {
    require(QFileInfo(settings_file).isAbsolute());
    return QFileInfo(settings_file).dir().filePath("storage-history.sqlite");
}

bool no_sidecars(const QString &path) {
    for (const auto *suffix : {"-journal", "-wal", "-shm"}) {
        const QFileInfo file(path + suffix);
        if (file.exists() || file.isSymbolicLink() || file.isJunction())
            return false;
    }
    return true;
}

bool publish(const QString &from, const QString &to) {
    // Both names are on the same filesystem. Never fall back to copying over an existing file.
#ifdef Q_OS_WIN
    return MoveFileExW(QDir::toNativeSeparators(from).toStdWString().c_str(),
                       QDir::toNativeSeparators(to).toStdWString().c_str(), MOVEFILE_WRITE_THROUGH);
#else
    return ::syscall(SYS_renameat2, AT_FDCWD, QFile::encodeName(from).constData(), AT_FDCWD,
                     QFile::encodeName(to).constData(), RENAME_NOREPLACE) == 0;
#endif
}

bool isolate_history(const QString &path, const archive::revision &expected) {
    const auto backup = path + ".previous-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto current = [&] {
        const auto attributes = archive::storage::inspect_space(path, false);
        return attributes.links == 1 && attributes.revision == expected && no_sidecars(path) && no_sidecars(backup);
    };
    // An idle SQLite connection may hold no transaction lock. Require exclusive
    // access to the actual file, including for a zero-byte interrupted creation.
#ifdef Q_OS_WIN
    const auto file = CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), DELETE | FILE_READ_ATTRIBUTES,
                                  0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const auto close = qScopeGuard([&] { CloseHandle(file); });
    const auto destination = QDir::toNativeSeparators(backup).toStdWString();
    if (destination.size() > 32767 || !current())
        return false;
    const auto bytes = static_cast<DWORD>(destination.size() * sizeof(wchar_t));
    const auto size = static_cast<DWORD>(sizeof(FILE_RENAME_INFO)) + bytes;
    auto storage = std::make_unique<std::byte[]>(size);
    auto *rename = std::construct_at(reinterpret_cast<FILE_RENAME_INFO *>(storage.get()));
    rename->ReplaceIfExists = FALSE;
    rename->FileNameLength = bytes;
    std::memcpy(rename->FileName, destination.data(), bytes);
    return SetFileInformationByHandle(file, FileRenameInfo, rename, size) != FALSE;
#else
    const auto name = QFile::encodeName(path);
    const auto fd = ::open(name.constData(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return false;
    const auto close = qScopeGuard([&] { ::close(fd); });
    // Use a descriptor-local notification with an ignored default disposition.
    // If another opener requests a lease break, give up instead of moving its file.
    if (::fcntl(fd, F_SETSIG, SIGURG) != 0 || ::fcntl(fd, F_SETLEASE, F_WRLCK) != 0)
        return false;
    struct stat held {
    }, named{};
    return current() && ::fstat(fd, &held) == 0 && ::lstat(name.constData(), &named) == 0 &&
           held.st_dev == named.st_dev && held.st_ino == named.st_ino && held.st_nlink == 1 &&
           ::fcntl(fd, F_GETLEASE) == F_WRLCK && publish(path, backup);
#endif
}

database open_database(const QString &path, bool write) {
    sqlite3 *raw = nullptr;
    auto mode = write ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY;
#ifdef SQLITE_OPEN_NOFOLLOW
    mode |= SQLITE_OPEN_NOFOLLOW;
#endif
    const auto status = sqlite3_open_v2(path.toUtf8().constData(), &raw, mode, nullptr);
    database db(raw, sqlite3_close);
    require(status == SQLITE_OK);
    sqlite3_busy_timeout(raw, write ? 1000 : 80);
    sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 256 * 1024);
    sqlite_execute(raw, "PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON;");
    return db;
}

constexpr auto owner_schema = "CREATE TABLE owner(profile TEXT PRIMARY KEY, version INTEGER NOT NULL)";
constexpr auto folders_schema =
    "CREATE TABLE folders(measurement INTEGER REFERENCES measurements ON DELETE CASCADE,"
    " identity BLOB NOT NULL,path TEXT NOT NULL, PRIMARY KEY(measurement,identity)) WITHOUT ROWID";
constexpr auto positions_schema =
    "CREATE TABLE survey_positions(measurement INTEGER PRIMARY KEY REFERENCES measurements ON DELETE CASCADE,"
    " format INTEGER NOT NULL,complete INTEGER NOT NULL,cursor BLOB NOT NULL)";
constexpr auto history_schema =
    "CREATE TABLE measurements(id INTEGER PRIMARY KEY, root TEXT NOT NULL, volume TEXT NOT NULL,"
    " identity BLOB NOT NULL, measured INTEGER NOT NULL, allocated INTEGER NOT NULL,"
    " free INTEGER NOT NULL, skipped INTEGER NOT NULL);"
    "CREATE INDEX by_area ON measurements(root,volume,identity,measured);"
    "CREATE TABLE files(measurement INTEGER REFERENCES measurements ON DELETE CASCADE,"
    " identity BLOB NOT NULL,path TEXT NOT NULL,allocated INTEGER NOT NULL,links INTEGER NOT NULL,"
    " modified INTEGER NOT NULL,created INTEGER NOT NULL,PRIMARY KEY(measurement,identity)) WITHOUT ROWID;"
    "CREATE TABLE issues(measurement INTEGER REFERENCES measurements ON DELETE CASCADE,path TEXT NOT NULL);"
    "CREATE INDEX skipped ON issues(measurement);"
    "CREATE TABLE growth(measurement INTEGER REFERENCES measurements ON DELETE CASCADE,path TEXT NOT NULL,"
    " bytes INTEGER NOT NULL);CREATE INDEX reasons ON growth(measurement);";

struct history_layout {
    bool owner = false;
    bool folders = false;
    bool positions = false;
};

history_layout check_layout(sqlite3 *db) {
    // The filename and an owner table alone do not identify a Fora.Deck database.
    // Only the original schema and recognized optional extensions are supported.
    auto required = QString::fromLatin1(history_schema).split(';', Qt::SkipEmptyParts);
    history_layout result;
    SqliteStatement rows(db, "SELECT sql FROM sqlite_master WHERE sql IS NOT NULL AND name NOT GLOB 'sqlite_*'");
    while (rows.next()) {
        auto sql = rows.qtext(0);
        if (sql == owner_schema)
            result.owner = true;
        else if (sql == positions_schema)
            result.positions = true;
        else if (sql.replace("folders( ", "folders(") == folders_schema)
            result.folders = true;
        else
            require(required.removeOne(sql));
    }
    require(required.isEmpty());
    return result;
}

void create_history(const QString &path, const QString &owner) {
    QTemporaryDir directory(path + ".init-XXXXXX");
    require(directory.isValid());
    const auto staging = directory.filePath("history.sqlite");
    {
        QFile empty(staging);
        require(empty.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFile::ReadOwner | QFile::WriteOwner));
    }
    {
        auto db = open_database(staging, true);
        auto *raw = db.get();
        sqlite_execute(raw, "BEGIN IMMEDIATE");
        sqlite_execute(raw, owner_schema);
        sqlite_execute(raw, history_schema);
        sqlite_execute(raw, folders_schema);
        sqlite_execute(raw, positions_schema);
        SqliteStatement grant(raw, "INSERT INTO owner(profile,version) VALUES(?,1)");
        grant.bind(1, owner);
        grant.next();
        sqlite_execute(raw, "COMMIT");
    }
    require(no_sidecars(staging) && no_sidecars(path) && publish(staging, path));
}

struct incompatible_history {
    archive::revision stamp;
};

database history(const QString &settings_file, bool write, bool create = false) {
    // Merely opening Storage or measuring without consent must never create a database.
    const auto path = history_path(settings_file);
    const QFileInfo info(path);
    require(!info.isSymbolicLink() && !info.isJunction() && no_sidecars(path));
    const auto owner = profile_settings::profile_identity(QSettings(settings_file, QSettings::IniFormat));
    if (!info.exists()) {
        if (!create)
            return {nullptr, sqlite3_close};
        create_history(path, owner);
    }
    const auto attributes = archive::storage::inspect_space(path, false);
    require(attributes.revision.valid() && attributes.links == 1);
    if (!attributes.revision.size)
        throw incompatible_history{attributes.revision};
    auto db = open_database(path, write);
    auto *raw = db.get();
    const auto layout = check_layout(raw);
    if (!layout.owner)
        throw incompatible_history{attributes.revision};
    {
        SqliteStatement grant(raw, "SELECT profile, version, typeof(version) FROM owner");
        if (!grant.next())
            throw incompatible_history{attributes.revision};
        const auto stored = grant.qtext(0);
        require(grant.number(1) == 1 && grant.qtext(2) == "integer" && !grant.next());
        require(stored.size() == 64 && QString::fromLatin1(QByteArray::fromHex(stored.toLatin1()).toHex()) == stored);
        if (stored != owner)
            throw incompatible_history{attributes.revision};
    }
    if (write) {
        sqlite_execute(raw, "PRAGMA secure_delete=ON;");
        if (!layout.folders)
            sqlite_execute(raw, folders_schema);
        if (!layout.positions)
            sqlite_execute(raw, positions_schema);
    }
    return db;
}

snapshot baseline(sqlite3 *db, const snapshot &current, const archive::control &job) {
    const auto &root = current.root;
    // Older history only recorded the OS file ID. Reuse it when the current folder
    // already existed at the time, never when the path and ID have since been reused.
    SqliteStatement lookup(db,
                           "SELECT id,measured,allocated,free,skipped FROM measurements "
                           "WHERE root=? AND volume=? AND (identity=? OR (identity=? AND measured>?)) AND measured<? "
                           "ORDER BY (measured<=?) DESC,measured DESC,id DESC LIMIT 1");
    lookup.bind(1, root.path);
    lookup.bind(2, root.volume);
    lookup.bind_blob(3, directory_id(root.identity, current.root_created));
    lookup.bind_blob(4, root.identity);
    lookup.bind(5, current.root_created);
    lookup.bind(6, current.measured.toMSecsSinceEpoch());
    lookup.bind(7, current.measured.addDays(-7).toMSecsSinceEpoch());
    if (!lookup.next())
        return {};
    const auto id = lookup.number(0);
    snapshot result;
    result.root = root;
    result.root_created = current.root_created;
    result.measured = QDateTime::fromMSecsSinceEpoch(lookup.number(1));
    result.allocated = lookup.number(2);
    result.free = lookup.number(3);
    result.skipped_count = lookup.number(4);
    require(result.measured.isValid() && result.allocated >= 0 && result.free >= 0 && result.skipped_count >= 0);
    SqliteStatement skips(db, "SELECT path FROM issues WHERE measurement=?");
    skips.bind(1, id);
    while (skips.next()) {
        const auto path = skips.qtext(0);
        require(result.skipped.size() < maximum_skips && inside(root.path, path));
        result.skipped.append(path);
    }
    SqliteStatement rows(db, "SELECT identity,path,allocated,links,modified,created FROM files WHERE measurement=?");
    rows.bind(1, id);
    qint64 sum = 0;
    qint64 path_bytes = 0;
    while (rows.next()) {
        if (job.stopped())
            return {};
        file item;
        item.revision.identity = rows.blob(0);
        item.path = rows.qtext(1);
        item.allocated = rows.number(2);
        item.links = rows.number(3);
        item.modified = rows.number(4);
        item.created = rows.number(5);
        path_bytes += item.path.size() * sizeof(QChar);
        require(!item.revision.identity.isEmpty() && item.revision.identity.size() <= 64 && add(sum, item.allocated) &&
                sum <= result.allocated && inside(root.path, item.path) && path_bytes <= maximum_path_bytes &&
                result.files.size() < maximum_paths);
        result.files.append(std::move(item));
    }
    if (result.skipped_count || current.skipped_count || current.folders.size() > 1) {
        SqliteStatement schema(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='folders'");
        if (schema.next()) {
            SqliteStatement folders(db, "SELECT identity,path FROM folders WHERE measurement=?");
            folders.bind(1, id);
            while (folders.next()) {
                if (job.stopped())
                    return {};
                const auto identity = folders.blob(0);
                const auto path = folders.qtext(1);
                path_bytes += path.size() * sizeof(QChar);
                require(!identity.isEmpty() && identity.size() <= 128 && inside(root.path, path) &&
                        path_bytes <= maximum_path_bytes &&
                        result.folders.size() + result.files.size() < maximum_paths);
                result.folders.append({path, 0, 0, identity});
            }
        }
    }
    return result;
}

struct history_full {};

bool insert_measurement(sqlite3 *db, const snapshot &current, const comparison &change, const archive::control &job) {
    const auto insert = [db](SqliteStatement &statement) {
        try {
            statement.next();
            statement.reset();
        } catch (const std::exception &) {
            // Finalizing another statement can overwrite the connection's error code.
            if (sqlite3_errcode(db) == SQLITE_FULL && !sqlite3_system_errno(db))
                throw history_full{};
            throw;
        }
    };
    SqliteStatement header(db, "INSERT INTO measurements(root,volume,identity,measured,allocated,free,skipped) "
                               "VALUES(?,?,?,?,?,?,?)");
    header.bind(1, current.root.path);
    header.bind(2, current.root.volume);
    header.bind_blob(3, directory_id(current.root.identity, current.root_created));
    header.bind(4, current.measured.toMSecsSinceEpoch());
    header.bind(5, current.allocated);
    header.bind(6, current.free);
    header.bind(7, current.skipped_count);
    insert(header);
    const auto id = sqlite3_last_insert_rowid(db);
    SqliteStatement directory(db, "INSERT INTO folders(measurement,identity,path) VALUES(?,?,?)");
    for (const auto &folder : current.folders) {
        if (job.stopped())
            return false;
        if (folder.name == current.root.path)
            continue;
        directory.bind(1, id);
        directory.bind_blob(2, folder.directory_id);
        directory.bind(3, folder.name);
        insert(directory);
    }
    SqliteStatement entry(db, "INSERT INTO files(measurement,identity,path,allocated,links,modified,created) "
                              "VALUES(?,?,?,?,?,?,?)");
    for (const auto &item : current.files) {
        if (job.stopped())
            return false;
        if (!item.counted)
            continue;
        entry.bind(1, id);
        entry.bind_blob(2, item.revision.identity);
        entry.bind(3, item.path);
        entry.bind(4, item.allocated);
        entry.bind(5, item.links);
        entry.bind(6, item.modified);
        entry.bind(7, item.created);
        insert(entry);
    }
    SqliteStatement issue(db, "INSERT INTO issues(measurement,path) VALUES(?,?)");
    for (const auto &path : current.skipped) {
        issue.bind(1, id);
        issue.bind(2, path);
        insert(issue);
    }
    SqliteStatement cause(db, "INSERT INTO growth(measurement,path,bytes) VALUES(?,?,?)");
    for (const auto &[path, bytes] : change.growth) {
        cause.bind(1, id);
        cause.bind(2, path);
        cause.bind(3, bytes);
        insert(cause);
    }
    // The survey has its own cursor. Neither a partial inventory nor a failed
    // transaction may advance it past a measurement that can be compared.
    SqliteStatement position(db, "INSERT INTO survey_positions(measurement,format,complete,cursor) VALUES(?,1,?,?)");
    position.bind(1, id);
    position.bind(2, current.complete() ? 1 : 0);
    position.bind_blob(3, current.committed_cursor());
    insert(position);
    if (job.stopped())
        return false;
    require(current_scope(current.root, current.root_created));
    sqlite_execute(db, "COMMIT");
    return true;
}

bool store(sqlite3 *db, const snapshot &current, comparison &change, const archive::control &job, int maximum_pages) {
    require(maximum_pages > 0 && maximum_pages <= history_page_limit);
    sqlite_execute(db, ("PRAGMA max_page_count=" + QByteArray::number(maximum_pages)).constData());
    int keep = 31;
    while (!job.stopped()) {
        sqlite_execute(db, "BEGIN IMMEDIATE");
        const auto rollback = qScopeGuard([&] {
            if (!sqlite3_get_autocommit(db))
                sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        });
        {
            SqliteStatement count(db, "SELECT COUNT(*) FROM measurements");
            require(count.next());
            keep = int(qMin<qint64>(keep, count.number(0)));
        }
        // Free the oldest pages before even the header is inserted. SQLITE_FULL can
        // roll back the entire transaction, so each retry also repeats the rotation.
        SqliteStatement rotate(db, "DELETE FROM measurements WHERE id NOT IN "
                                   "(SELECT id FROM measurements ORDER BY id DESC LIMIT ?)");
        rotate.bind(1, keep);
        rotate.next();
        try {
            return insert_measurement(db, current, change, job);
        } catch (const history_full &) {
            if (!keep) {
                change.error = QCoreApplication::translate(
                    "Fora.Deck", "This measurement exceeds the history size limit. Choose a smaller folder.");
                return false;
            }
            --keep;
        }
    }
    return false;
}
}

comparison review(const QString &settings_file, const snapshot &current, bool save, const archive::control &job) {
    return detail::review_with_page_limit(settings_file, current, save, job, history_page_limit);
}

comparison detail::review_with_page_limit(const QString &settings_file, const snapshot &current, bool save,
                                          const archive::control &job, int maximum_pages) {
    comparison result;
    if (!current.ready() || job.stopped())
        return result;
    const std::shared_lock lock(history_access);
    try {
        require(current_scope(current.root, current.root_created));
        auto db = history(settings_file, save, save);
        if (!db)
            return result;
        const auto previous = baseline(db.get(), current, job);
        if (job.stopped())
            return {};
        result = compare(previous, current, job);
        if (save && !job.stopped())
            result.saved = store(db.get(), current, result, job, maximum_pages);
    } catch (const incompatible_history &other) {
        result.incompatible_history = other.stamp;
        result.error = QCoreApplication::translate("Fora.Deck", "Measurement history needs recovery.");
    } catch (const std::exception &) {
        result.history_unavailable = true;
        result.error = QCoreApplication::translate(
            "Fora.Deck", "Could not read or save measurement history. The current measurement is still available.");
    }
    return result;
}

summary latest(const QSettings &settings) {
    const std::shared_lock lock(history_access);
    try {
        auto db = history(settings.fileName(), false);
        if (!db)
            return {};
        SqliteStatement header(db.get(), "SELECT id,root,measured,allocated,free,skipped FROM measurements "
                                         "ORDER BY id DESC LIMIT 1");
        if (!header.next())
            return {};
        summary result;
        result.root = header.qtext(1);
        result.measured = QDateTime::fromMSecsSinceEpoch(header.number(2));
        result.allocated = header.number(3);
        result.free = header.number(4);
        result.skipped_count = header.number(5);
        require(QDir::isAbsolutePath(result.root) && result.measured.isValid() && result.allocated >= 0 &&
                result.free >= 0 && result.skipped_count >= 0);
        SqliteStatement causes(db.get(), "SELECT path,bytes FROM growth WHERE measurement=? "
                                         "ORDER BY bytes DESC,path LIMIT 3");
        causes.bind(1, header.number(0));
        while (causes.next()) {
            const auto path = causes.qtext(0);
            const auto bytes = causes.number(1);
            require(inside(result.root, path) && bytes > 0 && bytes <= result.allocated);
            result.growth.append({path, bytes});
        }
        return result;
    } catch (const incompatible_history &other) {
        summary result;
        result.incompatible_history = other.stamp;
        return result;
    } catch (const std::exception &) {
        summary result;
        result.history_unavailable = true;
        return result;
    }
}

bool clear_history(const QString &settings_file) {
    const std::shared_lock lock(history_access);
    try {
        auto db = history(settings_file, true);
        if (db)
            sqlite_execute(db.get(), "BEGIN IMMEDIATE; DELETE FROM measurements; COMMIT; VACUUM;");
        return true;
    } catch (const incompatible_history &) {
        return false;
    } catch (const std::exception &) {
        return false;
    }
}

bool recover_history(const QString &settings_file, const archive::revision &expected) {
    const std::unique_lock lock(history_access, std::try_to_lock);
    if (!lock || !expected.valid())
        return false;
    try {
        const auto path = history_path(settings_file);
        if (!no_sidecars(path))
            return false;
        // Reconfirm the incompatibility. A newer measurement or a now-readable
        // store must never be moved on the strength of an earlier confirmation.
        try {
            history(settings_file, false);
            return false;
        } catch (const incompatible_history &other) {
            if (other.stamp != expected)
                return false;
        }
        return isolate_history(path, expected);
    } catch (const std::exception &) {
        return false;
    }
}
}
