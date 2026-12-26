#include <algorithm>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "Manager.h"
#include "SqliteHelpers.h"

namespace {
app_record steam_card(const QString &name, const QString &app_id) {
    app_record record;
    record.name = name;
    record.target_kind = "steam";
    record.path = app_id;
    return record;
}

bool write_file(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size() && file.flush();
}
}

class CatalogTest : public QObject {
    Q_OBJECT
private slots:
    void discovery_offers_one_launch_configuration_per_target() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        app_record application;
        application.name = "Example";
        application.path = temporary.filePath("example.exe");
        QVERIFY(write_file(application.path, {}));
        auto variant = application;
        variant.arguments = "--alternate";
        auto another = application;
        another.path = temporary.filePath("another.exe");
        QVERIFY(write_file(another.path, {}));

        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("library.db"));
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        const auto control = std::make_shared<discovery_control>();
        const discovery_inventory inventory{{application, variant, another}, {}, {}};
        manager.review_inventory(inventory, control, false);
        QCOMPARE(previews.size(), 1);
        const auto offered = previews.takeFirst().at(1).value<QVector<app_record>>();
        QCOMPARE(offered.size(), 2);
        QCOMPARE(offered.front().path, application.path);
        QVERIFY(offered.front().arguments.isEmpty());
        QCOMPARE(offered.back().path, another.path);

        const auto manual_id = manager.store->save_application(variant);
        manager.refresh();
        manager.review_inventory(inventory, control, false);
        QCOMPARE(previews.size(), 1);
        const auto rescanned = previews.takeFirst().at(1).value<QVector<app_record>>();
        QCOMPARE(rescanned.size(), 2);
        QCOMPARE(rescanned.front().path, variant.path);
        QCOMPARE(rescanned.front().arguments, variant.arguments);
        QCOMPARE(rescanned.back().path, another.path);

        const auto plain_id = manager.store->save_application(application);
        manager.refresh();
        manager.review_inventory(inventory, control, false);
        QCOMPARE(previews.size(), 1);
        const auto saved = manager.store->read().applications;
        QCOMPARE(saved.size(), 2);
        QCOMPARE(saved.front().id, manual_id);
        QCOMPARE(saved.front().arguments, variant.arguments);
        QCOMPARE(saved.back().id, plain_id);
        QVERIFY(saved.back().arguments.isEmpty());
    }

#ifdef Q_OS_WIN
    void package_update_uses_registration_and_preserves_relative_executables() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto packages = directory.filePath("WindowsApps/");
        const auto old_root = packages + "Example.Editor_1.0.0.0_x64__8wekyb3d8bbwe";
        const auto new_root = packages + "Example.Editor_2.0.0.0_x64__8wekyb3d8bbwe";
        const auto other = packages + "Example.Editor_2.0.0.0_x64__2p2nqsd0c76g0";
        for (const auto &root : {new_root, other}) {
            QVERIFY(QDir().mkpath(root + "/app/resources"));
            QVERIFY(write_file(root + "/app/Editor.exe", "GUI"));
            QVERIFY(write_file(root + "/app/resources/Editor.exe", "CLI"));
        }
        app_record gui;
        gui.id = 1;
        gui.name = "Work";
        gui.path = old_root + "/app/Editor.exe";
        gui.working_directory = old_root + "/app";
        gui.available = false;
        auto cli = gui;
        cli.id = 2;
        cli.path = old_root + "/app/resources/Editor.exe";
        cli.working_directory.clear();
        QSet<qint64> pending;
        QString family;
        const auto resolve = [&](const std::optional<QStringList> &roots) {
            pending.clear();
            return Application::windows_updates({gui, cli}, {}, pending, [&](const QString &key) {
                family = key;
                return roots;
            });
        };
        const auto updates = resolve(QStringList{new_root});
        QCOMPARE(family, QString("Example.Editor_8wekyb3d8bbwe"));
        QCOMPARE(updates.size(), 2);
        QCOMPARE(updates.front().new_path, new_root + "/app/Editor.exe");
        QCOMPARE(updates.front().new_directory, new_root + "/app");
        QCOMPARE(updates.back().new_path, new_root + "/app/resources/Editor.exe");
        QVERIFY(updates.back().new_directory.isEmpty());
        QVERIFY(resolve(QStringList{other}).isEmpty());
        QVERIFY(resolve(QStringList{old_root, new_root}).isEmpty());
        QCOMPARE(pending.size(), 2);
        QVERIFY(resolve(std::nullopt).isEmpty());
        QCOMPARE(pending.size(), 2);
        QVERIFY(resolve(QStringList{}).isEmpty());
        QVERIFY(pending.isEmpty());
        QVERIFY(QFile::remove(new_root + "/app/Editor.exe"));
        const auto remaining = resolve(QStringList{new_root});
        QCOMPARE(remaining.size(), 1);
        QCOMPARE(remaining.front().application_id, cli.id);
        QVERIFY(pending.contains(gui.id));
    }

    void scan_recovers_updated_executable_without_offering_a_second_card() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto old_root = directory.filePath("Editor/app-1.9.0");
        const auto new_root = directory.filePath("Editor/app-1.10.0");
        QVERIFY(QDir().mkpath(old_root + "/bin"));
        QVERIFY(QDir().mkpath(new_root + "/bin"));
        app_record saved;
        saved.name = "My editor";
        saved.path = old_root + "/bin/Editor.exe";
        saved.icon_path = directory.filePath("custom.png");
        saved.installation_directory = old_root;
        saved.executable_path = saved.path;
        saved.discovery_source = directory.filePath("Editor.lnk");
        saved.working_directory = old_root;
        saved.arguments = "--project personal";
        saved.favorite = true;
        saved.tags = {"Work"};
        saved.aliases = {"Edit"};
        QVERIFY(write_file(saved.path, "old"));
        Manager manager;
        manager.store = std::make_unique<Database>(directory.filePath("profile.db"));
        const auto id = manager.store->save_application(saved);
        manager.store->record_launch(id);
        workspace_item item;
        item.application_id = id;
        manager.store->save_workspace({0, "Desk", {item}});
        manager.store->save_scenario({0, "Start", {{id, 0, true, {}}}});
        manager.store->save_target_shortcut(false, id, "Ctrl+Alt+E");
        manager.refresh();
        const auto old_configuration = manager.catalog.applications.front().configuration_id;
        QVERIFY(QFile::remove(saved.path));
        app_record update;
        update.name = "Editor";
        update.path = new_root + "/bin/Editor.exe";
        update.discovery_source = directory.filePath("New Editor.lnk");
        update.arguments = "--default";
        QVERIFY(write_file(update.path, "new"));

        const auto control = std::make_shared<discovery_control>();
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        manager.review_inventory({{update}, {}, {}}, control, true);
        QCOMPARE(previews.size(), 1);
        const auto preview = previews.takeFirst();
        QVERIFY(preview.at(1).value<QVector<app_record>>().isEmpty());
        QVERIFY(preview.at(2).value<QVector<app_record>>().isEmpty());
        QVERIFY(preview.at(3).value<QVector<app_record>>().isEmpty());
        QCOMPARE(manager.store->read().applications.front().path, saved.path);
        inventory_choices choices;
        choices.updates = preview.at(5).value<QVector<path_relocation>>();
        QCOMPARE(choices.updates.size(), 1);
        manager.apply_catalog_preview({}, {}, control, import_conflict_policy::skip, {}, true, choices);
        const auto snapshot = manager.store->read();
        QCOMPARE(snapshot.applications.size(), 1);
        const auto &app = snapshot.applications.front();
        QCOMPARE(app.id, id);
        QVERIFY(app.configuration_id != old_configuration);
        QCOMPARE(app.path, update.path);
        QCOMPARE(app.name, saved.name);
        QCOMPARE(app.arguments, saved.arguments);
        QCOMPARE(app.working_directory, new_root);
        QCOMPARE(app.aliases, saved.aliases);
        QCOMPARE(app.tags, saved.tags);
        QVERIFY(app.discovery_sources.contains(saved.discovery_source));
        QVERIFY(app.discovery_sources.contains(update.discovery_source));
        QCOMPARE(app.installation_directory, new_root);
        QCOMPARE(app.executable_path, update.path);
        QCOMPARE(app.icon_path, saved.icon_path);
        QCOMPARE(app.launch_count, 1);
        QVERIFY(app.available && app.favorite);
        QCOMPARE(snapshot.workspaces.front().items.front().application_id, id);
        QCOMPARE(snapshot.scenarios.front().steps.front().application_id, id);
        QCOMPARE(snapshot.target_shortcuts.front().target_id, id);
        app_record launched;
        manager.launch_record(id, Application::launch_mode::launch, {launch_origin::workspace, 0, app.configuration_id},
                              {}, [&](const auto &record, auto) {
                                  launched = record;
                                  return 42;
                              });
        QCOMPARE(launched.path, update.path);
        QCOMPARE(launched.arguments, saved.arguments);
    }

    void recovery_needs_one_matching_newer_executable() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        app_record saved;
        saved.id = 7;
        saved.name = "Editor";
        saved.path = directory.filePath("Editor/app-1.0.0/bin/Editor.exe");
        saved.working_directory = directory.path();
        saved.available = false;
        const auto candidate = [&](const QString &relative) {
            auto record = saved;
            record.id = 0;
            record.path = directory.filePath(relative);
            record.available = true;
            return record;
        };
        const auto first = candidate("Editor/app-1.1.0/bin/Editor.exe");
        const auto second = candidate("Editor/app-1.2.0/bin/Editor.exe");
        const QVector<app_record> unrelated{
            candidate("Other/app-1.1.0/bin/Editor.exe"), candidate("Editor/app-1.1.0/resources/Editor.exe"),
            candidate("Editor/app-1.1.0/bin/Other.exe"), candidate("Editor/app-0.9.9/bin/Editor.exe")};
        for (const auto &record : unrelated + QVector<app_record>{first, second}) {
            QVERIFY(QDir().mkpath(QFileInfo(record.path).absolutePath()));
            QVERIFY(write_file(record.path, "fixture"));
        }
        QSet<qint64> pending;
        QVERIFY(Application::windows_updates({saved}, unrelated, pending).isEmpty());
        QVERIFY(pending.isEmpty());
        QVERIFY(Application::windows_updates({saved}, {first, second}, pending).isEmpty());
        QVERIFY(pending.contains(saved.id));
        auto variant = first;
        variant.arguments = "--other";
        const auto updates = Application::windows_updates({saved}, {first, variant}, pending);
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.front().new_path, first.path);
        QCOMPARE(updates.front().new_directory, saved.working_directory);
        saved.volume_unavailable = true;
        QVERIFY(Application::windows_updates({saved}, {first}, pending).isEmpty());
        saved.volume_unavailable = false;
        saved.running = true;
        QVERIFY(Application::windows_updates({saved}, {first}, pending).isEmpty());
        saved.running = false;
        saved.available = true;
        QVERIFY(Application::windows_updates({saved}, {first}, pending).isEmpty());
    }

    void scan_rechecks_updates_and_rolls_back_on_cancellation() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Manager manager;
        manager.store = std::make_unique<Database>(directory.filePath("profile.db"));
        app_record saved;
        saved.name = "Editor";
        saved.path = directory.filePath("Editor/1.0.0/Editor.exe");
        QVERIFY(QDir().mkpath(QFileInfo(saved.path).absolutePath()));
        const auto id = manager.store->save_application(saved);
        manager.refresh();
        auto updated = saved;
        updated.path = directory.filePath("Editor/2.0.0/Editor.exe");
        QVERIFY(QDir().mkpath(QFileInfo(updated.path).absolutePath()));
        QVERIFY(write_file(updated.path, "new"));
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        const auto client = std::make_shared<discovery_control>();
        client->additions_only = true;
        manager.review_inventory({{updated}, {}, {}}, client, true);
        QVERIFY(previews.takeFirst().at(5).value<QVector<path_relocation>>().isEmpty());
        manager.review_inventory({{updated}, {}, {}}, std::make_shared<discovery_control>(), true);
        inventory_choices choices;
        choices.updates = previews.takeFirst().at(5).value<QVector<path_relocation>>();
        QCOMPARE(choices.updates.size(), 1);
        const auto cancelled = std::make_shared<discovery_control>();
        const auto cancel = [&](qsizetype, qsizetype) { cancelled->phase.store(discovery_phase::cancelling); };
        QVERIFY_THROWS_EXCEPTION(DiscoveryCancelled,
                                 manager.apply_catalog_preview({steam_card("Other", "42")}, {}, cancelled,
                                                               import_conflict_policy::skip, cancel, true, choices));
        const auto unchanged = [&] {
            const auto records = manager.store->read().applications;
            QCOMPARE(records.size(), 1);
            QCOMPARE(records.front().id, id);
            QCOMPARE(records.front().path, saved.path);
        };
        unchanged();
        const auto apply = [&] {
            manager.apply_catalog_preview({}, {}, std::make_shared<discovery_control>(), import_conflict_policy::skip,
                                          {}, true, choices);
        };
        QVERIFY(write_file(saved.path, "original reappeared"));
        apply();
        unchanged();
        QVERIFY(QFile::remove(saved.path));
        QVERIFY(QFile::remove(updated.path));
        apply();
        unchanged();
    }
#endif

    void missing_steam_games_sharing_a_parent_use_their_own_volume_identity() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const QStorageInfo volume(temporary.path());
        QVERIFY(volume.isValid() && volume.isReady() && !volume.device().isEmpty());
        const auto root = normalized_path(volume.rootPath());
        const auto device = QString::fromLatin1(volume.device().toHex());
        auto removed = steam_card("Removed", "42");
        removed.installation_directory = temporary.filePath("removed");
        auto disconnected = steam_card("Disconnected", "43");
        disconnected.installation_directory = temporary.filePath("disconnected");
        Manager manager;
        manager.catalog.applications = {removed, disconnected};
        manager.verified_locations.insert(normalized_path(removed.installation_directory), QStringList{root, device});
        manager.verified_locations.insert(normalized_path(disconnected.installation_directory),
                                          QStringList{root, device + "00"});

        manager.poll(true);

        QCOMPARE(manager.monitor_state, operation_state::ready);
        QCOMPARE(manager.last_unavailable.size(), 2);
        QVERIFY(!manager.catalog.applications[0].volume_unavailable);
        QVERIFY(manager.catalog.applications[1].volume_unavailable);
    }

    void steam_cleanup_rechecks_observed_volume() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        auto game = steam_card("Game", "42");
        game.installation_directory = temporary.filePath("steamapps/common/game");
        game.discovery_source = temporary.filePath("steamapps/appmanifest_42.acf");
        QVERIFY(QDir().mkpath(game.installation_directory));
        QVERIFY(write_file(game.discovery_source, {}));

        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("library.db"));
        manager.store->save_application(game);
        manager.refresh();
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        const auto preview_cleanup = [&] {
            manager.review_inventory({}, std::make_shared<discovery_control>(), true);
            return previews.takeFirst().at(3).value<QVector<app_record>>();
        };
        const auto apply = [&](const QVector<app_record> &confirmed, const QVector<app_record> &cleanup) {
            manager.apply_catalog_preview({}, {}, std::make_shared<discovery_control>(), import_conflict_policy::skip,
                                          {}, true, inventory_choices{{}, confirmed, cleanup});
        };
        const auto observed = manager.verified_locations;
        const auto installation_key = normalized_path(game.installation_directory);
        auto disconnected = observed.value(installation_key).toStringList();
        QCOMPARE(disconnected.size(), 2);
        // Simulate the old mount root falling back to its parent while the game is absent.
        disconnected[0] = temporary.filePath("steamapps");
        manager.verified_locations.insert(installation_key, disconnected);
        QVERIFY(QDir().rmdir(game.installation_directory));
        QVERIFY(QFile::remove(game.discovery_source));

        QVERIFY(preview_cleanup().isEmpty());
        apply({}, {});
        QCOMPARE(manager.catalog.applications.size(), 1);
        QVERIFY(manager.catalog.applications.front().volume_unavailable);

        manager.verified_locations = observed;
        QVERIFY(QDir().mkpath(game.installation_directory));
        manager.poll(true);
        QVERIFY(manager.catalog.applications.front().available);
        QVERIFY(!manager.catalog.applications.front().volume_unavailable);
        QVERIFY(preview_cleanup().isEmpty());
        apply({}, {});
        QCOMPARE(manager.catalog.applications.size(), 1);

        QVERIFY(QDir().rmdir(game.installation_directory));
        manager.poll(true);
        const auto removal = manager.catalog.applications;
        QVERIFY(!removal.front().available);
        QVERIFY(!removal.front().volume_unavailable);

        // The old preview is no longer valid if the drive changes before confirmation.
        auto replacement = observed.value(installation_key).toStringList();
        replacement[1].append("00");
        manager.verified_locations.insert(installation_key, replacement);
        apply(removal, {});
        QCOMPARE(manager.catalog.applications.size(), 1);

        // A volume change delivered after the final poll must also stop automatic cleanup.
        manager.verified_locations = observed;
        const auto cleanup = preview_cleanup();
        QCOMPARE(cleanup.size(), 1);
        const auto change_after_poll = connect(&manager, &Manager::state_changed, &manager, [&] {
            manager.verified_locations.insert(installation_key, replacement);
        });
        apply({}, cleanup);
        disconnect(change_after_poll);
        QCOMPARE(manager.catalog.applications.size(), 1);

        manager.verified_locations = observed;
        apply({}, cleanup);
        QVERIFY(manager.catalog.applications.isEmpty());
    }

    void discovery_review_defers_all_writes_until_confirmation() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        auto installed = steam_card("Installed", "42");
        installed.installation_directory = temporary.filePath("previous-library/game");
        installed.executable_path = temporary.filePath("previous-library/game/game.exe");
        auto relocated = installed;
        relocated.installation_directory = temporary.filePath("relocated-library/game");
        relocated.executable_path = temporary.filePath("relocated-library/game/game.exe");
        relocated.discovery_source = temporary.filePath("relocated-library/steamapps/appmanifest_42.acf");
        const auto stale = steam_card("Stale", "43");
        const auto added = steam_card("New", "44");

        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("profile.db"));
        const auto installed_id = manager.store->save_application(installed);
        const auto stale_id = manager.store->save_application(stale);
        manager.refresh();
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        const discovery_inventory discovery{{relocated, added}, {}, {}};
        manager.review_inventory(discovery, std::make_shared<discovery_control>(), true);
        QCOMPARE(previews.size(), 1);
        const auto cleanup = previews.front().at(3).value<QVector<app_record>>();
        QCOMPARE(cleanup.size(), 1);
        QCOMPARE(cleanup.front().id, stale_id);
        const inventory_choices choices{discovery.records, {}, cleanup};
        const auto check_unchanged = [&] {
            const auto records = manager.store->read().applications;
            QCOMPARE(records.size(), 2);
            QCOMPARE(records.front().installation_directory, installed.installation_directory);
            QCOMPARE(records.front().executable_path, installed.executable_path);
            QCOMPARE(records.back().id, stale_id);
            QVERIFY(!manager.store->can_undo_removal());
        };
        check_unchanged();

        auto cancelled = std::make_shared<discovery_control>();
        const auto cancel_after_staging = [&](qsizetype, qsizetype) {
            auto expected = discovery_phase::running;
            QVERIFY(cancelled->phase.compare_exchange_strong(expected, discovery_phase::cancelling));
            cancelled->requested.store(true);
        };
        QSignalSpy reports(&manager, &Manager::discovery_report_ready);
        QVERIFY_THROWS_EXCEPTION(DiscoveryCancelled,
                                 manager.apply_catalog_preview({added}, {}, cancelled, import_conflict_policy::skip,
                                                               cancel_after_staging, true, choices));
        QCOMPARE(reports.size(), 1);
        QVERIFY(reports.takeFirst().front().toString().contains("changes were not saved"));
        check_unchanged();

        auto confirmed = std::make_shared<discovery_control>();
        bool reached_commit = false;
        const auto late_cancel = [&](qsizetype done, qsizetype total) {
            if (done != total)
                return;
            reached_commit = true;
            auto expected = discovery_phase::running;
            QVERIFY(!confirmed->phase.compare_exchange_strong(expected, discovery_phase::cancelling));
            QVERIFY(expected == discovery_phase::committing);
        };
        manager.apply_catalog_preview({added}, {}, confirmed, import_conflict_policy::skip, late_cancel, true, choices);
        QVERIFY(reached_commit);
        QCOMPARE(reports.size(), 1);
        QVERIFY(reports.takeFirst().front().toString().contains("Removed: 1."));
        const auto records = manager.store->read().applications;
        QCOMPARE(records.size(), 2);
        QCOMPARE(records.front().id, installed_id);
        QCOMPARE(records.front().installation_directory, relocated.installation_directory);
        QCOMPARE(records.front().executable_path, relocated.executable_path);
        QCOMPARE(records.front().discovery_source, relocated.discovery_source);
        QCOMPARE(records.back().path, added.path);
        QVERIFY(manager.store->can_undo_removal());
    }

#ifdef Q_OS_WIN
    void missing_shortcut_and_incomplete_registry_do_not_hide_steam_removal() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        auto game = steam_card("Game", "42");
        game.installation_directory = temporary.filePath("steamapps/common/game");
        game.discovery_source = temporary.filePath("steamapps/appmanifest_42.acf");
        QVERIFY(QDir().mkpath(game.installation_directory));
        QVERIFY(write_file(game.discovery_source, {}));
        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("profile.db"));
        const auto id = manager.store->save_application(game);
        manager.refresh();
        QVERIFY(QDir().rmdir(game.installation_directory));
        QVERIFY(QFile::remove(game.discovery_source));

        discovery_inventory inventory{{},
                                      {{"Broken shortcut", "Target is missing", discovery_issue_kind::missing_target},
                                       {"Registry", "Could not enumerate App Paths", discovery_issue_kind::error}},
                                      {discovery_source_kind::windows_registry}};
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        manager.review_inventory(inventory, std::make_shared<discovery_control>());
        QCOMPARE(previews.size(), 1);
        const auto removed = previews.takeFirst().at(2).value<QVector<app_record>>();
        QCOMPARE(removed.size(), 1);
        QCOMPARE(removed.front().id, id);

        inventory.incomplete_sources.insert(discovery_source_kind::steam);
        manager.review_inventory(inventory, std::make_shared<discovery_control>());
        QCOMPARE(previews.size(), 1);
        QVERIFY(previews.takeFirst().at(2).value<QVector<app_record>>().isEmpty());
    }
#endif

    void opening_library_merges_existing_duplicate_cards() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto profile_path = temporary.filePath("library.db");
        qint64 original_id = 0;
        qint64 duplicate_id = 0;
        qint64 other_profile_id = 0;
        qint64 other_arguments_id = 0;
        {
            Database db(profile_path);
            app_record browser;
            browser.name = "Browser";
            browser.path = temporary.filePath("chrome.exe");
            browser.tags = {"work"};
            original_id = db.save_application(browser);
            db.record_launch(original_id);
            const auto original = db.read().applications.front();
            const auto clone = [&]() {
                foradeck::SqliteStatement insert(db.get_connection(),
                                                 "INSERT INTO applications(name,configuration_id) VALUES(?,?);");
                insert.bind(1, original.name);
                insert.bind(2, original.configuration_id);
                insert.next();
                return sqlite3_last_insert_rowid(db.get_connection());
            };
            duplicate_id = clone();
            auto duplicate = original;
            duplicate.id = duplicate_id;
            duplicate.name = "Browser from scan";
            duplicate.aliases = {"Web"};
            duplicate.tags = {"research"};
            duplicate.favorite = true;
            QCOMPARE(db.save_application(duplicate), duplicate_id);
            db.record_launch(duplicate_id);
            db.record_launch(duplicate_id);
            db.save_target_shortcut(false, duplicate_id, "Ctrl+Alt+B");

            other_profile_id = clone();
            auto private_browser = original;
            private_browser.id = other_profile_id;
            private_browser.default_launch_profile = "private";
            QCOMPARE(db.save_application(private_browser), other_profile_id);

            browser.arguments = "--guest";
            other_arguments_id = db.save_application(browser);
            db.save_scenario({0, "Start research", {{duplicate_id, 25, true, "normal"}, {original_id, 0, false, {}}}});
            workspace_item browser_set;
            browser_set.application_id = duplicate_id;
            browser_set.reuse_existing = false;
            browser_set.browser_set = workspace_browser_set{false, {"https://example.org/research"}};
            db.save_workspace({0, "Research", {browser_set}});
            QCOMPARE(db.read().applications.size(), 4);
        }

        Manager manager(profile_path, std::make_shared<std::atomic<quint64>>(0));
        manager.initialize(1);
        QVERIFY(manager.store);
        const auto snapshot = manager.store->read();
        QCOMPARE(snapshot.applications.size(), 3);
        QCOMPARE(snapshot.applications.front().id, original_id);
        QCOMPARE(snapshot.applications.front().name, QString("Browser"));
        QCOMPARE(snapshot.applications.front().tags, QStringList({"research", "work"}));
        QVERIFY(snapshot.applications.front().aliases.contains("Browser from scan"));
        QVERIFY(snapshot.applications.front().aliases.contains("Web"));
        QVERIFY(snapshot.applications.front().favorite);
        QCOMPARE(snapshot.applications.front().launch_count, 3);
        QCOMPARE(snapshot.applications[1].id, other_profile_id);
        QCOMPARE(snapshot.applications[1].default_launch_profile, QString("private"));
        QCOMPARE(snapshot.applications[2].id, other_arguments_id);
        QCOMPARE(snapshot.applications[2].arguments, QString("--guest"));
        QCOMPARE(snapshot.target_shortcuts.size(), 1);
        QCOMPARE(snapshot.target_shortcuts.front().target_id, original_id);
        QCOMPARE(snapshot.target_shortcuts.front().sequence, QString("Ctrl+Alt+B"));
        QCOMPARE(snapshot.scenarios.size(), 1);
        QCOMPARE(snapshot.scenarios.front().steps.size(), 2);
        QCOMPARE(snapshot.scenarios.front().steps.front().application_id, original_id);
        QCOMPARE(snapshot.scenarios.front().steps.front().delay_ms, 25);
        QCOMPARE(snapshot.scenarios.front().steps.front().launch_profile, QString("normal"));
        QCOMPARE(snapshot.workspaces.size(), 1);
        QCOMPARE(snapshot.workspaces.front().items.size(), 1);
        const auto &saved_set = snapshot.workspaces.front().items.front();
        QCOMPARE(saved_set.application_id, original_id);
        QVERIFY(saved_set.browser_set);
        QCOMPARE(saved_set.browser_set->urls, QStringList({"https://example.org/research"}));

        manager.initialize(2);
        QVERIFY(manager.store);
        QCOMPARE(manager.store->read().applications.front().launch_count, 3);
    }

    void invalid_json_preserves_catalog_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<QString>("diagnostic");
        QTest::newRow("malformed") << QByteArray("{") << "offset";
        QTest::newRow("root-array") << QByteArray("[]") << "root";
        QTest::newRow("unsupported-format") << QByteArray(R"({"format":2,"applications":[]})") << "format";
        QTest::newRow("string-format") << QByteArray(R"({"format":"1","applications":[]})") << "format";
        QTest::newRow("invalid-collection") << QByteArray(R"({"format":1,"applications":{}})") << "applications";

        const auto invalid_record = [](const char *label, const QJsonValue &record, const QString &field) {
            const QJsonObject first{{"name", "Valid first card"}, {"path", "10"}, {"target_kind", "steam"}};
            const QJsonObject root{{"format", 1}, {"applications", QJsonArray{first, record}}};
            QTest::newRow(label) << QJsonDocument(root).toJson(QJsonDocument::Compact)
                                 << QString("Record 2, field %1:").arg(field);
        };
        const QJsonObject second{{"name", "Second"}, {"path", "20"}, {"target_kind", "steam"}};
        const auto invalid_field = [&](const char *label, const QString &field, const QJsonValue &value,
                                       const QString &reported_field) {
            auto row = second;
            row.insert(field, value);
            invalid_record(label, row, reported_field);
        };
        invalid_record("non-object", 1, "applications[]");
        invalid_record("missing-path", QJsonObject{{"name", "Missing target"}}, "path");
        invalid_field("blank-name", "name", "  ", "name");
        invalid_field("null-string", "arguments", QJsonValue::Null, "arguments");
        invalid_field("numeric-favorite", "favorite", 1, "favorite");
        invalid_field("tags-not-array", "tags", "work", "tags");
        invalid_field("invalid-tag", "tags", QJsonArray{"ok", "two words"}, "tags[2]");
        invalid_field("multiline-alias", "aliases", QJsonArray{"one\ntwo"}, "aliases");
        invalid_field("relative-workdir", "working_directory", "relative", "working_directory");
        invalid_field("steam-id-overflow", "path", "4294967296", "application");
        invalid_field("steam-arguments", "arguments", "--flag", "application");
        invalid_field("invalid-profile", "default_launch_profile", "profile:", "application");
        QByteArray oversized(R"({"format":1,"applications":[]})");
        oversized.append(QByteArray(32 * 1024 * 1024 + 1 - oversized.size(), ' '));
        QTest::newRow("byte-limit") << oversized << "32 MiB";
        QByteArray too_many(R"({"format":1,"applications":[)");
        too_many += QByteArray("{},").repeated(50000) + "{}]}";
        QTest::newRow("application-limit") << too_many << "50000";
    }

    void invalid_json_preserves_catalog() {
        QFETCH(QByteArray, contents);
        QFETCH(QString, diagnostic);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("catalog.json");
        QVERIFY(write_file(path, contents));
        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("profile.db"));
        const auto id = manager.store->save_application(steam_card("Existing", "30"));
        QSignalSpy previews(&manager, &Manager::preview_ready);
        QSignalSpy results(&manager, &Manager::result);
        manager.execute(
            7, "import", [&](Manager &worker) { worker.import_catalog(path); }, operation_error_source::filesystem);
        QCOMPARE(previews.size(), 0);
        QCOMPARE(results.size(), 1);
        const auto result = results.front().front().value<operation_result>();
        QCOMPARE(result.id, 7);
        QCOMPARE(result.state, operation_state::error);
        QCOMPARE(result.error.source, operation_error_source::validation);
        QVERIFY2(result.error.user_message.contains(diagnostic), qPrintable(result.error.user_message));
        const auto apps = manager.store->read().applications;
        QCOMPARE(apps.size(), 1);
        QCOMPARE(apps.front().id, id);
        QCOMPARE(apps.front().name, QString("Existing"));
    }

    void exports_preserve_active_profile_files_data() {
        QTest::addColumn<QString>("destination");
        QTest::addColumn<bool>("diagnostics");
        QTest::newRow("library") << QString("profile.db") << false;
        QTest::newRow("settings") << QString("settings.ini") << true;
        QTest::newRow("file-index") << QString("file-index.sqlite") << false;
        QTest::newRow("index-journal") << QString("file-index.sqlite-wal") << true;
        QTest::newRow("plugin-approvals") << QString("plugin-authorizations.ini") << false;
        QTest::newRow("restore-journal") << QString("profile.db.profile-restore.json") << true;
    }

    void exports_preserve_active_profile_files() {
        QFETCH(QString, destination);
        QFETCH(bool, diagnostics);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto database = temporary.filePath("profile.db");
        const auto path = temporary.filePath(destination);
        Manager manager;
        manager.store = std::make_unique<Database>(database);
        manager.store->save_application(steam_card("Kept", "10"));
        if (path != database)
            QVERIFY(write_file(path, "keep"));
        if (diagnostics)
            QVERIFY_THROWS_EXCEPTION(std::exception, manager.export_diagnostics(path, "{}"));
        else
            QVERIFY_THROWS_EXCEPTION(std::exception, manager.export_catalog(path));
        if (path != database) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), QByteArray("keep"));
        }
        manager.store.reset();
        Database reopened(database);
        QCOMPARE(reopened.read().applications.size(), 1);
    }

    void export_and_preview_card_metadata() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("profile.db"));
        app_record app;
        app.name = "Editor";
        app.path = temporary.filePath("editor.exe");
        app.arguments = "--open \"two words\"";
        app.working_directory = temporary.path();
        app.default_launch_profile = "profile:Default";
        app.tags = {"work"};
        app.aliases = {"first alias", "editor alias"};
        app.favorite = true;
        const auto id = manager.store->save_application(app);
        manager.store->record_launch(id);
        manager.catalog = manager.store->read();
        const auto path = temporary.filePath("catalog.json");
        manager.export_catalog(path);

        QFile export_file(path);
        QVERIFY(export_file.open(QIODevice::ReadOnly));
        const auto exported = QJsonDocument::fromJson(export_file.readAll()).object();
        QCOMPARE(exported.value("format").toInt(), 1);
        const auto cards = exported.value("applications").toArray();
        QCOMPARE(cards.size(), 1);
        const auto card = cards.first().toObject();
        QVERIFY(!card.contains("id"));
        QVERIFY(!card.contains("launch_count"));
        QVERIFY(!card.contains("last_launch"));
        export_file.close();

        Manager destination;
        destination.store = std::make_unique<Database>(temporary.filePath("destination.db"));
        QSignalSpy previews(&destination, &Manager::preview_ready);
        destination.import_catalog(path);
        QCOMPARE(previews.size(), 1);
        QVERIFY(destination.store->read().applications.isEmpty());
        const auto records = previews.front().at(1).value<QVector<app_record>>();
        QCOMPARE(records.size(), 1);
        const auto &preview = records.front();
        QCOMPARE(preview.name, app.name);
        QCOMPARE(preview.path, app.path);
        QCOMPARE(preview.target_kind, QString("executable"));
        QCOMPARE(preview.arguments, app.arguments);
        QCOMPARE(preview.working_directory, app.working_directory);
        QCOMPARE(preview.default_launch_profile, app.default_launch_profile);
        QCOMPARE(preview.tags, app.tags);
        QCOMPARE(preview.aliases, app.aliases);
        QCOMPARE(preview.favorite, app.favorite);
    }

    void legacy_catalog_with_only_required_fields() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto target = temporary.filePath("editor.exe");
        const QJsonObject app{{"name", "Editor"}, {"path", target}};
        const auto path = temporary.filePath("legacy.json");
        QVERIFY(write_file(path, QJsonDocument(QJsonObject{{"format", 1}, {"applications", QJsonArray{app}}})
                                     .toJson(QJsonDocument::Compact)));
        Manager manager;
        manager.store = std::make_unique<Database>(temporary.filePath("profile.db"));
        QSignalSpy previews(&manager, &Manager::preview_ready);
        manager.import_catalog(path);
        QCOMPARE(previews.size(), 1);
        const auto records = previews.front().at(1).value<QVector<app_record>>();
        QCOMPARE(records.size(), 1);
        QCOMPARE(manager.store->import_records(records).added, 1);
        const auto saved = manager.store->read().applications;
        QCOMPARE(saved.size(), 1);
        QCOMPARE(saved.front().target_kind, QString("executable"));
        QCOMPARE(saved.front().path, target);
        QCOMPARE(saved.front().name, QString("Editor"));
        QVERIFY(!saved.front().favorite);
        QVERIFY(saved.front().tags.isEmpty());
        QVERIFY(saved.front().aliases.isEmpty());
    }

    void duplicate_policy_for_existing_and_repeated_cards_data() {
        QTest::addColumn<bool>("replace");
        QTest::newRow("skip") << false;
        QTest::newRow("replace") << true;
    }

    void duplicate_policy_for_existing_and_repeated_cards() {
        QFETCH(bool, replace);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        auto original = steam_card("Original", "10");
        original.installation_directory = temporary.filePath("first-library/game");
        original.executable_path = temporary.filePath("first-library/game/game.exe");
        original.icon_path = temporary.filePath("first-library/game/icon.png");
        original.discovery_source = temporary.filePath("first-library/steamapps/appmanifest_10.acf");
        const auto id = db.save_application(original);
        db.record_launch(id);
        const auto last_launch = db.read().applications.front().last_launch;
        const auto scenario_id = db.save_scenario({0, "Session", {{id, 230, true, {}}}});
        auto updated = steam_card("Imported", original.path);
        updated.tags = {"new-tag"};
        updated.aliases = {"new alias"};
        updated.favorite = true;
        auto first = steam_card("First", "20");
        auto last = first;
        last.name = "Last";
        const auto counts =
            db.import_records({updated, first, last}, nullptr, {}, nullptr,
                              replace ? import_conflict_policy::replace_metadata : import_conflict_policy::skip);
        QCOMPARE(counts.added, 1);
        QCOMPARE(counts.updated, replace ? 2 : 0);
        QCOMPARE(counts.duplicates, replace ? 0 : 2);
        const auto snapshot = db.read();
        QCOMPARE(snapshot.applications.size(), 2);
        const auto &existing = snapshot.applications.front();
        const auto &expected = replace ? updated : original;
        QCOMPARE(existing.id, id);
        QCOMPARE(existing.name, expected.name);
        QCOMPARE(existing.tags, expected.tags);
        QCOMPARE(existing.aliases, expected.aliases);
        QCOMPARE(existing.favorite, expected.favorite);
        QCOMPARE(existing.installation_directory, original.installation_directory);
        QCOMPARE(existing.executable_path, original.executable_path);
        QCOMPARE(existing.icon_path, original.icon_path);
        QCOMPARE(existing.discovery_sources, QStringList{original.discovery_source});
        QCOMPARE(existing.launch_count, 1);
        QCOMPARE(existing.last_launch, last_launch);
        QCOMPARE(snapshot.applications.back().name, replace ? last.name : first.name);
        QCOMPARE(snapshot.scenarios.size(), 1);
        QCOMPARE(snapshot.scenarios.front().id, scenario_id);
        QCOMPARE(snapshot.scenarios.front().steps.size(), 1);
        QCOMPARE(snapshot.scenarios.front().steps.front().application_id, id);
    }

    void bulk_metadata_preserves_mixed_assignments_and_rolls_back_stale_selection() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        auto first = steam_card("First", "10");
        first.tags = {"private", "Shared"};
        first.favorite = true;
        const auto first_id = db.save_application(first);
        auto second = steam_card("Second", "20");
        second.tags = {"Shared"};
        const auto second_id = db.save_application(second);
        db.update_metadata({first_id, second_id}, {"added"}, {"SHARED"}, -1);
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.update_metadata({first_id, 99999}, {"lost"}, {}, 0));
        const auto snapshot = db.read();
        QCOMPARE(snapshot.applications.size(), 2);
        QCOMPARE(snapshot.applications.front().tags, (QStringList{"added", "private"}));
        QVERIFY(snapshot.applications.front().favorite);
        QCOMPARE(snapshot.applications.back().tags, QStringList{"added"});
        QVERIFY(!snapshot.applications.back().favorite);
        QVERIFY(!snapshot.tags.contains("lost"));
    }

    void undo_keeps_intervening_tag_changes() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        auto removed = steam_card("Removed", "10");
        removed.tags = {"work", "retired"};
        const auto id = db.save_application(removed);
        db.remove_application(id);
        db.save_tag("work", "renamed");
        db.remove_tag("retired");
        db.undo_removal();
        const auto restored = db.read();
        QCOMPARE(restored.tags, QStringList{"renamed"});
        QCOMPARE(restored.applications.size(), 1);
        QCOMPARE(restored.applications.front().tags, QStringList{"renamed"});
    }

    void undo_restores_metadata_shortcut_and_ordered_scenario_steps() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        auto removed = steam_card("Removed", "10");
        removed.tags = {"work"};
        removed.aliases = {"first", "second"};
        removed.favorite = true;
        const auto id = db.save_application(removed);
        const auto keep_id = db.save_application(steam_card("Kept", "20"));
        db.save_scenario({0, "Session", {{id, 50, false, "private"}, {keep_id, 20, true, {}}, {id, 0, true, {}}}});
        db.record_launch(id);
        db.save_target_shortcut(false, id, "Ctrl+Alt+T");
        const auto before = db.read();
        db.remove_application(id);
        QVERIFY(db.can_undo_removal());
        const auto after = db.read();
        QCOMPARE(after.applications.size(), 1);
        QCOMPARE(after.applications.front().id, keep_id);
        QVERIFY(after.target_shortcuts.isEmpty());
        QCOMPARE(after.scenarios.size(), 1);
        QCOMPARE(after.scenarios.front().steps.size(), 1);
        QCOMPARE(after.scenarios.front().steps.front().application_id, keep_id);

        db.undo_removal();
        QVERIFY(!db.can_undo_removal());
        const auto restored = db.read();
        QCOMPARE(restored.applications.size(), 2);
        const auto &app = restored.applications.front();
        QCOMPARE(app.id, id);
        QCOMPARE(app.name, removed.name);
        QCOMPARE(app.tags, removed.tags);
        QCOMPARE(app.aliases, removed.aliases);
        QVERIFY(app.favorite);
        QCOMPARE(app.launch_count, 1);
        QCOMPARE(app.last_launch, before.applications.front().last_launch);
        QCOMPARE(restored.target_shortcuts.size(), 1);
        QCOMPARE(restored.target_shortcuts.front().target_id, id);
        QCOMPARE(restored.target_shortcuts.front().sequence, QString("Ctrl+Alt+T"));
        QCOMPARE(restored.scenarios.size(), 1);
        const auto &steps = restored.scenarios.front().steps;
        const auto &expected = before.scenarios.front().steps;
        QCOMPARE(steps.size(), expected.size());
        for (qsizetype i = 0; i < steps.size(); ++i) {
            QCOMPARE(steps[i].application_id, expected[i].application_id);
            QCOMPARE(steps[i].delay_ms, expected[i].delay_ms);
            QCOMPARE(steps[i].enabled, expected[i].enabled);
            QCOMPARE(steps[i].launch_profile, expected[i].launch_profile);
        }
    }

    void undo_restores_unchanged_workspace_resources_only() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        app_record chrome;
        chrome.name = "Chrome";
        chrome.path = temporary.filePath("chrome.exe");
        const auto browser_id = db.save_application(chrome);
        auto edge = chrome;
        edge.name = "Edge";
        edge.path = temporary.filePath("msedge.exe");
        const auto replacement_id = db.save_application(edge);
        workspace_item application;
        application.application_id = browser_id;
        auto browser_set = application;
        browser_set.reuse_existing = false;
        browser_set.browser_set = workspace_browser_set{false, {"https://example.org/"}};
        const auto workspace_id =
            db.save_workspace({0, "Workspace", {application, browser_set, browser_set, application}});
        const auto deleted_workspace_id = db.save_workspace({0, "Deleted", {browser_set}});

        db.remove_application(browser_id);
        db.remove_workspace(deleted_workspace_id);
        auto workspace = db.read().workspaces.front();
        QCOMPARE(workspace.id, workspace_id);
        QCOMPARE(workspace.items[0].application_id, 0);
        QCOMPARE(workspace.items[1].application_id, 0);
        workspace.items[2].browser_set->urls = {"https://example.net/edited"};
        workspace.items[3].application_id = replacement_id;
        db.save_workspace(workspace);

        db.undo_removal();
        const auto restored = db.read();
        QCOMPARE(restored.workspaces.size(), 1);
        const auto &items = restored.workspaces.front().items;
        QCOMPARE(items[0].application_id, browser_id);
        QCOMPARE(items[1].application_id, browser_id);
        QCOMPARE(items[1].browser_set, browser_set.browser_set);
        QCOMPARE(items[2].application_id, 0);
        QCOMPARE(items[2].browser_set, workspace.items[2].browser_set);
        QCOMPARE(items[3].application_id, replacement_id);
    }

#ifdef Q_OS_WIN
    void windows_launch_validation_accepts_missing_supported_targets_only() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        app_record file;
        file.name = "Document";
        file.path = temporary.filePath("document.pdf");
        QVERIFY(write_file(file.path, "test"));

        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.import_records({file}));
        QVERIFY(!Application::target_available(file));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
                                 Application::launch_application(file, Application::launch_mode::launch));

        file.name = "Portable program";
        file.path = temporary.filePath("program.EXE");
        QCOMPARE(db.import_records({file}).added, 1);
        QVERIFY(!Application::target_available(file));
    }
#endif

    void moved_folder_recovery_rechecks_files_and_preserves_card_identity() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto old_root = directory.filePath("old");
        const auto new_root = directory.filePath("moved");
        QVERIFY(QDir().mkpath(new_root));
        Database db(directory.filePath("profile.db"));
        app_record app;
        app.name = "Editor";
        app.path = QDir(old_root).filePath("editor.exe");
        app.working_directory = old_root;
        app.arguments = "--offline";
        app.favorite = true;
        app.tags = {"work"};
        const auto editor_id = db.save_application(app);
        db.record_launch(editor_id);
        const auto scenario_id = db.save_scenario({0, "Desk", {{editor_id, 0, true, {}}}});
        auto second = app;
        second.name = "Viewer";
        second.path = QDir(old_root).filePath("viewer.exe");
        db.save_application(second);
        auto neighbor = app;
        neighbor.name = "Outside";
        neighbor.path = directory.filePath("old-other/editor.exe");
        db.save_application(neighbor);

        for (const auto &name : {"editor.exe", "viewer.exe"}) {
            QFile file(QDir(new_root).filePath(name));
            QVERIFY(write_file(file.fileName(), "fixture"));
#ifdef Q_OS_LINUX
            QVERIFY(file.setPermissions(file.permissions() | QFileDevice::ExeOwner));
#endif
        }
        const auto preview = db.preview_relocation(old_root, new_root);
        QCOMPARE(preview.size(), 2);
        for (const auto &candidate : preview) {
            QVERIFY(candidate.issue.isEmpty());
            QCOMPARE(candidate.new_directory, new_root);
        }
        const auto editor = std::ranges::find(preview, editor_id, &path_relocation::application_id);
        QVERIFY(editor != preview.end());
        QCOMPARE(editor->new_path, QDir(new_root).filePath("editor.exe"));

        // The second replacement disappears after preview. Applying the batch must roll back the first.
        const auto viewer = std::ranges::find(preview, QString("Viewer"), &path_relocation::name);
        QVERIFY(viewer != preview.end());
        QVERIFY(QFile::remove(viewer->new_path));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.apply_relocation({*editor, *viewer}));
        const auto unchanged = db.read().applications;
        const auto original = std::ranges::find(unchanged, editor_id, &app_record::id);
        QVERIFY(original != unchanged.end());
        QCOMPARE(original->path, app.path);
        db.apply_relocation({*editor});
        const auto recovered = db.read();
        const auto moved = std::ranges::find(recovered.applications, editor_id, &app_record::id);
        QVERIFY(moved != recovered.applications.end());
        QCOMPARE(moved->path, editor->new_path);
        QCOMPARE(moved->working_directory, new_root);
        QCOMPARE(moved->arguments, app.arguments);
        QCOMPARE(moved->tags, app.tags);
        QVERIFY(moved->favorite);
        QCOMPARE(moved->launch_count, 1);
        QCOMPARE(recovered.scenarios.size(), 1);
        QCOMPARE(recovered.scenarios.front().id, scenario_id);
        QCOMPARE(recovered.scenarios.front().steps.size(), 1);
        QCOMPARE(recovered.scenarios.front().steps.front().application_id, editor_id);
    }

#ifdef Q_OS_LINUX
    void moved_activation_only_entry_checks_launch_overrides() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto old_root = directory.filePath("old");
        const auto new_root = directory.filePath("moved");
        QVERIFY(QDir().mkpath(new_root));
        Database db(directory.filePath("profile.db"));
        app_record app;
        app.name = "Editor";
        app.path = QDir(old_root).filePath("org.example.Editor.desktop");
        app.arguments = "--custom";
        db.save_application(app);
        const auto replacement = QDir(new_root).filePath("org.example.Editor.desktop");
        const QByteArray header = "[Desktop Entry]\nType=Application\nName=Editor\nDBusActivatable=true\n";
        QVERIFY(write_file(replacement, header));
        auto preview = db.preview_relocation(old_root, new_root);
        QCOMPARE(preview.size(), 1);
        QVERIFY(!preview.front().issue.isEmpty());

        QVERIFY(write_file(replacement,
                           header + "Exec=\"" + QFile::encodeName(QCoreApplication::applicationFilePath()) + "\"\n"));
        preview = db.preview_relocation(old_root, new_root);
        QCOMPARE(preview.size(), 1);
        QVERIFY2(preview.front().issue.isEmpty(), qPrintable(preview.front().issue));
        QVERIFY(write_file(replacement, header));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.apply_relocation(preview));
        QCOMPARE(db.read().applications.front().path, app.path);
    }

    void moved_desktop_entry_requires_a_valid_replacement_data() {
        QTest::addColumn<bool>("change_after_preview");
        QTest::addColumn<bool>("missing_directory");
        QTest::newRow("invalid-at-preview") << false << false;
        QTest::newRow("invalidated-after-preview") << true << false;
        QTest::newRow("missing-default-directory") << false << true;
        QTest::newRow("removed-default-directory") << true << true;
    }

    void moved_desktop_entry_requires_a_valid_replacement() {
        QFETCH(bool, change_after_preview);
        QFETCH(bool, missing_directory);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto old_root = directory.filePath("old");
        const auto new_root = directory.filePath("moved");
        QVERIFY(QDir().mkpath(new_root));
        Database db(directory.filePath("profile.db"));
        app_record app;
        app.name = "Editor";
        app.path = QDir(old_root).filePath("org.example.Editor.desktop");
        const auto id = db.save_application(app);

        const auto replacement = QDir(new_root).filePath("org.example.Editor.desktop");
        const QByteArray header = "[Desktop Entry]\nType=Application\nName=Editor\n";
        // An entry that activates over D-Bus does not require an Exec fallback.
        const auto valid_entry = header + "DBusActivatable=true\n";
        const auto missing = QFile::encodeName(directory.filePath("removed"));
        const auto broken_entry = missing_directory ? header + "Exec=\"" +
                                                          QFile::encodeName(QCoreApplication::applicationFilePath()) +
                                                          "\"\nPath=" + missing + "\n"
                                                    : header + "Exec=\"" + missing + "\"\n";
        QVERIFY(write_file(replacement, change_after_preview ? valid_entry : broken_entry));
        const auto preview = db.preview_relocation(old_root, new_root);
        QCOMPARE(preview.size(), 1);
        QCOMPARE(preview.front().application_id, id);
        if (change_after_preview) {
            QVERIFY2(preview.front().issue.isEmpty(), qPrintable(preview.front().issue));
            QVERIFY(write_file(replacement, broken_entry));
            QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.apply_relocation(preview));
        } else {
            QVERIFY2(!preview.front().issue.isEmpty(), "An unavailable replacement was offered.");
        }
        QCOMPARE(db.read().applications.front().path, app.path);

        QVERIFY(write_file(replacement, valid_entry + "Path=" + missing + "\n"));
        const auto valid_preview = db.preview_relocation(old_root, new_root);
        QCOMPARE(valid_preview.size(), 1);
        QVERIFY2(valid_preview.front().issue.isEmpty(), qPrintable(valid_preview.front().issue));
        db.apply_relocation(valid_preview);
        QCOMPARE(db.read().applications.front().path, replacement);
    }
#endif

    void undo_conflicts_preserve_intervening_changes_data() {
        QTest::addColumn<bool>("edit_scenario");
        QTest::newRow("linked-scenario-edited") << true;
        QTest::newRow("launch-configuration-readded") << false;
    }

    void undo_conflicts_preserve_intervening_changes() {
        QFETCH(bool, edit_scenario);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        const auto first_id = db.save_application(steam_card("First", "10"));
        const auto second_id = db.save_application(steam_card("Second", "20"));
        const auto keep_id = db.save_application(steam_card("Kept", "30"));
        const auto scenario_id = db.save_scenario({0, "Session", {{first_id, 0, true, {}}, {keep_id, 50, true, {}}}});
        db.remove_applications({first_id, second_id});
        qint64 replacement_id = 0;
        if (edit_scenario)
            db.save_scenario({scenario_id, "Session", {{keep_id, 200, true, {}}}});
        else
            replacement_id = db.save_application(steam_card("Replacement", "20"));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.undo_removal());
        const auto snapshot = db.read();
        QCOMPARE(snapshot.applications.size(), edit_scenario ? 1 : 2);
        QCOMPARE(snapshot.applications.front().id, keep_id);
        if (!edit_scenario) {
            QCOMPARE(snapshot.applications.back().id, replacement_id);
            QCOMPARE(snapshot.applications.back().name, QString("Replacement"));
        }
        QCOMPARE(snapshot.scenarios.size(), 1);
        QCOMPARE(snapshot.scenarios.front().steps.size(), 1);
        QCOMPARE(snapshot.scenarios.front().steps.front().application_id, keep_id);
        QCOMPARE(snapshot.scenarios.front().steps.front().delay_ms, edit_scenario ? 200 : 50);
    }
};

QTEST_GUILESS_MAIN(CatalogTest)
#include "catalog_test.moc"
