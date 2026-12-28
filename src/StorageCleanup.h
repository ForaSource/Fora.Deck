#ifndef FORADECK_STORAGE_CLEANUP_H
#define FORADECK_STORAGE_CLEANUP_H

#include <optional>
#include <QHash>

#include "StorageSurvey.h"

namespace storage_cleanup {
inline constexpr qint64 large_bytes = 100LL * 1024 * 1024;
inline constexpr int unchanged_days = 180;

// Settings and catalog references are copied on the GUI thread. All filesystem
// checks, including resolution of aliases, run on the review worker.
struct protections {
    QString settings_file;
    QString downloads;
    QStringList exclusions;
    QSet<QString> linked;
    QHash<QString, qint64> opened_seconds;
    archive::folder reference;
    bool operator==(const protections &) const = default;
};

enum class issue {
    none,
    unavailable,
    protections_changed,
    protected_location,
    stale,
    unsafe,
    no_selection,
    overflow,
    needs_copy,
    outside_archive,
    unconfirmed_drives,
    different_contents,
    cancelled,
    trash_unavailable
};
struct reasons {
    bool download = false;
    bool installer = false;
    bool large = false;
    bool old = false;
    bool needs_copy = false;
    bool operator==(const reasons &) const = default;
};

struct copy {
    QString path;
    archive::revision revision;
    issue error = issue::none;
    bool verified() const { return error == issue::none && revision.valid() && !path.isEmpty(); }
};
struct item {
    storage_survey::file file;
    reasons why;
    qint64 opened_seconds = 0;
    copy archived{};
    bool selectable() const { return !why.needs_copy || archived.verified(); }
};

struct review {
    archive::folder root;
    QDateTime measured;
    protections rules;
    QVector<item> files;
    qsizetype skipped = 0;
    issue error = issue::none;
    qint64 root_created = 0;
    QHash<QString, QByteArray> exclusion_ids{};
    QSet<QString> excluded_mounts{};
    bool ready() const { return root.valid() && measured.isValid() && error == issue::none; }
};

struct selection {
    review approved;
    qint64 allocated = 0;
    bool ready() const { return approved.ready() && !approved.files.isEmpty(); }
};

struct outcome {
    QStringList moved;
    qint64 moved_bytes = 0;
    std::optional<qint64> free_before;
    std::optional<qint64> free_after;
    issue error = issue::none;
    QString stopped_at;
};

review inspect(const storage_survey::snapshot &measurement, const protections &rules, const archive::control &job = {});
copy verify_copy(const review &list, int row, const QString &path, const protections &current,
                 const archive::control &job = {});
selection prepare(const review &list, const QSet<int> &rows, const protections &current,
                  const archive::control &job = {});
outcome move_to_trash(const selection &confirmed, const protections &current, const archive::control &job = {});

namespace detail {
bool different_volume(const archive::folder &saved, const archive::folder &measured);
bool installer_executable(const QString &name);
issue copy_location(const review &list, const item &row, const QString &reference_mount, const QString &file_mount,
                    archive::placement drives);
#ifdef Q_OS_LINUX
bool user_media_root(const QString &account, const QString &mount, const QString &reference,
                     const QByteArray &subvolume);
#endif
// The tests substitute a disposable destination and never access the user's Trash.
using recycle = std::function<bool(const item &)>;
#ifndef Q_OS_WIN
bool confirmed_destination(const item &row, const QString &path);
#endif
outcome dispatch(const selection &confirmed, const protections &current, const archive::control &job,
                 const recycle &move);
}
}

#endif
