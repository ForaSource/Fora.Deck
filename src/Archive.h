#ifndef FORADECK_ARCHIVE_H
#define FORADECK_ARCHIVE_H

#include <functional>
#include <QDateTime>
#include <QSet>
#include <QStringList>
#include <QVector>

class QSettings;
class QImage;

namespace archive {
// A volume identifier tells us which filesystem we opened. It does not establish physical independence.
struct folder {
    QString path;
    QString volume;
    QByteArray identity;
    // Keep the native file ID unchanged. Filesystems can reuse it after a directory is removed.
    qint64 created_ns = 0;
    qint64 legacy_check_ms = 0;

    bool valid() const { return !path.isEmpty() && !volume.isEmpty() && !identity.isEmpty(); }
    bool operator==(const folder &) const = default;
};

folder inspect_folder(const QString &path);
bool available(const folder &location);
QStringList important_folders(const QSettings &settings);
QString reference_folder(const QSettings &settings);
QStringList cleanup_exclusions(const QSettings &settings);
void save_folders(QSettings &settings, const QStringList &important, const folder &reference,
                  const QStringList &exclusions);
folder reference_location(const QSettings &settings);

// Reminders are opt-in. Only metadata of a previously selected filesystem and directory is checked.
struct reminder {
    folder reference;
    QString relative;
    bool enabled() const { return reference.valid() && !relative.isEmpty(); }
    bool operator==(const reminder &) const = default;
};
bool supports_reminders(const folder &reference);
bool same_reference(const folder &previous, const folder &candidate);
reminder reconnect_reminder(const QSettings &settings);
bool request_reminder(QSettings &settings, bool enabled);
folder find_reference(const reminder &request);
bool accept_reference(QSettings &settings, const folder &candidate);

struct revision {
    QByteArray identity;
    QByteArray times;
    qint64 size = -1;
    bool valid() const { return !identity.isEmpty() && size >= 0; }
    bool operator==(const revision &) const = default;
};

struct control {
    std::function<bool()> cancelled{};
    std::function<void(const QString &path, qint64 bytes)> progress{};
    bool stopped() const { return cancelled && cancelled(); }
};

enum class placement { unknown, same_volume, same_drive, different_drives };
placement drive_placement(const QString &first, const QString &second);

// A past observation is never sufficient to authorize a copy or report a drive as connected.
struct check_summary {
    QDateTime checked;
    int verified = 0;
    int single = 0;
    int changed = 0;
    int unchecked = 0;
    bool partial = false;
    placement drives = placement::unknown;
    bool limited = false;
    folder source;
    folder target;
    QByteArray records;
};
check_summary last_check(const QSettings &settings, const QString &source);
// Overview snapshot, in important-folder order. Omits the per-file records used for comparisons.
QVector<check_summary> last_checks(const QSettings &settings);

enum class task { compare, duplicates, backup, verify, restore, resume };
inline bool needs_target(task operation) {
    return operation != task::duplicates && operation != task::verify;
}
enum class status {
    missing,
    exact,
    similar,
    edition,
    hard_link,
    conflict,
    unchecked,
    copied,
    failed,
    planned,
    verified,
    damaged,
    incomplete,
    excluded
};

struct entry {
    QString relative;
    QString path;
    QString peer;
    QString destination;
    QString reason;
    status state = status::unchecked;
    revision original;
    revision other;
    QByteArray digest;
    bool single = false;
    QDateTime changed_since;
    bool new_since_check = false;
    bool edited_since_check = false;
    bool review_album = false;

    bool can_copy() const;
};

struct report {
    task operation = task::compare;
    placement drives = placement::unknown;
    folder source;
    folder target;
    QVector<entry> entries;
    QStringList warnings;
    QStringList directories;
    QString description;
    QByteArray manifest_digest;
    bool selection = false;
    bool transferred = false;
    QDateTime checked;
    QString error;
    check_summary history;
    QDateTime previous_check;
    bool cancelled = false;
    bool partial = false;
    bool recreate_folders = false;
    bool existing_backup = false;
    qsizetype picture_comparisons = 0;
    bool pictures_limited = false;

    bool ready() const { return checked.isValid() && error.isEmpty() && !cancelled; }
    bool folders_only() const {
        if (transferred || partial)
            return false;
        if (operation == task::resume)
            return recreate_folders && count(status::planned) == 0;
        return entries.isEmpty() && (operation == task::backup || operation == task::restore);
    }
    qsizetype count(status state) const;
};

// I/O functions are synchronous and intended for a worker. No global file index or search grants are used.
bool same_content(const QString &first, const QString &second, const control &job = {});
QImage preview(const entry &item, bool other, int maximum_side);
report compare(const folder &source, const folder &target, bool similar_pictures = true, const control &job = {},
               const check_summary &history = {}, bool selected_album = false);
void remember_check(QSettings &settings, const report &result);
report duplicates(const folder &source, const control &job = {});
// Ordinary files plus a portable description. Verification and restore never need the original profile.
report plan_backup(const folder &source, const folder &target, const control &job = {});
report verify_backup(const folder &backup, const control &job = {});
report plan_restore(const folder &backup, const folder &target, const control &job = {});
report plan_resume(const folder &source, const folder &backup, const control &job = {});
report copy_selected(report plan, const QSet<int> &rows, const control &job = {});
}

#endif
