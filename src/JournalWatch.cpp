#include <algorithm>
#include <QScopeGuard>

#include "ArchiveStorage.h"
#include "FileWatch.h"
#include "PathHelpers.h"
#include "ProcessingBudget.h"
#include "SqliteHelpers.h"
#include "VolumeIndex.h"

namespace {
using foradeck::sqlite_execute;
using foradeck::SqliteStatement;
}

bool file_index::advance_journals(sqlite3 *db, const QString &scope, const QVector<journal_update> &updates,
                                  const std::function<bool()> &cancelled) {
    if (updates.isEmpty() || cancelled())
        return false;
    sqlite_execute(db, "BEGIN IMMEDIATE");
    auto rollback = qScopeGuard([&] { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); });
    SqliteStatement update(db, "UPDATE index_journals SET position=? WHERE scope=? AND root=? AND position=?");
    for (const auto &item : updates) {
        if (item.previous.isEmpty() || item.next.isEmpty() || cancelled())
            return false;
        update.bind_blob(1, item.next);
        update.bind(2, scope);
        update.bind(3, item.root);
        update.bind_blob(4, item.previous);
        update.next();
        if (sqlite3_changes(db) != 1)
            return false;
        update.reset();
    }
    if (cancelled())
        return false;
    sqlite_execute(db, "COMMIT");
    rollback.dismiss();
    return true;
}

bool file_index::depth_permits(const QString &root, const QString &path, int depth) {
    if (root.isEmpty() || depth < -1 || !contains_path(root, path))
        return false;
    if (depth < 0 || root == path)
        return true;
    const auto relative = QStringView(path).mid(root.size() + !root.endsWith('/'));
    return relative.count('/') < depth;
}

bool FileWatch::permits_directory(const QString &path) const {
    for (auto root = roots.cbegin(); root != roots.cend(); ++root) {
        const auto cursor = journals.constFind(root.key());
        if (file_index::depth_permits(root.key(), path, cursor == journals.cend() ? -1 : cursor->depth))
            return true;
    }
    return false;
}

void FileWatch::incomplete_directory(const QString &path) {
    // An inaccessible branch on one drive must not discard a healthy drive's cursor.
    for (auto it = journals.cbegin(); it != journals.cend(); ++it)
        if (file_index::depth_permits(it.key(), path, it->depth))
            incomplete_journals.insert(it.key());
}

void FileWatch::start_journals(const QHash<QString, int> &sources) {
    if (sources.isEmpty())
        return;
    QStringList missing;
    try {
        SqliteStatement positions(database.get(), "SELECT position FROM index_journals WHERE scope=? AND root=?");
        for (auto source = sources.cbegin(); source != sources.cend(); ++source) {
            if (cancelled())
                return;
            positions.bind(1, scope);
            positions.bind(2, source.key());
            const auto cursor = positions.next() ? positions.blob(0) : QByteArray{};
            positions.reset();
            if (cursor.isEmpty() || !roots.contains(source.key())) {
                missing.append(source.key());
                continue;
            }
            journals.insert(source.key(), {source.value(), cursor, cursor});
            directory_ids.insert(source.key(), archive::storage::inspect_space(source.key(), true).revision.identity);
        }
    } catch (const std::exception &error) {
        emit failed(expected, QString::fromUtf8(error.what()));
        missing = sources.keys();
    }
    for (const auto &root : missing) {
        roots.remove(root);
        journals.remove(root);
    }
    if (!missing.isEmpty())
        emit reconcile_required(expected, missing);
    if (!journals.isEmpty())
        journal_poll->start(0);
}

void FileWatch::commit_journals() {
    // Settle and write the observed revisions first. If interrupted before this checkpoint, the
    // old range is replayed. A stale watcher cannot replace the position of a newer snapshot.
    if (cancelled() || journal_error)
        return;
    const auto busy = [this](const QString &root) {
        const auto inside = [&](const QString &path) { return file_index::contains_path(root, path); };
        return std::ranges::any_of(dirty, inside) || std::ranges::any_of(touched, inside) ||
               std::any_of(pending.keyBegin(), pending.keyEnd(), inside);
    };
    const auto now = clock.elapsed();
    QVector<file_index::journal_update> ready;
    for (auto it = journals.cbegin(); it != journals.cend(); ++it) {
        if (it->next != it->committed && now - it->last_commit >= (it->changed ? 5000 : 60000) && !busy(it.key()))
            ready.append({it.key(), it->committed, it->next});
    }
    if (ready.isEmpty())
        return;
    if (!file_index::advance_journals(database.get(), scope, ready, [this] { return cancelled(); })) {
        journal_error = true;
        return;
    }
    for (const auto &update : ready) {
        auto &cursor = journals[update.root];
        cursor.committed = cursor.next;
        cursor.changed = false;
        cursor.last_commit = now;
    }
}

void FileWatch::poll_journals() {
    if (cancelled() || !watcher || journals.isEmpty())
        return;
    const processing_budget::Scope workload(budget, processing_budget::activity::names);
    QElapsedTimer elapsed;
    elapsed.start();
    QStringList lost;
    for (auto it = journals.begin(); it != journals.end() && !cancelled() && !journal_error; ++it) {
        const auto root = it.key();
        if (incomplete_journals.contains(root))
            continue;
        const auto volume = approved_volume(root);
        if (volume.isEmpty() || volume != roots.value(root)) {
            lost.append(root);
            continue;
        }
        const auto interrupted = [this] { return cancelled(); };
        volume_index::request scope_request{root,       volume_index::purpose::names, it->depth, exclusions, expected,
                                            interrupted};
        scope_request.binding = binding;
        const auto result = volume_index::changes(scope_request, it->next);
        if (!result || approved_volume(root) != volume) {
            lost.append(root);
            continue;
        }
        for (const auto &directory : result->folders) {
            const auto key = normalized_path(directory);
            if (result->recursive.contains(directory))
                recursive_updates.insert(key);
            else if (!dirty.contains(key))
                shallow_updates.insert(key);
            dirty.insert(key);
        }
        it->next = result->cursor;
        it->changed |= !result->folders.isEmpty();
    }
    if (cancelled())
        return;
    // A rename and a write below it may be reported in either order. Process
    // the subtree once, even if an existing child also has a watch notification.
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
    }
    shallow_updates.subtract(recursive_updates);
    if (!dirty.isEmpty() && !journal_error)
        scan(false);
    shallow_updates.clear();
    recursive_updates.clear();
    lost.append(incomplete_journals.values());
    lost.removeDuplicates();
    try {
        if (lost.isEmpty())
            commit_journals();
    } catch (const std::exception &error) {
        journal_error = true;
        emit failed(expected, QString::fromUtf8(error.what()));
    }
    if (journal_error)
        lost = journals.keys();
    if (cancelled())
        return;
    if (!lost.isEmpty()) {
        emit reconcile_required(expected, lost);
        return;
    }
    journal_poll->start(static_cast<int>(std::clamp<qint64>(elapsed.elapsed() * 10, 750, 30000)));
}
