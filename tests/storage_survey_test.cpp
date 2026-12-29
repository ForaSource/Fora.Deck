#include <QFile>
#include <QProcess>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "ArchiveStorage.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"
#include "StorageSurvey.h"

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
        const auto current = measure(archive::inspect_folder(root));
        QVERIFY2(current.ready(), qPrintable(current.error));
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
            foradeck::sqlite_execute(db, "DROP TABLE folders");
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
