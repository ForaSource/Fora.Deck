#ifndef FORADECK_STORAGE_SURVEY_H
#define FORADECK_STORAGE_SURVEY_H

#include <optional>
#include <QHash>

#include "Archive.h"

class QSettings;
namespace archive::storage {
struct space_info;
}
namespace volume_index {
struct snapshot;
}

namespace storage_survey {
struct file {
    QString path;
    archive::revision revision;
    qint64 modified = 0;
    qint64 allocated = -1;
    qint64 links = 0;
    bool counted = true;
    qint64 created = 0;
    // The directory entry supplies an ID but no link count. Verify before acting on the name.
    bool listed = false;

    bool single_link() const;
};

// Display data needs neither a full path for every leaf nor a revision usable for file operations.
struct file_entry {
    QString name;
    qint64 logical = 0;
    qint64 allocated = 0;
    qint64 modified = 0;
    bool counted = true;
};

struct bucket {
    QString name;
    qint64 allocated = 0;
    qint64 files = 0;
    QByteArray directory_id{};
    qint64 logical = 0;
    qint64 directories = 0;
    qint64 modified = 0;
    qint64 own_bytes = 0;
    // Files directly in this directory are contiguous, even after sorting the directory list.
    qsizetype first_file = 0;
    qsizetype file_count = 0;
    bool incomplete = false;
    bool pending = false;
};

struct volume {
    QString path;
    QString device;
    QString label;
    qint64 total = 0;
    qint64 free = 0;
    qint64 available = 0;
};
QVector<volume> volumes();

struct measurement_cost {
    quint64 listing_ms = 0;
    quint64 access_ms = 0;
    quint64 refinement_ms = 0;
    qsizetype refined_files = 0;
};

struct snapshot {
    archive::folder root;
    QDateTime measured;
    QVector<file> files;
    QStringList skipped;
    qint64 skipped_count = 0;
    qint64 allocated = 0;
    qint64 total = 0;
    qint64 free = 0;
    QString error;
    bool cancelled = false;
    bool limited = false;
    qint64 linked = 0;
    qint64 directory_bytes = 0;
    QVector<bucket> folders;
    QVector<bucket> categories;
    qint64 available = -1;
    // Keep unsafe subtrees separate from the bounded diagnostic list of skipped paths.
    QStringList incomplete_directories;
    qint64 root_created = 0;
    QSet<QString> excluded_mounts{};
    QByteArray journal_cursor{};
    bool indexed = false;
    measurement_cost cost{};
    qint64 logical = 0;
    bool compact = false;
    QVector<file_entry> entries{};
    bool used_service = false;
    bool fallback = false;
    bool one_shot = false;

    qsizetype file_count() const { return compact ? entries.size() : files.size(); }
    file_entry file_at(qsizetype index) const;
    bool ready() const { return root.valid() && measured.isValid() && error.isEmpty() && !cancelled; }
    bool complete() const {
        return ready() && !limited && !compact && !skipped_count && skipped.isEmpty() &&
               incomplete_directories.isEmpty();
    }
    QByteArray committed_cursor() const { return complete() && indexed ? journal_cursor : QByteArray{}; }
    qint64 unchecked() const { return qMax<qint64>(0, total - free - allocated); }
};

enum class phase { waiting, connecting, service, verifying, scanning, retrying, totaling, comparing };
struct progress {
    phase stage = phase::waiting;
    QString path;
    qint64 examined = 0;
    // Provisional rows have no measurement timestamp, history cursor or cleanup authority.
    snapshot preview;
};
using progress_handler = std::function<void(progress)>;

// Only paths and filesystem metadata are examined. The caller grants one directory per run.
enum class measurement_mode { verified, browse };
snapshot measure(const archive::folder &root, const archive::control &job = {}, const progress_handler &report = {},
                 measurement_mode mode = measurement_mode::verified);
bool current_scope(const archive::folder &root, qint64 created);

struct summary {
    QString root;
    QDateTime measured;
    qint64 allocated = 0;
    qint64 free = 0;
    qint64 skipped_count = 0;
    QVector<QPair<QString, qint64>> growth;
    archive::revision incompatible_history{};
    bool history_unavailable = false;
};

struct comparison {
    QDateTime previous;
    QVector<QPair<QString, qint64>> growth;
    qint64 allocated_change = 0;
    qint64 free_change = 0;
    qint64 moved = 0;
    qint64 moved_bytes = 0;
    qint64 unchecked = 0;
    qint64 previous_skips = 0;
    bool saved = false;
    QString error;
    archive::revision incompatible_history{};
    bool history_unavailable = false;
};

comparison compare(const snapshot &previous, const snapshot &current, const archive::control &job = {});
comparison review(const QString &settings_file, const snapshot &current, bool save, const archive::control &job = {});
summary latest(const QSettings &settings);
bool clear_history(const QString &settings_file);
bool recover_history(const QString &settings_file, const archive::revision &expected);

namespace detail {
bool confirmed_single(const file &item, const archive::storage::space_info &current);
#ifdef Q_OS_WIN
std::optional<QHash<QString, file>> system_entries(const archive::folder &root, QByteArrayView page);
#endif
struct retention {
    qsizetype entries = 1000000;
    qint64 path_bytes = 256 * 1024 * 1024;
};
using metadata_reader = std::function<archive::storage::space_info(const QString &, bool)>;
std::optional<snapshot> index_snapshot(const archive::folder &root, const archive::storage::space_info &source,
                                       const QSet<QString> &mounts, volume_index::snapshot index,
                                       const archive::control &job, const metadata_reader &read, retention limits = {});
comparison review_with_page_limit(const QString &settings_file, const snapshot &current, bool save,
                                  const archive::control &job, int maximum_pages);
}
}
#endif
