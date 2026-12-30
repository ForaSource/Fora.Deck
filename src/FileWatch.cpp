#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <limits>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>

#include "ArchiveStorage.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "FileManager.h"
#ifdef Q_OS_WIN
#include <windows.h>

#include <QWinEventNotifier>
#endif
#include "FileWatch.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"
#include "VolumeIndex.h"

namespace {
constexpr int maximum_directories = 4096;
#ifndef Q_OS_WIN
constexpr int maximum_files = 4096;
#endif
constexpr int root_check_ms = 2000;
constexpr int reconcile_ms = 60000;
using file_index::entry;
using file_index::settle_ms;
using foradeck::SqliteStatement;

int quiet_interval(const QString &path) {
    const auto suffix = QFileInfo(path).suffix().toLower();
    return content_video::supported(suffix) || content_speech::supported(suffix) ? file_index::recording_settle_ms
                                                                                 : settle_ms;
}
}
bool file_index::being_written(const QString &path) {
#ifdef Q_OS_WIN
    // Do not admit a recording while another handle still holds write access.
    const auto native = QDir::toNativeSeparators(path);
    auto handle =
        CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(handle);
#else
    Q_UNUSED(path)
#endif
    return false;
}

namespace {
entry snapshot(const QFileInfo &info, const QStringList &volume) {
    const auto path = normalized_path(info.absoluteFilePath());
    return {path,
            info.fileName(),
            volume[0],
            volume[1],
            info.size(),
            info.lastModified().toMSecsSinceEpoch(),
            FileManager::file_revision(path),
            info.birthTime().toMSecsSinceEpoch()};
}

bool absent(const QString &path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(filesystem_path(path), error);
    return status.type() == std::filesystem::file_type::not_found &&
           (!error || error == std::errc::no_such_file_or_directory);
}

QByteArray directory_id(const QString &path) {
    if (!QFileInfo(path).isReadable())
        return {};
    return archive::storage::inspect_space(path, true).revision.identity;
}

// Keep saved links and temporarily inaccessible entries, invalidating their last successful probe once.
constexpr auto mark_unavailable = "UPDATE files SET size=-1 WHERE scope=? AND volume_root=? AND volume_device=? "
                                  "AND (path=? OR (path>=? AND path<?)) AND size>=0";
bool update_subtree(sqlite3 *db, SqliteStatement &statement, const QString &scope, const QStringList &volume,
                    const QString &path) {
    statement.bind(1, scope);
    statement.bind(2, volume[0]);
    statement.bind(3, volume[1]);
    statement.bind(4, path);
    statement.bind(5, path + '/');
    statement.bind(6, path + '0');
    statement.next();
    const bool changed = sqlite3_changes(db) > 0;
    statement.reset();
    return changed;
}
}

QByteArray file_index::journal_binding(const QString &database, const QString &scope) {
    return QCryptographicHash::hash(normalized_path(database).toUtf8() + '\0' + scope.toUtf8(),
                                    QCryptographicHash::Sha256);
}

#ifdef Q_OS_WIN
// Windows rejects a directory rename while a descendant has an open handle. Qt watches a file
// by opening its parent directory, so subscribe recursively only at the approved root instead.
class FileWatch::RootWatch final : public QObject {
    FileWatch &owner;
    const QString root;
    using handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    handle directory{nullptr, CloseHandle};
    handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
    QWinEventNotifier notifier;
    OVERLAPPED operation{};
    alignas(DWORD) std::array<std::byte, 16384> buffer;
    bool pending = false;
    qint64 scan_deadline = 0;

    bool subscribe() {
        operation = {};
        operation.hEvent = event.get();
        ResetEvent(event.get());
        constexpr DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                 FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                                 FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION |
                                 FILE_NOTIFY_CHANGE_SECURITY;
        pending = ReadDirectoryChangesW(directory.get(), buffer.data(), static_cast<DWORD>(buffer.size()), TRUE, filter,
                                        nullptr, &operation, nullptr) != FALSE;
        return pending;
    }

    bool consume(DWORD bytes) {
        constexpr auto header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        for (size_t offset = 0; offset + header <= bytes;) {
            FILE_NOTIFY_INFORMATION entry{};
            std::memcpy(&entry, buffer.data() + offset, header);
            const auto length = entry.FileNameLength;
            if (!length || length % sizeof(wchar_t) || length > bytes - offset - header)
                return false;
            const auto *name = reinterpret_cast<const wchar_t *>(buffer.data() + offset + header);
            const auto path = normalized_path(root + '/' + QString::fromWCharArray(name, length / sizeof(wchar_t)));
            if (path != root && file_index::contains_path(root, path) &&
                !file_index::excluded_path(owner.exclusions, path)) {
                if (entry.Action == FILE_ACTION_MODIFIED)
                    owner.file_changed(path);
                else
                    owner.dirty.insert(normalized_path(QFileInfo(path).absolutePath()));
            }
            if (!entry.NextEntryOffset)
                return true;
            if (entry.NextEntryOffset < header + length || entry.NextEntryOffset % alignof(DWORD) ||
                entry.NextEntryOffset > bytes - offset)
                return false;
            offset += entry.NextEntryOffset;
        }
        return false;
    }

    void completed() {
        DWORD bytes = 0;
        const auto ok = GetOverlappedResult(directory.get(), &operation, &bytes, FALSE);
        const auto error = ok ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_IO_INCOMPLETE)
            return;
        pending = false;
        if (owner.cancelled()) {
            notifier.setEnabled(false);
            return;
        }
        // A save-by-replacement produces several name changes. Opening the destination to read
        // its revision between saves can block the next rename, even with FILE_SHARE_DELETE.
        // Wait for a quiet interval, but keep a busy tree from postponing other updates indefinitely.
        if (!owner.debounce->isActive())
            scan_deadline = owner.clock.elapsed() + 2 * settle_ms;
        const bool current = directory_id(root) == owner.directory_ids.value(root);
        const bool received = current && ok && bytes && bytes <= buffer.size() && consume(bytes);
        if (!current || (!ok && error != ERROR_NOTIFY_ENUM_DIR) || !subscribe())
            notifier.setEnabled(false);
        // A zero length means that Windows discarded an overflowing batch. Reconcile this tree
        // using the same volume, link, exclusion and stable-write checks as a normal scan.
        if (!received || !pending) {
            owner.dirty.insert(root);
            owner.recursive_updates.insert(root);
        }
        if (!owner.dirty.isEmpty()) {
            const auto remaining = scan_deadline - owner.clock.elapsed();
            if (remaining > 0 || !owner.debounce->isActive())
                owner.debounce->start(static_cast<int>(std::clamp<qint64>(remaining, 0, 150)));
        }
    }

public:
    RootWatch(FileWatch &owner, const QString &root) : QObject(&owner), owner(owner), root(root) {
        if (!event)
            return;
        const auto native = QDir::toNativeSeparators(root).toStdWString();
        const auto raw = CreateFileW(
            native.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, nullptr);
        if (raw == INVALID_HANDLE_VALUE)
            return;
        directory.reset(raw);
        notifier.setHandle(event.get());
        connect(&notifier, &QWinEventNotifier::activated, this, &RootWatch::completed);
        notifier.setEnabled(subscribe());
    }

    bool active() const { return pending; }

    ~RootWatch() override {
        notifier.setEnabled(false);
        if (pending) {
            CancelIoEx(directory.get(), &operation);
            DWORD ignored = 0;
            GetOverlappedResult(directory.get(), &operation, &ignored, TRUE);
        }
    }
};

void FileWatch::watch_root(const QString &root) {
    if (journals.contains(root) || !roots.contains(root))
        return;
    for (auto it = roots.cbegin(); it != roots.cend(); ++it)
        if (it.key() != root && !journals.contains(it.key()) && file_index::contains_path(it.key(), root))
            return;
    auto *monitor = subscriptions.value(root);
    if (!monitor && subscriptions.size() < maximum_directories) {
        monitor = new RootWatch(*this, root);
        subscriptions.insert(root, monitor);
    }
    if (!monitor || !monitor->active())
        limited = true;
}
#endif

FileWatch::FileWatch(std::shared_ptr<std::atomic<quint64>> current, std::shared_ptr<processing_budget::Runtime> budget)
    : generation(std::move(current)), budget(std::move(budget)), debounce(new QTimer(this)),
      reconcile(new QTimer(this)), root_check(new QTimer(this)), settle(new QTimer(this)),
      journal_poll(new QTimer(this)) {
    for (auto *timer : {debounce, reconcile, root_check, settle, journal_poll})
        timer->setSingleShot(true);
    connect(debounce, &QTimer::timeout, this, [this] { scan(false); });
    connect(reconcile, &QTimer::timeout, this, [this] { scan(true); });
    connect(root_check, &QTimer::timeout, this, &FileWatch::check_roots);
    connect(settle, &QTimer::timeout, this, &FileWatch::confirm_writes);
    connect(journal_poll, &QTimer::timeout, this, &FileWatch::poll_journals);
}

bool FileWatch::cancelled() const {
    return expected != generation->load();
}

void FileWatch::stop() {
    debounce->stop();
    settle->stop();
    journal_poll->stop();
    journals.clear();
    shallow_updates.clear();
    recursive_updates.clear();
    journal_error = false;
    incomplete_journals.clear();
    reconcile->stop();
    root_check->stop();
#ifdef Q_OS_WIN
    qDeleteAll(subscriptions);
    subscriptions.clear();
#else
    watcher.reset();
#endif
    database.reset();
    dirty.clear();
    touched.clear();
    pending.clear();
    directory_ids.clear();
    roots.clear();
    limited = false;
}

void FileWatch::start(const quint64 revision, const QString &path, const QString &key,
                      QHash<QString, QStringList> sources, const QStringList &excluded,
                      const QHash<QString, int> &journal_roots) {
    stop();
    expected = revision;
    if (cancelled())
        return;
    try {
        database = file_index::open_index(path);
    } catch (const std::exception &error) {
        emit failed(expected, QString::fromUtf8(error.what()));
        return;
    }
    clock.start();
    scope = key;
    binding = file_index::journal_binding(path, key);
    roots = std::move(sources);
    exclusions = excluded;
#ifndef Q_OS_WIN
    watcher = std::make_unique<QFileSystemWatcher>();
    connect(watcher.get(), &QFileSystemWatcher::directoryChanged, this, [this](const QString &directory) {
        if (cancelled())
            return;
        dirty.insert(normalized_path(directory));
        if (!debounce->isActive())
            debounce->start(150);
    });
    connect(watcher.get(), &QFileSystemWatcher::fileChanged, this, &FileWatch::file_changed);
#endif
    start_journals(journal_roots);
    scan(true);
    if (!cancelled())
        root_check->start(root_check_ms);
}

void FileWatch::file_changed(const QString &path) {
    if (cancelled())
        return;
    const auto key = normalized_path(path);
    auto candidate = pending.find(key);
    if (candidate != pending.end())
        candidate->due = clock.elapsed() + quiet_interval(key);
    touched.insert(key);
    if (!debounce->isActive())
        debounce->start(150);
}

void FileWatch::check_roots() {
    // A rename of the root itself can be silent. Check only its directory identity,
    // without registering a watch on a parent outside the approved search area.
    QElapsedTimer duration;
    duration.start();
    for (auto root = roots.cbegin(); root != roots.cend(); ++root) {
        if (cancelled())
            return;
        if (directory_ids.value(root.key()) != directory_id(root.key())) {
            dirty.insert(root.key());
            continue;
        }
#ifdef Q_OS_WIN
        // Back off after a failed subscription. Rescan across the gap only once notifications resume.
        if (const auto *watch = subscriptions.value(root.key());
            watch && !watch->active() && !approved_volume(root.key()).isEmpty()) {
            delete subscriptions.take(root.key());
            watch_root(root.key());
            if (const auto *resumed = subscriptions.value(root.key()); resumed && resumed->active()) {
                dirty.insert(root.key());
                recursive_updates.insert(root.key());
            }
        }
#endif
    }
    if (!dirty.isEmpty() && !debounce->isActive())
        debounce->start(150);
    root_check->start(static_cast<int>(std::clamp<qint64>(duration.elapsed() * 20, root_check_ms, 30000)));
}

QStringList FileWatch::approved_volume(const QString &directory) const {
    if (!permits_directory(directory))
        return {};
    const QFileInfo info(directory);
    if (!file_index::traversable_directory(info) || !info.isReadable() ||
        normalized_path(info.canonicalFilePath()) != directory || file_index::excluded_path(exclusions, directory))
        return {};
    const auto current = file_index::volume_identity(directory);
    if (current.size() != 2)
        return {};
    for (auto root = roots.cbegin(); root != roots.cend(); ++root)
        if (file_index::contains_path(root.key(), directory) && root.value() == current)
            return current;
    return {};
}

void FileWatch::observe(const entry &item, bool indexed) {
    const auto old = pending.constFind(item.path);
    if (old == pending.cend() || old->item != item)
        pending.insert(item.path, {item, clock.elapsed() + quiet_interval(item.path), indexed});
}

void FileWatch::collect_writes(const QSet<QString> &monitored) {
    // A long download can deliver a file notification for every chunk. Look
    // up just that row unless a rename or removal invalidated the watch.
    const auto events = std::exchange(touched, {});
    QHash<QString, QStringList> checked;
    SqliteStatement rows(database.get(), "SELECT name,size,modified,revision FROM files WHERE scope=? AND "
                                         "path=? AND volume_root=? AND volume_device=?");
    for (const auto &path : events) {
        if (cancelled())
            return;
        const QFileInfo file(path);
        const auto parent = normalized_path(file.absolutePath());
        if (dirty.contains(parent) || file_index::excluded_path(exclusions, path))
            continue;
        if (!monitored.contains(path) || !file_index::eligible_file(file)) {
            dirty.insert(parent);
            continue;
        }
        if (!checked.contains(parent))
            checked.insert(parent, approved_volume(parent));
        const auto volume = checked.value(parent);
        if (volume.isEmpty()) {
            dirty.insert(parent);
            continue;
        }
        // Observe the newest revision at the end of the event burst. Waiting
        // until its old deadline here would require two full quiet intervals.
        if (auto candidate = pending.constFind(path); candidate != pending.cend()) {
            auto latest = snapshot(file, volume);
            latest.name = candidate->item.name;
            observe(latest, candidate->indexed);
            continue;
        }
        rows.bind(1, scope);
        rows.bind(2, path);
        rows.bind(3, volume[0]);
        rows.bind(4, volume[1]);
        if (rows.next()) {
            auto item = snapshot(file, volume);
            // Watch keys are case folded on Windows; keep the directory spelling.
            item.name = rows.qtext(0);
            if (item.size != rows.number(1) || item.modified != rows.number(2) || item.revision != rows.number(3))
                observe(item, rows.number(1) >= 0);
        } else
            dirty.insert(parent);
        rows.reset();
    }
}

void FileWatch::report_coverage() {
    if (cancelled())
        return;
    QStringList paths;
    for (auto it = pending.cbegin(); it != pending.cend() && paths.size() < 25; ++it)
        paths.append(it.key());
    emit coverage(expected, static_cast<int>(qMin<qsizetype>(pending.size(), std::numeric_limits<int>::max())), paths,
                  limited);
}

void FileWatch::scan(bool full) {
    if (cancelled() || !database)
        return;
    QElapsedTimer duration;
    duration.start();
    debounce->stop();
    if (full)
        limited = false;
    QSet<QString> visited;
#ifdef Q_OS_WIN
    const auto directories = directory_ids.keys();
    // The recursive notification identifies each written path directly.
    const auto monitored = touched;
#else
    const auto directories = watcher->directories();
    const auto watched_files = watcher->files();
    QSet<QString> monitored(watched_files.cbegin(), watched_files.cend());
#endif
    QSet<QString> watched(directories.cbegin(), directories.cend());
    QHash<QString, QStringList> unavailable;
    bool refresh_results = false;
    bool folders_changed = false;
    // Native watches can follow the old directory across a rename. Retire that subtree
    // before subscribing at its replacement's path.
    const auto retire = [&](const QString &directory) {
        QStringList stale;
        for (auto it = directory_ids.begin(); it != directory_ids.end();) {
            if (!file_index::contains_path(directory, it.key())) {
                ++it;
                continue;
            }
            if (watched.remove(it.key()))
                stale.append(it.key());
            if (it.key() != directory)
                visited.remove(it.key());
            it = directory_ids.erase(it);
        }
#ifdef Q_OS_WIN
        for (const auto &path : std::as_const(stale))
            delete subscriptions.take(path);
#else
        const auto under = [&](const QString &path) {
            if (!file_index::contains_path(directory, path))
                return false;
            stale.append(path);
            return true;
        };
        monitored.removeIf(under);
        if (!stale.isEmpty())
            watcher->removePaths(stale);
#endif
    };
    try {
        if (full)
            touched.clear();
        else if (!touched.isEmpty())
            collect_writes(monitored);
        // A journal rename or an overflowing notification buffer covers the entire subtree.
        // Coalesce after collect_writes so a shallow child cannot be visited before its parent.
        if (!recursive_updates.isEmpty()) {
            QSet<QString> redundant;
            for (const auto &path : std::as_const(dirty)) {
                auto parent = path;
                while (parent.size() > 3) {
                    const auto slash = parent.lastIndexOf('/');
                    if (slash < 2)
                        break;
                    parent.truncate(slash == 2 ? 3 : slash);
                    if (recursive_updates.contains(parent)) {
                        redundant.insert(path);
                        break;
                    }
                }
            }
            dirty.subtract(redundant);
            recursive_updates.subtract(redundant);
            shallow_updates.subtract(recursive_updates);
        }
        auto folders = full ? roots.keys() : dirty.values();
        if (full) {
            folders.removeIf([this](const auto &root) { return journals.contains(root); });
            for (const auto &path : std::as_const(dirty))
                if (!folders.contains(path))
                    folders.append(path);
        }
        std::optional<volume_index::ScanGuard> exclusive;
        if ((full || !recursive_updates.isEmpty()) && !folders.isEmpty())
            exclusive.emplace(folders, [this] { return cancelled(); });
        dirty.clear();
        // A move must release the old watches even if the subtree has no catalog rows.
        QHash<QString, QSet<QString>> watched_children;
        if (!folders.isEmpty())
            for (const auto &path : directories)
                watched_children[path.left(path.lastIndexOf('/') + 1)].insert(path);
        std::deque<QString> queue(folders.cbegin(), folders.cend());
        // A write at a drive root must not fetch every descendant. Directory rows
        // identify moved subtrees independently of the OS watch budget.
        SqliteStatement rows(database.get(),
                             "SELECT path,name,size,modified,revision,created,directory FROM files WHERE scope=? "
                             "AND parent=? AND volume_root=? AND volume_device=?");
        QHash<QString, QString> spelling;
        while (!queue.empty() && !cancelled()) {
            auto directory = std::move(queue.front());
            queue.pop_front();
            if (visited.contains(directory))
                continue;
            visited.insert(directory);
            const bool recursive = recursive_updates.remove(directory);
            const auto volume = approved_volume(directory);
            if (volume.isEmpty()) {
                if (!journals.isEmpty() && !absent(directory))
                    incomplete_directory(directory);
                refresh_results |= roots.contains(directory) && directory_ids.contains(directory);
                retire(directory);
                // A removed child can be confirmed only by its accessible parent. A lost
                // source or a replacement drive must never evict cached links.
                const auto parent = normalized_path(QFileInfo(directory).absolutePath());
                if (parent != directory && !roots.contains(directory) && absent(directory) &&
                    !approved_volume(parent).isEmpty())
                    queue.push_back(parent);
                continue;
            }
            const auto id = directory_id(directory);
            if (directory_ids.contains(directory) && directory_ids.value(directory) != id)
                retire(directory);
#ifdef Q_OS_WIN
            watch_root(directory);
            if (!shallow_updates.contains(directory) &&
                (roots.contains(directory) || watched.size() < maximum_directories))
                watched.insert(directory);
#else
            if (!shallow_updates.contains(directory) && !watched.contains(directory) &&
                watched.size() < maximum_directories && watcher->addPath(directory))
                watched.insert(directory);
#endif
            if (!watched.contains(directory) && !shallow_updates.contains(directory))
                limited = true;
            if (watched.contains(directory) || roots.contains(directory))
                directory_ids.insert(directory, id);
            const auto prefix = directory.endsWith('/') ? directory : directory + '/';
            rows.bind(1, scope);
            rows.bind(2, directory);
            rows.bind(3, volume[0]);
            rows.bind(4, volume[1]);
            QHash<QString, entry> known;
            auto children = watched_children.take(prefix);
            while (rows.next()) {
                if (cancelled())
                    return;
                const auto path = rows.qtext(0);
                if (rows.number(6)) {
                    children.insert(path);
                    continue;
                }
                known.insert(path, {path, rows.qtext(1), volume[0], volume[1], rows.number(2), rows.number(3),
                                    rows.number(4), rows.number(5)});
            }
            rows.reset();
            std::error_code error;
            std::filesystem::directory_iterator entries(filesystem_path(directory), error);
            const std::filesystem::directory_iterator last;
            const bool empty = entries == last;
#ifndef Q_OS_WIN
            QStringList add;
            QStringList changed;
#endif
            for (; !error && entries != last && !cancelled(); entries.increment(error)) {
                const QFileInfo file(path_text(entries->path()));
                const auto path = normalized_path(file.absoluteFilePath());
                const bool was_folder = children.remove(path);
                if (file_index::excluded_path(exclusions, path))
                    continue;
                if (file_index::traversable_directory(file)) {
                    // A directory can be moved away and a replacement installed at
                    // the very same path before the parent notification arrives.
                    if (permits_directory(path) && (recursive || (!shallow_updates.contains(directory) &&
                                                                  (full || !watched.contains(path) ||
                                                                   directory_ids.value(path) != directory_id(path))))) {
                        // An ACL change on an existing directory can affect inherited rights
                        // without changing any of the child identities or watch handles.
                        if (recursive) {
                            recursive_updates.insert(path);
                            shallow_updates.remove(path);
                        }
                        spelling.insert(path, file.fileName());
                        queue.push_back(path);
                    }
                    continue;
                }
                if (was_folder) {
                    retire(path);
                    unavailable.insert(path, volume);
                }
                if (!file_index::eligible_file(file))
                    continue;
                const auto item = snapshot(file, volume);
                const auto previous = known.take(path);
                const bool fresh = previous != item;
                const auto age = QDateTime::currentMSecsSinceEpoch() - item.modified;
                if (fresh || (full && quiet_interval(path) > settle_ms &&
                              ((age >= 0 && age < file_index::recording_settle_ms) || file_index::being_written(path))))
                    observe(item, previous.size >= 0);
#ifndef Q_OS_WIN
                if (!shallow_updates.contains(directory) && !monitored.contains(path)) {
                    if (fresh && changed.size() < maximum_files)
                        changed.append(path);
                    else if (monitored.size() + add.size() < maximum_files)
                        add.append(path);
                }
#endif
            }
            if (cancelled())
                return;
            if (error || approved_volume(directory) != volume) {
                incomplete_directory(directory);
                continue;
            }
            const QFileInfo folder(directory);
            if (!roots.contains(directory) && !folder.isHidden() && !folder.fileName().startsWith('.')) {
                const auto modified = folder.lastModified().toMSecsSinceEpoch();
                SqliteStatement state(
                    database.get(),
                    "SELECT modified,empty_directory,name FROM files WHERE scope=? AND path=? AND directory=1");
                state.bind(1, scope);
                state.bind(2, directory);
                const bool exists = state.next();
                auto name = spelling.take(directory);
                if (name.isEmpty() && exists)
                    name = state.qtext(2);
                if (name.isEmpty())
                    name = QFileInfo(folder.canonicalFilePath()).fileName();
                const bool changed_folder = !name.isEmpty() && (!exists || state.number(0) != modified ||
                                                                state.number(1) != empty || state.qtext(2) != name);
                state.reset();
                if (changed_folder) {
                    file_index::write_entries(database.get(), scope,
                                              {{directory, name, volume[0], volume[1], -1, modified, 0,
                                                folder.birthTime().toMSecsSinceEpoch(), true, empty ? 1 : 0}},
                                              QDateTime::currentMSecsSinceEpoch(), true,
                                              [this] { return cancelled(); });
                    folders_changed = true;
                }
            }
            for (const auto &child : std::as_const(children)) {
                if (!absent(child))
                    continue;
                retire(child);
                unavailable.insert(child, volume);
            }
#ifndef Q_OS_WIN
            // Keep rewrites of newly arrived files observable even in a folder
            // with more existing files than our per-file watch budget.
            const auto overflow = monitored.size() + changed.size() - maximum_files;
            if (overflow > 0) {
                limited = true;
                const auto oldest = watcher->files().first(overflow);
                watcher->removePaths(oldest);
                for (const auto &path : oldest)
                    monitored.remove(path);
            }
            add = changed + add.mid(0, maximum_files - monitored.size() - changed.size());
            if (!add.isEmpty()) {
                const auto missed = watcher->addPaths(add);
                if (!missed.isEmpty())
                    limited = true;
                for (const auto &path : std::as_const(add))
                    if (!missed.contains(path))
                        monitored.insert(path);
            }
#endif
            for (const auto &item : std::as_const(known))
                if (item.size >= 0 || absent(item.path))
                    unavailable.insert(item.path, volume);
        }
        if (cancelled())
            return;
        if (!unavailable.isEmpty()) {
            foradeck::sqlite_execute(database.get(), "BEGIN IMMEDIATE");
            // The parent enumeration also proves a renamed subtree disappeared,
            // but only for entries on that same volume. Saved links remain intact.
            SqliteStatement erase(database.get(), "DELETE FROM files WHERE scope=? AND volume_root=? AND "
                                                  "volume_device=? AND (path=? OR (path>=? AND path<?)) AND "
                                                  "NOT EXISTS(SELECT 1 FROM saved WHERE path=files.path)");
            SqliteStatement invalidate(database.get(), mark_unavailable);
            QHash<QString, QStringList> checked;
            for (auto it = unavailable.cbegin(); it != unavailable.cend(); ++it) {
                if (cancelled())
                    break;
                const auto &path = it.key();
                const auto parent = normalized_path(QFileInfo(path).absolutePath());
                if (!checked.contains(parent))
                    checked.insert(parent, approved_volume(parent));
                if (checked.value(parent) != it.value())
                    continue;
                if (absent(path)) {
                    pending.remove(path);
                    refresh_results |= update_subtree(database.get(), erase, scope, it.value(), path);
                }
                refresh_results |= update_subtree(database.get(), invalidate, scope, it.value(), path);
            }
            foradeck::sqlite_execute(database.get(), cancelled() ? "ROLLBACK" : "COMMIT");
        }
        if (refresh_results && !cancelled())
            emit updated(expected, {});
        else if (folders_changed && !cancelled())
            emit folders_updated(expected);
    } catch (const std::exception &error) {
        journal_error |= !journals.isEmpty();
        sqlite3_exec(database.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        emit failed(expected, QString::fromUtf8(error.what()));
    }
    if (!pending.isEmpty() && !settle->isActive())
        settle->start(settle_ms);
#ifndef Q_OS_WIN
    if (monitored.size() >= maximum_files)
        limited = true;
#endif
    report_coverage();
    // Qt can coalesce events, lose a watch on replacement, or exhaust the OS
    // budget. Also compare non-watched files, with backoff on a slow disk.
    if (full && journals.size() != roots.size())
        reconcile->start(static_cast<int>(std::clamp<qint64>(duration.elapsed() * 20, reconcile_ms, 300000)));
}

void FileWatch::confirm_writes() {
    if (cancelled())
        return;
    auto candidates = std::exchange(pending, {});
    QHash<QString, QStringList> checked;
    QVector<entry> ready;
    QStringList changed;
    QVector<entry> rejected;
    qint64 delay = settle_ms;
    for (const auto &candidate : std::as_const(candidates)) {
        if (cancelled())
            return;
        const auto &item = candidate.item;
        const auto remaining = candidate.due - clock.elapsed();
        if (remaining > 0) {
            delay = qMin(delay, remaining);
            pending.insert(item.path, candidate);
            continue;
        }
        const QFileInfo info(QFileInfo(item.path).absoluteDir(), item.name);
        const auto directory = normalized_path(info.absolutePath());
        if (!checked.contains(directory))
            checked.insert(directory, approved_volume(directory));
        const auto volume = checked.value(directory);
        if (volume != QStringList{item.volume_root, item.volume_device} || !info.isFile() || info.isSymLink() ||
            normalized_path(info.canonicalFilePath()) != item.path)
            continue;
        const auto current = snapshot(info, volume);
        if (current != item) {
            observe(current, candidate.indexed);
            continue;
        }
        if (quiet_interval(item.path) > settle_ms && file_index::being_written(item.path)) {
            pending.insert(item.path, {item, clock.elapsed() + quiet_interval(item.path), candidate.indexed});
            continue;
        }
        const auto status = FileManager::supports_file_extension(info.suffix()) ? file_index::probe_file(info)
                            : file_index::eligible_file(info)                   ? file_index::availability::accepted
                                                                                : file_index::availability::rejected;
        if (status != file_index::availability::accepted) {
            // An exclusive writer can release a lock without emitting another event.
            if (status == file_index::availability::busy && candidate.retries < 5)
                pending.insert(item.path, {item, clock.elapsed() + (1000 << candidate.retries), candidate.indexed,
                                           candidate.retries + 1});
            else if (candidate.indexed)
                rejected.append(item);
            continue;
        }
        if (snapshot(QFileInfo(info.filePath()), volume) != current) {
            dirty.insert(directory);
            continue;
        }
        ready.append(item);
        changed.append(item.path);
    }
    if (!dirty.isEmpty() && !debounce->isActive())
        debounce->start(150);
    if (!pending.isEmpty())
        settle->start(static_cast<int>(delay));
    report_coverage();
    if ((ready.isEmpty() && rejected.isEmpty()) || cancelled())
        return;
    try {
        bool invalidated = false;
        if (!rejected.isEmpty()) {
            foradeck::sqlite_execute(database.get(), "BEGIN IMMEDIATE");
            SqliteStatement invalidate(database.get(), mark_unavailable);
            for (const auto &item : std::as_const(rejected))
                invalidated |= update_subtree(database.get(), invalidate, scope, {item.volume_root, item.volume_device},
                                              item.path);
            foradeck::sqlite_execute(database.get(), cancelled() ? "ROLLBACK" : "COMMIT");
        }
        if (!ready.isEmpty() && !cancelled())
            file_index::write_entries(database.get(), scope, ready, QDateTime::currentMSecsSinceEpoch(), true,
                                      [this] { return cancelled(); });
        if (!cancelled() && (invalidated || !changed.isEmpty()))
            emit updated(expected, invalidated ? QStringList{} : changed);
    } catch (const std::exception &error) {
        journal_error |= !journals.isEmpty();
        sqlite3_exec(database.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        emit failed(expected, QString::fromUtf8(error.what()));
    }
}
