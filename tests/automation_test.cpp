#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QtConcurrentRun>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include "appearance.h"
#include "Database.h"
#include "DesktopService.h"
#include "PluginPresentation.h"
#include "ProfileBackup.h"
#include "ProfileSchema.h"
#include "ProfileSettings.h"
#include "SqliteHelpers.h"
#include "UiRegistry.h"
#include "workspace_automation.h"
#include "workspace_window_fixture.h"

namespace {
app_record client(const QString &path = QCoreApplication::applicationFilePath()) {
    app_record result;
    result.name = "Client";
    result.path = path;
    result.id = 1;
    result.target_kind = "executable";
    return result;
}

workspace_condition automatic_condition() {
    workspace_condition rule;
    rule.manual = false;
    rule.timeout_seconds = 3;
    rule.application_key = workspace_application_key(client().path);
    rule.window_class = "Fixture";
    rule.button = {"action", "Button", "main", "Container", "Connect"};
    rule.status = {"connection", "Text", "main", "Container", "Offline"};
    rule.ready_text = "Online";
    return rule;
}

workspace_record morning(const workspace_condition &rule) {
    workspace_item source;
    source.application_id = 1;
    source.condition = rule;
    workspace_item link;
    link.kind = workspace_item_kind::url;
    link.target = "https://example.invalid/after";
    link.requires_ready = true;
    return {0, "Morning", {source, link}};
}

std::unique_ptr<FakeBackend> desktop_with_client() {
    workspace_window window{1, 42, 900, client().path, "Fixture", {30, 40, 350, 260}};
    return std::make_unique<FakeBackend>(workspace_desktop{true, false, {}, {}, {window}});
}

auto no_launch = [](const auto &...) { return quint64{0}; };
}

class AutomationTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QCoreApplication::setApplicationVersion("1.0.0"); }

    void condition_contract() {
        auto rule = automatic_condition();
        const auto json = foradeck::workspace_condition_json(rule);
        QCOMPARE(foradeck::workspace_condition_from_json(json), std::optional{rule});
        auto invalid = json;
        invalid.insert("timeout_seconds", "60");
        QVERIFY(!foradeck::workspace_condition_from_json(invalid));
        invalid = json;
        invalid.insert("mode", "manual");
        QVERIFY(!foradeck::workspace_condition_from_json(invalid));
        invalid = json;
        invalid.insert("unexpected", true);
        QVERIFY(!foradeck::workspace_condition_from_json(invalid));
        rule.ready_text = rule.status.label;
        QVERIFY(!foradeck::valid_workspace_condition(rule));
        auto workspace = morning({});
        QVERIFY(foradeck::workspace_record_issue(workspace).isEmpty());
        std::swap(workspace.items[0], workspace.items[1]);
        QVERIFY(!foradeck::workspace_record_issue(workspace).isEmpty());
        workspace = morning({});
        workspace.items.front().requires_ready = true;
        QVERIFY(!foradeck::workspace_record_issue(workspace).isEmpty());
        workspace = morning({});
        workspace.items.append(workspace.items.front());
        QVERIFY(!foradeck::workspace_record_issue(workspace).isEmpty());
        workspace = morning({});
        workspace.items.front().enabled = false;
        QVERIFY(!foradeck::workspace_record_issue(workspace).isEmpty());
    }

    void migrate_backup_restore() {
        QTemporaryDir directory;
        const auto db_path = directory.filePath("profile.db");
        const auto archive = directory.filePath("morning.foradeckprofile");
        const auto settings = directory.filePath("settings.ini");
        {
            Database database(db_path);
            auto app = client();
            app.id = 0;
            QCOMPARE(database.save_application(app), 1);
            auto old = morning({});
            old.items[0].condition.reset();
            old.items[1].requires_ready = false;
            database.save_workspace(old);
            foradeck::sqlite_execute(
                database.get_connection(),
                "DROP TABLE file_collection; DROP TABLE workspace_condition; PRAGMA user_version=12;");
        }
        workspace_record expected;
        {
            Database database(db_path);
            QCOMPARE(database.schema_version(), foradeck::profile_schema_version);
            auto record = database.read().workspaces.front();
            QVERIFY(!record.items[0].condition);
            QVERIFY(!record.items[1].requires_ready);
            record.items[0].condition = automatic_condition();
            record.items[1].requires_ready = true;
            database.save_workspace(record);
            QCOMPARE(database.read().workspaces.front(), record);
            expected = record;
        }
        {
            QSettings source(settings, QSettings::IniFormat);
            source.setValue("automation/login_workspace", expected.id);
            source.setValue("automation/login_consent", "local");
        }
        ProfileBackup::create(archive, db_path, settings);
        const auto manifest = ProfileBackup::inspect(archive);
        QCOMPARE(manifest.counts.value("workspace_condition"), 2);
        {
            Database database(db_path);
            database.remove_application(1);
            const auto orphan = database.read().workspaces.front();
            QCOMPARE(orphan.items[0].application_id, 0);
            QVERIFY(orphan.items[0].condition);
            QVERIFY(orphan.items[1].requires_ready);
            database.remove_workspace(expected.id);
            foradeck::SqliteStatement rows(database.get_connection(), "SELECT COUNT(*) FROM workspace_condition;");
            QVERIFY(rows.next());
            QCOMPARE(rows.number(0), 0);
        }
        ProfileBackup::restore(archive, db_path, settings, manifest.fingerprint);
        Database restored(db_path);
        QCOMPARE(restored.read().workspaces.front(), expected);
        QVERIFY(!QSettings(settings, QSettings::IniFormat).contains("automation/login_workspace"));
        foradeck::sqlite_execute(restored.get_connection(), "UPDATE workspace_condition SET rule='{}';");
        QVERIFY_THROWS_EXCEPTION(std::exception, foradeck::validate_profile(restored.get_connection()));
    }

    void readiness_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<int>("openings");
        QTest::addColumn<int>("presses");
        QTest::newRow("already connected") << "active" << 1 << 0;
        QTest::newRow("connection delayed") << "delayed" << 1 << 1;
        QTest::newRow("lost immediately before opening") << "lost" << 0 << 0;
        QTest::newRow("missing or duplicate button") << "timeout" << 0 << 0;
        QTest::newRow("action failed") << "failed" << 0 << 0;
        QTest::newRow("no automatic support") << "unsupported" << 0 << 0;
        QTest::newRow("cancel before ready") << "cancel" << 0 << 1;
    }

    void readiness() {
        QFETCH(QString, mode);
        QFETCH(int, openings);
        QFETCH(int, presses);
        std::atomic_int samples = 0;
        std::atomic_int invocations = 0;
        QVector<QUrl> opened;
        WorkspaceCoordinator runs(desktop_with_client(), no_launch, [&](const QUrl &url) {
            opened.append(url);
            return true;
        });
        runs.set_condition_probe([&](const auto &, const auto &, const bool press, const auto &current) {
            const auto count = ++samples;
            if (!current() || mode == "failed")
                return workspace_observation::failed;
            if (mode == "unsupported")
                return workspace_observation::unavailable;
            if (mode == "timeout" || (mode == "lost" && count > 1))
                return workspace_observation::waiting;
            if (mode == "delayed" || mode == "cancel") {
                if (press) {
                    ++invocations;
                    return workspace_observation::invoked;
                }
                if (count < 3)
                    return workspace_observation::waiting;
            }
            return workspace_observation::ready;
        });
        auto rule = automatic_condition();
        if (mode == "timeout")
            rule.timeout_seconds = 1;
        const auto id = runs.prepare(morning(rule), {client()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        if (mode == "cancel") {
            QTRY_VERIFY(runs.report()[0].condition_invoked);
            runs.cancel();
            QTest::qWait(400);
        }
        QTRY_VERIFY(!runs.active());
        QCOMPARE(opened.size(), openings);
        QCOMPARE(invocations.load(), presses);
        QCOMPARE(runs.report()[1].requested, openings == 1);
        QCOMPARE(runs.report()[1].opened, openings == 1);
        if (openings) {
            QVERIFY(samples >= 2);
            QVERIFY(runs.report()[0].condition_confirmed);
            QVERIFY(runs.report()[1].accepted_ms >= runs.report()[0].condition_ms);
            QCOMPARE(runs.outcome(), workspace_outcome::completed);
        } else if (mode == "cancel") {
            QCOMPARE(runs.outcome(), workspace_outcome::cancelled);
        } else {
            QCOMPARE(runs.report()[1].state, workspace_step_state::skipped);
            QCOMPARE(runs.outcome(), workspace_outcome::partial);
        }
        const auto report = QJsonDocument(runs.diagnostics()).toJson();
        QVERIFY(report.contains("condition_confirmed"));
        QVERIFY(!report.contains("example.invalid"));
        QVERIFY(!report.contains("Offline"));
    }

    void manual_approval_is_run_local() {
        int requests = 0;
        WorkspaceCoordinator runs(desktop_with_client(), no_launch, [&](const auto &) {
            ++requests;
            return true;
        });
        QSignalSpy asked(&runs, &WorkspaceCoordinator::readiness_requested);
        quint64 previous = 0;
        for (const bool accept : {true, false}) {
            const auto id = runs.prepare(morning({}), {client()});
            QTRY_VERIFY(runs.awaiting_confirmation());
            QVERIFY(runs.start(id));
            QTRY_VERIFY(runs.awaiting_readiness());
            runs.confirm_readiness(previous, true);
            QVERIFY(runs.awaiting_readiness());
            runs.confirm_readiness(id, accept);
            QTRY_VERIFY(!runs.active());
            QCOMPARE(requests, 1);
            previous = id;
        }
        QCOMPARE(asked.count(), 2);
    }

    void cancelled_probe_does_not_authorize_later_run() {
        int requests = 0;
        std::atomic_bool entered = false;
        WorkspaceCoordinator runs(desktop_with_client(), no_launch, [&](const auto &) {
            ++requests;
            return true;
        });
        runs.set_condition_probe([&](const auto &...) {
            entered = true;
            QThread::msleep(150);
            return workspace_observation::ready;
        });
        auto id = runs.prepare(morning(automatic_condition()), {client()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(entered.load());
        runs.cancel();
        id = runs.prepare(morning({}), {client()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(runs.awaiting_readiness());
        QCOMPARE(requests, 0);
        runs.cancel();
    }

    void recording_controls_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("light") << "light";
        QTest::newRow("dark") << "dark";
    }

    void recording_controls() {
        QFETCH(QString, theme);
        QTemporaryDir directory;
        const auto path = directory.filePath("profile.db");
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("appearance/theme", theme);
        settings.setValue("onboarding/completed", false);
        settings.sync();
        appearance::apply(settings);
        {
            Database database(path);
            auto app = client();
            app.id = 0;
            QCOMPARE(database.save_application(app), 1);
        }
        DesktopService service(nullptr, directory.path(), path);
        QTRY_VERIFY(service.is_ready());
        QWidget owner;
        owner.show();
        PluginPresentation presentation(&service);
        presentation.set_main_window(&owner);
        ui_context context;
        context.settings = &service.settings;
        context.service = &service;
        context.window = &owner;
        auto draft = morning({});
        draft.items[0].condition.reset();
        draft.items[1].requires_ready = false;
        const auto original = draft;
        for (const bool keep : {false, true}) {
            bool exercised = false;
            QTimer::singleShot(0, &owner, [&] {
                auto *dialog = owner.findChild<QDialog *>("workspace_recorder");
                QVERIFY(dialog);
                const auto cleanup = qScopeGuard([&] {
                    if (dialog->isVisible())
                        dialog->reject();
                });
                auto *start = dialog->findChild<QPushButton *>("automation_start");
                auto *pause = dialog->findChild<QPushButton *>("automation_pause");
                auto *stop = dialog->findChild<QPushButton *>("automation_stop");
                auto *cancel = dialog->findChild<QPushButton *>("automation_cancel");
                auto *manual = dialog->findChild<QCheckBox *>("automation_manual");
                auto *list = dialog->findChild<QTreeWidget *>("automation_dependencies");
                auto *options = dialog->findChild<QPushButton *>("automation_options");
                auto *timeout = dialog->findChild<QSpinBox *>("automation_timeout");
                auto *ready = dialog->findChild<QLineEdit *>("automation_ready");
                auto *guide = dialog->findChild<QLabel *>("automation_guide");
                QVERIFY(start && pause && stop && cancel && manual && list && options && timeout && ready && guide);
                QVERIFY(!timeout->isVisible());
                QVERIFY(!ready->isVisible());
                QVERIFY(!guide->text().isEmpty());
                manual->setChecked(true);
                QCOMPARE(list->topLevelItemCount(), 1);
                QCOMPARE(list->topLevelItem(0)->checkState(0), Qt::Checked);
                QVERIFY(!list->isEnabled());
                QTest::keyClick(start, Qt::Key_Space);
                QVERIFY(list->isEnabled());
                if (manual->isVisible() && manual->isEnabled()) {
                    manual->click();
                    QVERIFY(!stop->isEnabled());
                    manual->click();
                }
                QVERIFY(stop->isEnabled());
                QVERIFY(options->isVisible() && !timeout->isVisible());
                options->click();
                QVERIFY(timeout->isVisible() && timeout->isEnabled());
                QVERIFY(!ready->isVisible());
                timeout->setValue(45);
                options->click();
                QVERIFY(!timeout->isVisible());
                pause->click();
                QVERIFY(!list->isEnabled());
                pause->click();
                QVERIFY(list->isEnabled());
                const auto original_color = list->palette().color(QPalette::Text);
                const QJsonObject palette{{"background", "#1c1526"},
                                          {"surface", "#2d223a"},
                                          {"text", "#f3ecfa"},
                                          {"accent", "#bc94eb"},
                                          {"accentText", "#251535"}};
                const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
                QVERIFY(presentation
                            .publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"surfaces", surfaces}}}})
                            .contains("result"));
                presentation.choose_theme("custom");
                QCoreApplication::processEvents();
                QCOMPARE(dialog->property("foradeckPluginCaptionColor").value<QColor>(), QColor("#1c1526"));
                presentation.remove("custom");
                QCOMPARE(list->palette().color(QPalette::Text), original_color);
                QVERIFY(!dialog->property("foradeckPluginCaptionColor").isValid());
                const auto captures = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
                if (!captures.isEmpty())
                    QVERIFY(dialog->grab().save(QDir(captures).filePath("recorder-" + theme + ".png")));
                exercised = true;
                (keep ? stop : cancel)->click();
            });
            QCOMPARE(record_workspace_actions(service, context, &owner, draft, {}), keep);
            QVERIFY(exercised);
            if (!keep)
                QCOMPARE(draft, original);
        }
        QVERIFY(draft.items[0].condition && draft.items[0].condition->manual);
        QCOMPARE(draft.items[0].condition->timeout_seconds, 45);
        QVERIFY(draft.items[1].requires_ready);
        QVERIFY(service.catalog().workspaces.isEmpty());
    }

    void login_consent_is_local_and_single_use() {
        QTemporaryDir directory;
        const auto path = directory.filePath("profile.db");
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        // Only the disposable profile flag is set. Never register the test executable with the OS.
        settings.setValue("behavior/autostart", true);
        settings.sync();
        {
            Database database(path);
            auto app = client();
            app.id = 0;
            QCOMPARE(database.save_application(app), 1);
            QCOMPARE(database.save_workspace(morning({})), 1);
        }
        int requests = 0;
        auto coordinator = std::make_unique<WorkspaceCoordinator>(desktop_with_client(), no_launch, [&](const auto &) {
            ++requests;
            return true;
        });
        DesktopService service(nullptr, directory.path(), path, std::move(coordinator));
        QTRY_VERIFY(service.is_ready());
        auto &runs = service.workspace_runs();
        QCOMPARE(login_workspace_id(service), 0);
        QWidget parent;
        const auto allow = [&] {
            auto *box = parent.findChild<QMessageBox *>("workspace_consent");
            QVERIFY(box);
            const auto close = qScopeGuard([&] {
                if (box->isVisible())
                    box->reject();
            });
            QVERIFY(box->property("foradeckPluginProtected").toBool());
            QCOMPARE(box->defaultButton(), box->button(QMessageBox::Cancel));
            QVERIFY(box->text().contains("Client"));
            QVERIFY(box->text().contains("example.invalid"));
            QVERIFY(!box->text().contains("/after"));
            QVERIFY(box->detailedText().contains("https://example.invalid/after"));
            box->button(QMessageBox::Yes)->click();
        };
        QTimer::singleShot(0, &parent, allow);
        QVERIFY(set_login_workspace(service, &parent, 1));
        QCOMPARE(login_workspace_id(service), 1);
        QSignalSpy prepared(&service, &DesktopService::workspace_prepared);
        schedule_login_workspace(service);
        schedule_login_workspace(service);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QCOMPARE(runs.run_id(), service.login_run());
        QVERIFY(confirm_workspace_automation(service, &parent, runs.run_id()));
        QVERIFY(runs.start(runs.run_id()));
        QTRY_VERIFY(runs.awaiting_readiness());
        request_workspace_readiness(service, &parent, runs.run_id(), "Client", 60);
        auto *manual = parent.findChild<QMessageBox *>("workspace_readiness");
        QVERIFY(manual && manual->property("foradeckPluginProtected").toBool());
        manual->button(QMessageBox::Yes)->click();
        QTRY_VERIFY(!runs.active());
        QCOMPARE(requests, 1);
        schedule_login_workspace(service);
        QTest::qWait(550);
        QCOMPARE(prepared.count(), 1);
        auto changed = service.catalog().workspaces.front();
        changed.items[1].target = "https://example.invalid/changed";
        QVERIFY(service.save_workspace(changed));
        QTRY_COMPARE(login_workspace_id(service), 0);
        QVERIFY(!service.settings.contains("automation/login_consent"));
        QCOMPARE(requests, 1);
    }

#ifdef Q_OS_WIN
    void windows_client_data() {
        QTest::addColumn<QString>("program");
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("idle");
        QTest::addColumn<QString>("ready");
        QTest::newRow("session client") << QString(CLIENT_A) << "Connect" << "Disconnected" << "Connected";
        QTest::newRow("tunnel client") << QString(CLIENT_B) << "Join" << "Offline" << "Online";
    }

    void windows_client() {
        QFETCH(QString, program);
        QFETCH(QString, action);
        QFETCH(QString, idle);
        QFETCH(QString, ready);
        QProcess process;
        const auto close = qScopeGuard([&] {
            if (process.state() == QProcess::Running) {
                process.terminate();
                process.waitForFinished(3000);
            }
        });
        process.start(program, {});
        QVERIFY2(process.waitForStarted(), qPrintable(process.errorString()));
        QTRY_VERIFY(process.canReadLine());
        const auto fields = process.readLine().trimmed().split(' ');
        QCOMPARE(fields.size(), 5);
        const auto executable = QFileInfo(program).canonicalFilePath();
        const QPoint button_point(fields[1].toInt(), fields[2].toInt());
        const QPoint status_point(fields[3].toInt(), fields[4].toInt());
        const auto window = workspace_action_window(fields.first().toULongLong());
        QCOMPARE(window.pid, process.processId());
        QVERIFY(valid_workspace_action_window(window));
        QCOMPARE(workspace_application_key(window.executable), workspace_application_key(executable));
        // Waiting on result() immediately can run the selection on the GUI thread's STA instead of an MTA worker.
        const auto pick = [executable](bool button, QPoint point) {
            return QtConcurrent::run([executable, button, point] {
                QString issue;
                auto selection = pick_workspace_control(executable, button, point, &issue);
                return std::pair{std::move(selection), std::move(issue)};
            });
        };
        const auto button_request = pick(true, button_point);
        QTRY_VERIFY(button_request.isFinished());
        const auto [button, button_issue] = button_request.result();
        QVERIFY2(button, qPrintable(button_issue));
        const auto status_request = pick(false, status_point);
        QTRY_VERIFY(status_request.isFinished());
        const auto [status, status_issue] = status_request.result();
        QVERIFY2(status, qPrintable(status_issue));
        QVERIFY(same_workspace_window(button->window, status->window));
        QCOMPARE(button->window.pid, process.processId());
        QCOMPARE(button->control.label, action);
        QCOMPARE(status->control.label, idle);
        workspace_condition rule{false,
                                 6,
                                 workspace_application_key(executable),
                                 button->window_class,
                                 button->window_id,
                                 button->control,
                                 status->control,
                                 ready};
        QVERIFY(foradeck::valid_workspace_condition(rule));
        process.terminate();
        QVERIFY(process.waitForFinished(3000));
        auto backend = std::make_unique<FakeBackend>(workspace_desktop{true, false, {}, {}, {}});
        auto *controlled = backend.get();
        int launches = 0;
        int openings = 0;
        WorkspaceCoordinator runs(
            std::move(backend), [&](const auto &...) { return ++launches; },
            [&](const auto &) {
                ++openings;
                return true;
            });
        runs.set_condition_probe(inspect_workspace_condition);
        for (const bool warm : {false, true}) {
            const auto id = runs.prepare(morning(rule), {client(executable)});
            QTRY_VERIFY(runs.awaiting_confirmation());
            QVERIFY(runs.start(id));
            if (!warm) {
                QTRY_COMPARE(launches, 1);
                process.start(program, {"moved"});
                QVERIFY2(process.waitForStarted(), qPrintable(process.errorString()));
                QTRY_VERIFY(process.canReadLine());
                const auto moved = process.readLine().trimmed().split(' ');
                const auto relocated = workspace_action_window(moved.first().toULongLong());
                QCOMPARE(relocated.pid, process.processId());
                QVERIFY(relocated.frame != button->window.frame);
                controlled->windows({relocated});
                runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, relocated.pid);
                QTRY_VERIFY(runs.report().front().condition_invoked);
                QCOMPARE(openings, 0);
            }
            QTRY_VERIFY_WITH_TIMEOUT(!runs.active(), 8500);
            QCOMPARE(runs.report().front().condition_confirmed, true);
            QCOMPARE(runs.report().front().condition_invoked, !warm);
            QCOMPARE(launches, 1);
            QCOMPARE(openings, warm ? 2 : 1);
        }
        QCOMPARE(process.readAllStandardOutput().trimmed(), QByteArray("invoked"));
    }
#endif
};

QTEST_MAIN(AutomationTest)
#include "automation_test.moc"
