#ifndef FORADECK_DISCOVERY_WATCH_H
#define FORADECK_DISCOVERY_WATCH_H

#include <memory>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include "CatalogTypes.h"

class QFileSystemWatcher;

// Separate the lifetime of an invitation from the seven-second lifetime of its banner.
// Only opaque configuration fingerprints are retained between runs, never commands to execute.
class DiscoveryInbox {
    quint64 generation = 0;
    discovery_groups dirty;
    QSet<QString> seen;
    QSet<QString> invitations;
    QSet<QString> available;
    QSet<QString> unannounced;
    qsizetype updates = 0;
    bool undo = false;
    bool playing = false;

public:
    struct notification {
        qsizetype pending = 0;
        qsizetype updated = 0;
        bool undo = false;
        explicit operator bool() const { return pending || updated || undo; }
    };

    static QString key(const app_record &record, bool removal = false);
    static bool revalidate(QVector<app_record> &selection, const discovery_inventory &fresh);
    quint64 reset(const QStringList &saved = {}, bool retain_seen = false);
    quint64 revision() const { return generation; }
    void changed(quint64 revision, discovery_groups groups);
    discovery_groups take_changes(bool busy);
    void reconcile(discovery_groups groups, const QSet<discovery_source_kind> &incomplete,
                   const QVector<app_record> &additions, const QVector<app_record> &removals, bool announce);
    const QSet<QString> &pending() const { return invitations; }
    const QSet<QString> &reviewable() const { return available; }
    discovery_groups pending_groups() const;
    bool has_removals() const;
    void resolved(const QSet<QString> &keys);
    void set_playing(bool value) { playing = value; }
    void defer_undo(bool value) { undo = value; }
    void library_changed(qsizetype updated, qsizetype removed);
    notification take_notice();
};

// Owns the system subscriptions on a separate event loop. No access to catalog data or widgets.
class DiscoveryWatch final : public QObject {
    Q_OBJECT

    struct observation {
        discovery_group group;
        qint64 modified;
        qint64 size;
        bool operator==(const observation &) const = default;
    };
    quint64 generation = 0;
    discovery_sources sources;
    std::shared_ptr<std::atomic_bool> stop;
    QFileSystemWatcher *paths;
    QTimer *settle;
    QTimer *retry;
    QTimer *verify;
    QElapsedTimer batch;
    QHash<QString, observation> observed;
    QSet<QString> registered;
    discovery_groups dirty;
    discovery_groups delayed;
    int retries = 0;
    std::unique_ptr<QObject> registry;
    void mark(discovery_groups groups);
    void refresh(bool initial);

public:
    explicit DiscoveryWatch(std::shared_ptr<std::atomic_bool> stop);
    void configure(quint64 revision, const discovery_sources &sources);
    void retry_incomplete(quint64 revision, discovery_groups groups);

signals:
    void changed(quint64 revision, discovery_groups groups);
};

#endif
