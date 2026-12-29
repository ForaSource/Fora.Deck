#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QLabel>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <stdexcept>

#include "appearance.h"
#include "ArchiveStorage.h"
#include "attachments.h"
#include "Database.h"
#include "DesktopService.h"
#include "PathHelpers.h"
#include "PluginPresentation.h"
#include "ProfileSettings.h"
#include "storage_cleanup.h"
#include "StorageCleanup.h"

namespace {
using namespace storage_cleanup;
bool write_file(const QString &path, const QByteArray &bytes = QByteArray(8192, 'x'), int age = 0) {
    QFile file(path);
    if (!QDir().mkpath(QFileInfo(path).path()) || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.flush())
        return false;
    file.close();
    if (!age)
        return true;
    return file.open(QIODevice::ReadWrite) &&
           file.setFileTime(QDateTime::currentDateTimeUtc().addDays(-age), QFile::FileModificationTime);
}

struct fixture {
    QTemporaryDir directory{QDir::current().filePath("storage-XXXXXX")};
    QString root = directory.filePath("measured");
    QString downloads = root + "/Downloads";
    QString installer = root + "/installer.msi";
    QString other = downloads + "/example.zip";
    QString reference = directory.filePath("reference");
    QString bin = directory.filePath("controlled-destination");
    protections rules;

    fixture() {
        if (!directory.isValid() || !QDir().mkpath(downloads) || !QDir().mkpath(reference) || !QDir().mkpath(bin))
            throw std::runtime_error("Cannot create the temporary cleanup folders");
        rules.downloads = downloads;
        rules.reference = archive::inspect_folder(reference);
    }

    storage_survey::snapshot measure() const { return storage_survey::measure(archive::inspect_folder(root)); }
    bool recycle(const item &row) const {
        if (!row.file.path.startsWith(root + '/'))
            return false;
        return QFile::rename(row.file.path, bin + '/' + QFileInfo(row.file.path).fileName());
    }
};

int index_of(const review &list, const QString &path) {
    for (int i = 0; i < list.files.size(); ++i)
        if (list.files[i].file.path == path)
            return i;
    return -1;
}
}

class StorageCleanupTest : public QObject {
    Q_OBJECT

private slots:
    void executable_names_do_not_confuse_removers_with_installers() {
        for (const auto *name : {"Setup.exe", "Fora.Deck-Setup.exe", "AppInstaller.exe", "install-x64.exe"})
            QVERIFY2(detail::installer_executable(name), name);
        for (const auto *name : {"Uninstall.exe", "Uninstall-Setup.exe", "unins000.exe", "App-Uninstaller.exe",
                                 "installed.exe", "reinstall.exe", "un-install.exe", "remove-setup.exe"})
            QVERIFY2(!detail::installer_executable(name), name);
    }

    void metadata_review_keeps_protected_files_out_and_dates_separate() {
        fixture test;
        QVERIFY(test.directory.isValid());
        const auto old = test.root + "/working-draft.txt";
        const auto unlinked = test.downloads + "/private-other/keep.zip";
        const auto favorite = test.downloads + "/favorite.zip";
        const auto workspace = test.downloads + "/workspace";
        const auto important = test.downloads + "/important";
        const auto private_folder = test.downloads + "/private";
        const auto archive_folder = test.downloads + "/reference";
        const auto paper = test.downloads + "/report.pdf";
        for (const auto &path :
             {test.installer, test.other, favorite, unlinked, paper, workspace + "/bundle.zip",
              private_folder + "/first.zip", important + "/second.zip", archive_folder + "/third.zip"})
            QVERIFY(write_file(path));
        QVERIFY(write_file(test.root + "/today.bin"));
        QVERIFY(write_file(old, "old", 190));
        for (const auto *name :
             {"family.jpeg",        "clip.MOV",           "scan.png",           "music.opus",
              "photo.dng",          "invoice.docx",       "final-revision.odt", "Договор №2.pdf",
              "Итоговый отчёт.doc", "Подписано.docx",     "счёт 452.xlsx",      "Кадровые/табель.zip",
              ".secret/hidden.msi", "AppData/cached.zip", "Windows/update.msi", "setup.exe.crdownload",
              "notes.part.zip",     "credentials.kdbx",   "application.exe",    "data.sqlite"})
            QVERIFY2(write_file(test.downloads + '/' + QString::fromUtf8(name), "private", 730), name);
        QSettings settings(test.directory.filePath("settings.ini"), QSettings::IniFormat);
        archive::save_folders(settings, {important}, archive::inspect_folder(archive_folder), {private_folder});
        settings.sync();
        test.rules.reference = archive::reference_location(settings);
        test.rules.exclusions = archive::cleanup_exclusions(settings);
        test.rules.settings_file = settings.fileName();
        test.rules.linked = {favorite, workspace};
        const auto opened = QDateTime::currentSecsSinceEpoch();
        test.rules.opened_seconds.insert(normalized_path(old), opened);
        auto measurement = test.measure();
        QVERIFY(measurement.ready());
        const auto list = inspect(measurement, test.rules);
        QVERIFY(list.ready());
        QCOMPARE(list.files.size(), 5);
        for (const auto &path : {test.installer, test.other, old, unlinked, paper})
            QVERIFY2(index_of(list, path) >= 0, qPrintable(path));
        const auto &aged = list.files[index_of(list, old)];
        QVERIFY(aged.why.old && aged.why.needs_copy && !aged.selectable());
        QCOMPARE(aged.opened_seconds, opened);
        QVERIFY(aged.file.modified < opened * 1000);
        QVERIFY(list.files[index_of(list, test.installer)].why.installer);
        QVERIFY(list.files[index_of(list, test.other)].why.download);
        QVERIFY(!list.files[index_of(list, paper)].selectable());
        QCOMPARE(prepare(list, {index_of(list, old)}, test.rules).approved.error, issue::needs_copy);
        QCOMPARE(prepare(list, {}, test.rules).approved.error, issue::no_selection);
        QVERIFY(!prepare(list, {-1}, test.rules).ready());
        QVERIFY(!prepare(list, {99999}, test.rules).ready());
        QVERIFY(QFileInfo::exists(old));
        QVERIFY(QFileInfo::exists(paper));
        auto partial = measurement;
        partial.skipped.append(test.downloads);
        ++partial.skipped_count;
        const auto restricted = inspect(partial, test.rules);
        QVERIFY(index_of(restricted, test.other) < 0);
        QVERIFY(index_of(restricted, test.installer) >= 0);
        // A forged cached size can change the review category, never authorize a move.
        auto &row = measurement.files[0];
        row.path = test.root + "/today.bin";
        row.allocated = large_bytes;
        const auto inflated = inspect(measurement, test.rules);
        const auto large = index_of(inflated, row.path);
        QVERIFY(large >= 0 && inflated.files[large].why.large);
        QVERIFY(!prepare(inflated, {large}, test.rules).ready());
    }

    void no_default_choice_and_only_selected_files_reach_a_controlled_destination() {
        fixture test;
        QVERIFY(write_file(test.installer));
        QVERIFY(write_file(test.other));
        const auto list = inspect(test.measure(), test.rules);
        QCOMPARE(list.files.size(), 2);
        int calls = 0;
        const auto move = [&](const item &row) {
            ++calls;
            return test.recycle(row);
        };
        QVERIFY(!selection{}.ready());
        QCOMPARE(detail::dispatch({}, test.rules, {}, move).error, issue::no_selection);
        QCOMPARE(calls, 0);
        const auto selected = prepare(list, {index_of(list, test.other)}, test.rules);
        QVERIFY(selected.ready());
        QCOMPARE(selected.allocated, archive::storage::inspect_space(test.other, false).allocated);
        auto wrong_size = selected;
        ++wrong_size.allocated;
        QCOMPARE(detail::dispatch(wrong_size, test.rules, {}, move).error, issue::stale);
        auto tampered = selected;
        tampered.approved.files[0].file.links = 2;
        QVERIFY(detail::dispatch(tampered, test.rules, {}, move).error != issue::none);
        QCOMPARE(detail::dispatch(selected, test.rules, {[] { return true; }, {}}, move).error, issue::cancelled);
        QCOMPARE(calls, 0);
        const auto done = detail::dispatch(selected, test.rules, {}, move);
        QCOMPARE(done.error, issue::none);
        QCOMPARE(done.moved, QStringList{test.other});
        QCOMPARE(done.moved_bytes, selected.allocated);
        QVERIFY(done.free_before && done.free_after);
        QVERIFY(*done.free_before >= 0 && *done.free_after >= 0);
        QCOMPARE(calls, 1);
        QVERIFY(QFileInfo::exists(test.installer));
        QVERIFY(QFileInfo::exists(test.bin + "/example.zip"));
        QVERIFY(!QFileInfo::exists(test.other));
        QVERIFY(detail::dispatch(selected, test.rules, {}, move).error != issue::none);
        QCOMPARE(calls, 1);
    }

    void unavailable_trash_or_a_change_mid_batch_stops_the_operation() {
        fixture test;
        QVERIFY(write_file(test.installer));
        QVERIFY(write_file(test.other));
        const auto list = inspect(test.measure(), test.rules);
        const auto selected = prepare(list, {0, 1}, test.rules);
        QVERIFY(selected.ready());
        int calls = 0;
        const auto unavailable = detail::dispatch(selected, test.rules, {}, [&](const item &) {
            ++calls;
            return false;
        });
        QCOMPARE(unavailable.error, issue::trash_unavailable);
        QVERIFY(unavailable.moved.isEmpty());
        QCOMPARE(calls, 1);
        QVERIFY(QFileInfo::exists(test.installer) && QFileInfo::exists(test.other));
        const auto &first = selected.approved.files[0].file;
        const auto &second = selected.approved.files[1].file;
        const auto interrupted = detail::dispatch(selected, test.rules, {}, [&](const item &row) {
            ++calls;
            return test.recycle(row) && write_file(second.path, "new contents");
        });
        QCOMPARE(calls, 2);
        QCOMPARE(interrupted.moved, QStringList{first.path});
        QCOMPARE(interrupted.moved_bytes, first.allocated);
        QCOMPARE(interrupted.stopped_at, second.path);
        QVERIFY(interrupted.error != issue::none);
        QVERIFY(interrupted.free_before && interrupted.free_after);
        QVERIFY(QFileInfo::exists(second.path));
        QFile surviving(second.path);
        QVERIFY(surviving.open(QIODevice::ReadOnly));
        QCOMPARE(surviving.readAll(), QByteArray("new contents"));
    }

    void protects_against_replacements_links_and_changed_scope() {
        fixture test;
        QVERIFY(write_file(test.installer));
        QVERIFY(write_file(test.other));
        auto measurement = test.measure();
        const auto list = inspect(measurement, test.rules);
        const auto both = prepare(list, {0, 1}, test.rules);
        QVERIFY(both.ready());
        auto changed = test.rules;
        changed.linked.insert(test.other);
        int calls = 0;
        const auto veto = [&](const item &) {
            ++calls;
            return false;
        };
        QCOMPARE(detail::dispatch(both, changed, {}, veto).error, issue::protections_changed);
        changed = test.rules;
        changed.exclusions.append(test.downloads);
        QCOMPARE(detail::dispatch(both, changed, {}, veto).error, issue::protections_changed);
        changed = test.rules;
        changed.opened_seconds.insert(normalized_path(test.installer), 123);
        QCOMPARE(detail::dispatch(both, changed, {}, veto).error, issue::protections_changed);
        auto foreign = both;
        foreign.approved.root.volume += "-other";
        QCOMPARE(detail::dispatch(foreign, test.rules, {}, veto).error, issue::unavailable);
        foreign = both;
        foreign.approved.root.identity += 'x';
        QCOMPARE(detail::dispatch(foreign, test.rules, {}, veto).error, issue::unavailable);
        foreign = both;
        foreign.approved.files[0].file.path = test.reference + "/other.msi";
        QVERIFY(write_file(foreign.approved.files[0].file.path));
        QCOMPARE(detail::dispatch(foreign, test.rules, {}, veto).error, issue::unsafe);
        const auto latest = both.approved.files.last().file;
        QVERIFY(QFile::rename(latest.path, test.directory.filePath("before-replacement")));
        QVERIFY(write_file(latest.path, QByteArray(latest.revision.size, 'z')));
        QFile replacement(latest.path);
        QVERIFY(replacement.open(QIODevice::ReadWrite));
        QVERIFY(replacement.setFileTime(QDateTime::fromMSecsSinceEpoch(latest.modified), QFile::FileModificationTime));
        replacement.close();
        QCOMPARE(detail::dispatch(both, test.rules, {}, veto).error, issue::stale);
        QCOMPARE(calls, 0);
        QVERIFY(QFileInfo::exists(test.installer));
        QVERIFY(QFileInfo::exists(test.other));

        const auto current = inspect(test.measure(), test.rules);
        const auto old_plan = prepare(current, {index_of(current, test.installer)}, test.rules);
        QVERIFY(old_plan.ready());
        std::error_code error;
        std::filesystem::create_hard_link(filesystem_path(test.installer),
                                          filesystem_path(test.downloads + "/link.msi"), error);
        if (!error) {
            const auto checked = inspect(test.measure(), test.rules);
            QVERIFY(index_of(checked, test.installer) < 0);
            QVERIFY(index_of(checked, test.downloads + "/link.msi") < 0);
            QVERIFY(detail::dispatch(old_plan, test.rules, {}, veto).error != issue::none);
            QCOMPARE(calls, 0);
        }
#ifdef Q_OS_LINUX
        const auto file = test.downloads + "/alias.zip";
        QVERIFY(QFile::link(test.other, file));
        auto linked = test.rules;
        linked.linked.insert(file);
        const auto checked = inspect(test.measure(), linked);
        QVERIFY(index_of(checked, file) < 0);
        QVERIFY(index_of(checked, test.other) < 0);
#endif
    }

    void a_copy_on_the_same_disk_never_authorizes_document_cleanup() {
        fixture test;
        const auto source = test.downloads + "/report.pdf";
        const auto peer = test.reference + "/renamed.pdf";
        QVERIFY(write_file(source, "same content", 190));
        QVERIFY(write_file(peer, "same content"));
        const auto list = inspect(test.measure(), test.rules);
        QCOMPARE(list.files.size(), 1);
        QVERIFY(!list.files[0].selectable());
        QCOMPARE(verify_copy(list, 0, source, test.rules).error, issue::outside_archive);
        const auto checked = verify_copy(list, 0, peer, test.rules);
        QVERIFY(!checked.verified());
        QCOMPARE(checked.error, issue::unconfirmed_drives);
        auto forged = list;
        forged.files[0].archived = {peer, archive::storage::inspect_file(peer)};
        QCOMPARE(prepare(forged, {0}, test.rules).approved.error, issue::unconfirmed_drives);
        QVERIFY(write_file(peer, "rewritten"));
        QCOMPARE(prepare(forged, {0}, test.rules).approved.error, issue::stale);
        QVERIFY(QFileInfo::exists(source));
    }

    void a_nested_archive_requires_a_skipped_mount_and_an_independent_drive() {
        review list;
        list.root = {"/", "main", "root"};
        list.rules.reference = {"/run/media/test/disk/saved", "external", "archive"};
        const auto mount = QStringLiteral("/run/media/test/disk");
        item row;
        row.file.path = "/home/test/downloads/report.pdf";
        row.archived.path = list.rules.reference.path + "/report.pdf";
        const auto location = [&](archive::placement drives) {
            return detail::copy_location(list, row, mount, mount, drives);
        };
        QCOMPARE(location(archive::placement::different_drives), issue::outside_archive);
        list.excluded_mounts = {"/run"};
        QCOMPARE(location(archive::placement::different_drives), issue::none);
        QCOMPARE(location(archive::placement::same_drive), issue::unconfirmed_drives);
        QCOMPARE(location(archive::placement::unknown), issue::unconfirmed_drives);
        list.excluded_mounts = {mount};
        QCOMPARE(location(archive::placement::different_drives), issue::none);
        QCOMPARE(detail::copy_location(list, row, mount, mount + "/other", archive::placement::different_drives),
                 issue::outside_archive);
        QVERIFY(!archive::storage::separate(list.root, list.rules.reference));
        row.file.path = list.rules.reference.path + "/another.pdf";
        QCOMPARE(location(archive::placement::different_drives), issue::outside_archive);
    }

    void limited_survey_cannot_authorize_a_move() {
        fixture test;
        QVERIFY(write_file(test.installer));
        auto partial = test.measure();
        QVERIFY(partial.ready());
        partial.limited = true;
        const auto list = inspect(partial, test.rules);
        QVERIFY(list.files.isEmpty());
        QVERIFY(!prepare(list, {0}, test.rules).ready());
        QVERIFY(QFileInfo::exists(test.installer));
    }

    void documents_and_projects_in_downloads_need_an_independent_copy() {
        fixture test;
        const QStringList extensions{"markdown", "epub", "mobi", "xlsb", "odg", "pptm", "xlsm", "blend"};
        for (const auto &extension : extensions)
            QVERIFY(write_file(test.downloads + "/details." + extension));
        QVERIFY(write_file(test.downloads + "/misleading\u2028name.zip"));
        QVERIFY(write_file(test.downloads + "/misleading\u2029name.zip"));
        const auto list = inspect(test.measure(), test.rules);
        QVERIFY(list.ready());
        QCOMPARE(list.files.size(), extensions.size());
        for (int i = 0; i < list.files.size(); ++i) {
            const auto &row = list.files.at(i);
            QVERIFY(row.why.download && row.why.needs_copy && !row.selectable());
            QCOMPARE(prepare(list, {i}, test.rules).approved.error, issue::needs_copy);
        }
    }

#ifdef Q_OS_LINUX
    void isolated_linux_trash() {
        const auto isolated = qEnvironmentVariable("FORADECK_TEST_TRASH_HOME");
        if (isolated.isEmpty()) {
            // Qt can cache standard paths before the test starts. Set them in a dedicated
            // child process, never in the test runner or in the user's desktop session.
            QTemporaryDir home(QDir::current().filePath("controlled-trash-XXXXXX"));
            QVERIFY(home.isValid());
            const auto data = home.filePath(".local/share");
            QVERIFY(QDir().mkpath(data + "/Trash/files"));
            QVERIFY(QDir().mkpath(data + "/Trash/info"));
            for (const auto &name : {"/Trash", "/Trash/files", "/Trash/info"})
                QVERIFY(QFile::setPermissions(data + name, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert("HOME", home.path());
            environment.insert("XDG_DATA_HOME", data);
            environment.insert("XDG_CONFIG_HOME", home.filePath(".config"));
            environment.insert("XDG_CACHE_HOME", home.filePath(".cache"));
            environment.insert("XDG_RUNTIME_DIR", home.path());
            environment.insert("QT_QPA_PLATFORM", "offscreen");
            environment.insert("FORADECK_TEST_TRASH_HOME", home.path());
            QProcess child;
            child.setWorkingDirectory(home.path());
            child.setProcessEnvironment(environment);
            child.setProcessChannelMode(QProcess::MergedChannels);
            child.start(QCoreApplication::applicationFilePath(), {"isolated_linux_trash"});
            QVERIFY(child.waitForFinished(15000));
            const auto output = child.readAll();
            QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
            QCOMPARE(QDir(data + "/Trash/files").entryList(QDir::Files).size(), 1);
            QCOMPARE(QDir(data + "/Trash/info").entryList(QDir::Files).size(), 1);
            return;
        }

        QCOMPARE(QDir::homePath(), isolated);
        QCOMPARE(QDir::currentPath(), isolated);
        QVERIFY(QFileInfo(isolated).fileName().startsWith("controlled-trash-"));
        const auto data = isolated + "/.local/share";
        QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation), data);
        const auto trash = data + "/Trash/files";
        QCOMPARE(QFileInfo(trash).canonicalFilePath(), trash);
        QVERIFY(QDir(trash).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
        fixture test;
        QVERIFY(test.directory.isValid());
        QVERIFY(test.root.startsWith(isolated + '/'));
        QVERIFY(write_file(test.other, "approved temporary contents"));
        QVERIFY(write_file(test.installer, "leave this fixture in place"));
        const auto device = archive::storage::inspect_space(trash, true).device;
        QVERIFY(!device.isEmpty());
        QCOMPARE(archive::storage::inspect_space(test.other, false).device, device);
        const auto list = inspect(test.measure(), test.rules);
        const auto selected = prepare(list, {index_of(list, test.other)}, test.rules);
        QVERIFY(selected.ready());
        const auto outcome = move_to_trash(selected, test.rules);
        QCOMPARE(outcome.error, issue::none);
        QCOMPARE(outcome.moved, QStringList{test.other});
        QVERIFY(!QFileInfo::exists(test.other));
        QVERIFY(QFileInfo::exists(test.installer));
        QFile moved(trash + "/example.zip");
        QVERIFY(moved.open(QIODevice::ReadOnly));
        QCOMPARE(moved.readAll(), "approved temporary contents");
        QFile metadata(data + "/Trash/info/example.zip.trashinfo");
        QVERIFY(metadata.open(QIODevice::ReadOnly));
        QVERIFY(metadata.readAll().contains("Path="));
    }

    void a_reported_destination_must_be_the_approved_object() {
        fixture test;
        QVERIFY(write_file(test.other));
        const auto list = inspect(test.measure(), test.rules);
        QCOMPARE(list.files.size(), 1);
        const auto selected = prepare(list, {0}, test.rules);
        QVERIFY(selected.ready());
        const auto destination = test.bin + "/example.zip";
        const auto unrelated = test.bin + "/other.zip";
        QVERIFY(write_file(unrelated));
        const auto &entry = selected.approved.files.at(0);
        QVERIFY(!detail::confirmed_destination(entry, {}));
        QVERIFY(!detail::confirmed_destination(entry, destination));
        QVERIFY(!detail::confirmed_destination(entry, unrelated));
        const auto result = detail::dispatch(selected, test.rules, {}, [&](const item &row) {
            return test.recycle(row) && detail::confirmed_destination(row, destination);
        });
        QCOMPARE(result.error, issue::none);
        QCOMPARE(result.moved, QStringList{test.other});
        QVERIFY(QFile::rename(destination, destination + ".original"));
        QVERIFY(QFile::rename(unrelated, destination));
        QVERIFY(!detail::confirmed_destination(entry, destination));
    }

    void a_retargeted_favorite_stops_a_batch() {
        fixture test;
        QVERIFY(write_file(test.other));
        QVERIFY(write_file(test.installer));
        const auto unrelated = test.directory.filePath("elsewhere");
        const auto alias = test.directory.filePath("favorite");
        QVERIFY(write_file(unrelated));
        QVERIFY(QFile::link(unrelated, alias));
        test.rules.linked.insert(alias);
        const auto list = inspect(test.measure(), test.rules);
        const auto selected = prepare(list, {0, 1}, test.rules);
        QVERIFY(selected.ready());
        const auto first = selected.approved.files.at(0).file.path;
        const auto second = selected.approved.files.at(1).file.path;
        bool replaced = false;
        int calls = 0;
        const auto result = detail::dispatch(selected, test.rules,
                                             {{},
                                              [&](const QString &next, qint64) {
                                                  if (next == second)
                                                      replaced = QFile::remove(alias) && QFile::link(second, alias);
                                              }},
                                             [&](const item &row) {
                                                 ++calls;
                                                 return test.recycle(row);
                                             });
        QVERIFY(replaced);
        QCOMPARE(result.moved, QStringList{first});
        QCOMPARE(result.stopped_at, second);
        QCOMPARE(calls, 1);
        QVERIFY(result.error != issue::none);
        QVERIFY(QFileInfo::exists(second) && QFileInfo::exists(alias));
    }

    void unstable_directory_after_many_skips_is_still_protected() {
        fixture test;
        QVERIFY(write_file(test.installer));
        for (int i = 0; i < 260; ++i)
            QVERIFY(QFile::link(test.installer, test.root + "/alias-" + QString::number(i)));
        const auto scope = archive::inspect_folder(test.root);
        const auto stable = storage_survey::measure(scope);
        QVERIFY(stable.ready() && stable.skipped_count > stable.skipped.size());
        const auto usable = inspect(stable, test.rules);
        QVERIFY(index_of(usable, test.installer) >= 0);
        bool changed = false;
        const auto partial = storage_survey::measure(scope, {{}, [&](const QString &path, qint64) {
                                                                 if (!changed && path == test.root)
                                                                     changed = write_file(test.root + "/appeared.txt");
                                                             }});
        QVERIFY(changed && partial.ready() && partial.skipped_count > partial.skipped.size());
        const auto restricted = inspect(partial, test.rules);
        QVERIFY(index_of(restricted, test.installer) < 0);
        QVERIFY(QFileInfo::exists(test.installer));
    }
#endif

    void changed_settings_cannot_reuse_an_old_confirmation() {
        fixture test;
        QVERIFY(write_file(test.installer));
        QSettings settings(test.directory.filePath("settings.ini"), QSettings::IniFormat);
        archive::save_folders(settings, {}, test.rules.reference, {});
        settings.sync();
        test.rules.exclusions = archive::cleanup_exclusions(settings);
        test.rules.settings_file = settings.fileName();
        const auto list = inspect(test.measure(), test.rules);
        const auto plan = prepare(list, {0}, test.rules);
        QVERIFY(plan.ready());
        archive::save_folders(settings, {test.root}, test.rules.reference, {});
        settings.sync();
        bool moved = false;
        const auto deny_move = [&](const item &) {
            moved = true;
            return false;
        };
        const auto outcome = detail::dispatch(plan, test.rules, {}, deny_move);
        QCOMPARE(outcome.error, issue::protections_changed);
        QVERIFY(!moved);
        QVERIFY(QFileInfo::exists(test.installer));
        archive::save_folders(settings, {}, test.rules.reference, {});
        settings.setValue("files/metadata", QVariantMap{{test.installer, QVariantMap{{"favorite", true}}}});
        settings.sync();
        QCOMPARE(detail::dispatch(plan, test.rules, {}, deny_move).error, issue::protections_changed);
        QVERIFY(!moved);
        QVERIFY(!prepare(list, {0}, test.rules).ready());
    }

    void protected_directory_keeps_its_identity_data() {
        QTest::addColumn<QString>("role");
        QTest::addColumn<bool>("new_boot");
        QTest::newRow("reference archive") << QString("reference") << false;
        QTest::newRow("important folder") << QString("important") << false;
        QTest::newRow("cleanup exclusion") << QString("excluded") << false;
#ifdef Q_OS_LINUX
        QTest::newRow("reference after reboot") << QString("reference") << true;
        QTest::newRow("important after reboot") << QString("important") << true;
        QTest::newRow("excluded after reboot") << QString("excluded") << true;
#endif
    }

    void protected_directory_keeps_its_identity() {
        QFETCH(QString, role);
        QFETCH(bool, new_boot);
        fixture test;
        const auto initial = test.root + "/photos";
        const auto renamed = test.root + "/stock";
        const auto content = QStringLiteral("/data/driver.deb");
        QVERIFY(write_file(test.installer));
        QVERIFY(write_file(initial + content));
        const auto original = archive::inspect_folder(initial);
        QVERIFY(original.valid());
        QSettings settings(test.directory.filePath("settings.ini"), QSettings::IniFormat);
        const auto save = [&](const archive::folder &folder) {
            archive::save_folders(settings, role == "important" ? QStringList{folder.path} : QStringList{},
                                  role == "reference" ? folder : archive::folder{},
                                  role == "excluded" ? QStringList{folder.path} : QStringList{});
            settings.sync();
            test.rules.reference = archive::reference_location(settings);
            test.rules.exclusions = archive::cleanup_exclusions(settings);
            test.rules.settings_file = settings.fileName();
        };
        save(original);
        QVERIFY(!profile_settings::read(settings.fileName()).contains("archive/cleanupLocations"));
        const auto rows = inspect(test.measure(), test.rules);
        QVERIFY(rows.ready());
        QCOMPARE(rows.files.size(), 1);
        QCOMPARE(rows.files.constFirst().file.path, test.installer);
        auto confirmed = prepare(rows, {0}, test.rules);
        QVERIFY(confirmed.ready());
        QVERIFY(QDir().rename(initial, renamed));
        if (new_boot) {
            // Simulate the old profile even on a CI filesystem with an exposed UUID.
            auto previous = original;
            previous.volume = "session:previous-boot:646576:1234:";
            auto current = previous;
            current.volume = "session:current-boot:646576:1234:";
            QVERIFY(!detail::different_volume(previous, current));
            if (role == "reference") {
                save(previous);
            } else {
                const auto key = normalized_path(initial);
                auto locations = settings.value("archive/cleanupLocations").toMap();
                auto binding = locations.value(key).toMap();
                binding.insert("volume", previous.volume);
                locations.insert(key, binding);
                settings.setValue("archive/cleanupLocations", locations);
                settings.sync();
            }
            // Even a selection built with this stale binding must be rejected before the first move.
            confirmed.approved.rules = test.rules;
            confirmed.approved.exclusion_ids.clear();
        }
        int calls = 0;
        const auto stop = [&](const item &) {
            ++calls;
            return false;
        };
        QCOMPARE(detail::dispatch(confirmed, test.rules, {}, stop).error, issue::protected_location);
        QCOMPARE(calls, 0);
        const auto moved = archive::inspect_folder(renamed);
        QCOMPARE(moved.identity, original.identity);
        for (const auto &root : {test.root, renamed, renamed + "/data"}) {
            const auto checked = inspect(storage_survey::measure(archive::inspect_folder(root)), test.rules);
            QCOMPARE(checked.error, issue::protected_location);
            QVERIFY(checked.files.isEmpty());
        }
        QVERIFY(QDir().mkpath(initial));
        // Saving an unrelated setting must not authorize the replacement at the old path.
        save(original);
        QCOMPARE(inspect(test.measure(), test.rules).error, issue::protected_location);
        save(moved);
        const auto recovered = inspect(test.measure(), test.rules);
        QVERIFY(recovered.ready());
        QCOMPARE(recovered.files.size(), 1);
        QCOMPARE(recovered.files.constFirst().file.path, test.installer);
        QVERIFY(QFileInfo::exists(renamed + content));
    }

    void path_only_exclusions_and_unknown_or_unrelated_drives() {
        fixture test;
        QVERIFY(write_file(test.installer));
        const auto original = test.root + "/private";
        const auto renamed = test.root + "/stored";
        QVERIFY(write_file(original + "/driver.deb"));
        QSettings settings(test.directory.filePath("settings.ini"), QSettings::IniFormat);
        // An older profile had just the configured path.
        settings.setValue("archive/important", QStringList{original});
        settings.sync();
        test.rules.reference = {};
        test.rules.settings_file = settings.fileName();
        test.rules.exclusions = archive::cleanup_exclusions(settings);
        const auto list = inspect(test.measure(), test.rules);
        QVERIFY(list.ready());
        QCOMPARE(list.files.size(), 1);
        const auto plan = prepare(list, {0}, test.rules);
        QVERIFY(plan.ready());
        QVERIFY(QDir().rename(original, renamed));
        QCOMPARE(inspect(test.measure(), test.rules).error, issue::protected_location);
        QVERIFY(QDir().mkpath(original));
        int calls = 0;
        const auto stopped = detail::dispatch(plan, test.rules, {}, [&](const item &) {
            ++calls;
            return false;
        });
        QCOMPARE(stopped.error, issue::protected_location);
        QCOMPARE(calls, 0);
        // A known offline archive on a different volume cannot have been renamed within this one.
        auto other = archive::inspect_folder(test.reference);
        QVERIFY(other.valid());
#ifdef Q_OS_LINUX
        other.volume = other.volume.startsWith("session:")
                           ? other.volume.section(':', 0, 1) + ":646966666572656e74:abcd:"
                           : QStringLiteral("uuid:00000000-0000-0000-0000-000000000001:");
#else
        other.volume += "-other";
#endif
        QVERIFY(detail::different_volume(other, list.root));
        QVERIFY(QDir().rmdir(test.reference));
        archive::save_folders(settings, {renamed}, other, {});
        settings.sync();
        test.rules.reference = other;
        test.rules.exclusions = archive::cleanup_exclusions(settings);
        const auto usable = inspect(test.measure(), test.rules);
        QVERIFY(usable.ready());
        QCOMPARE(usable.files.size(), 1);
        QVERIFY(prepare(usable, {0}, test.rules).ready());
    }

    void an_exclusion_moved_during_a_batch_stops_the_next_item() {
        fixture test;
        const auto private_path = test.root + "/private";
        const auto relocated = test.root + "/relocated";
        QVERIFY(write_file(test.installer));
        QVERIFY(write_file(test.other));
        QVERIFY(write_file(private_path + "/file.msi"));
        QSettings settings(test.directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("files/exclusions", QStringList{private_path});
        settings.sync();
        test.rules.reference = {};
        test.rules.exclusions = {private_path};
        test.rules.settings_file = settings.fileName();
        const auto rows = inspect(test.measure(), test.rules);
        QCOMPARE(rows.files.size(), 2);
        const auto confirmed = prepare(rows, {0, 1}, test.rules);
        QVERIFY(confirmed.ready());
        int calls = 0;
        const auto result = detail::dispatch(confirmed, test.rules, {}, [&](const item &row) {
            ++calls;
            return test.recycle(row) && QDir().rename(private_path, relocated) && QDir().mkpath(private_path);
        });
        QCOMPARE(calls, 1);
        QCOMPARE(result.error, issue::protected_location);
        QCOMPARE(result.moved, QStringList{rows.files.constFirst().file.path});
        QCOMPARE(result.moved_bytes, rows.files.constFirst().file.allocated);
        QVERIFY(QFileInfo::exists(rows.files.constLast().file.path));
        QVERIFY(QFileInfo::exists(relocated + "/file.msi"));
    }

#ifdef Q_OS_LINUX
    void only_a_user_media_mount_can_host_an_archive_under_run() {
        const auto mount = QStringLiteral("/run/media/alex/Photos 2026");
        const auto folder = mount + "/Family";
        QVERIFY(detail::user_media_root("alex", mount, mount, {}));
        QVERIFY(detail::user_media_root("alex", mount, folder, "/"));
        QVERIFY(!detail::user_media_root("alex", mount, folder, "/etc"));
        QVERIFY(!detail::user_media_root("other", mount, folder, {}));
        QVERIFY(!detail::user_media_root("alex", mount, mount + "-other", {}));
        QVERIFY(!detail::user_media_root("alex", mount, folder + "/../../other", {}));
        for (const auto &invalid : {"/", "/run", "/run/user/1000", "/run/media", "/run/media/alex",
                                    "/run/media/alex/.hidden", "/run/media/alex/outer/inner", "/run/media/alex/.."})
            QVERIFY(!detail::user_media_root("alex", invalid, QString::fromLatin1(invalid) + "/archive", {}));
    }

    void inaccessible_ancestors_stop_a_previous_selection() {
        fixture test;
        const auto middle = test.root + "/sub";
        const auto parent = middle + "/nested";
        const auto installer = parent + "/driver.msi";
        QVERIFY(write_file(installer));
        const auto snapshot = test.measure();
        const auto list = inspect(snapshot, test.rules);
        const auto plan = prepare(list, {0}, test.rules);
        QVERIFY(plan.ready());
        for (const auto &directory : {test.root, middle, parent}) {
            const auto permissions = QFile::permissions(directory);
            QVERIFY(QFile::setPermissions(directory, QFile::WriteOwner | QFile::ExeOwner));
            const auto reset = qScopeGuard([&] { QFile::setPermissions(directory, permissions); });
            if (QFileInfo(directory).isReadable())
                QSKIP("This account bypasses directory read restrictions");
            QVERIFY(QFileInfo(installer).isReadable());
            QVERIFY(QFileInfo(parent).isWritable());
            QVERIFY(test.measure().files.isEmpty());
            QVERIFY(inspect(snapshot, test.rules).files.isEmpty());
            QVERIFY(!prepare(list, {0}, test.rules).ready());
            int calls = 0;
            const auto result = detail::dispatch(plan, test.rules, {}, [&](const item &) {
                ++calls;
                return false;
            });
            QCOMPARE(calls, 0);
            QVERIFY(result.moved.isEmpty());
            QVERIFY(result.error != issue::none);
            QVERIFY(QFileInfo::exists(installer));
        }
        QVERIFY(prepare(list, {0}, test.rules).ready());
        // Access can be revoked after the whole batch has passed preflight.
        const auto permissions = QFile::permissions(middle);
        const auto reset = qScopeGuard([&] { QFile::setPermissions(middle, permissions); });
        bool revoked = false;
        const archive::control revoke{{}, [&](const QString &, qint64) {
                                          revoked = QFile::setPermissions(middle, QFile::WriteOwner | QFile::ExeOwner);
                                      }};
        int calls = 0;
        const auto result = detail::dispatch(plan, test.rules, revoke, [&](const item &) {
            ++calls;
            return false;
        });
        QVERIFY(revoked);
        QCOMPARE(calls, 0);
        QVERIFY(result.moved.isEmpty());
        QVERIFY(result.error != issue::none);
        QVERIFY(QFileInfo::exists(installer));
    }
#endif

    void rejected_review_discards_the_selection() {
        fixture test;
        QVERIFY(write_file(test.installer));
        const auto profile = test.directory.filePath("profile");
        QVERIFY(QDir().mkpath(profile));
        DesktopService service(nullptr, profile, profile + "/library.db");
        QTRY_VERIFY(service.is_ready());
        QMainWindow window;
        window.show();
        show_storage_cleanup(service, test.measure(), &window);
        auto *dialog = window.findChild<QDialog *>("storage_cleanup_review");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableView *>("cleanup_files");
        auto *approve = dialog->findChild<QPushButton *>("cleanup_review_selection");
        auto *summary = dialog->findChild<QLabel *>("cleanup_summary");
        QVERIFY(table && approve && summary);
        auto *model = table->model();
        QTRY_COMPARE(model->rowCount(), 1);
        const auto first = model->index(0, 0);
        table->setCurrentIndex(first);
        const auto unchecked = summary->text();
        QVERIFY(model->setData(first, Qt::Checked, Qt::CheckStateRole));
        QVERIFY(approve->isEnabled());
        QVERIFY(unchecked != summary->text());
        QVERIFY(write_file(test.installer, "different contents"));
        approve->click();
        QTRY_VERIFY(table->isEnabled());
        QVERIFY(!dialog->findChild<QDialog *>("storage_cleanup_confirmation"));
        QVERIFY(!approve->isEnabled());
        QCOMPARE(first.data(Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
        QCOMPARE(summary->text(), unchecked);
        QVERIFY(QFileInfo::exists(test.installer));
        dialog->reject();
    }

    void review_dialog_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("light") << "light";
        QTest::newRow("dark") << "dark";
    }

    void review_dialog() {
        QFETCH(QString, theme);
        fixture test;
        const auto protected_file = test.root + "/work.msi";
        const auto important = test.root + "/important";
        const auto favorite = test.root + "/favorite.msi";
        const auto attached = test.root + "/notes.txt";
        const auto old = test.root + "/draft.txt";
        for (const auto &path : {test.installer, protected_file, important + "/example.msi", favorite, attached, old})
            QVERIFY(write_file(path, "example", 200));
        const auto profile = test.directory.filePath("profile");
        QVERIFY(QDir().mkpath(profile));
        const auto database_path = profile + "/library.db";
        {
            Database database(database_path);
            workspace_record workspace;
            workspace.name = "Work";
            workspace_item file;
            file.kind = workspace_item_kind::file;
            file.target = protected_file;
            workspace.items.append(file);
            QVERIFY(database.save_workspace(workspace) > 0);
        }
        DesktopService service(nullptr, profile, database_path);
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/theme", theme);
        appearance::apply(service.settings);
        archive::save_folders(service.settings, {important}, test.rules.reference, {});
        service.settings.sync();
        service.files->update_metadata(favorite, {}, true);
        QVERIFY(service.attachments->add(attached));
        PluginPresentation presentation;
        QMainWindow window;
        presentation.set_main_window(&window);
        window.resize(980, 720);
        window.show();
        bool refreshed = false;
        show_storage_cleanup(service, test.measure(), &window, [&] { refreshed = true; });
        auto *dialog = window.findChild<QDialog *>("storage_cleanup_review");
        QVERIFY(dialog && dialog->isVisible());
        const auto style = dialog->styleSheet();
        const QJsonObject palette{{"background", "#ffc0a0"},
                                  {"surface", "#ffc0a0"},
                                  {"text", "#000000"},
                                  {"accent", "#000000"},
                                  {"accentText", "#ffffff"}};
        const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
        const QJsonObject theme_data{{"surfaces", surfaces}, {"palette", palette}};
        QVERIFY(presentation.publish("test", "ui.themes.publish", {{"theme", theme_data}}).contains("result"));
        presentation.choose_theme("test");
        QTRY_VERIFY(dialog->styleSheet() != style);
        presentation.remove("test");
        QTRY_COMPARE(dialog->styleSheet(), style);
        auto *table = dialog->findChild<QTableView *>("cleanup_files");
        auto *category = dialog->findChild<QComboBox *>("cleanup_category");
        auto *approve = dialog->findChild<QPushButton *>("cleanup_review_selection");
        auto *summary = dialog->findChild<QLabel *>("cleanup_summary");
        QVERIFY(table && category && approve && summary);
        auto *model = table->model();
        QTRY_COMPARE(model->rowCount(), 2);
        QVERIFY(!approve->isEnabled());
        const auto first = model->index(0, 0);
        const auto second = model->index(1, 0);
        const auto paper = first.data().toString() == "draft.txt" ? first : second;
        const auto setup = paper == first ? second : first;
        QCOMPARE(paper.data().toString(), QString("draft.txt"));
        QCOMPARE(setup.data().toString(), QString("installer.msi"));
        QVERIFY(!model->setData(paper, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(setup.data(Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
        table->setCurrentIndex(setup);
        table->setFocus();
        QTRY_VERIFY(table->hasFocus());
        QTest::keyClick(table, Qt::Key_Space);
        QVERIFY(approve->isEnabled());
        QTest::keyClick(table, Qt::Key_Tab);
        QTRY_VERIFY(!table->hasFocus());
        QVERIFY(dialog->focusWidget() && dialog->focusWidget()->isVisible());
        category->setCurrentIndex(2);
        QCOMPARE(model->rowCount(), 1);
        QVERIFY(!approve->isEnabled());
        QVERIFY(model->setData(model->index(0, 0), Qt::Checked, Qt::CheckStateRole));
        approve->click();
        QTRY_VERIFY(dialog->findChild<QDialog *>("storage_cleanup_confirmation"));
        QPointer<QDialog> prompt(dialog->findChild<QDialog *>("storage_cleanup_confirmation"));
        QVERIFY(prompt->property("foradeckPluginProtected").toBool());
        auto *description = prompt->findChild<QPlainTextEdit *>("cleanup_confirmation_files");
        QVERIFY(description && description->isReadOnly());
        QVERIFY(description->toPlainText().contains(QDir::toNativeSeparators(test.installer)));
        QVERIFY(!description->toPlainText().contains(QDir::toNativeSeparators(old)));
        auto *buttons = prompt->findChild<QDialogButtonBox *>();
        QVERIFY(buttons && buttons->button(QDialogButtonBox::Cancel)->isDefault());
        prompt->resize(prompt->minimumSize());
        auto *note = prompt->findChild<QLabel *>("cleanup_confirmation_note");
        QVERIFY(note);
        QVERIFY(note->text().contains("0 bytes freed now"));
        QVERIFY(note->text().contains("Emptying Trash later"));
        QVERIFY(!note->text().contains("%2"));
        QTRY_VERIFY(note->height() >= note->heightForWidth(note->width()));
        QVERIFY(description->viewport()->height() >= description->fontMetrics().lineSpacing());
        QVERIFY(prompt->rect().contains(buttons->geometry()));
        const auto captures = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
        if (!captures.isEmpty())
            QVERIFY(prompt->grab().save(QDir(captures).filePath("cleanup-confirmation-" + theme + ".png")));
        QTest::keyClick(prompt, Qt::Key_Escape);
        QTRY_VERIFY(!prompt);
        QVERIFY(QFileInfo::exists(test.installer));
        QVERIFY(!refreshed);
        approve->click();
        QTRY_VERIFY(dialog->findChild<QDialog *>("storage_cleanup_confirmation"));
        prompt = dialog->findChild<QDialog *>("storage_cleanup_confirmation");
        service.files->update_metadata(test.installer, {}, true);
        QTRY_VERIFY(!prompt);
        QVERIFY(!approve->isEnabled());
        QCOMPARE(model->index(0, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
        QVERIFY(summary->text().isEmpty());
        dialog->reject();
    }
};

QTEST_MAIN(StorageCleanupTest)
#include "storage_cleanup_test.moc"
