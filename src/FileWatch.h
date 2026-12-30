#ifndef FORADECK_FILE_WATCH_H
#define FORADECK_FILE_WATCH_H

#include <atomic>
#include <functional>
#include <memory>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <sqlite3.h>

namespace processing_budget {
class Runtime;
}

namespace file_index {
inline constexpr int settle_ms = 450;
inline constexpr int recording_settle_ms = 2500;
bool being_written(const QString &path);
using connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
connection open_index(const QString &path, bool create = false);
void prepare_catalog(sqlite3 *db);
bool contains_path(const QString &root, const QString &path);
bool excluded_path(const QStringList &exclusions, const QString &path);
bool traversable_directory(const QFileInfo &info);
bool eligible_file(const QFileInfo &info);
enum class availability { accepted, rejected, busy };
availability probe_file(const QFileInfo &info);
QStringList volume_identity(const QString &path, bool cache_location = false);
bool depth_permits(const QString &root, const QString &path, int depth);
QByteArray journal_binding(const QString &database, const QString &scope);
struct journal_update {
    QString root;
    QByteArray previous;
    QByteArray next;
};
bool advance_journals(sqlite3 *db, const QString &scope, const QVector<journal_update> &updates,
                      const std::function<bool()> &cancelled);

struct entry {
    QString path, name, volume_root, volume_device;
    qint64 size = -1;
    qint64 modified = 0;
    qint64 revision = 0;
    qint64 created = 0;
    bool directory = false;
    int empty_directory = -1;
    bool operator==(const entry &) const = default;
};
void prepare_names(sqlite3 *db);
void write_entries(sqlite3 *db, const QString &scope, const QVector<entry> &entries, qint64 seen, bool live,
                   const std::function<bool()> &cancelled = {});
}

// Both watch registration and reconciliation can touch removable drives. Keep
// them together on the monitor's event loop, away from searches and the UI.
class FileWatch final : public QObject {
    Q_OBJECT
    std::shared_ptr<std::atomic<quint64>> generation;
    std::shared_ptr<processing_budget::Runtime> budget;
    quint64 expected = 0;
    QString scope;
    QHash<QString, QStringList> roots;
    QStringList exclusions;
    file_index::connection database{nullptr, sqlite3_close};
#ifdef Q_OS_WIN
    class RootWatch;
    QHash<QString, RootWatch *> subscriptions;
    void watch_root(const QString &root);
#else
    std::unique_ptr<QFileSystemWatcher> watcher;
#endif
    QTimer *debounce;
    QTimer *reconcile;
    QTimer *root_check;
    QTimer *settle;
    QTimer *journal_poll;
    QByteArray binding;
    struct journal_source {
        int depth = -1;
        QByteArray committed;
        QByteArray next;
        bool changed = false;
        qint64 last_commit = 0;
    };
    QHash<QString, journal_source> journals;
    QSet<QString> shallow_updates;
    QSet<QString> recursive_updates;
    bool journal_error = false;
    QSet<QString> incomplete_journals;
    void incomplete_directory(const QString &path);
    void start_journals(const QHash<QString, int> &sources);
    void poll_journals();
    void commit_journals();
    bool permits_directory(const QString &path) const;
    QHash<QString, QByteArray> directory_ids;
    QSet<QString> dirty;
    QSet<QString> touched;
    struct pending_write {
        file_index::entry item;
        qint64 due;
        bool indexed;
        int retries = 0;
    };
    QElapsedTimer clock;
    QHash<QString, pending_write> pending;
    void observe(const file_index::entry &item, bool indexed);
    void file_changed(const QString &path);
    bool limited = false;
    void report_coverage();
    bool cancelled() const;
    void check_roots();
    QStringList approved_volume(const QString &directory) const;
    void collect_writes(const QSet<QString> &monitored);
    void scan(bool full);
    void confirm_writes();

public:
    explicit FileWatch(std::shared_ptr<std::atomic<quint64>> current,
                       std::shared_ptr<processing_budget::Runtime> budget = {});
    void start(quint64 revision, const QString &path, const QString &key, QHash<QString, QStringList> sources,
               const QStringList &excluded, const QHash<QString, int> &journal_roots = {});
    void stop();

signals:
    void reconcile_required(quint64 revision, const QStringList &roots);
    void updated(quint64 revision, const QStringList &paths);
    void folders_updated(quint64 revision);
    void coverage(quint64 revision, int count, const QStringList &paths, bool limited);
    void failed(quint64 revision, const QString &reason);
};

#endif
