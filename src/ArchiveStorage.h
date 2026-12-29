#ifndef FORADECK_ARCHIVE_STORAGE_H
#define FORADECK_ARCHIVE_STORAGE_H

#include <QFile>

#include "Archive.h"

namespace archive::storage {
inline constexpr qsizetype max_entries = 250000;
inline constexpr qsizetype max_picture_comparisons = 250000;
using thumbnail_reader = QImage (*)(const entry &item);
void match_pictures(report &result, const QVector<entry> &files, const control &job, thumbnail_reader read);

struct inventory {
    QVector<entry> files;
    QStringList directories;
    QStringList issues;
    bool partial = false;
};

enum class save_result { saved, unavailable, failed };
save_result save_protection(QSettings &settings, const QStringList &important, const folder &reference,
                            const QStringList &exclusions, bool remind);

struct device {
    QString local_id;
    QByteArray serial;
};
#ifdef Q_OS_LINUX
device linux_disk(const QString &disk);
#endif

bool safe_relative(const QString &relative);
bool same_creation(const folder &expected, const folder &current);
bool same_location(const folder &expected, const folder &current);
folder read_reference(const QSettings &settings, const QStringList *folders);
qint64 first_reference_check(const QSettings &settings, const QStringList &folders);
bool separate(const folder &source, const folder &target);
bool free_path(const folder &target, const QString &relative);
inventory scan(const folder &root, const control &job);
revision inspect_file(const QString &path);
struct space_info {
    archive::revision revision;
    QByteArray device;
    qint64 allocated = -1;
    qint64 links = 0;
    qint64 modified = 0;
    qint64 created = 0;
};
space_info inspect_space(const QString &path, bool directory);
// Revalidate directory-list access when consuming a previously enumerated set of names.
space_info inspect_listed_directory(const QString &path);
bool open_current(QFile &input, const revision &expected);
bool unchanged(QFile &input, const QString &path, const revision &expected);
QByteArray digest(const QString &path, const revision &expected, const control &job);
bool identical(const QString &left, const revision &first, const QString &right, const revision &second,
               const control &job);
bool copy_file(const folder &source, const folder &target, entry &item, const QString &relative, const control &job);
// Single approved file, no recursive traversal. The new folder can be a child of the source directory.
bool copy_attachment(const folder &target, entry &item, const QString &relative, const control &job);
bool create_directory(const folder &root, const QString &relative);
bool store_bytes(const folder &root, const QString &relative, const QByteArray &bytes, const control &job);
bool prepare_transfer(report &plan, const QSet<int> &rows, const control &job);
bool verify_manifest(report &plan, const control &job);
void inspect_layout(report &plan, const control &job);
bool validate(report &result);
void finish(report &result, const control &job);
void update_history(report &result);
void forget_check(QSettings &settings, const QString &source);
}

#endif
