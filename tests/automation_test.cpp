#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include "appearance.h"
#include "Application.h"
#include "Database.h"
#include "desktop_fixture.h"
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

bool approve_login(DesktopService &service, QString &details) {
    QWidget owner;
    QTimer::singleShot(0, &owner, [&] {
        auto *box = owner.findChild<QMessageBox *>("workspace_consent");
        QVERIFY(box);
        details = box->detailedText();
        box->button(QMessageBox::Yes)->click();
    });
    return set_login_workspace(service, &owner, 1);
}
}

class AutomationTest : public QObject {
    Q_OBJECT
public:
    static void initMain() { qputenv("QT_QPA_PLATFORM", "offscreen"); }

private slots:
    void initTestCase() {
        QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
        QCoreApplication::setApplicationVersion("1.0.0");
    }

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

    void workspace_dependencies_are_loaded_with_their_items() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Database database(directory.filePath("profile.db"));
        auto app = client();
        app.id = 0;
        QCOMPARE(database.save_application(app), 1);
        auto record = morning(automatic_condition());
        while (record.items.size() < foradeck::workspace_item_limit) {
            workspace_item item;
            item.kind = workspace_item_kind::url;
            item.target = QString("https://example.org/%1").arg(record.items.size());
            record.items.append(item);
        }
        workspace_item browser;
        browser.application_id = 1;
        browser.reuse_existing = false;
        browser.browser_set = workspace_browser_set{true, {"https://example.org/first", "https://example.org/last"}};
        record.items[16] = browser;
        QCOMPARE(database.save_workspace(record), 1);
        auto *connection = database.get_connection();
        int statements = 0;
        const auto count = [](unsigned, void *context, void *, void *) {
            ++*static_cast<int *>(context);
            return 0;
        };
        QCOMPARE(sqlite3_trace_v2(connection, SQLITE_TRACE_STMT, count, &statements), SQLITE_OK);
        const auto cleanup = qScopeGuard([&] { sqlite3_trace_v2(connection, 0, nullptr, nullptr); });
        const auto loaded = foradeck::read_workspaces(connection);
        QCOMPARE(statements, 2);
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.front().items.size(), record.items.size());
        for (qsizetype index = 0; index < record.items.size(); ++index) {
            const auto &item = loaded.front().items[index];
            const auto &source = record.items[index];
            QCOMPARE(item.target, source.target);
            QCOMPARE(item.condition, source.condition);
            QCOMPARE(item.requires_ready, source.requires_ready);
            QCOMPARE(item.browser_set, source.browser_set);
        }
        foradeck::sqlite_execute(connection, "DROP TABLE workspace_condition; DROP TABLE workspace_browser_set;");
        const auto old = foradeck::read_workspaces(connection, false, false);
        QCOMPARE(old.size(), 1);
        QCOMPARE(old.front().items.size(), record.items.size());
        QVERIFY(!old.front().items.front().condition);
        QVERIFY(!old.front().items[1].requires_ready);
        QVERIFY(!old.front().items[16].browser_set);
    }

    void stale_workspace_edit_cannot_undo_a_rename() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("profile.db");
        {
            Database database(path);
            workspace_item item;
            item.kind = workspace_item_kind::url;
            item.target = "https://example.org/old";
            QCOMPARE(database.save_workspace({0, "Original", {item}}), 1);
        }
        operation_result result;
        DesktopService service(nullptr, checked_fixture_path(directory), path, {}, fixture_environment());
        QTRY_VERIFY(service.is_ready());
        QCOMPARE(service.catalog().workspaces.size(), 1);
        const auto original = service.catalog().workspaces.front();
        auto renamed = original;
        renamed.name = "Renamed";
        QVERIFY(service.save_workspace(renamed));
        QTRY_COMPARE(service.catalog().workspaces.front(), renamed);
        auto draft = original;
        draft.items.front().target = "https://example.org/new";
        connect(&service, &DesktopService::operation_changed, &service, [&](const operation_result &update) {
            if (update.operation == "save_workspace")
                result = update;
        });
        const auto request = service.save_workspace(draft, original);
        QVERIFY(request);
        QTRY_VERIFY(result.id == request && result.state == operation_state::error);
        QCOMPARE(service.catalog().workspaces.front(), renamed);
        draft.name = renamed.name;
        QVERIFY(service.save_workspace(draft, renamed));
        QTRY_COMPARE(service.catalog().workspaces.front(), draft);
    }

    void migrate_backup_restore() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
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
        QVERIFY(directory.isValid());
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
        DesktopService service(nullptr, checked_fixture_path(directory), path, {}, fixture_environment());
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

    void browser_set_consent_data() {
        QTest::addColumn<QString>("card");
        QTest::addColumn<bool>("private_window");
        QTest::addColumn<bool>("explicit_profile");
        QTest::newRow("normal set ignores private card") << QString("private") << false << false;
        QTest::newRow("private set ignores normal card") << QString("normal") << true << false;
        QTest::newRow("explicit profile and private window") << QString("normal") << true << true;
    }

    void browser_set_consent() {
        QFETCH(QString, card);
        QFETCH(bool, private_window);
        QFETCH(bool, explicit_profile);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
#ifdef Q_OS_WIN
        const char *variable = "APPDATA";
        const auto root = directory.filePath("Mozilla/Firefox");
        const auto path = directory.filePath("firefox.exe");
#else
        const char *variable = "HOME";
        const auto root = directory.filePath(".mozilla/firefox");
        const auto path = directory.filePath("firefox");
#endif
        const auto original = qgetenv(variable);
        const auto restore = qScopeGuard([&] {
            if (original.isNull())
                qunsetenv(variable);
            else
                qputenv(variable, original);
        });
        QVERIFY(qputenv(variable, QFile::encodeName(directory.path())));
        // Only a file name and a disposable profile are needed. No browser process exists.
        QFile placeholder(path);
        QVERIFY(placeholder.open(QIODevice::WriteOnly));
        placeholder.close();
#ifdef Q_OS_LINUX
        QVERIFY(placeholder.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
#endif
        QVERIFY(QDir().mkpath(root + "/main"));
        QFile config(root + "/profiles.ini");
        QVERIFY(config.open(QIODevice::WriteOnly));
        QVERIFY(config.write("[Profile0]\nName=main\nPath=main\n") > 0);
        config.close();
        const auto database_path = directory.filePath("profile.db");
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("behavior/autostart", true);
        settings.sync();
        workspace_item item;
        item.reuse_existing = false;
        item.browser_set = workspace_browser_set{private_window, {"https://example.invalid/test"}};
        if (explicit_profile)
            item.launch_profile = "profile:" + root + "/main";
        {
            Database database(database_path);
            auto browser = client(path);
            browser.id = 0;
            browser.default_launch_profile = card;
            item.application_id = database.save_application(browser);
            QCOMPARE(database.save_workspace({0, "Browser", {item}}), 1);
        }
        std::optional<workspace_browser_set> launched;
        QString profile;
        auto coordinator = std::make_unique<WorkspaceCoordinator>(
            std::make_unique<FakeBackend>(workspace_desktop{}),
            [&](const auto &, const QString &selected, bool, quint64, const auto &, const auto &set) {
                profile = selected;
                launched = set;
                return 1;
            },
            [](const auto &) { return false; });
        DesktopService service(nullptr, checked_fixture_path(directory), database_path, std::move(coordinator),
                               fixture_environment());
        QTRY_VERIFY(service.is_ready());
        QString details;
        QVERIFY(approve_login(service, details));
        auto &runs = service.workspace_runs();
        schedule_login_workspace(service);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(confirm_workspace_automation(service, nullptr, runs.run_id()));
        QVERIFY(runs.start(runs.run_id()));
        QTRY_VERIFY(launched.has_value());
        QCOMPARE(launched, item.browser_set);
        QCOMPARE(profile, item.launch_profile);
        const auto lines = details.split('\n');
        QVERIFY(lines.contains("Launch profile · " + (profile.isEmpty() ? QString("Browser default") : profile)));
        QVERIFY(lines.contains(launched->private_window ? "Private window" : "Normal window"));
        QVERIFY(!lines.contains(card));
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}});
    }

#ifdef Q_OS_LINUX
    void desktop_consent_data() {
        QTest::addColumn<QString>("changed");
        QTest::newRow("arguments") << QString("Exec");
        QTest::newRow("working directory") << QString("Path");
        QTest::newRow("terminal") << QString("Terminal");
    }

    void desktop_consent() {
        QFETCH(QString, changed);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("client.desktop");
        const auto save_entry = [&](const QString &change) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly))
                return false;
            const auto body = QString("[Desktop Entry]\nType=Application\nName=Client\n"
                                      "Exec=\"%1\" %2\nPath=%3\nTerminal=%4\n")
                                  .arg(client().path, change == "Exec" ? "--new" : "--old",
                                       change == "Path" ? directory.path() : QDir::tempPath(),
                                       change == "Terminal" ? "true" : "false")
                                  .toUtf8();
            return file.write(body) == body.size();
        };
        QVERIFY(save_entry({}));
        const auto database_path = directory.filePath("profile.db");
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("behavior/autostart", true);
        settings.sync();
        {
            Database database(database_path);
            workspace_item item;
            item.application_id = database.save_application(Application::resolve_application(path));
            QCOMPARE(database.save_workspace({0, "Login", { item }}), 1);
        }
        int launches = 0;
        QByteArray approved;
        auto coordinator = std::make_unique<WorkspaceCoordinator>(
            std::make_unique<FakeBackend>(workspace_desktop{}),
            [&](const app_record &app, const auto &...) {
                approved = app.approved_desktop_digest;
                return ++launches;
            },
            [](const auto &) { return false; });
        DesktopService service(nullptr, checked_fixture_path(directory), database_path, std::move(coordinator),
                               fixture_environment());
        QTRY_VERIFY(service.is_ready());
        QString details;
        QVERIFY(approve_login(service, details));
        QCOMPARE(login_workspace_id(service), 1);
        QVERIFY(save_entry(changed));
        QCOMPARE(login_workspace_id(service), 0);
        QVERIFY(save_entry({}));
        auto &runs = service.workspace_runs();
        schedule_login_workspace(service);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(confirm_workspace_automation(service, nullptr, runs.run_id()));
        QVERIFY(save_entry(changed));
        QVERIFY(runs.start(runs.run_id()));
        QTRY_VERIFY(!runs.active());
        QCOMPARE(launches, 0);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QVERIFY(approve_login(service, details));
        QCOMPARE(login_workspace_id(service), 1);
        const auto next = service.prepare_workspace(1);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(next));
        QTRY_COMPARE(launches, 1);
        QCOMPARE(approved, Application::desktop_digest(path));
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}});
    }
#endif

    void login_consent_is_local_and_single_use() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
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
        DesktopService service(nullptr, checked_fixture_path(directory), path, std::move(coordinator),
                               fixture_environment());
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

    void recorded_client_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("idle");
        QTest::addColumn<QString>("ready");
        QTest::newRow("session client") << QString("Connect") << QString("Disconnected") << QString("Connected");
        QTest::newRow("tunnel client") << QString("Join") << QString("Offline") << QString("Online");
    }

    void recorded_client() {
        QFETCH(QString, action);
        QFETCH(QString, idle);
        QFETCH(QString, ready);
        auto rule = automatic_condition();
        rule.button.label = action;
        rule.status.label = idle;
        rule.ready_text = ready;
        QVERIFY(foradeck::valid_workspace_condition(rule));
        auto backend = desktop_with_client();
        auto *controlled = backend.get();
        auto relocated = controlled->snapshot().windows.front();
        relocated.frame.translate(160, 200);
        controlled->windows({});
        int launches = 0;
        int openings = 0;
        std::atomic_int presses = 0;
        std::atomic_int checks = 0;
        WorkspaceCoordinator runs(
            std::move(backend), [&](const auto &...) { return ++launches; },
            [&](const auto &) {
                ++openings;
                return true;
            });
        runs.set_condition_probe([&](const auto &window, const auto &condition, bool allow_press, const auto &current) {
            if (!current() || !same_workspace_window(window, relocated) || window.frame != relocated.frame ||
                condition != rule)
                return workspace_observation::failed;
            ++checks;
            if (!presses.load() && allow_press) {
                ++presses;
                return workspace_observation::invoked;
            }
            return workspace_observation::ready;
        });
        for (const bool warm : {false, true}) {
            const auto id = runs.prepare(morning(rule), {client()});
            QTRY_VERIFY(runs.awaiting_confirmation());
            QVERIFY(runs.start(id));
            if (!warm) {
                QTRY_COMPARE(launches, 1);
                controlled->windows({relocated});
                runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, relocated.pid);
                QTRY_VERIFY(runs.report().front().condition_invoked);
                QCOMPARE(openings, 0);
            }
            QTRY_VERIFY(!runs.active());
            QVERIFY(runs.report().front().condition_confirmed);
            QCOMPARE(runs.report().front().condition_invoked, !warm);
            QCOMPARE(launches, 1);
            QCOMPARE(openings, warm ? 2 : 1);
            QCOMPARE(presses.load(), 1);
            QCOMPARE(checks.load(), warm ? 5 : 3);
        }
    }

    void changed_client_requires_new_recording() {
        auto backend = desktop_with_client();
        auto *controlled = backend.get();
        int launches = 0;
        int openings = 0;
        std::atomic_int probes = 0;
        WorkspaceCoordinator runs(
            std::move(backend), [&](const auto &...) { return ++launches; },
            [&](const auto &) {
                ++openings;
                return true;
            });
        runs.set_condition_probe([&](const auto &...) {
            ++probes;
            return workspace_observation::ready;
        });
        auto old_client = client();
        old_client.path += ".old";
        auto replacement = client();
        replacement.id = 2;
        auto record = morning(automatic_condition());
        auto &source = record.items.front();
        source.condition->application_key = workspace_application_key(old_client.path);
        source.application_id = replacement.id;
        source.placement = workspace_placement{"primary", {0, 0, 0.5, 1}};
        const QVector<app_record> apps{old_client, replacement};
        const auto initial = controlled->snapshot().windows;
        for (const bool running : {false, true}) {
            controlled->windows(running ? initial : QVector<workspace_window>{});
            QVERIFY(!WorkspaceCoordinator::check_resources(record, apps, controlled->snapshot())["canRun"].toBool());
            const auto id = runs.prepare(record, apps);
            QTRY_VERIFY(runs.awaiting_confirmation());
            QVERIFY(runs.window_choices().isEmpty());
            QVERIFY(runs.start(id));
            QTRY_VERIFY(!runs.active());
            QCOMPARE(runs.report()[0].state, workspace_step_state::skipped);
            QCOMPARE(runs.report()[1].state, workspace_step_state::skipped);
            QCOMPARE(controlled->activation_count.load(), 0);
            QCOMPARE(controlled->placement_count.load(), 0);
            QCOMPARE(launches, 0);
            QCOMPARE(openings, 0);
            QCOMPARE(probes.load(), 0);
        }
        source.condition = automatic_condition();
        source.placement.reset();
        const auto id = runs.prepare(record, apps);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(!runs.active());
        QCOMPARE(openings, 1);
    }
};

QTEST_MAIN(AutomationTest)
#include "automation_test.moc"
