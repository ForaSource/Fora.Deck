#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <QCryptographicHash>
#include <QHash>
#include <QStorageInfo>
#include <QtEndian>

#include "MetadataService.h"
#include "NtfsRecords.h"
#include "PathHelpers.h"
#include "ProcessingBudget.h"
#include "VolumeIndex.h"

#ifdef Q_OS_WIN
#include "Windows/NtfsListing.h"
#include "Windows/ServicePipe.h"
#endif

namespace volume_index {
namespace {
using namespace service_protocol;
constexpr qint64 maximum_cache = 256 * 1024 * 1024;
constexpr qsizetype fingerprint_size = 32;
std::mutex scan_mutex;
std::condition_variable scan_finished;
QStringList scanning;

bool contains(const QString &root, const QString &path) {
    return path == root || path.startsWith(root.endsWith('/') ? root : root + '/');
}

bool stopped(const request &query) {
    return query.cancelled && query.cancelled();
}

QString native(QString value) {
    return value.replace('/', '\\');
}

QString local(const std::u16string &value) {
    return QString::fromStdU16String(value).replace('\\', '/');
}

QByteArray fingerprint(const request &scope) {
    const auto key = normalized_path(scope.root) + '\n' + QString::number(static_cast<int>(scope.selection)) + '\n' +
                     QString::number(scope.depth) + '\n' + scope.exclusions.join('\n');
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(scope.binding);
    hash.addData(QByteArrayView("\0", 1));
    hash.addData(key.toUtf8());
    return hash.result();
}

std::optional<bytes> encode(const request &scope, const QByteArray &position) {
    if (scope.quick_measure &&
        (scope.selection != purpose::space || !position.isEmpty() || scope.depth != -1 || !scope.exclusions.isEmpty()))
        return {};
    if (scope.root.size() < 3 || scope.root.at(1) != ':' || scope.root.at(2) != '/' ||
        !ntfs_records::valid_relative(native(scope.root.mid(3)).toStdU16String()) || scope.depth < -1 ||
        scope.depth > 512 || scope.exclusions.size() > 256)
        return {};
    const auto root = normalized_path(scope.root);
    QStringList relative;
    for (const auto &path : scope.exclusions) {
        const auto key = normalized_path(path);
        if (contains(key, root))
            return {};
        if (contains(root, key))
            relative.append(native(key.mid(root.size() + !root.endsWith('/'))));
    }
    Writer output;
    const auto command = scope.quick_measure  ? operation::measure
                         : position.isEmpty() ? operation::snapshot
                                              : operation::changes;
    output.header(static_cast<std::uint32_t>(command));
    output.number(static_cast<std::uint32_t>(scope.selection));
    output.wide(scope.generation);
    output.number(scope.depth < 0 ? recursive : static_cast<std::uint32_t>(scope.depth));
    output.number(static_cast<std::uint32_t>(std::clamp(scope.packet_size, 4096, static_cast<int>(frame_limit))));
    output.text(native(scope.root).toStdU16String());
    output.number(static_cast<std::uint32_t>(relative.size()));
    for (const auto &path : relative) {
        if (path.size() > path_limit || output.buffer().size() > frame_limit)
            return {};
        output.text(path.toStdU16String());
    }
    if (!position.isEmpty() &&
        (position.size() <= fingerprint_size || position.size() > fingerprint_size + cursor_limit ||
         !position.startsWith(fingerprint(scope))))
        return {};
    if (position.isEmpty())
        output.number(0);
    else
        output.binary({reinterpret_cast<const std::uint8_t *>(position.constData() + fingerprint_size),
                       static_cast<std::size_t>(position.size() - fingerprint_size)});
    if (output.buffer().size() > frame_limit)
        return {};
    return output.buffer();
}

qint64 timestamp(quint64 ticks) {
    if (!ticks || ticks > static_cast<quint64>(std::numeric_limits<qint64>::max()))
        return 0;
    return static_cast<qint64>(ticks / 10000) - 11644473600000LL;
}

class Receiver {
    const request &scope;
    bool refresh;
    snapshot result;
    qint64 remaining = maximum_cache;
    qsizetype file_count = 0;
    QSet<QString> excluded;
    QSet<QString> replacements;
    QHash<QString, quint32> retained_gaps;
    bool failed = false;

    static qint64 cost(const file &item) {
        return qint64(sizeof(file)) + 32 + item.name.size() * 2 + item.identity.size();
    }

    void release(const directory &folder) {
        file_count -= folder.files.size();
        remaining += 256 + folder.path.size() * 4;
        for (const auto &item : folder.files)
            remaining += cost(item);
    }

    bool allowed(const QString &key) const {
        return std::ranges::none_of(excluded, [&](const auto &root) { return contains(root, key); });
    }

    bool dirty(const QString &path, const QString &key, Reader &input) {
        const auto descend = input.number();
        if (descend > 1 || !input.done() || result.completion.folders.size() >= folder_limit)
            return false;
        result.completion.folders.append(path);
        if (descend)
            result.completion.recursive.insert(path);
        if (!refresh) {
            // A replacement packet supersedes every link in the old listing, even when it is now empty.
            replacements.insert(key);
            if (const auto prior = result.directories.find(key); prior != result.directories.end()) {
                if (!descend && prior->skipped)
                    retained_gaps.insert(key, prior->skipped);
                release(*prior);
                result.directories.erase(prior);
            }
            if (descend) {
                const auto prefix = key.endsWith('/') ? key : key + '/';
                auto it = result.directories.lowerBound(prefix);
                while (it != result.directories.end() && it.key().startsWith(prefix)) {
                    if (stopped(scope))
                        return false;
                    release(*it);
                    it = result.directories.erase(it);
                }
            }
        }
        return true;
    }

    bool listing(const QString &path, const QString &key, Reader &input) {
        auto &folder = result.directories[key];
        const auto object = input.wide();
        const auto parent = input.wide();
        const auto attributes = input.number();
        if (!object || !(attributes & ntfs_records::directory) || (attributes & ntfs_records::reparse) ||
            (folder.object && (folder.object != object || folder.parent != parent || folder.path != path)))
            return false;
        const bool first_batch = !folder.object;
        if (first_batch) {
            replacements.remove(key);
            remaining -= 256 + path.size() * 4;
            if (!fits_snapshot(file_count, result.directories.size() - 1) || remaining < 0)
                return false;
        }
        folder.path = path;
        folder.object = object;
        folder.parent = parent;
        folder.attributes = attributes;
        folder.created = timestamp(input.wide());
        folder.modified = timestamp(input.wide());
        if (scope.quick_measure) {
            const auto identity = input.binary(24);
            const auto allocation = input.wide();
            if (identity.size() != 24 || ntfs_records::field<quint64>(identity, 8) != object ||
                allocation > std::numeric_limits<qint64>::max())
                return false;
            const QByteArray id(reinterpret_cast<const char *>(identity.data()), 24);
            if (!folder.identity.isEmpty() && folder.identity != id)
                return false;
            folder.identity = id;
            folder.allocated = static_cast<qint64>(allocation);
        }
        const auto empty = input.number();
        const auto skipped = input.number();
        if (empty > 1 || skipped > examined_limit - folder.skipped)
            return false;
        folder.empty &= empty != 0;
        folder.skipped += skipped;
        Reader files(input.binary(frame_limit));
        if (!input.done())
            return false;
        const auto first = folder.files.size();
        while (!files.done()) {
            const auto name = files.text();
            if (!ntfs_records::valid_name(name))
                return false;
            file item;
            item.name = QString::fromStdU16String(name);
            item.object = files.wide();
            item.attributes = files.number();
            const auto size = files.wide();
            item.created = timestamp(files.wide());
            const auto write_time = files.wide();
            item.modified = timestamp(write_time);
            const auto change = files.wide();
            if (scope.quick_measure) {
                const auto upper_id = files.wide();
                const auto allocation = files.wide();
                if (allocation > std::numeric_limits<qint64>::max())
                    return false;
                item.identity = folder.identity;
                qToLittleEndian(item.object, item.identity.data() + 8);
                qToLittleEndian(upper_id, item.identity.data() + 16);
                item.allocated = static_cast<qint64>(allocation);
            } else if (scope.selection == purpose::space) {
                const auto identity = files.binary(24);
                if (!identity.empty()) {
                    if (identity.size() != 24 || ntfs_records::field<quint64>(identity, 8) != item.object)
                        return false;
                    item.identity = QByteArray(reinterpret_cast<const char *>(identity.data()), 24);
                    const auto allocation = files.wide();
                    item.links = files.number();
                    if (allocation > std::numeric_limits<qint64>::max() || !item.links)
                        return false;
                    item.allocated = static_cast<qint64>(allocation);
                }
            }
            remaining -= cost(item);
            if (remaining < 0 || !fits_snapshot(++file_count, result.directories.size() - 1) || !files.good() ||
                !item.object || (item.attributes & (ntfs_records::directory | ntfs_records::reparse)) ||
                size > std::numeric_limits<qint64>::max() || change > std::numeric_limits<qint64>::max() ||
                write_time > std::numeric_limits<qint64>::max() ||
                (!excluded.isEmpty() && !allowed(normalized_path(QDir(path).filePath(item.name)))))
                return false;
            item.size = static_cast<qint64>(size);
            item.revision = static_cast<qint64>(change);
            item.write_time = static_cast<qint64>(write_time);
            folder.files.append(std::move(item));
        }
        if (folder.empty && (!folder.files.isEmpty() || folder.skipped))
            return false;
        // Catch-up replaces earlier listings. Only the completed snapshot can account for those changes.
        if ((scope.quick_measure || scope.listed) && scope.selection == purpose::space &&
            result.completion.folders.isEmpty()) {
            // Initial listings are parent-first. Do not expose an orphan even provisionally.
            if (path != scope.root) {
                const auto upper = QFileInfo(path).path();
                const auto known = result.directories.find(normalized_path(upper));
                if (known == result.directories.end() || known->empty || known->path != upper ||
                    known->object != folder.parent)
                    return false;
                if (scope.quick_measure) {
                    if (!folder.identity.startsWith(known->identity.first(8)))
                        return false;
                    if (first_batch)
                        known->children.append(path);
                }
            } else if (scope.quick_measure && folder.parent) {
                return false;
            }
            if (scope.listed)
                scope.listed(folder, first);
        }
        return true;
    }

    bool read(ntfs_records::block message, bool packed = false) {
        if (message.size() > frame_limit || stopped(scope) || !result.completion.cursor.isEmpty() || result.one_shot)
            return false;
        Reader input(message);
        if (!input.header())
            return false;
        const auto code = static_cast<status>(input.number());
        if (!packed && (code == status::retry || code == status::incompatible) && input.done()) {
            // A one-shot retry may only concern a single inaccessible branch. It does not mean
            // the volume lacks journal support or that the remaining branches should go local.
            if (scope.on_retry && !refresh && scope.selection == purpose::space && result.directories.isEmpty() &&
                (!scope.quick_measure || code == status::incompatible))
                scope.on_retry();
            return false;
        }
        if (input.wide() != scope.generation)
            return false;
        if (scope.quick_measure) {
            if (!packed && code == status::packed) {
                if (input.done())
                    return false;
                while (!input.done()) {
                    const auto record = input.binary(frame_limit);
                    if (record.empty() || !read(record, true))
                        return false;
                }
                return true;
            }
            if (!packed && code == status::measured) {
                const auto folders = input.wide();
                const auto files = input.wide();
                result.completion.listing_ms = input.wide();
                result.completion.access_ms = input.wide();
                result.completion.refinement_ms = input.wide();
                if (!input.done() || folders != static_cast<quint64>(result.directories.size()) ||
                    files != static_cast<quint64>(file_count))
                    return false;
                result.one_shot = true;
                return true;
            }
            if (!packed || (code != status::batch && code != status::gap))
                return false;
        }
        if (code == status::complete) {
            const auto cursor = input.binary(cursor_limit);
            result.completion.listing_ms = input.wide();
            result.completion.access_ms = input.wide();
            result.completion.refinement_ms = input.wide();
            if (!input.done() || cursor.empty())
                return false;
            result.completion.cursor = fingerprint(scope) + QByteArray(reinterpret_cast<const char *>(cursor.data()),
                                                                       static_cast<qsizetype>(cursor.size()));
            return true;
        }
        const auto relative = input.text();
        if (!input.good() || !ntfs_records::valid_relative(relative))
            return false;
        const auto path = relative.empty() ? scope.root : QDir(scope.root).filePath(local(relative));
        const auto key = normalized_path(path);
        if (!allowed(key) || (scope.depth >= 0 && !relative.empty() &&
                              std::count(relative.begin(), relative.end(), u'\\') + 1 > scope.depth))
            return false;
        if (code == status::dirty)
            return dirty(path, key, input);
        if (refresh)
            return false;
        if (code == status::gap) {
            auto parent = result.directories.find(key);
            if (!input.done() || parent == result.directories.end() || parent->skipped >= examined_limit)
                return false;
            ++parent->skipped;
            return true;
        }
        return code == status::batch && listing(path, key, input);
    }

public:
    Receiver(const request &query, bool incremental) : scope(query), refresh(incremental) {
        for (const auto &path : scope.exclusions)
            excluded.insert(normalized_path(path));
    }

    bool accept(const bytes &message) {
        failed = failed || !read(message);
        return !failed;
    }

    std::optional<snapshot> finish() {
        if (failed || stopped(scope) || (scope.quick_measure ? !result.one_shot : result.completion.cursor.isEmpty()) ||
            !replacements.isEmpty())
            return {};
        if (!refresh) {
            const auto root = normalized_path(scope.root);
            if (!result.directories.contains(root))
                return {};
            // A one-shot transfer is strictly parent-first and has no journal replacements.
            if (scope.quick_measure)
                return std::move(result);
            for (auto it = result.directories.begin(); it != result.directories.end(); ++it) {
                if (stopped(scope))
                    return {};
                // A shallow refresh did not revisit denied children. Never turn a known gap into
                // complete coverage merely because a different file in the parent changed.
                it->skipped = std::max(it->skipped, retained_gaps.value(it.key()));
                if (it.key() == root)
                    continue;
                const auto parent = result.directories.find(normalized_path(QFileInfo(it->path).path()));
                if (parent == result.directories.end() || parent->empty || (it->parent && parent->object != it->parent))
                    return {};
                parent->children.append(it->path);
            }
        }
        return std::move(result);
    }
};

std::optional<snapshot> exchange(const request &scope, const QByteArray &cursor) {
#ifdef Q_OS_WIN
    if (!metadata_service::enabled() || stopped(scope))
        return {};
    const QStorageInfo mounted(scope.root);
    if (!mounted.isReady() || mounted.fileSystemType().toUpper() != "NTFS" ||
        GetDriveTypeW(QDir::toNativeSeparators(mounted.rootPath()).toStdWString().c_str()) != DRIVE_FIXED)
        return {};
    auto limited = scope;
    limited.packet_size = processing_budget::io_batch(scope.packet_size);
    return detail::receive(limited, cursor, [&](const bytes &command, const auto &accept) {
        const auto pipe = service_pipe::connect_service(true, scope.cancelled);
        if (!pipe)
            return false;
        ULONG service_pid = 0;
        GetNamedPipeServerProcessId(pipe.get(), &service_pid);
        const processing_budget::ChildProcess active(service_pid);
        service_pipe::Connection channel(pipe.get(), scope.cancelled, std::chrono::seconds(240));
        if (!channel.send(command))
            return false;
        if (scope.connected)
            scope.connected();
        bytes message;
        while (channel.read(message)) {
            if (!processing_budget::ready(scope.cancelled) || !accept(message))
                return false;
            Reader input(message);
            const auto terminal = scope.quick_measure ? status::measured : status::complete;
            if (input.header() && input.number() == static_cast<std::uint32_t>(terminal))
                return QStorageInfo(scope.root).device() == mounted.device();
        }
        return false;
    });
#else
    Q_UNUSED(scope)
    Q_UNUSED(cursor)
    return {};
#endif
}
}

std::optional<snapshot> detail::receive(const request &scope, const QByteArray &position, const exchange &transport) {
    const auto command = encode(scope, position);
    if (!command || stopped(scope))
        return {};
    Receiver receiver(scope, !position.isEmpty());
    if (!transport(*command, [&](const bytes &packet) { return receiver.accept(packet); }))
        return {};
    return receiver.finish();
}

std::optional<snapshot> enumerate(const request &scope) {
    return exchange(scope, {});
}

std::optional<snapshot> measure_locally(const request &scope) {
#ifdef Q_OS_WIN
    if (!scope.quick_measure || stopped(scope))
        return {};
    auto listing = detail::receive(scope, {}, [&](const bytes &, const auto &accept) {
        return ntfs_listing::measure(
            native(scope.root).toStdU16String(), scope.generation, frame_limit, [&] { return stopped(scope); }, accept);
    });
    if (listing)
        listing->local = true;
    return listing;
#else
    Q_UNUSED(scope)
    return {};
#endif
}

std::optional<delta> changes(const request &scope, const QByteArray &cursor) {
    if (!cursor.isEmpty()) {
        auto response = exchange(scope, cursor);
        if (response)
            return std::move(response->completion);
    }
    return {};
}

std::optional<delta> changes(const QString &root, const QByteArray &cursor, const cancellation &cancelled) {
    return changes({root, purpose::space, -1, {}, 0, cancelled}, cursor);
}

ScanGuard::ScanGuard(const QStringList &roots, const cancellation &cancelled) {
    QStringList requested;
    for (const auto &root : roots)
        requested.append(normalized_path(root));
    requested.removeDuplicates();
    std::unique_lock lock(scan_mutex);
    while (std::ranges::any_of(requested, [](const auto &root) {
        return std::ranges::any_of(scanning,
                                   [&](const auto &other) { return contains(root, other) || contains(other, root); });
    })) {
        if (cancelled && cancelled())
            return;
        scan_finished.wait_for(lock, std::chrono::milliseconds(100));
    }
    if (!cancelled || !cancelled()) {
        owned = std::move(requested);
        scanning.append(owned);
    }
}

ScanGuard::~ScanGuard() {
    if (owned.isEmpty())
        return;
    {
        std::lock_guard lock(scan_mutex);
        for (const auto &root : owned)
            scanning.removeOne(root);
    }
    scan_finished.notify_all();
}
}
