#ifndef FORADECK_FILE_WATCH_H
#define FORADECK_FILE_WATCH_H

#include <atomic>
#include <memory>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <sqlite3.h>

namespace file_index {
inline constexpr int settle_ms = 450;
using connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
connection open_index(const QString &path);
bool contains_path(const QString &root, const QString &path);
bool excluded_path(const QStringList &exclusions, const QString &path);
bool traversable_directory(const QFileInfo &info);
bool eligible_file(const QFileInfo &info);
enum class availability { accepted, rejected, busy };
availability probe_file(const QFileInfo &info);
QStringList volume_identity(const QString &path);

struct entry {
    QString path, name, volume_root, volume_device;
    qint64 size = -1;
    qint64 modified = 0;
    qint64 revision = 0;
    bool operator==(const entry &) const = default;
};
void write_entries(sqlite3 *db, const QString &scope, const QVector<entry> &entries, qint64 seen, bool live);
}

// Both watch registration and reconciliation can touch removable drives. Keep
// them together on the monitor's event loop, away from searches and the UI.
class FileWatch final : public QObject {
    Q_OBJECT
    std::shared_ptr<std::atomic<quint64>> generation;
    quint64 expected = 0;
    QString scope;
    QHash<QString, QStringList> roots;
    QStringList exclusions;
    file_index::connection database{nullptr, sqlite3_close};
    std::unique_ptr<QFileSystemWatcher> watcher;
    QTimer *debounce;
    QTimer *reconcile;
    QTimer *root_check;
    QTimer *settle;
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
    bool cancelled() const;
    void check_roots();
    QStringList approved_volume(const QString &directory) const;
    void collect_writes(const QSet<QString> &monitored);
    void scan(bool full);
    void confirm_writes();

public:
    explicit FileWatch(std::shared_ptr<std::atomic<quint64>> current);
    void start(quint64 revision, const QString &path, const QString &key, QHash<QString, QStringList> sources,
               const QStringList &excluded);
    void stop();

signals:
    void updated(quint64 revision, const QStringList &paths);
    void failed(quint64 revision, const QString &reason);
};

#endif
