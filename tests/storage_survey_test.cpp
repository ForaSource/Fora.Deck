#ifdef _WIN32
#include <windows.h>
#endif

#include <cstddef>
#include <cstring>
#include <limits>
#include <QFile>
#include <QProcess>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "ArchiveStorage.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"
#include "StorageSurvey.h"
#include "VolumeIndex.h"

namespace {
using namespace storage_survey;

bool create_file(const QString &path, int size) {
    QFile output(path);
    QByteArray contents(size, Qt::Uninitialized);
    for (int i = 0; i < size; ++i)
        contents[i] = static_cast<char>((i * 197 + i / 97) % 251);
    return output.open(QIODevice::NewOnly | QIODevice::WriteOnly) && output.write(contents) == contents.size();
}

const storage_survey::file *find_file(const snapshot &result, const QString &path) {
    const auto found = std::ranges::find(result.files, path, &storage_survey::file::path);
    return found == result.files.cend() ? nullptr : &*found;
}
}

class StorageSurveyTest final : public QObject {
    Q_OBJECT

private slots:
#ifdef Q_OS_WIN
    void locked_system_entries_use_only_the_listing_and_cannot_authorize_cleanup() {
        archive::folder root{"C:/", "volume", QByteArray(24, 'a')};
        const QString name = QStringLiteral("pagefile.sys");
        FILE_ID_EXTD_DIR_INFO record{};
        record.FileId.Identifier[0] = 77;
        record.FileNameLength = static_cast<ULONG>(name.size() * sizeof(wchar_t));
        record.FileAttributes = FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN;
        // Windows only defines this tag if the reparse-point attribute is present.
        record.ReparsePointTag = 1234;
        record.EndOfFile.QuadPart = 8193;
        record.AllocationSize.QuadPart = 12288;
        record.LastWriteTime.QuadPart = 116444736030000000LL;
        const auto make_page = [&] {
            QByteArray page(reinterpret_cast<const char *>(&record), offsetof(FILE_ID_EXTD_DIR_INFO, FileName));
            page.append(reinterpret_cast<const char *>(name.utf16()), name.size() * sizeof(wchar_t));
            return page;
        };
        auto listed = detail::system_entries(root, make_page());
        QVERIFY(listed && listed->size() == 1);
        const auto row = listed->value("C:/pagefile.sys");
        QCOMPARE(row.revision.size, 8193);
        QCOMPARE(row.allocated, 12288);
        QCOMPARE(row.modified, 3000);
        QCOMPARE(row.revision.identity.size(), 24);
        QCOMPARE(row.links, 0);
        QVERIFY(row.revision.times.isEmpty());
        for (const DWORD excluded : {FILE_ATTRIBUTE_SPARSE_FILE, FILE_ATTRIBUTE_COMPRESSED, FILE_ATTRIBUTE_DIRECTORY,
                                     FILE_ATTRIBUTE_REPARSE_POINT}) {
            record.FileAttributes = FILE_ATTRIBUTE_SYSTEM | excluded;
            listed = detail::system_entries(root, make_page());
            QVERIFY(listed && listed->isEmpty());
        }
        record.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        listed = detail::system_entries(root, make_page());
        QVERIFY(listed && listed->isEmpty());
        record.NextEntryOffset = 1;
        QVERIFY(!detail::system_entries(root, make_page()));
        record.NextEntryOffset = 0;
        record.FileNameLength += 2;
        QVERIFY(!detail::system_entries(root, make_page()));
    }
#endif

    void index_keeps_ntfs_allocation_and_link_ownership() {
        const auto id = [](quint64 object, quint64 serial = 17) {
            QByteArray bytes(24, '\0');
            qToLittleEndian(serial, bytes.data());
            qToLittleEndian(object, bytes.data() + 8);
            return bytes;
        };
        const archive::folder root{"C:/sample", "volume", id(1)};
        const auto device = root.identity.first(8);
        const auto stamp = [&](quint64 object, qint64 allocated) -> archive::storage::space_info {
            return {{id(object), "stamp", object == 4 ? 1000000 : 0}, device, allocated, 1, 2000, 1000};
        };
        const auto file = [&](const QString &name, quint64 number) {
            volume_index::file value;
            value.name = name;
            value.object = number;
            value.size = 8192;
            value.allocated = 12288;
            value.created = 1000;
            value.modified = 2000;
            value.revision = 116444736030000000LL;
            value.write_time = 116444736020000000LL;
            value.identity = id(number);
            value.links = 2;
            return value;
        };
        volume_index::snapshot source;
        source.completion.cursor = "verified position";
        source.completion.folders = {root.path, root.path};
        source.completion.refinement_ms = 7;
        source.completion.listing_ms = 5;
        auto &folder = source.directories[normalized_path(root.path)];
        folder.path = root.path;
        folder.object = 1;
        folder.attributes = 0x10;
        folder.created = 1000;
        folder.empty = false;
        folder.files = {file("z.bin", 3)};
        folder.children = {root.path + "/nested"};
        auto &child = source.directories[normalized_path(folder.children.constFirst())];
        child.path = folder.children.constFirst();
        child.object = 2;
        child.parent = 1;
        child.attributes = 0x10;
        child.created = 1000;
        child.empty = false;
        auto sparse = file("sparse.bin", 4);
        sparse.attributes = 0x200;
        sparse.allocated = -1;
        sparse.identity.clear();
        sparse.links = 0;
        child.files = {file("a.bin", 3), sparse};
        QStringList reads;
        bool deny = false;
        const auto read = [&](const QString &path, bool directory) -> archive::storage::space_info {
            reads.append(path);
            if (directory && path == root.path)
                return stamp(1, 32);
            if (deny)
                return {};
            if (directory && path == child.path)
                return stamp(2, 64);
            if (!directory && path == child.path + "/sparse.bin")
                return stamp(4, 512);
            return {};
        };
        const auto run = [&](const archive::control &job = {}) {
            return detail::index_snapshot(root, stamp(1, 32), {}, source, job, read);
        };
        auto result = run();
        QVERIFY(result);
        QVERIFY(!result->ready());
        QVERIFY(result->committed_cursor().isEmpty());
        result->measured = QDateTime::fromMSecsSinceEpoch(3000);
        QVERIFY(result->complete() && result->indexed);
        QCOMPARE(result->journal_cursor, source.completion.cursor);
        QCOMPARE(result->committed_cursor(), source.completion.cursor);
        auto cancelled = *result;
        cancelled.cancelled = true;
        QVERIFY(cancelled.committed_cursor().isEmpty());
        auto incomplete = *result;
        incomplete.incomplete_directories.append(child.path);
        QVERIFY(incomplete.committed_cursor().isEmpty());
        incomplete.incomplete_directories.clear();
        incomplete.limited = true;
        QVERIFY(incomplete.committed_cursor().isEmpty());
        QCOMPARE(result->cost.refined_files, 1);
        QCOMPARE(result->cost.listing_ms, 5);
        QVERIFY(result->cost.refinement_ms >= 7);
        QCOMPARE(result->folders.size(), 2);
        QCOMPARE(result->files.size(), 3);
        QCOMPARE(result->directory_bytes, 96);
        QCOMPARE(result->linked, 1);
        QCOMPARE(result->allocated, 32 + 64 + 12288 + 512);
        QCOMPARE(result->logical, 8192 + 1000000);
        QCOMPARE(result->folders.constFirst().allocated, result->allocated);
        QCOMPARE(result->folders.constFirst().logical, result->logical);
        QCOMPARE(result->folders.constFirst().directories, 1);
        QCOMPARE(result->folders.constFirst().files, 2);
        QCOMPARE(result->folders.constFirst().own_bytes, 32);
        QCOMPARE(result->folders.constLast().own_bytes, 64);
        QCOMPARE(result->folders.constLast().directories, 0);
        QCOMPARE(result->folders.constLast().file_count, 2);
        QCOMPARE(result->folders.constLast().allocated, 64 + 12288 + 512);
        QCOMPARE(reads, QStringList({root.path, child.path, child.path + "/sparse.bin"}));
        const auto *alias = find_file(*result, root.path + "/z.bin");
        const auto *first = find_file(*result, child.path + "/a.bin");
        const auto *small = find_file(*result, child.path + "/sparse.bin");
        QVERIFY(first && alias && small);
        QVERIFY(first->counted && !alias->counted);
        QCOMPARE(first->revision.identity, alias->revision.identity);
        QCOMPARE(first->revision.times, QByteArray("116444736030000000/116444736020000000"));
        QCOMPARE(small->allocated, 512);
        QCOMPARE(small->revision.size, 1000000);

        // A bulk listing supplies directory IDs and allocations, but no verified link counts.
        // Only the root and sparse file should require extra reads.
        auto bulk = source;
        bulk.completion = {};
        bulk.one_shot = true;
        for (auto &directory : bulk.directories) {
            directory.identity = id(directory.object);
            directory.allocated = directory.object == 1 ? 32 : 64;
            directory.modified = 2000;
            for (auto &item : directory.files)
                item.links = 0;
        }
        reads.clear();
        const auto quick = detail::index_snapshot(root, stamp(1, 32), {}, bulk, {}, read);
        QVERIFY(quick);
        QCOMPARE(reads, QStringList({root.path, child.path + "/sparse.bin"}));
        QCOMPARE(quick->allocated, result->allocated);
        QCOMPARE(quick->logical, result->logical);
        QCOMPARE(quick->linked, 1);
        QCOMPARE(quick->cost.refined_files, 1);
        QVERIFY(quick->journal_cursor.isEmpty() && !quick->indexed);
        const auto *listed = find_file(*quick, child.path + "/a.bin");
        QVERIFY(listed && listed->listed && listed->links == 0 && listed->counted);
        auto current = stamp(3, listed->allocated);
        current.revision = listed->revision;
        QVERIFY(detail::confirmed_single(*listed, current));
        current.links = 2;
        QVERIFY(!detail::confirmed_single(*listed, current));
        current.links = 1;
        ++current.allocated;
        QVERIFY(!detail::confirmed_single(*listed, current));
        --current.allocated;
        current.revision.identity = id(7);
        QVERIFY(!detail::confirmed_single(*listed, current));
        // NTFS can cache different sizes under two names of the same file. Resolve only that object.
        auto stale = bulk;
        stale.directories.first().files.first().allocated = 4096;
        reads.clear();
        const auto refreshed =
            detail::index_snapshot(root, stamp(1, 32), {}, stale, {}, [&](const QString &path, bool is_folder) {
                if (!is_folder && path == child.path + "/a.bin") {
                    reads.append(path);
                    auto info = stamp(3, 16384);
                    info.revision.size = 13500;
                    info.links = 2;
                    return info;
                }
                return read(path, is_folder);
            });
        QVERIFY(refreshed);
        QCOMPARE(refreshed->allocated, 32 + 64 + 16384 + 512);
        QCOMPARE(refreshed->logical, 13500 + 1000000);
        QCOMPARE(refreshed->linked, 1);
        QCOMPARE(reads.count(child.path + "/a.bin"), 1);
        auto unbound = bulk;
        unbound.directories.last().identity = id(2, 44);
        QVERIFY(!detail::index_snapshot(root, stamp(1, 32), {}, unbound, {}, read));
        unbound = bulk;
        unbound.completion.cursor = "unexpected position";
        QVERIFY(!detail::index_snapshot(root, stamp(1, 32), {}, unbound, {}, read));

        child.files.first().modified = 6000;
        child.files.first().write_time += 40000000;
        folder.files.first() = child.files.first();
        folder.files.first().name = "z.bin";
        const auto newer = run();
        QVERIFY(newer);
        QCOMPARE(newer->folders.constFirst().modified, 6000);
        QCOMPARE(newer->folders.constLast().modified, 6000);
        child.files.first().size = std::numeric_limits<qint64>::max();
        folder.files.first().size = child.files.first().size;
        QVERIFY(!run());
        child.files.first().size = folder.files.first().size = 8192;
        auto compact = detail::index_snapshot(root, stamp(1, 32), {}, source, {}, read, {2, 1024});
        QVERIFY(compact && compact->compact && !compact->limited);
        QCOMPARE(compact->allocated, result->allocated);
        QCOMPARE(compact->logical, result->logical);
        QCOMPARE(compact->file_count(), 3);
        QCOMPARE(compact->linked, 1);
        QVERIFY(compact->files.isEmpty());
        QCOMPARE(compact->file_at(compact->folders.constFirst().first_file).name, QString("z.bin"));
        QVERIFY(!compact->file_at(compact->folders.constFirst().first_file).counted);
        QCOMPARE(compact->file_at(compact->folders.constLast().first_file + 1).logical, 1000000);
        compact->measured = result->measured.addSecs(1);
        QVERIFY(compact->ready() && !compact->complete());
        QVERIFY(compact->committed_cursor().isEmpty());
        QVERIFY(!compare(*result, *compact).previous.isValid());
        const auto long_paths = detail::index_snapshot(root, stamp(1, 32), {}, source, {}, read, {100, 8});
        QVERIFY(long_paths && long_paths->compact && !long_paths->limited);
        QCOMPARE(long_paths->file_count(), 3);
        QCOMPARE(long_paths->allocated, result->allocated);
        QCOMPARE(long_paths->folders.constFirst().files, 2);

        // A replaced drive, parent or file ID must not inherit another object's cursor.
        folder.files.first().identity = id(3, 19);
        QVERIFY(!run());
        folder.files.first().identity = id(3);
        child.parent = 87;
        QVERIFY(!run());
        child.parent = 1;
        child.files.first().name = "../other";
        QVERIFY(!run());
        child.files.first().name = "a.bin";
        bool stopped = false;
        QVERIFY(!run({[&] { return stopped; }, [&](const QString &, qint64) { stopped = true; }}));

        reads.clear();
        deny = true;
        const auto restricted = run();
        QVERIFY(restricted);
        QCOMPARE(restricted->folders.size(), 1);
        QCOMPARE(restricted->files.size(), 1);
        QCOMPARE(restricted->skipped, QStringList{root.path});
        QCOMPARE(restricted->incomplete_directories, QStringList{root.path});
        QVERIFY(restricted->journal_cursor.isEmpty());
        QVERIFY(!reads.contains(child.path + "/sparse.bin"));
        deny = false;
        child.skipped = 300;
        const auto gaps = run();
        QVERIFY(gaps);
        QCOMPARE(gaps->skipped_count, 300);
        QVERIFY(gaps->folders.constFirst().incomplete);
        QVERIFY(gaps->folders.constLast().incomplete);
        QCOMPARE(gaps->incomplete_directories, QStringList{child.path});
        QVERIFY(gaps->journal_cursor.isEmpty());
        child.skipped = 0;
        const auto mounted =
            detail::index_snapshot(root, stamp(1, 32), {normalized_path(child.path)}, source, {}, read);
        QVERIFY(mounted);
        QCOMPARE(mounted->files.size(), 1);
        QVERIFY(mounted->excluded_mounts.contains(normalized_path(child.path)));
        QVERIFY(mounted->journal_cursor.isEmpty());
        source.completion.cursor.clear();
        QVERIFY(!run());
    }

    void allocated_space_matches_du() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        QVERIFY(QDir().mkpath(root + "/node_modules/.cache"));
        QVERIFY(create_file(root + "/visible.txt", 8200));
        QVERIFY(create_file(root + "/.hidden", 16000));
        QVERIFY(create_file(root + "/node_modules/.cache/current.bin", 64000));
        QFile sparse(root + "/large.sparse");
        QVERIFY(sparse.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(sparse.resize(8 * 1024 * 1024));
        sparse.close();
        std::error_code error;
        std::filesystem::create_hard_link(filesystem_path(root + "/visible.txt"),
                                          filesystem_path(root + "/node_modules/linked.txt"), error);
        snapshot first_rows;
        progress latest;
        const auto current = measure(archive::inspect_folder(root), {}, [&](progress update) {
            if (first_rows.folders.isEmpty() && update.preview.folders.size() > 1)
                first_rows = update.preview;
            latest = std::move(update);
        });
        QVERIFY2(current.ready(), qPrintable(current.error));
        QVERIFY(!first_rows.ready() && first_rows.files.isEmpty());
        QCOMPARE(first_rows.folders.size(), 2);
        QCOMPARE(first_rows.folders.constLast().name, root + "/node_modules");
        QVERIFY(first_rows.folders.constLast().pending);
        QCOMPARE(first_rows.file_count(), 3);
        QVERIFY(!latest.preview.ready() && latest.preview.committed_cursor().isEmpty());
        QCOMPARE(latest.stage, phase::totaling);
        QCOMPARE(latest.preview.allocated, current.allocated);
        QCOMPARE(latest.preview.logical, current.logical);
        QCOMPARE(latest.preview.folders.constFirst().files, 4);
        QCOMPARE(latest.preview.folders.constFirst().directories, 2);
        QCOMPARE(current.skipped_count, 0);
        QCOMPARE(current.files.size(), error ? 4 : 5);
        QCOMPARE(current.linked, error ? 0 : 1);
        QVERIFY(find_file(current, root + "/node_modules/.cache/current.bin"));
        const auto *hidden = find_file(current, root + "/.hidden");
        QVERIFY(hidden);
        QCOMPARE(hidden->revision, archive::storage::inspect_file(hidden->path));
        QCOMPARE(hidden->modified, QFileInfo(hidden->path).lastModified().toMSecsSinceEpoch());
        const auto *main = find_file(current, root + "/visible.txt");
        QVERIFY(main);
        if (!error) {
            const auto *alias = find_file(current, root + "/node_modules/linked.txt");
            QVERIFY(alias);
            QCOMPARE(alias->revision.identity, main->revision.identity);
            QVERIFY(alias->counted != main->counted);
            QCOMPARE(main->links, 2);
        }
        QCOMPARE(current.folders.size(), 3);
        const auto folder = std::ranges::find(current.folders, root, &bucket::name);
        QVERIFY(folder != current.folders.cend());
        QCOMPARE(folder->files, 4);
        QCOMPARE(folder->allocated, current.allocated);
        qint64 categories = 0;
        for (const auto &group : current.categories)
            categories += group.allocated;
        QCOMPARE(categories, current.allocated);
        QVERIFY(current.total >= current.free);
        QVERIFY(current.unchecked() >= 0);
#ifndef Q_OS_WIN
        QVERIFY(find_file(current, sparse.fileName())->allocated < sparse.size());
        QProcess du;
        du.start(QStandardPaths::findExecutable("du"), {"--summarize", "--block-size=1", "--", root});
        QVERIFY(du.waitForFinished(10000));
        QCOMPARE(du.exitCode(), 0);
        bool ok = false;
        const auto bytes = du.readAllStandardOutput().split('\t').first().toLongLong(&ok);
        QVERIFY(ok);
        QCOMPARE(current.allocated, bytes);
#endif
    }

    void weekly_growth_renames_and_consent() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto settings_path = directory.filePath("settings.ini");
        const QSettings settings(settings_path, QSettings::IniFormat);
        for (const auto &group : {"/one", "/two", "/three", "/four"})
            QVERIFY(QDir().mkpath(root + group));
        QVERIFY(create_file(root + "/one/move.bin", 102400));
        QVERIFY(create_file(root + "/two/rename.bin", 36000));
        const auto scope = archive::inspect_folder(root);
        auto first = measure(scope);
        QVERIFY(first.ready());
        first.measured = first.measured.addDays(-8);
        const auto initial = review(settings_path, first, false);
        QVERIFY(!initial.previous.isValid() && !initial.saved && initial.error.isEmpty());
        QVERIFY(!latest(settings).measured.isValid());
        QVERIFY(!QFileInfo::exists(directory.filePath("storage-history.sqlite")));
        const auto stored = review(settings_path, first, true);
        QVERIFY2(stored.saved, qPrintable(stored.error));
        QVERIFY(!stored.previous.isValid());
        auto interim = first;
        interim.measured = first.measured.addDays(7);
        QVERIFY(review(settings_path, interim, true).saved);
        QVERIFY(QFile::rename(root + "/one/move.bin", root + "/four/moved.bin"));
        QVERIFY(QFile::rename(root + "/two/rename.bin", root + "/two/renamed.bin"));
        int size = 0;
        for (const auto &group : {"/one", "/two", "/three", "/four"}) {
            size += 65536;
            QVERIFY(create_file(root + group + "/growth.dat", size));
        }
        const auto current = measure(scope);
        QVERIFY(current.ready());
        QVERIFY(!compare(first, current, {[] { return true; }}).previous.isValid());
        const auto result = review(settings_path, current, true);
        QVERIFY2(result.saved, qPrintable(result.error));
        QCOMPARE(result.previous, first.measured);
        QCOMPARE(result.moved, 2);
        QCOMPARE(result.unchecked, 0);
        QCOMPARE(result.growth.size(), 3);
        QCOMPARE(result.growth.at(0).first, root + "/four");
        QCOMPARE(result.growth.at(1).first, root + "/three");
        QCOMPARE(result.growth.at(2).first, root + "/two");
        QCOMPARE(result.growth.at(0).second, find_file(current, root + "/four/growth.dat")->allocated);
        QCOMPARE(result.allocated_change, current.allocated - first.allocated);
        QCOMPARE(result.free_change, current.free - first.free);
        const auto last = latest(settings);
        QCOMPARE(last.root, scope.path);
        QCOMPARE(last.measured, current.measured);
        QCOMPARE(last.growth, result.growth);
        const auto other = measure(archive::inspect_folder(root + "/one"));
        QVERIFY(other.ready());
        QVERIFY(!review(settings_path, other, false).previous.isValid());
        auto replaced = current;
        replaced.root.volume = "new volume";
        QVERIFY(!compare(first, replaced).previous.isValid());
        QVERIFY(!review(settings_path, replaced, true).saved);
        QCOMPARE(latest(settings).measured, current.measured);
        QVERIFY(clear_history(settings_path));
        QVERIFY(!latest(settings).measured.isValid());
        QVERIFY(!review(settings_path, current, false).previous.isValid());
        QVERIFY(QFileInfo::exists(root + "/four/moved.bin"));
    }

    void atomic_save_in_a_renamed_folder_data() {
        QTest::addColumn<int>("extra");
        QTest::newRow("unchanged allocation") << 0;
        QTest::newRow("larger replacement") << 512 * 1024;
    }

    void atomic_save_in_a_renamed_folder() {
        QFETCH(int, extra);
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto original = root + "/before";
        const auto renamed = root + "/after";
        const auto settings = directory.filePath("settings.ini");
        QVERIFY(QDir().mkpath(original));
        QVERIFY(create_file(original + "/project.dat", 2 * 1024 * 1024));
        const auto scope = archive::inspect_folder(root);
        auto first = measure(scope);
        QVERIFY(first.ready());
        first.measured = first.measured.addDays(-8);
        QVERIFY(review(settings, first, true).saved);
        QVERIFY(QDir().rename(original, renamed));
        const auto path = renamed + "/project.dat";
        QFile input(path);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto data = input.readAll();
        input.close();
        QSaveFile replacement(path);
        QVERIFY(replacement.open(QIODevice::WriteOnly));
        QCOMPARE(replacement.write(data), data.size());
        QCOMPARE(replacement.write(data.constData(), extra), extra);
        QVERIFY(replacement.commit());

        for (const bool reuse_name : {false, true}) {
            if (reuse_name) {
                QVERIFY(QDir().mkpath(original));
                QVERIFY(create_file(original + "/added.dat", 128 * 1024));
            }
            const auto now = measure(scope);
            QVERIFY(now.ready());
            QCOMPARE(now.skipped_count, 0);
            const auto *edited = find_file(now, path);
            QVERIFY(edited);
            QVERIFY(edited->revision.identity != first.files.constFirst().revision.identity);
            const auto increase = edited->allocated - first.files.constFirst().allocated;
            QVERIFY(extra ? increase > 0 : increase == 0);
            for (const auto &result : {compare(first, now), review(settings, now, false)}) {
                QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
                QCOMPARE(result.previous, first.measured);
                QCOMPARE(result.allocated_change, now.allocated - first.allocated);
                QCOMPARE(result.unchecked, 0);
                QCOMPARE(result.growth.size(), int(reuse_name) + int(increase > 0));
                if (increase > 0)
                    QVERIFY(result.growth.contains({renamed, increase}));
                if (reuse_name) {
                    const auto *added = find_file(now, original + "/added.dat");
                    QVERIFY(added);
                    QVERIFY(result.growth.contains({original, added->allocated}));
                }
            }
        }
    }

    void cancellation_and_replaced_root() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(create_file(root + "/a.bin", 150));
        const auto scope = archive::inspect_folder(root);
        bool stopped = false;
        const auto cancelled =
            measure(scope, {[&] { return stopped; }, [&](const QString &, qint64) { stopped = true; }});
        QVERIFY(cancelled.cancelled);
        QVERIFY(cancelled.files.isEmpty());
        QVERIFY(!cancelled.ready());
        QVERIFY(QDir().rename(root, directory.filePath("moved")));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(create_file(root + "/new.bin", 300));
        const auto stale = measure(scope);
        QVERIFY(!stale.ready() && !stale.error.isEmpty() && stale.files.isEmpty());
    }

    void recreated_root_does_not_inherit_history() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto settings = directory.filePath("settings.ini");
        QVERIFY(QDir().mkpath(root));
        auto first = measure(archive::inspect_folder(root));
        QVERIFY(first.ready());
        first.measured = first.measured.addDays(-8);
        QVERIFY(review(settings, first, true).saved);
        QTest::qWait(25);
        QVERIFY(QDir().rmdir(root));
        QVERIFY(QDir().mkpath(root));
        QVERIFY(create_file(root + "/new.bin", 65536));
        const auto next = measure(archive::inspect_folder(root));
        QVERIFY(next.ready());
        if (first.root_created && next.root_created && first.root_created != next.root_created) {
            // Some filesystems give the old inode straight back, others choose a new one.
            first.root.identity = next.root.identity;
            QVERIFY(!compare(first, next).previous.isValid());
            QVERIFY(!current_scope(first.root, first.root_created));
            QVERIFY(!review(settings, first, true).saved);
        }
        if (first.root != next.root || first.root_created != next.root_created) {
            const auto checked = review(settings, next, false);
            QVERIFY(checked.error.isEmpty());
            QVERIFY(!checked.previous.isValid());
            QVERIFY(checked.growth.isEmpty());
        }
    }

    void history_without_directory_birth_stamps() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto settings = directory.filePath("settings.ini");
        const auto history = directory.filePath("storage-history.sqlite");
        QVERIFY(QDir().mkpath(root + "/subfolder"));
        QVERIFY(create_file(root + "/subfolder/one.txt", 1024));
        auto first = measure(archive::inspect_folder(root));
        QVERIFY(first.ready());
        first.measured = first.measured.addMSecs(100);
        QVERIFY(review(settings, first, true).saved);
        {
            sqlite3 *db = nullptr;
            QCOMPARE(sqlite3_open(history.toUtf8().constData(), &db), SQLITE_OK);
            const auto close = qScopeGuard([&] { sqlite3_close(db); });
            foradeck::sqlite_execute(db, "DROP TABLE folders; DROP TABLE survey_positions");
            foradeck::SqliteStatement update(db, "UPDATE measurements SET identity=?");
            update.bind_blob(1, first.root.identity);
            QVERIFY(!update.next());
        }
        auto now = first;
        now.measured = first.measured.addDays(1);
        now.skipped.append(root + "/unreadable");
        ++now.skipped_count;
        const auto compatible = review(settings, now, false);
        QVERIFY(compatible.error.isEmpty());
        QCOMPARE(compatible.previous, first.measured);
        if (now.root_created > 0) {
            sqlite3 *db = nullptr;
            QCOMPARE(sqlite3_open(history.toUtf8().constData(), &db), SQLITE_OK);
            const auto close = qScopeGuard([&] { sqlite3_close(db); });
            foradeck::SqliteStatement update(db, "UPDATE measurements SET measured=?");
            update.bind(1, now.root_created - 1);
            QVERIFY(!update.next());
            const auto earlier = review(settings, now, false);
            QVERIFY(earlier.error.isEmpty() && !earlier.previous.isValid());
        }
        QVERIFY(review(settings, now, true).saved);
        auto later = now;
        later.measured = now.measured.addSecs(1);
        QCOMPARE(review(settings, later, false).previous, now.measured);
    }

    void recovery_preserves_the_previous_file_and_requires_the_same_revision() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto profile = directory.filePath("settings.ini");
        const auto path = directory.filePath("storage-history.sqlite");
        QSettings settings(profile, QSettings::IniFormat);
        QVERIFY(QDir().mkdir(root));
        auto current = measure(archive::inspect_folder(root));
        QVERIFY(current.ready());
        QVERIFY(create_file(path, 0));
        const auto empty = latest(settings).incompatible_history;
        QVERIFY(empty.valid() && !empty.size);
        QVERIFY(!clear_history(profile));
        QVERIFY(!review(profile, current, true).saved);
        QVERIFY(recover_history(profile, empty));
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(review(profile, current, true).saved);
        QVERIFY(!recover_history(profile, empty));
        const auto moved = directory.filePath("moved");
        QVERIFY(QDir().mkdir(moved));
        const auto moved_path = moved + "/storage-history.sqlite";
        const auto moved_profile = moved + "/settings.ini";
        QVERIFY(QFile::copy(path, moved_path));
        QSettings other(moved_profile, QSettings::IniFormat);
        const auto foreign = latest(other).incompatible_history;
        QVERIFY(foreign.valid() && foreign.size > 0);
        QVERIFY(!recover_history(moved_profile, empty));
        QCOMPARE(review(moved_profile, current, true).incompatible_history, foreign);
        {
            sqlite3 *db = nullptr;
            QCOMPARE(sqlite3_open(moved_path.toUtf8().constData(), &db), SQLITE_OK);
            const auto close = qScopeGuard([&] { sqlite3_close(db); });
            QVERIFY(!recover_history(moved_profile, foreign));
            foradeck::sqlite_execute(db, "BEGIN IMMEDIATE");
            QVERIFY(!recover_history(moved_profile, foreign));
        }
        QVERIFY(recover_history(moved_profile, foreign));
        const auto preserved = QDir(moved).entryList({"storage-history.sqlite.previous-*"}, QDir::Files);
        QCOMPARE(preserved.size(), 1);
        QVERIFY(archive::same_content(path, QDir(moved).filePath(preserved.first())));
        auto next = current;
        next.measured = current.measured.addSecs(1);
        const auto saved = review(moved_profile, next, true);
        QVERIFY(saved.saved && !saved.previous.isValid());
        QCOMPARE(latest(other).measured, next.measured);
        QCOMPARE(latest(settings).measured, current.measured);
        const auto active = archive::storage::inspect_file(moved_path);
        QVERIFY(create_file(moved_path + "-wal", 0));
        QVERIFY(!recover_history(moved_profile, active));
        QCOMPARE(archive::storage::inspect_file(moved_path), active);
    }

    void recovery_requires_a_recognized_history_data() {
        QTest::addColumn<QByteArray>("alteration");
        QTest::addColumn<bool>("recoverable");
        QTest::newRow("missing-owner-table") << QByteArray("DROP TABLE owner") << true;
        QTest::newRow("missing-owner-row") << QByteArray("DELETE FROM owner") << true;
        QTest::newRow("original-schema") << QByteArray("DROP TABLE folders; DROP TABLE owner") << true;
        QTest::newRow("newer-version") << QByteArray("UPDATE owner SET version=2") << false;
        QTest::newRow("malformed-owner") << QByteArray("UPDATE owner SET profile='invalid'") << false;
        QTest::newRow("unexpected-table") << QByteArray("DROP TABLE owner; CREATE TABLE personal(text TEXT)") << false;
        QTest::newRow("incomplete-schema") << QByteArray("DROP TABLE growth; DROP TABLE owner") << false;
        QTest::newRow("foreign-database")
            << QByteArray("CREATE TABLE owner(profile TEXT PRIMARY KEY, version INTEGER NOT NULL);"
                          "INSERT INTO owner VALUES(lower(hex(zeroblob(32))),1);CREATE TABLE personal(value TEXT)")
            << false;
        QTest::newRow("damaged") << QByteArray{} << false;
        QTest::newRow("pending-journal") << QByteArray("DELETE FROM owner") << false;
    }

    void recovery_requires_a_recognized_history() {
        QFETCH(QByteArray, alteration);
        QFETCH(bool, recoverable);
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto profile = directory.filePath("settings.ini");
        const auto path = directory.filePath("storage-history.sqlite");
        QSettings settings(profile, QSettings::IniFormat);
        QVERIFY(QDir().mkdir(root));
        const auto current = measure(archive::inspect_folder(root));
        QVERIFY(current.ready());
        if (alteration.isEmpty()) {
            QVERIFY(create_file(path, 512));
        } else {
            if (!alteration.startsWith("CREATE TABLE owner"))
                QVERIFY(review(profile, current, true).saved);
            sqlite3 *db = nullptr;
            QCOMPARE(sqlite3_open(path.toUtf8().constData(), &db), SQLITE_OK);
            const auto close = qScopeGuard([&] { sqlite3_close(db); });
            foradeck::sqlite_execute(db, alteration.constData());
        }
        const bool journal = QByteArray(QTest::currentDataTag()) == "pending-journal";
        if (journal)
            QVERIFY(create_file(path + "-journal", 64));
        const auto before = archive::storage::inspect_file(path);
        QVERIFY(before.valid() && before.size > 0);
        const auto prior = latest(settings);
        QVERIFY(!prior.measured.isValid());
        QCOMPARE(prior.history_unavailable, !recoverable);
        QCOMPARE(prior.incompatible_history.valid(), recoverable);
        QVERIFY(!clear_history(profile));
        const auto attempted = review(profile, current, true);
        QVERIFY(!attempted.saved && !attempted.error.isEmpty());
        QCOMPARE(attempted.incompatible_history, prior.incompatible_history);
        QCOMPARE(attempted.history_unavailable, !recoverable);
        QCOMPARE(archive::storage::inspect_file(path), before);
        QCOMPARE(recover_history(profile, before), recoverable);
        const auto preserved = QDir(directory.path()).entryList({"storage-history.sqlite.previous-*"}, QDir::Files);
        if (recoverable) {
            QCOMPARE(preserved.size(), 1);
            const auto kept = archive::storage::inspect_file(directory.filePath(preserved.first()));
            QCOMPARE(kept.identity, before.identity);
            QCOMPARE(kept.size, before.size);
            QVERIFY(!QFileInfo::exists(path));
            QVERIFY(review(profile, current, true).saved);
        } else {
            QVERIFY(preserved.isEmpty());
            QCOMPARE(archive::storage::inspect_file(path), before);
            if (journal)
                QCOMPARE(QFileInfo(path + "-journal").size(), 64);
        }
    }

    void page_limit_rotates_old_snapshots_and_rolls_back_an_oversized_one() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto profile = directory.filePath("settings.ini");
        QSettings settings(profile, QSettings::IniFormat);
        QVERIFY(QDir().mkdir(root));
        auto current = measure(archive::inspect_folder(root));
        QVERIFY(current.ready());
        const auto save = [&](int count) {
            current.measured = current.measured.addDays(1);
            current.files.clear();
            current.allocated = count;
            for (int i = 0; i < count; ++i) {
                file row;
                row.path = root + '/' + QString(155, 'a') + QString::number(i);
                row.revision.identity = QByteArray::number(i);
                row.links = row.allocated = 1;
                current.files.append(row);
            }
            return detail::review_with_page_limit(profile, current, true, {}, 40);
        };
        for (int i = 0; i < 6; ++i) {
            const auto change = save(200);
            QVERIFY2(change.saved, qPrintable(change.error));
            QCOMPARE(latest(settings).measured, current.measured);
        }
        const auto previous = current.measured;
        const auto excessive = save(2000);
        QVERIFY(!excessive.saved && excessive.error.contains("size limit"));
        QCOMPARE(latest(settings).measured, previous);
        const auto smaller = save(1);
        QVERIFY(smaller.saved);
        QCOMPARE(smaller.previous, previous);
    }

    void history_is_bounded_across_scopes() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("first");
        const auto second = directory.filePath("second");
        const auto settings = directory.filePath("settings.ini");
        QVERIFY(QDir().mkpath(first));
        QVERIFY(QDir().mkpath(second));
        QVERIFY(create_file(first + "/one.bin", 16000));
        QVERIFY(create_file(second + "/two.bin", 16000));
        auto saved = measure(archive::inspect_folder(first));
        auto next = measure(archive::inspect_folder(second));
        QVERIFY(saved.ready() && next.ready());
        saved.measured = saved.measured.addDays(-2);
        next.measured = next.measured.addDays(-1);
        QVERIFY(review(settings, saved, true).saved);
        QVERIFY(!review(settings, next, false).previous.isValid());
        for (int i = 0; i < 32; ++i) {
            next.measured = next.measured.addSecs(1);
            QVERIFY(review(settings, next, true).saved);
        }
        saved.measured = QDateTime::currentDateTimeUtc();
        const auto result = review(settings, saved, false);
        QVERIFY(result.error.isEmpty() && !result.previous.isValid());
        QCOMPARE(latest(QSettings(settings, QSettings::IniFormat)).root, second);
    }

#ifndef Q_OS_WIN
    void an_inaccessible_folder_stays_a_gap_after_renaming_in_both_directions() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto original = root + "/before";
        const auto locked = root + "/private";
        const auto renamed = root + "/after";
        const auto settings = directory.filePath("settings.ini");
        QVERIFY(QDir().mkpath(original));
        QVERIFY(create_file(original + "/file.dat", 65536));
        const auto scope = archive::inspect_folder(root);
        auto first = measure(scope);
        first.measured = first.measured.addDays(-2);
        QVERIFY(review(settings, first, true).saved);
        QVERIFY(QDir().rename(original, locked));
        storage_survey::snapshot partial;
        {
            const auto permissions = QFile::permissions(locked);
            QVERIFY(QFile::setPermissions(locked, QFile::ExeOwner));
            const auto restore = qScopeGuard([&] { QFile::setPermissions(locked, permissions); });
            if (QFileInfo(locked).isReadable())
                QSKIP("This account bypasses directory read permissions.");
            partial = measure(scope);
            partial.measured = partial.measured.addDays(-1);
            QCOMPARE(partial.skipped, QStringList{locked});
            QCOMPARE(compare(first, partial).unchecked, 1);
            const auto hidden = review(settings, partial, true);
            QVERIFY2(hidden.saved, qPrintable(hidden.error));
            QCOMPARE(hidden.unchecked, 1);
            QVERIFY(hidden.growth.isEmpty());
        }
        QVERIFY(QDir().rename(locked, renamed));
        const auto extra = root + "/new.bin";
        QVERIFY(create_file(extra, 16384));
        const auto now = measure(scope);
        QVERIFY(now.ready());
        const auto *created = find_file(now, extra);
        QVERIFY(created);
        for (const auto &visible : {compare(partial, now), review(settings, now, false)}) {
            QVERIFY2(visible.error.isEmpty(), qPrintable(visible.error));
            QCOMPARE(visible.previous, partial.measured);
            QCOMPARE(visible.unchecked, 1);
            QCOMPARE(visible.growth.size(), 1);
            QCOMPARE(visible.growth.first().first, root);
            QCOMPARE(visible.growth.first().second, created->allocated);
        }
    }

    void inaccessible_folder_is_a_gap() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto locked = root + "/private";
        QVERIFY(QDir().mkpath(locked));
        QVERIFY(create_file(locked + "/original.bin", 64000));
        const auto scope = archive::inspect_folder(root);
        auto first = measure(scope);
        QVERIFY(first.ready());
        first.measured = first.measured.addDays(-1);
        const auto original = QFile::permissions(locked);
        QVERIFY(QFile::setPermissions(locked, QFile::ExeOwner));
        const auto restore = qScopeGuard([&] { QFile::setPermissions(locked, original); });
        if (QFileInfo(locked).isReadable())
            QSKIP("This account bypasses directory read permissions.");
        const auto partial = measure(scope);
        QVERIFY(partial.ready());
        QCOMPARE(partial.skipped, QStringList{locked});
        QVERIFY(partial.files.isEmpty());
        QCOMPARE(compare(first, partial).unchecked, 1);
    }

    void skips_cannot_look_like_removals_or_new_space() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        const auto location = root + "/private";
        const auto outside = directory.filePath("outside");
        QVERIFY(QDir().mkpath(location));
        QVERIFY(create_file(location + "/original.bin", 64000));
        const auto scope = archive::inspect_folder(root);
        auto first = measure(scope);
        QVERIFY(first.ready());
        first.measured = first.measured.addDays(-1);
        QVERIFY(QDir().rename(location, outside));
        QVERIFY(QFile::link(outside, location));
        QVERIFY(create_file(outside + "/unrelated.bin", 24000));
        const auto partial = measure(scope);
        QVERIFY(partial.ready());
        QCOMPARE(partial.skipped_count, 1);
        QCOMPARE(partial.skipped, QStringList{location});
        QVERIFY(partial.files.isEmpty());
        const auto changed = compare(first, partial);
        QCOMPARE(changed.unchecked, 1);
        QVERIFY(changed.growth.isEmpty());
        auto later = first;
        later.measured = partial.measured.addDays(1);
        const auto recovered = compare(partial, later);
        QCOMPARE(recovered.unchecked, 1);
        QVERIFY(recovered.growth.isEmpty());
    }

    void history_does_not_follow_links() {
        QTemporaryDir directory(QDir::current().filePath("space-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("survey");
        QVERIFY(QDir().mkpath(root));
        const auto source = directory.filePath("untouched");
        QVERIFY(create_file(source, 128));
        const auto before = archive::storage::inspect_file(source);
        QVERIFY(QFile::link(source, directory.filePath("storage-history.sqlite")));
        const auto current = measure(archive::inspect_folder(root));
        QVERIFY(current.ready());
        const auto settings = directory.filePath("settings.ini");
        const auto attempt = review(settings, current, true);
        QVERIFY(!attempt.saved && !attempt.error.isEmpty());
        QVERIFY(!clear_history(settings));
        QVERIFY(!recover_history(settings, before));
        QCOMPARE(archive::storage::inspect_file(source), before);
    }
#endif
};
QTEST_GUILESS_MAIN(StorageSurveyTest)
#include "storage_survey_test.moc"
