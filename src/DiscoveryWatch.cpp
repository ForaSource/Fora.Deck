#include <algorithm>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileSystemWatcher>
#include <utility>

#include "Application.h"
#include "DiscoveryWatch.h"
#ifdef Q_OS_WIN
#include "Windows/RegistryScan.h"
#endif

QString DiscoveryInbox::key(const app_record &record, const bool removal) {
    auto identity = Application::launch_key(record);
    if (removal)
        identity.prepend(QString::number(record.id) + ':');
    const auto hash = QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256);
    return (Application::target_kind(record) == "steam" ? QStringLiteral("g") : QStringLiteral("a")) +
           (removal ? '-' : '+') + QString::fromLatin1(hash.toHex());
}

bool DiscoveryInbox::revalidate(QVector<app_record> &selection, const discovery_inventory &fresh) {
    QHash<QString, const app_record *> matches;
    for (const auto &record : fresh.records)
        if (record.available)
            matches.insert(Application::launch_key(record), &record);
    for (auto &record : selection) {
        const auto *current = matches.value(Application::launch_key(record));
        if (!current || current->path != record.path || current->name != record.name ||
            current->executable_path != record.executable_path ||
            current->installation_directory != record.installation_directory ||
            current->approved_desktop_digest != record.approved_desktop_digest)
            return false;
        record = *current;
    }
    return true;
}

quint64 DiscoveryInbox::reset(const QStringList &saved, const bool retain_seen) {
    dirty = {};
    if (!retain_seen) {
        seen.clear();
        unannounced.clear();
        updates = 0;
        undo = false;
    }
    available.clear();
    invitations.clear();
    for (const auto &token : saved)
        if (token.size() == 66 && (token.startsWith('a') || token.startsWith('g')) &&
            (token.at(1) == '+' || token.at(1) == '-'))
            invitations.insert(token);
    unannounced.intersect(invitations);
    return ++generation;
}

void DiscoveryInbox::changed(const quint64 revision, const discovery_groups groups) {
    if (generation == revision)
        dirty |= groups;
}

discovery_groups DiscoveryInbox::take_changes(const bool busy) {
    return busy ? discovery_groups{} : std::exchange(dirty, {});
}

void DiscoveryInbox::reconcile(const discovery_groups groups, const QSet<discovery_source_kind> &incomplete,
                               const QVector<app_record> &additions, const QVector<app_record> &removals,
                               const bool announce) {
    QSet<QString> current;
    for (const auto &record : additions)
        current.insert(key(record));
    for (const auto &record : removals)
        current.insert(key(record, true));
    auto complete = groups;
    for (const auto source : incomplete)
        complete.setFlag(
            source == discovery_source_kind::steam ? discovery_group::games : discovery_group::applications, false);
    // An unreadable source cannot prove an application disappeared. Never lose pending choices on a partial read.
    const auto group_of = [](const QString &token) {
        return token.startsWith('g') ? discovery_group::games : discovery_group::applications;
    };
    const auto absent = [&](const QString &token) {
        return complete.testFlag(group_of(token)) && !current.contains(token);
    };
    seen.removeIf(absent);
    invitations.removeIf(absent);
    unannounced.intersect(invitations);
    // A partial scan can keep fingerprints for later, but it can only present entries it actually verified.
    available.removeIf([&](const QString &token) { return groups.testFlag(group_of(token)); });
    for (const auto &token : current) {
        if (!groups.testFlag(group_of(token)))
            continue;
        if (announce && !seen.contains(token) && !invitations.contains(token)) {
            invitations.insert(token);
            unannounced.insert(token);
        }
        if (invitations.contains(token))
            available.insert(token);
        seen.insert(token);
    }
}

void DiscoveryInbox::resolved(const QSet<QString> &keys) {
    invitations.subtract(keys);
    available.subtract(keys);
    unannounced.subtract(keys);
    for (const auto &token : keys)
        if (token.size() > 1 && token.at(1) == '+')
            seen.remove(token);
}

discovery_groups DiscoveryInbox::pending_groups() const {
    discovery_groups groups;
    for (const auto &token : available)
        groups |= token.startsWith('g') ? discovery_group::games : discovery_group::applications;
    return groups;
}

bool DiscoveryInbox::has_removals() const {
    return std::ranges::any_of(available, [](const auto &token) { return token.at(1) == '-'; });
}

void DiscoveryInbox::library_changed(const qsizetype updated, const qsizetype removed) {
    // A reversible removal has its own action. Do not count it a second time as a generic update.
    updates += updated + (undo ? 0 : removed);
}

DiscoveryInbox::notification DiscoveryInbox::take_notice() {
    if (playing)
        return {};
    const auto pending = unannounced.intersects(available) ? available.size() : 0;
    unannounced.subtract(available);
    return {pending, std::exchange(updates, 0), std::exchange(undo, false)};
}

DiscoveryWatch::DiscoveryWatch(std::shared_ptr<std::atomic_bool> cancellation)
    : stop(std::move(cancellation)), paths(new QFileSystemWatcher(this)), settle(new QTimer(this)),
      retry(new QTimer(this)), verify(new QTimer(this)) {
    settle->setSingleShot(true);
    retry->setSingleShot(true);
    verify->setInterval(60000);
    const auto touched = [this](const QString &path) {
        if (const auto it = observed.constFind(path); it != observed.cend())
            mark(it->group);
    };
    connect(paths, &QFileSystemWatcher::directoryChanged, this, touched);
    connect(paths, &QFileSystemWatcher::fileChanged, this, touched);
    connect(verify, &QTimer::timeout, this, [this] { refresh(false); });
    connect(settle, &QTimer::timeout, this, [this] {
        refresh(false);
        settle->stop();
        if (!dirty || stop->load())
            return;
        // A shortcut or App Paths entry may precede the executable.
        retries = 0;
        delayed |= dirty;
        retry->start(20000);
        emit changed(generation, std::exchange(dirty, {}));
    });
    connect(retry, &QTimer::timeout, this, [this] {
        if (!dirty && !stop->load())
            emit changed(generation, std::exchange(delayed, {}));
    });
}

void DiscoveryWatch::retry_incomplete(quint64 revision, discovery_groups groups) {
    // A missing executable can appear silently. Back off and stop retrying
    // permanently broken shortcuts until another notification arrives.
    constexpr int delays[] = {40000, 120000, 300000};
    if (revision != generation || stop->load() || !groups || retries >= static_cast<int>(std::size(delays)))
        return;
    delayed |= groups;
    if (!retry->isActive())
        retry->start(delays[retries++]);
}

void DiscoveryWatch::mark(const discovery_groups groups) {
    if (!groups)
        return;
    if (!dirty)
        batch.start();
    dirty |= groups;
    // Keep an unrelated stream of directory writes from postponing discovery indefinitely.
    settle->start(static_cast<int>(std::clamp<qint64>(12000 - batch.elapsed(), 0, 2500)));
}

void DiscoveryWatch::configure(const quint64 revision, const discovery_sources &next) {
    generation = revision;
    sources = next;
    dirty = delayed = {};
    retries = 0;
    settle->stop();
    retry->stop();
    verify->stop();
    registry.reset();
#ifdef Q_OS_WIN
    if (sources.system)
        registry = foradeck::watch_app_paths([this] { mark(discovery_group::applications); });
#endif
    refresh(true);
    if (sources.groups())
        verify->start();
}

void DiscoveryWatch::refresh(const bool initial) {
    if (stop->load())
        return;
    QHash<QString, observation> next;
    const auto collect = [&](const QStringList &roots, const QStringList &patterns, const discovery_group group,
                             const bool recursive) {
        for (const auto &root : roots) {
            if (stop->load())
                return;
            const QFileInfo folder(root);
            if (!folder.isAbsolute() || !folder.isDir() || !folder.isReadable() ||
                (!recursive && group == discovery_group::applications && (folder.isSymLink() || folder.isJunction())))
                continue;
            next.insert(folder.absoluteFilePath(), {group, 0, -1});
            // QDir::NoSymLinks also excludes Windows shortcuts. Do not follow directory links.
            QDirIterator entries(root, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                                 recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
            while (!stop->load() && entries.hasNext()) {
                const auto entry = entries.nextFileInfo();
                if (entry.isDir()) {
                    if (recursive && !entry.isSymLink() && !entry.isJunction())
                        next.insert(entry.absoluteFilePath(), {group, 0, -1});
                } else if (!entry.isSymbolicLink() && QDir::match(patterns, entry.fileName())) {
                    next.insert(entry.absoluteFilePath(),
                                {group, entry.lastModified().toMSecsSinceEpoch(), entry.size()});
                }
            }
        }
    };
#ifdef Q_OS_WIN
    const QStringList launchers{"*.lnk"};
#else
    const QStringList launchers{"*.desktop"};
#endif
    collect(Application::discovery_directories(sources), launchers, discovery_group::applications, true);
    collect(sources.folders, launchers, discovery_group::applications, false);
    if (sources.steam)
        collect(Application::steam_directories(*stop), {"appmanifest_*.acf", "libraryfolders.vdf"},
                discovery_group::games, false);
    if (stop->load())
        return;
    const auto list = paths->directories() + paths->files();
    const QSet<QString> active(list.cbegin(), list.cend());
    QStringList obsolete;
    for (const auto &path : active)
        if (!next.contains(path))
            obsolete.append(path);
    if (!obsolete.isEmpty())
        paths->removePaths(obsolete);
    QStringList additions;
    discovery_groups changed_groups;
    // Keep an inexpensive snapshot for handles dropped by atomic replacement or platform watch limits.
    for (auto it = next.cbegin(); it != next.cend(); ++it) {
        const auto before = observed.constFind(it.key());
        if (before == observed.cend() || *before != *it ||
            (registered.contains(it.key()) && !active.contains(it.key())))
            changed_groups |= it->group;
        if (!active.contains(it.key()) && additions.size() + active.size() < 4096)
            additions.append(it.key());
    }
    for (auto it = observed.cbegin(); it != observed.cend(); ++it)
        if (!next.contains(it.key()))
            changed_groups |= it->group;
    if (!additions.isEmpty())
        paths->addPaths(additions);
    const auto monitored = paths->directories() + paths->files();
    registered = QSet<QString>(monitored.cbegin(), monitored.cend());
    observed = std::move(next);
    if (!initial)
        mark(changed_groups);
}
