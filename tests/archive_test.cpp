#include <filesystem>
#include <limits>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <stdexcept>

#include "Archive.h"
#include "ArchiveStorage.h"
#include "Database.h"
#include "PathHelpers.h"
#include "ProfileSettings.h"

namespace {
using namespace archive;

bool write(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) &&
           file.write(bytes) == bytes.size() && file.flush();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct folders {
    QTemporaryDir root{QDir::current().filePath("archive-test-XXXXXX")};
    const QString source = root.filePath("Originals");
    const QString target = root.filePath("Archive");

    folders() {
        if (!root.isValid() || !QDir().mkpath(source) || !QDir().mkpath(target))
            throw std::runtime_error("Cannot create the temporary archive folders");
    }

    report check(bool pictures = true, const control &job = {}) const {
        return compare(inspect_folder(source), inspect_folder(target), pictures, job);
    }
};

QSet<int> missing(const report &result) {
    QSet<int> selected;
    for (int i = 0; i < result.entries.size(); ++i)
        if (result.entries.at(i).state == status::missing)
            selected.insert(i);
    return selected;
}

QImage photograph(int number) {
    QImage image(192, 144, QImage::Format_RGB32);
    for (int cell = 0; cell < 16; ++cell) {
        const auto code = QCryptographicHash::hash(QByteArray::number(number * 100 + cell), QCryptographicHash::Sha256);
        for (int y = 0; y < 36; ++y) {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(cell / 4 * 36 + y));
            std::fill_n(line + cell % 4 * 48, 48, qRgb(code[0], code[1], code[2]));
        }
    }
    return image;
}
}

class ArchiveTest final : public QObject {
    Q_OBJECT
private slots:
    void explicit_scope_and_protection() {
        folders tree;
        QVERIFY(tree.root.isValid());
        const auto reference = inspect_folder(tree.target);
        QVERIFY(reference.valid());
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        settings.setValue("content/enabled", false);
        settings.setValue("monitor/history", false);
        const auto excluded = tree.root.filePath("exclude");
        save_folders(settings, {tree.source}, reference, {excluded, tree.source});
        settings.sync();
        QCOMPARE(important_folders(settings), QStringList{tree.source});
        QCOMPARE(reference_location(settings), reference);
        QCOMPARE(cleanup_exclusions(settings).size(), 3);
        QVERIFY(cleanup_exclusions(settings).contains(excluded));
        QVERIFY(cleanup_exclusions(settings).contains(tree.source));
        QVERIFY(cleanup_exclusions(settings).contains(tree.target));
        QVERIFY(!settings.value("content/enabled").toBool());
        QVERIFY(!settings.value("monitor/history").toBool());
        const auto portable = profile_settings::read(settings.fileName());
        for (const auto &key : portable.keys())
            QVERIFY(!key.startsWith("archive/"));
        save_folders(settings, {}, {}, {});
        QVERIFY(cleanup_exclusions(settings).isEmpty());
        QVERIFY(!reference_location(settings).valid());
    }

    void rejected_archive_change_preserves_prior_check_history() {
        folders tree;
        const auto source = inspect_folder(tree.source);
        const auto reference = inspect_folder(tree.target);
        const auto excluded = tree.root.filePath("private");
        QVERIFY(write(tree.source + "/a", "original"));
        QVERIFY(write(tree.target + "/b", "original"));
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        QCOMPARE(storage::save_protection(settings, {tree.source}, reference, {excluded}, false),
                 storage::save_result::saved);
        const auto report = compare(source, reference, false, {}, last_check(settings, tree.source));
        QVERIFY(report.ready());
        remember_check(settings, report);
        const auto before = last_check(settings, tree.source);
        QCOMPARE(before.verified, 1);
        auto offline = reference;
        offline.path = tree.root.filePath("offline");
        QCOMPARE(storage::save_protection(settings, {}, offline, {}, true), storage::save_result::unavailable);
        QCOMPARE(reference_location(settings), reference);
        QCOMPARE(important_folders(settings), QStringList{tree.source});
        QVERIFY(cleanup_exclusions(settings).contains(excluded));
        QCOMPARE(last_check(settings, tree.source).records, before.records);
        settings.setProperty("profile_locked", true);
        QCOMPARE(storage::save_protection(settings, {}, {}, {}, false), storage::save_result::failed);
        QCOMPARE(reference_location(settings), reference);
        QCOMPARE(last_check(settings, tree.source).records, before.records);
    }

    void settings_write_failure_keeps_active_exclusions() {
        folders tree;
        const auto reference = inspect_folder(tree.target);
        const auto excluded = tree.root.filePath("protected");
        const auto path = tree.root.filePath("profile.ini");
        QSettings settings(path, QSettings::IniFormat);
        QCOMPARE(storage::save_protection(settings, {tree.source}, reference, {excluded}, false),
                 storage::save_result::saved);
        const auto before = cleanup_exclusions(settings);
        // A directory in place of the INI makes the next atomic save fail even when running as root.
        QVERIFY(QFile::rename(path, path + ".before"));
        QVERIFY(QDir().mkdir(path));
        QCOMPARE(storage::save_protection(settings, {}, {}, {}, false), storage::save_result::failed);
        QCOMPARE(reference_location(settings), reference);
        QCOMPARE(cleanup_exclusions(settings), before);
    }

    void reused_directory_id_cannot_confirm_or_receive_files() {
        folders tree;
        const auto source = inspect_folder(tree.source);
        const auto target = inspect_folder(tree.target);
        const auto original = tree.source + "/draft.txt";
        QVERIFY(write(original, "original"));
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        save_folders(settings, {tree.source}, target, {});
        settings.sync();
        const auto plan = plan_backup(source, target);
        QVERIFY(plan.ready());
        QTest::qWait(15);
        QVERIFY(QDir().rmdir(tree.target));
        QVERIFY(QDir().mkdir(tree.target));
        const auto replacement = inspect_folder(tree.target);
        QVERIFY(replacement.valid());
        if (replacement.identity != target.identity || replacement.created_ns != target.created_ns) {
            QVERIFY(!available(reference_location(settings)));
            QVERIFY(!copy_selected(plan, {0}).ready());
        }
        // Force ID reuse even on filesystems which allocate a fresh inode or have coarse timestamps.
        auto stale_plan = plan;
        stale_plan.target = replacement;
        ++stale_plan.target.created_ns;
        save_folders(settings, {tree.source}, stale_plan.target, {});
        QVERIFY(!available(reference_location(settings)));
        QVERIFY(!plan_backup(source, stale_plan.target).ready());
        QVERIFY(!copy_selected(stale_plan, {0}).ready());
        QVERIFY(QDir(tree.target).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
        QVERIFY(write(tree.target + "/copy.txt", "original"));
        QVERIFY(!compare(source, stale_plan.target, false).ready());
        auto stale_source = source;
        ++stale_source.created_ns;
        const auto checked = compare(stale_source, replacement, false);
        QVERIFY(!checked.ready());
        QCOMPARE(checked.count(status::exact), 0);
        QVERIFY(!duplicates(stale_source).ready());
        QCOMPARE(compare(source, replacement, false).count(status::exact), 1);
        QCOMPARE(read(original), QByteArray("original"));
    }

    void legacy_archive_check_is_upgraded_only_with_historical_evidence() {
        folders tree;
        const auto source = inspect_folder(tree.source);
        const auto target = inspect_folder(tree.target);
        QVERIFY(write(tree.source + "/a", "original"));
        QVERIFY(write(tree.target + "/b", "original"));
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        save_folders(settings, {tree.source}, target, {});
        QTest::qWait(15);
        const auto first = compare(source, target, false, {}, last_check(settings, tree.source));
        QVERIFY(first.ready());
        remember_check(settings, first);
        settings.remove("archive/createdNs");
        for (const auto &key : settings.allKeys()) {
            if (!key.startsWith("archive/checks/"))
                continue;
            auto check = settings.value(key).toMap();
            check.remove("createdNs");
            settings.setValue(key, check);
        }
        settings.sync();
        const auto legacy = last_check(settings, tree.source);
        QCOMPARE(legacy.target.legacy_check_ms, first.checked.toMSecsSinceEpoch());
        QCOMPARE(legacy.source.legacy_check_ms, first.checked.toMSecsSinceEpoch());
        QVERIFY(available(legacy.target));
        QVERIFY(available(legacy.source));
        save_folders(settings, {tree.source}, legacy.target, {});
        QCOMPARE(reference_location(settings), legacy.target);
        const auto refreshed = compare(source, legacy.target, false, {}, legacy);
        QVERIFY(refreshed.ready());
        QCOMPARE(refreshed.previous_check, first.checked);
        remember_check(settings, refreshed);
        QCOMPARE(last_check(settings, tree.source).source, source);
        if (!target.created_ns)
            return;
        QCOMPARE(reference_location(settings), target);
        auto newer = legacy.target;
        newer.legacy_check_ms = target.created_ns / 1000000;
        QVERIFY(!available(newer));
        settings.remove("archive/checks");
        settings.remove("archive/createdNs");
        QVERIFY(!available(reference_location(settings)));
        save_folders(settings, {tree.source}, target, {});
        QVERIFY(available(reference_location(settings)));
    }

    void reconnect_requires_the_selected_volume_and_directory() {
        folders tree;
        auto reference = inspect_folder(tree.target);
        auto foreign = inspect_folder(tree.source);
        QVERIFY(reference.valid() && foreign.valid());
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        save_folders(settings, {tree.source}, reference, {});
        QVERIFY(!reconnect_reminder(settings).enabled());
        QVERIFY(!accept_reference(settings, reference));
        if (supports_reminders(reference)) {
            QVERIFY(request_reminder(settings, true));
            const auto request = reconnect_reminder(settings);
            QVERIFY(request.enabled());
            QCOMPARE(request.reference, reference);
            QVERIFY(same_reference(reference, inspect_folder(reference.path)));
            QCOMPARE(find_reference(request), reference);
            QVERIFY(!accept_reference(settings, foreign));
            QVERIFY(accept_reference(settings, reference));
            QVERIFY(QDir().rename(tree.target, tree.target + "-away"));
            QVERIFY(QDir().mkdir(tree.target));
            QVERIFY(!find_reference(request).valid());
            QVERIFY(!accept_reference(settings, inspect_folder(tree.target)));
            QCOMPARE(reference_location(settings), reference);
            QVERIFY(request_reminder(settings, false));
            QVERIFY(!reconnect_reminder(settings).enabled());
        } else {
            QVERIFY(!request_reminder(settings, true));
            QVERIFY(!reconnect_reminder(settings).enabled());
        }
        reference.volume = "session:temporary";
        QVERIFY(!supports_reminders(reference));
        QVERIFY(!same_reference(reference, reference));
#ifdef Q_OS_WIN
        reference.volume =
            QString::fromLatin1(QByteArray(R"(\\?\Volume{fad51682-806d-4c64-b62d-af893f3fe22e}\)").toHex());
#else
        reference.volume = "uuid:fad51682-806d-4c64-b62d-af893f3fe22e:";
#endif
        QVERIFY(supports_reminders(reference));
        auto remounted = reference;
        remounted.path = tree.root.filePath("other mount");
        QVERIFY(same_reference(reference, remounted));
        ++remounted.created_ns;
        QVERIFY(!same_reference(reference, remounted));
        --remounted.created_ns;
        remounted.volume += "de";
        QVERIFY(!same_reference(reference, remounted));
        foreign.path = reference.path;
        foreign.volume = reference.volume;
        QVERIFY(!same_reference(reference, foreign));
        QVERIFY(!find_reference({reference, "../outside"}).valid());
        save_folders(settings, {tree.source}, reference, {});
        settings.setValue("archive/reconnectRelative", "example");
        QVERIFY(reconnect_reminder(settings).enabled());
        save_folders(settings, {}, {}, {});
        QVERIFY(!reconnect_reminder(settings).enabled());
    }

#ifdef Q_OS_LINUX
    void logical_units_do_not_prove_independent_drives() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto make_disk = [&](const QString &hardware, const QString &name, const QByteArray &id) {
            const auto path = hardware + "/block/" + name;
            if (!QDir().mkpath(path + "/slaves") || !QFile::link(hardware, path + "/device") ||
                !write(hardware + "/wwid", id))
                return QString{};
            return path;
        };
        // Two LUNs behind a single storage controller can have different WWIDs.
        const auto target = directory.filePath("pci0000:00/host0/target0:0:0");
        const auto a = make_disk(target + "/0:0:0:0", "sda", "naa.600001");
        const auto b = make_disk(target + "/0:0:0:1", "sdb", "naa.600002");
        QVERIFY(!a.isEmpty() && !b.isEmpty());
        QVERIFY(storage::linux_disk(a).serial.isEmpty());
        QVERIFY(storage::linux_disk(b).serial.isEmpty());
        QVERIFY(storage::linux_disk(a).local_id.isEmpty());
        const auto usb = directory.filePath("pci0000:00/usb1/1-2");
        const auto enclosure = usb + "/1-2:1.0/host1/target1:0:0";
        const auto c = make_disk(enclosure + "/1:0:0:0", "sdc", "naa.600003");
        const auto d = make_disk(enclosure + "/1:0:0:1", "sdd", "naa.600004");
        QVERIFY(!c.isEmpty() && !d.isEmpty());
        QVERIFY(write(usb + "/idVendor", "abcd") && write(usb + "/idProduct", "0123"));
        QVERIFY(storage::linux_disk(c).serial.isEmpty());
        QVERIFY(write(usb + "/serial", "EXTERNAL123\n"));
        QCOMPARE(storage::linux_disk(c).serial, QByteArray("EXTERNAL123"));
        QCOMPARE(storage::linux_disk(d).serial, storage::linux_disk(c).serial);
        const auto local = directory.filePath("pci0000:00/ata2/host2/target2:0:0/2:0:0:0");
        const auto sata = make_disk(local, "sde", "naa.600005");
        QVERIFY(!sata.isEmpty());
        QVERIFY(write(local + "/vendor", "ATA     \n"));
        QCOMPARE(storage::linux_disk(sata).serial, QByteArray("naa.600005"));
        QVERIFY(write(local + "/model", "VBOX HARDDISK"));
        QVERIFY(storage::linux_disk(sata).serial.isEmpty());
        const auto nvme = directory.filePath("pci0000:00/nvme/nvme0");
        const auto first = make_disk(nvme, "nvme0n1", "volume-one");
        const auto second = make_disk(nvme, "nvme0n2", "volume-two");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        QVERIFY(write(nvme + "/serial", "CONTROLLER1"));
        QVERIFY(write(nvme + "/transport", "tcp"));
        QVERIFY(storage::linux_disk(first).serial.isEmpty());
        QVERIFY(storage::linux_disk(first).local_id.isEmpty());
        QVERIFY(write(nvme + "/transport", "pcie"));
        QCOMPARE(storage::linux_disk(first).serial, QByteArray("CONTROLLER1"));
        QCOMPARE(storage::linux_disk(first).local_id, storage::linux_disk(second).local_id);
    }
#endif

    void monitored_folders_keep_only_historical_evidence() {
        folders tree;
        const auto path = tree.source + "/original";
        const auto other = tree.target + "/renamed";
        QVERIFY(write(path, "old"));
        QVERIFY(write(other, "old"));
        QVERIFY(write(tree.source + "/not archived", "other data"));
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        const auto reference = inspect_folder(tree.target);
        const auto originals = inspect_folder(tree.source);
        QVERIFY(reference.valid() && originals.valid());
        QCOMPARE(drive_placement(path, other), placement::same_volume);
        QCOMPARE(drive_placement(path, tree.target + "/absent"), placement::unknown);
        QCOMPARE(drive_placement(tree.source, {}), placement::unknown);
        const auto run = [&] {
            auto result = compare(originals, reference, false, {}, last_check(settings, tree.source));
            remember_check(settings, result);
            return result;
        };
        QVERIFY(run().ready());
        QVERIFY(!last_check(settings, tree.source).checked.isValid());
        save_folders(settings, {tree.source}, reference, {});
        auto first = run();
        QVERIFY(first.ready());
        QCOMPARE(first.drives, placement::same_volume);
        QCOMPARE(first.history.verified, 1);
        QCOMPARE(first.history.single, 1);
        QCOMPARE(first.history.changed, 0);
        QCOMPARE(last_check(settings, tree.source).checked, first.checked);
        QVERIFY(write(path, "new"));
        QVERIFY(write(tree.source + "/new", "added after the check"));
        const auto second = run();
        QCOMPARE(second.history.verified, 0);
        QCOMPARE(second.history.single, 3);
        QCOMPARE(second.history.changed, 1);
        QCOMPARE(second.entries.back().changed_since, first.checked);
        QVERIFY(second.entries.back().edited_since_check);
        QVERIFY(second.entries.front().new_since_check);
        const auto again = run();
        QCOMPARE(again.history.changed, 1);
        QCOMPARE(again.entries.back().changed_since, first.checked);
        QVERIFY(!again.entries.back().edited_since_check);
        auto copied = copy_selected(again, missing(again));
        QVERIFY(copied.ready());
        QCOMPARE(copied.history.changed, 0);
        QCOMPARE(copied.history.verified, 3);
        remember_check(settings, copied);
        settings.sync();
        QSettings reopened(settings.fileName(), QSettings::IniFormat);
        const auto previous = last_check(reopened, tree.source);
        QCOMPARE(previous.verified, 3);
        QCOMPARE(previous.checked, copied.checked);
        QVERIFY(!previous.records.isEmpty());
        const auto unchecked = tree.root.filePath("other");
        settings.setValue("archive/important", QStringList{unchecked, tree.source, unchecked});
        const auto overview = last_checks(settings);
        QCOMPARE(overview.size(), 2);
        QCOMPARE(overview.first().source.path, unchecked);
        QVERIFY(!overview.first().checked.isValid());
        QCOMPARE(overview.last().source, previous.source);
        QCOMPARE(overview.last().target, previous.target);
        QCOMPARE(overview.last().verified, previous.verified);
        QVERIFY(overview.last().records.isEmpty());
        settings.setValue("archive/important", QStringList{tree.source});
        QCOMPARE(last_checks(settings).size(), 1);
        QCOMPARE(overview.size(), 2);
        QVERIFY(QDir().rename(tree.target, tree.target + "-disconnected"));
        const auto disconnected = run();
        QVERIFY(!disconnected.ready());
        QCOMPARE(disconnected.drives, placement::unknown);
        QCOMPARE(disconnected.count(status::exact), 0);
        QCOMPARE(last_check(settings, tree.source).checked, copied.checked);
        save_folders(settings, {}, reference, {});
        save_folders(settings, {tree.source}, reference, {});
        QVERIFY(!last_check(settings, tree.source).checked.isValid());
    }

    void interrupted_read_preserves_the_date_of_the_last_known_copy() {
        folders tree;
        const auto original = tree.source + "/a";
        const auto archived = tree.target + "/copy";
        QVERIFY(write(original, "original"));
        QVERIFY(write(archived, "original"));
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        const auto reference = inspect_folder(tree.target);
        save_folders(settings, {tree.source}, reference, {});
        const auto run = [&](const control &job = {}) {
            auto result =
                compare(inspect_folder(tree.source), reference, false, job, last_check(settings, tree.source));
            remember_check(settings, result);
            return result;
        };
        const auto first = run();
        QCOMPARE(first.history.verified, 1);
        bool changed = false;
        const control intervene{{}, [&](const QString &file, qint64) {
                                    if (!changed && file == archived)
                                        changed = write(archived, "other file arrived");
                                }};
        const auto second = run(intervene);
        QVERIFY(changed);
        QCOMPARE(second.history.verified, 0);
        QCOMPARE(second.history.unchecked, 1);
        QCOMPARE(second.history.single, 0);
        QCOMPARE(second.history.changed, 0);
        QVERIFY(write(original, "new edition"));
        const auto third = run();
        QCOMPARE(third.history.changed, 1);
        QCOMPARE(third.entries.first().changed_since, first.checked);
    }

    void skipped_subtree_keeps_its_verified_copy_until_a_complete_walk() {
        report result;
        result.source = {"/source", "a", "source"};
        result.target = {"/backup", "b", "backup"};
        result.history.target = result.target;
        result.checked = QDateTime::fromMSecsSinceEpoch(1000, QTimeZone::utc());
        entry original;
        original.relative = "unavailable/report";
        original.original.identity = "original";
        original.digest = QByteArray(32, 'a');
        original.state = status::exact;
        result.entries = {original};
        storage::update_history(result);
        QCOMPARE(result.history.verified, 1);
        const auto verified = result.checked;
        auto visible = original;
        visible.relative = "visible";
        visible.original.identity = "second";
        visible.digest = QByteArray(32, 'b');
        result.entries = {visible};
        result.partial = true;
        result.checked = verified.addSecs(1);
        storage::update_history(result);
        QVERIFY(result.history.partial);
        QCOMPARE(result.history.verified, 1);
        const auto second = result.checked;
        original.digest = QByteArray(32, 'c');
        visible.digest = QByteArray(32, 'd');
        original.state = visible.state = status::missing;
        result.entries = {original, visible};
        result.partial = false;
        result.checked = second.addSecs(1);
        storage::update_history(result);
        QCOMPARE(result.history.changed, 2);
        QCOMPARE(result.entries.first().changed_since, verified);
        QCOMPARE(result.entries.last().changed_since, second);
    }

    void no_single_copy_claim_for_identical_files_or_partial_scan() {
        folders tree;
        QSettings settings(tree.root.filePath("profile.ini"), QSettings::IniFormat);
        const auto reference = inspect_folder(tree.target);
        save_folders(settings, {tree.source}, reference, {});
        const auto tracked = [&] {
            return compare(inspect_folder(tree.source), reference, false, {}, last_check(settings, tree.source));
        };
        QVERIFY(write(tree.source + "/a", "data"));
        QVERIFY(write(tree.source + "/b", "data"));
        QCOMPARE(tracked().history.single, 0);
        QVERIFY(write(tree.source + "/c", "one known copy"));
        QCOMPARE(tracked().history.single, 1);
        QVERIFY(write(tree.target + "/.foradeck-part-interrupted", "partial"));
        const auto report = tracked();
        QVERIFY(report.partial);
        QCOMPARE(report.history.single, 0);
        QCOMPARE(report.count(status::exact), 0);
    }

    void backup_without_originals_or_profile() {
        folders tree;
        QVERIFY(write(tree.source + "/family/1998/фото.png", "full size"));
        QVERIFY(write(tree.source + "/.hidden", "private"));
        QVERIFY(write(tree.source + "/empty.bin", {}));
        QVERIFY(QDir().mkpath(tree.source + "/empty/folder"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        QVERIFY2(plan.ready(), qPrintable(plan.error));
        QCOMPARE(plan.count(status::planned), 3);
        QVERIFY(!QFileInfo::exists(tree.target + "/Fora.Deck.json"));
        const auto done = copy_selected(plan, {0, 1, 2});
        QVERIFY2(done.ready(), qPrintable(done.error));
        QCOMPARE(done.count(status::copied), 3);
        for (const auto &item : plan.entries)
            QCOMPARE(storage::inspect_file(item.path), item.original);
        QCOMPARE(read(tree.target + "/Files/family/1998/фото.png"), QByteArray("full size"));
        QCOMPARE(read(tree.target + "/Files/.hidden"), QByteArray("private"));
        QVERIFY(QFileInfo(tree.target + "/Files/empty/folder").isDir());
        const auto expected = read(tree.target + "/Fora.Deck.json");
        QVERIFY(!expected.contains(tree.source.toUtf8()));
        QVERIFY(expected.contains("SHA-256"));
        const auto repeated = plan_backup(source, backup);
        QVERIFY(!repeated.ready());
        QVERIFY(repeated.existing_backup);
        QVERIFY(repeated.entries.isEmpty());
        QCOMPARE(read(tree.target + "/Fora.Deck.json"), expected);
        QVERIFY(QDir().rename(tree.source, tree.source + "-offline"));
        QVERIFY(!available(source));
        // Simulate recovery with just a JSON reader, checksum tool and file manager.
        const auto manual = tree.root.filePath("Manual recovery");
        QVERIFY(QDir().mkdir(manual));
        const auto listing = QJsonDocument::fromJson(read(tree.target + "/Fora.Deck.json")).object();
        QVERIFY(listing.value("restore").toString().contains("Files"));
        const auto folders = listing.value("folders").toArray();
        for (const auto &folder : folders)
            QVERIFY(QDir(manual).mkpath(folder.toString()));
        const auto files = listing.value("files").toArray();
        QCOMPARE(files.size(), 3);
        for (const auto &file : files) {
            const auto details = file.toObject();
            const auto relative = details.value("path").toString();
            const auto path = QDir(tree.target + "/Files").filePath(relative);
            const auto bytes = read(path);
            QCOMPARE(QString::number(bytes.size()), details.value("bytes").toString());
            QCOMPARE(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(),
                     details.value("sha256").toString().toLatin1());
            const auto output = QDir(manual).filePath(relative);
            QVERIFY(QFile::copy(path, output));
            QCOMPARE(read(output), bytes);
        }
        QCOMPARE(read(manual + "/family/1998/фото.png"), QByteArray("full size"));
        QCOMPARE(read(manual + "/.hidden"), QByteArray("private"));
        QVERIFY(QFileInfo(manual + "/empty/folder").isDir());
        QVERIFY(QFileInfo::exists(manual + "/empty.bin"));
        const auto inspected = verify_backup(backup);
        QVERIFY2(inspected.ready(), qPrintable(inspected.error));
        QCOMPARE(inspected.count(status::verified), 3);
        const auto restored = tree.root.filePath("New computer");
        QVERIFY(QDir().mkpath(restored));
        const auto restore = plan_restore(backup, inspect_folder(restored));
        QVERIFY2(restore.ready(), qPrintable(restore.error));
        QCOMPARE(restore.count(status::planned), 3);
        const auto recovered = copy_selected(restore, {0, 1, 2});
        QVERIFY2(recovered.ready(), qPrintable(recovered.error));
        QCOMPARE(recovered.count(status::copied), 3);
        QCOMPARE(read(restored + "/family/1998/фото.png"), QByteArray("full size"));
        QCOMPARE(read(restored + "/.hidden"), QByteArray("private"));
        QVERIFY(QFileInfo(restored + "/empty/folder").isDir());
        QVERIFY(QFileInfo::exists(restored + "/empty.bin"));
        QVERIFY(!plan_restore(backup, inspect_folder(restored)).ready());
        QCOMPARE(read(tree.target + "/Fora.Deck.json"), expected);
        for (const auto &item : plan.entries) {
            const auto original = QDir(tree.source + "-offline").filePath(item.relative);
            QCOMPARE(read(original), read(QDir(restored).filePath(item.relative)));
            QCOMPARE(read(original), read(QDir(manual).filePath(item.relative)));
        }
    }

    void transfer_rechecks_authorization_before_committing_new_paths() {
        folders tree;
        Database database(tree.root.filePath("catalog.db"));
        app_record record;
        record.name = "Portable editor";
        record.path = tree.source + "/editor.exe";
        record.working_directory = tree.source;
        record.arguments = "--editor";
        const auto candidate = tree.target + "/editor.exe";
        QVERIFY(write(record.path, "fixture"));
        QVERIFY(write(candidate, "fixture"));
#ifdef Q_OS_LINUX
        QVERIFY(QFile::setPermissions(record.path, QFile::permissions(record.path) | QFileDevice::ExeOwner));
        QVERIFY(QFile::setPermissions(candidate, QFile::permissions(candidate) | QFileDevice::ExeOwner));
#endif
        const auto id = database.save_application(record);
        QVERIFY(database.preview_relocation(tree.source, tree.target).isEmpty());
        const auto current = inspect_folder(tree.target);
        const auto confirmed = [&](const path_relocation &change) {
            return available(current) && change.new_path == candidate && same_content(record.path, change.new_path);
        };
        const auto preview = database.preview_relocation(tree.source, tree.target, confirmed);
        QCOMPARE(preview.size(), 1);
        QVERIFY(preview.first().issue.isEmpty());
        int checks = 0;
        const auto expired = [&](const path_relocation &) { return ++checks == 1; };
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, database.apply_relocation(preview, expired));
        QCOMPARE(checks, 2);
        QCOMPARE(database.read().applications.first().path, record.path);
        QVERIFY(QDir().rename(tree.target, tree.target + "-away"));
        QVERIFY(write(candidate, "fixture"));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, database.apply_relocation(preview, confirmed));
        QCOMPARE(database.read().applications.first().path, record.path);
        QVERIFY(QDir().rename(tree.target, tree.target + "-foreign"));
        QVERIFY(QDir().rename(tree.target + "-away", tree.target));
        database.apply_relocation(preview, confirmed);
        const auto moved = database.read().applications.first();
        QCOMPARE(moved.id, id);
        QCOMPARE(moved.path, candidate);
        QCOMPARE(moved.arguments, record.arguments);
        QCOMPARE(moved.working_directory, tree.target);
        QVERIFY(QFileInfo::exists(record.path));
    }

    void selective_transfer_and_tamper_detection() {
        folders tree;
        QVERIFY(write(tree.source + "/family/a", "first"));
        QVERIFY(write(tree.source + "/family/b", "other"));
        QVERIFY(write(tree.source + "/private/c", "excluded"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        const auto copied = copy_selected(plan, {0, 1});
        QCOMPARE(copied.count(status::copied), 2);
        QVERIFY(copied.ready() && copied.selection && !copied.partial);
        QVERIFY(!QFileInfo::exists(tree.target + "/Files/private"));
        QVERIFY(!read(tree.target + "/Fora.Deck.json").contains("private"));
        QCOMPARE(read(tree.source + "/private/c"), QByteArray("excluded"));
        QVERIFY(write(tree.target + "/Files/family/b", "wrong"));
        const auto verify = verify_backup(backup);
        QVERIFY(verify.partial);
        QCOMPARE(verify.count(status::verified), 1);
        QCOMPARE(verify.count(status::damaged), 1);
        const auto output = tree.root.filePath("restored");
        QVERIFY(QDir().mkpath(output));
        const auto restore = plan_restore(backup, inspect_folder(output));
        QCOMPARE(restore.count(status::planned), 1);
        QCOMPARE(restore.count(status::damaged), 1);
        QVERIFY(!copy_selected(restore, {0, 1}).ready());
        QCOMPARE(copy_selected(restore, {0}).count(status::copied), 1);
        QCOMPARE(read(output + "/family/a"), QByteArray("first"));
        QVERIFY(!QFileInfo::exists(output + "/family/b"));
    }

    void incomplete_backup_can_resume_without_replacement() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "small"));
        const QByteArray payload(1024 * 1024, 'x');
        QVERIFY(write(tree.source + "/b", payload));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        bool stop = false;
        const control cancel{[&] { return stop; },
                             [&](const QString &file, qint64 bytes) {
                                 if (bytes > 0 && file == tree.source + "/b")
                                     stop = true;
                             }};
        const auto partial = copy_selected(plan, {0, 1}, cancel);
        QVERIFY(partial.cancelled);
        const auto checked = verify_backup(backup);
        QVERIFY(checked.partial);
        QCOMPARE(checked.count(status::verified), 1);
        QCOMPARE(checked.count(status::incomplete), 1);
        const auto second = plan_resume(source, backup);
        QVERIFY(second.ready());
        QCOMPARE(second.count(status::planned), 1);
        QCOMPARE(second.count(status::verified), 1);
        QVERIFY(!copy_selected(second, {0}).ready());
        const auto resumed = copy_selected(second, {1});
        QCOMPARE(resumed.count(status::copied), 1);
        QCOMPARE(read(tree.target + "/Files/b"), payload);
        QCOMPARE(verify_backup(backup).count(status::verified), 2);
        QVERIFY(write(tree.target + "/Files/a", "foreign"));
        const auto conflict = plan_resume(source, backup);
        QCOMPARE(conflict.count(status::damaged), 1);
        QCOMPARE(conflict.count(status::planned), 0);
        QVERIFY(!copy_selected(conflict, {0}).ready());
        QCOMPARE(read(tree.target + "/Files/a"), QByteArray("foreign"));
    }

    void resume_distinguishes_skipped_files_from_exclusions_in_the_manifest() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "first"));
        QVERIFY(write(tree.source + "/b", "second"));
        QVERIFY(write(tree.source + "/c", "third"));
        QVERIFY(write(tree.source + "/private", "excluded from backup"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto selected = copy_selected(plan_backup(source, backup), {0, 1, 2});
        QCOMPARE(selected.count(status::copied), 3);
        QCOMPARE(selected.count(status::excluded), 1);
        const auto manifest = read(tree.target + "/Fora.Deck.json");
        QVERIFY(!manifest.isEmpty());
        QVERIFY(QFile::rename(tree.target + "/Files/b", tree.root.filePath("b")));
        QVERIFY(QFile::rename(tree.target + "/Files/c", tree.root.filePath("c")));
        const auto pending = plan_resume(source, backup);
        QCOMPARE(pending.count(status::verified), 1);
        QCOMPARE(pending.count(status::planned), 2);
        const auto resumed = copy_selected(pending, {1});
        QVERIFY(resumed.ready() && resumed.partial && resumed.selection);
        QCOMPARE(resumed.count(status::verified), 1);
        QCOMPARE(resumed.count(status::copied), 1);
        QCOMPARE(resumed.count(status::excluded), 0);
        QCOMPARE(resumed.count(status::incomplete), 1);
        QCOMPARE(resumed.entries.at(2).path, tree.target + "/Files/c");
        QVERIFY(!resumed.entries.at(2).reason.isEmpty());
        QCOMPARE(verify_backup(backup).count(status::incomplete), 1);
        const auto completed = copy_selected(plan_resume(source, backup), {2});
        QVERIFY(completed.ready() && !completed.partial && completed.selection);
        QCOMPARE(completed.count(status::copied), 1);
        QCOMPARE(verify_backup(backup).count(status::verified), 3);
        QCOMPARE(read(tree.target + "/Fora.Deck.json"), manifest);
        QVERIFY(!QFileInfo::exists(tree.target + "/Files/private"));
    }

    void manifests_are_untrusted_and_checked_before_restoring() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "source"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        QCOMPARE(copy_selected(plan, {0}).count(status::copied), 1);
        const auto manifest = tree.target + "/Fora.Deck.json";
        const auto valid = QJsonDocument::fromJson(read(manifest)).object();
        const auto restored = tree.root.filePath("new");
        QVERIFY(QDir().mkpath(restored));
        const auto target = inspect_folder(restored);
        const auto reviewed = plan_restore(backup, target);
        QVERIFY(reviewed.ready());
        for (const auto &name :
             {QString("../escape"), QString("a/b/../c"), QString("/etc/passwd"), QString("C:/absolute"),
              QString("name:data"), QString("nUl.txt"), QString("subdir\\file"), QString("a//b"), QString("tail.")}) {
            auto malicious = valid;
            auto file = malicious.value("files").toArray().at(0).toObject();
            file.insert("path", name);
            malicious.insert("files", QJsonArray{file});
            QVERIFY(write(manifest, QJsonDocument(malicious).toJson()));
            QVERIFY2(!plan_restore(backup, target).ready(), qPrintable(name));
        }
        QVERIFY(!copy_selected(reviewed, {0}).ready());
        QVERIFY(QDir(restored).isEmpty());
        QVERIFY(!QFileInfo::exists(tree.root.filePath("escape")));
        auto repeated = valid;
        const auto file = valid.value("files").toArray().at(0);
        repeated.insert("files", QJsonArray{file, file});
        QVERIFY(write(manifest, QJsonDocument(repeated).toJson()));
        QVERIFY(!verify_backup(backup).ready());
        auto mixed = valid;
        auto file_with_parent = file.toObject();
        file_with_parent.insert("path", "family/a");
        mixed.insert("folders", QJsonArray{"Family"});
        mixed.insert("files", QJsonArray{file_with_parent});
        QVERIFY(write(manifest, QJsonDocument(mixed).toJson()));
        QVERIFY(!verify_backup(backup).ready());
    }

    void resume_or_restore_empty_directories() {
        folders tree;
        QVERIFY(QDir().mkpath(tree.source + "/family/1998"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        QVERIFY(plan.ready() && plan.folders_only());
        QVERIFY(copy_selected(plan, {}).ready());
        QVERIFY(QFileInfo(tree.target + "/Files/family/1998").isDir());
        QVERIFY(QDir().rename(tree.target + "/Files", tree.root.filePath("offline")));
        QVERIFY(verify_backup(backup).partial);
        const auto resume = plan_resume(source, backup);
        QVERIFY(resume.ready() && resume.folders_only());
        QVERIFY(copy_selected(resume, {}).ready());
        QVERIFY(!verify_backup(backup).partial);
        QVERIFY(QFileInfo(tree.target + "/Files/family/1998").isDir());
        QVERIFY(!plan_resume(source, backup).folders_only());
        const auto output = tree.root.filePath("new");
        QVERIFY(QDir().mkdir(output));
        const auto restore = plan_restore(backup, inspect_folder(output));
        QVERIFY(restore.ready() && restore.folders_only());
        QVERIFY(copy_selected(restore, {}).ready());
        QVERIFY(QFileInfo(output + "/family/1998").isDir());
    }

    void disappearing_empty_directory_marks_a_backup_as_incomplete() {
        folders tree;
        QVERIFY(QDir().mkpath(tree.source + "/family/1998"));
        QVERIFY(write(tree.source + "/notes", "notes"));
        const auto backup = inspect_folder(tree.target);
        const auto source = inspect_folder(tree.source);
        QVERIFY(copy_selected(plan_backup(source, backup), {0}).ready());
        const auto directory = tree.target + "/Files/family/1998";
        bool removed = false;
        const control intervene{{}, [&](const QString &file, qint64 bytes) {
                                    if (!removed && bytes > 0 && file == tree.target + "/Fora.Deck.json")
                                        removed = QDir().rmdir(directory);
                                }};
        const auto checked = verify_backup(backup, intervene);
        QVERIFY(removed);
        QVERIFY(checked.ready());
        QVERIFY(checked.partial);
        QVERIFY(checked.warnings.contains(directory));
        QVERIFY(checked.recreate_folders);
        QCOMPARE(checked.count(status::verified), 1);
        const auto resume = plan_resume(source, backup);
        QVERIFY(resume.ready() && resume.folders_only());
        QVERIFY(copy_selected(resume, {}).ready());
        QVERIFY(!verify_backup(backup).partial);
    }

    void reject_late_backup_conflict_and_description_replacement() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "source"));
        const auto source = inspect_folder(tree.source);
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(source, backup);
        QVERIFY(write(tree.target + "/.arrived", "other data"));
        QVERIFY(!copy_selected(plan, {0}).ready());
        QVERIFY(!QFileInfo::exists(tree.target + "/Fora.Deck.json"));
        QVERIFY(QDir().rename(tree.target + "/.arrived", tree.root.filePath("arrived")));
        bool replaced = false;
        const control change{{}, [&](const QString &file, qint64 bytes) {
                                 if (!replaced && bytes > 0 && file == tree.source + "/a")
                                     replaced = write(tree.target + "/Fora.Deck.json", "other description");
                             }};
        const auto interrupted = copy_selected(plan, {0}, change);
        QVERIFY(replaced);
        QVERIFY(!interrupted.ready());
        QVERIFY(!verify_backup(backup).ready());
        QCOMPARE(read(tree.target + "/Fora.Deck.json"), QByteArray("other description"));
        QCOMPARE(read(tree.source + "/a"), QByteArray("source"));
    }

    void changed_during_final_description_check() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "source"));
        const auto backup = inspect_folder(tree.target);
        const auto plan = plan_backup(inspect_folder(tree.source), backup);
        QVERIFY(copy_selected(plan, {0}).ready());
        bool changed = false;
        const control intervene{{}, [&](const QString &file, qint64 bytes) {
                                    if (!changed && bytes > 0 && file == tree.target + "/Fora.Deck.json")
                                        changed = write(tree.target + "/Files/a", "changed");
                                }};
        const auto checked = verify_backup(backup, intervene);
        QVERIFY(changed);
        QVERIFY(checked.partial);
        QCOMPARE(checked.count(status::verified), 0);
        QCOMPARE(checked.count(status::unchecked), 1);
        QCOMPARE(read(tree.source + "/a"), QByteArray("source"));
    }

    void undecided_comparison_is_not_a_missing_copy() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "first"));
        QVERIFY(write(tree.target + "/b", "first"));
        bool changed = false;
        const control change{{}, [&](const QString &file, qint64) {
                                 if (!changed && file == tree.target + "/b")
                                     changed = write(file, "other contents");
                             }};
        const auto checked = compare(inspect_folder(tree.source), inspect_folder(tree.target), false, change);
        QVERIFY(changed);
        QVERIFY(checked.partial);
        QCOMPARE(checked.count(status::exact), 0);
        QCOMPARE(checked.count(status::missing), 0);
        QCOMPARE(checked.count(status::unchecked), 1);
        QVERIFY(!checked.entries.first().can_copy());
    }

    void size_then_contents_and_conflicts() {
        folders tree;
        const auto nested = "/1998/Море с семьёй.jpg";
        QVERIFY(write(tree.source + nested, "original"));
        QVERIFY(write(tree.target + "/new name.png", "original"));
        QVERIFY(write(tree.source + "/empty", {}));
        QVERIFY(write(tree.target + "/other/blank", {}));
        QVERIFY(write(tree.source + "/invoice.pdf", "not a pdf"));
        QVERIFY(write(tree.target + "/other/invoice.pdf", "other pdf"));
        QVERIFY(write(tree.source + "/new.bin", "unique"));
        QVERIFY(write(tree.source + "/conflict", "before"));
        QVERIFY(write(tree.target + "/conflict", "after!"));
        QVERIFY(write(tree.source + "/blocked/child", "hello"));
        QVERIFY(write(tree.target + "/blocked", "not a directory"));
        const auto plan = tree.check(false);
        QVERIFY2(plan.ready(), qPrintable(plan.error));
        QCOMPARE(plan.entries.size(), 6);
        QCOMPARE(plan.count(status::exact), 2);
        QCOMPARE(plan.count(status::edition), 1);
        QCOMPARE(plan.count(status::missing), 1);
        QCOMPARE(plan.count(status::conflict), 2);
        const auto result = copy_selected(plan, missing(plan));
        QVERIFY2(result.ready(), qPrintable(result.error));
        QCOMPARE(result.count(status::copied), 1);
        QCOMPARE(read(tree.target + "/new.bin"), QByteArray("unique"));
        QCOMPARE(read(tree.target + "/conflict"), QByteArray("after!"));
        QCOMPARE(read(tree.target + "/blocked"), QByteArray("not a directory"));
        QVERIFY(!QFileInfo::exists(tree.target + nested));
        QVERIFY(!QFileInfo::exists(tree.target + "/invoice.pdf"));
        QCOMPARE(read(tree.source + nested), QByteArray("original"));
        const auto second = tree.check(false);
        QCOMPARE(second.count(status::exact), 3);
        QCOMPARE(second.count(status::missing), 0);
    }

    void links_are_not_independent_copies() {
        folders tree;
        const auto path = tree.source + "/a";
        QVERIFY(write(path, "bytes"));
        std::error_code error;
        std::filesystem::create_hard_link(filesystem_path(path), filesystem_path(tree.target + "/alias"), error);
        if (error)
            QSKIP("Hard links are unavailable on this filesystem");
        QVERIFY(!same_content(path, tree.target + "/alias"));
        QVERIFY(!same_content(path, path));
        const auto linked = tree.check();
        QVERIFY(linked.ready());
        QCOMPARE(linked.count(status::hard_link), 1);
        QCOMPARE(linked.count(status::exact), 0);
        QVERIFY(write(tree.target + "/copy", "bytes"));
        QVERIFY(same_content(path, tree.target + "/copy"));
        const auto separate = tree.check();
        QCOMPARE(separate.count(status::exact), 1);
        QCOMPARE(separate.entries.front().peer, tree.target + "/copy");
        std::filesystem::create_hard_link(filesystem_path(path), filesystem_path(tree.source + "/b"), error);
        QVERIFY(!error);
        QVERIFY(write(tree.source + "/c", "bytes"));
        auto groups = duplicates(inspect_folder(tree.source));
        QVERIFY(groups.ready());
        QCOMPARE(groups.count(status::hard_link), 1);
        QCOMPARE(groups.count(status::exact), 1);
        QVERIFY(wrong_selection_rejected(groups));
    }

    void stale_plan_does_not_overwrite_new_destinations() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "1234"));
        QVERIFY(write(tree.source + "/b", "second"));
        const auto plan = tree.check();
        QVERIFY(plan.ready());
        QCOMPARE(missing(plan).size(), 2);
        QVERIFY(wrong_selection_rejected(plan));
        QVERIFY(write(tree.source + "/a", "longer"));
        QVERIFY(write(tree.target + "/b", "arrived after preview"));
        auto copied = copy_selected(plan, missing(plan));
        QCOMPARE(copied.count(status::copied), 0);
        QVERIFY(!QFileInfo::exists(tree.target + "/a"));
        QCOMPARE(read(tree.target + "/b"), QByteArray("arrived after preview"));
        QCOMPARE(read(tree.source + "/a"), QByteArray("longer"));
        QCOMPARE(read(tree.source + "/b"), QByteArray("second"));
    }

    void scope_changes_and_detachment() {
        folders tree;
        QVERIFY(write(tree.source + "/a", "original"));
        const auto plan = tree.check();
        QVERIFY(plan.ready());
        QVERIFY(!compare(plan.source, plan.source).ready());
        QVERIFY(!compare(plan.source, inspect_folder(tree.root.path())).ready());
        QVERIFY(!compare(inspect_folder(tree.root.path()), plan.target).ready());
        QVERIFY(!inspect_folder("").valid());
        QVERIFY(!inspect_folder(".").valid());
        QVERIFY(!inspect_folder(tree.source + "/a").valid());
        QVERIFY(QDir().rename(tree.target, tree.target + "-old"));
        QVERIFY(!available(plan.target));
        QVERIFY(!compare(plan.source, plan.target).ready());
        QVERIFY(!copy_selected(plan, missing(plan)).ready());
        QVERIFY(!QFileInfo::exists(tree.target));
        QVERIFY(QDir().mkdir(tree.target));
        QVERIFY(!available(plan.target));
        QVERIFY(!copy_selected(plan, missing(plan)).ready());
        QVERIFY(!QFileInfo::exists(tree.target + "/a"));
        auto changed = inspect_folder(tree.target);
        changed.volume += "-other";
        QVERIFY(!compare(plan.source, changed).ready());
    }

    void canceled_copy_can_be_rechecked_and_completed() {
        folders tree;
        const QByteArray contents(5 * 1024 * 1024, 'x');
        QVERIFY(write(tree.source + "/a", "small"));
        QVERIFY(write(tree.source + "/b", contents));
        const auto plan = tree.check(false);
        QVERIFY(plan.ready());
        bool stopped = false;
        const control stop{[&] { return stopped; },
                           [&](const QString &file, qint64 bytes) {
                               if (file.endsWith("/b") && bytes > 0)
                                   stopped = true;
                           }};
        const auto partial = copy_selected(plan, missing(plan), stop);
        QVERIFY(partial.cancelled);
        QCOMPARE(partial.count(status::copied), 1);
        QCOMPARE(read(tree.target + "/a"), QByteArray("small"));
        QVERIFY(!QFileInfo::exists(tree.target + "/b"));
        QCOMPARE(QDir(tree.target).entryList(QDir::Files | QDir::Hidden), QStringList{"a"});
        QCOMPARE(read(tree.source + "/b"), contents);
        const auto resumed = tree.check(false);
        QCOMPARE(resumed.count(status::exact), 1);
        QCOMPARE(resumed.count(status::missing), 1);
        const auto complete = copy_selected(resumed, missing(resumed));
        QVERIFY(complete.ready());
        QCOMPARE(complete.count(status::copied), 1);
        QCOMPARE(read(tree.target + "/b"), contents);
        QCOMPARE(tree.check(false).count(status::exact), 2);
    }

    void changing_source_during_io() {
        folders tree;
        const QByteArray contents(3 * 1024 * 1024, 'x');
        QVERIFY(write(tree.source + "/a", contents));
        const auto plan = tree.check(false);
        QVERIFY(plan.ready());
        bool changed = false;
        const control edit{{}, [&](const QString &file, qint64 bytes) {
                               if (!changed && bytes > 0 && file == tree.source + "/a")
                                   changed = write(file, "changed by another program");
                           }};
        const auto result = copy_selected(plan, missing(plan), edit);
#ifdef Q_OS_WIN
        if (!changed) {
            // The input can be locked against writers for the duration of a Windows copy.
            QVERIFY(same_content(tree.source + "/a", tree.target + "/a"));
            return;
        }
#endif
        QVERIFY(changed);
        QCOMPARE(result.count(status::copied), 0);
        QVERIFY(!QFileInfo::exists(tree.target + "/a"));
        QCOMPARE(read(tree.source + "/a"), QByteArray("changed by another program"));
    }

    void cannot_redirect_output_or_read_links() {
        folders tree;
        const auto outside = tree.root.filePath("private");
        QVERIFY(write(outside + "/secret", "private"));
        QVERIFY(write(tree.source + "/nested/a", "approved"));
        const auto plan = tree.check(false);
        QVERIFY(plan.ready());
        std::error_code error;
        std::filesystem::create_directory_symlink(filesystem_path(outside), filesystem_path(tree.target + "/nested"),
                                                  error);
        if (error)
            QSKIP("Cannot create symlinks in this test session");
        std::filesystem::create_directory_symlink(filesystem_path(outside), filesystem_path(tree.source + "/link"),
                                                  error);
        QVERIFY(!error);
        QVERIFY(!inspect_folder(tree.target + "/nested").valid());
        const auto invalid = copy_selected(plan, missing(plan));
        QCOMPARE(invalid.count(status::copied), 0);
        QVERIFY(!QFileInfo::exists(outside + "/a"));
        const auto now = tree.check(false);
        QVERIFY(now.partial);
        QCOMPARE(now.count(status::exact), 0);
        QCOMPARE(now.count(status::unchecked), 1);
        QCOMPARE(now.count(status::conflict), 1);
        QCOMPARE(read(outside + "/secret"), QByteArray("private"));
    }

    void late_conflict_and_recheck_after_write() {
        folders tree;
        const QByteArray original(2 * 1024 * 1024, 'o');
        QVERIFY(write(tree.source + "/a", original));
        const auto plan = tree.check(false);
        bool arrived = false;
        const control intervene{{}, [&](const QString &path, qint64 count) {
                                    if (!arrived && count > 0 && path == tree.source + "/a")
                                        arrived = write(tree.target + "/a", "new file");
                                }};
        const auto failed = copy_selected(plan, missing(plan), intervene);
        QVERIFY(arrived);
        QCOMPARE(failed.count(status::failed), 1);
        QCOMPARE(read(tree.target + "/a"), QByteArray("new file"));
        QCOMPARE(read(tree.source + "/a"), original);
        QVERIFY(QDir().rename(tree.target + "/a", tree.target + "/another"));
        bool verified_again = false;
        const control verify{{}, [&](const QString &path, qint64 count) {
                                 if (count > 0 && path == tree.target + "/a")
                                     verified_again = true;
                             }};
        const auto copied = copy_selected(plan, missing(plan), verify);
        QVERIFY(verified_again);
        QCOMPARE(copied.count(status::copied), 1);
        QCOMPARE(read(tree.target + "/another"), QByteArray("new file"));
    }

#ifndef Q_OS_WIN
    void directory_moved_during_write() {
        folders tree;
        QVERIFY(write(tree.source + "/nested/a", "approved"));
        QVERIFY(QDir().mkdir(tree.target + "/nested"));
        const auto plan = tree.check(false);
        const auto other = tree.root.filePath("moved");
        bool moved = false;
        const control move{{}, [&](const QString &path, qint64 count) {
                               if (!moved && count > 0 && path == tree.source + "/nested/a")
                                   moved = QDir().rename(tree.target + "/nested", other) &&
                                           QDir().mkdir(tree.target + "/nested");
                           }};
        const auto failed = copy_selected(plan, missing(plan), move);
        QVERIFY(moved);
        QCOMPARE(failed.count(status::failed), 1);
        QVERIFY(QDir(other).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));
        QVERIFY(!QFileInfo::exists(tree.target + "/nested/a"));
        QCOMPARE(read(tree.source + "/nested/a"), QByteArray("approved"));
    }

    void insufficient_space_stops_before_writing() {
        folders tree;
        const auto available = QStorageInfo(tree.target).bytesAvailable();
        constexpr auto extra = 1024 * 1024 * 1024;
        if (available < 0 || available > std::numeric_limits<qint64>::max() - extra)
            QSKIP("Free space unavailable");
        // A sparse source exercises the capacity check without reserving any blocks.
        QFile original(tree.source + "/large");
        QVERIFY(original.open(QIODevice::WriteOnly));
        if (!original.resize(available + extra))
            QSKIP("Sparse file exceeds the filesystem's maximum file length");
        original.close();
        const auto plan = tree.check(false);
        QCOMPARE(plan.count(status::missing), 1);
        bool attempted = false;
        const control safety{[&] { return attempted; }, [&](const QString &, qint64 bytes) { attempted |= bytes > 0; }};
        const auto failed = copy_selected(plan, missing(plan), safety);
        QVERIFY(!attempted);
        QCOMPARE(failed.count(status::failed), 1);
        QCOMPARE(failed.entries.first().reason, QStringLiteral("Not enough free space. The original is unchanged."));
        QVERIFY(!QFileInfo::exists(tree.target + "/large"));
        QCOMPARE(QFileInfo(original.fileName()).size(), available + extra);
    }
#endif

    void visual_comparison_is_bounded_even_in_one_brightness_bin() {
        const auto read = [](const entry &item) {
            QImage cells(8, 8, QImage::Format_RGBA8888_Premultiplied);
            cells.fill(item.relative == "source" ? qRgb(255, 0, 0) : qRgb(0, 255, 0));
            return cells;
        };
        QVector<entry> images(501);
        report result;
        for (int i = 0; i < 501; ++i) {
            images[i].digest = QByteArray::number(i);
            entry photo;
            photo.relative = "source";
            photo.digest = QByteArray::number(i + 1000);
            photo.state = status::missing;
            result.entries.append(photo);
        }
        result.entries.last().state = status::exact;
        auto cancelled = result;
        storage::match_pictures(result, images, {}, read);
        QCOMPARE(result.picture_comparisons, storage::max_picture_comparisons);
        QVERIFY(result.pictures_limited);
        QCOMPARE(result.entries.last().state, status::exact);
        QCOMPARE(result.count(status::similar), 0);
        const control stop{[&] { return cancelled.picture_comparisons >= 7; }, {}};
        storage::match_pictures(cancelled, images, stop, read);
        QCOMPARE(cancelled.picture_comparisons, 7);
        QVERIFY(!cancelled.pictures_limited);
    }

    void original_album_with_renamed_and_resized_photos() {
        folders tree;
        QVERIFY(QDir(tree.target).mkdir("1998"));
        for (int i = 0; i < 120; ++i) {
            const auto image = photograph(i);
            const auto original = tree.source + "/IMG_" + QString::number(i) + ".png";
            const auto other = tree.target + "/1998/" + QString::number(i + 1000) + ".png";
            QVERIFY(image.save(original));
            if (i < 84)
                QVERIFY(QFile::copy(original, other));
            else if (i < 95)
                QVERIFY(image.scaled(64, 48, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).save(other));
        }
        const auto plan = tree.check();
        QVERIFY2(plan.ready(), qPrintable(plan.error));
        QCOMPARE(plan.count(status::exact), 84);
        QCOMPARE(plan.count(status::similar), 11);
        QCOMPARE(plan.count(status::missing), 25);
        const auto done = copy_selected(plan, missing(plan));
        QVERIFY2(done.ready(), qPrintable(done.error));
        QCOMPARE(done.count(status::copied), 25);
        QCOMPARE(QDir(tree.source).entryList(QDir::Files).size(), 120);
        QCOMPARE(QDir(tree.target + "/1998").entryList(QDir::Files).size(), 95);
        QCOMPARE(QDir(tree.target).entryList(QDir::Files).size(), 25);
        const auto updated = tree.check();
        QCOMPARE(updated.count(status::exact), 109);
        QCOMPARE(updated.count(status::similar), 11);
        QCOMPARE(updated.count(status::missing), 0);
    }

private:
    static bool wrong_selection_rejected(const report &plan) {
        return !copy_selected(plan, {-1}).ready() && !copy_selected(plan, {int(plan.entries.size())}).ready();
    }
};

QTEST_GUILESS_MAIN(ArchiveTest)
#include "archive_test.moc"
