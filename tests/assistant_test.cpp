#include <algorithm>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextTable>
#include <QTimer>
#include <QTranslator>
#include <QTreeWidget>
#include <QtTest>
#include <QUuid>

#include "ai_cloud.h"
#include "ai_review.h"
#include "ai_service.h"
#include "Database.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "LaunchArguments.h"
#include "Manager.h"
#include "PluginCatalog.h"
#include "PluginManager.h"
#include "PluginProtocol.h"
#include "ProfileSettings.h"
#include "WorkspaceCoordinator.h"

namespace ai = foradeck::ai;
namespace {
const auto fixture_model = QStringLiteral("fixture-1");
const auto tag_tool = QStringLiteral("foradeck_assign_tags");

QJsonObject tags(const QString &id, const QString &name = "Tools") {
    return {{"ids", QJsonArray{id}}, {"tags", QJsonArray{name}}};
}

QByteArray encoded(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray response(const QString &provider, const QJsonObject &args, const QString &name = tag_tool) {
    if (provider == "openai")
        return encoded({{"status", "completed"},
                        {"output", QJsonArray{QJsonObject{{"type", "function_call"},
                                                          {"status", "completed"},
                                                          {"name", name},
                                                          {"call_id", "a"},
                                                          {"arguments", QString::fromUtf8(encoded(args))}}}}});
    return encoded(
        {{"stop_reason", "tool_use"},
         {"content", QJsonArray{QJsonObject{{"type", "tool_use"}, {"id", "a"}, {"name", name}, {"input", args}}}}});
}

struct fixture {
    QTemporaryDir directory;
    QString profile = checked_fixture_path(directory);
    QString database = directory.filePath("library.db");
    DesktopService service;
    QWidget window;
    AiService assistant;

    explicit fixture(desktop_environment environment = fixture_environment(),
                     const std::function<DesktopService &(DesktopService &)> &install_monitor = {})
        : service(nullptr, profile, database, nullptr, std::move(environment)),
          assistant(install_monitor ? install_monitor(service) : install_fixture_monitor(service), window) {}

    void enable(const QStringList &grants, bool automatic = true, const QString &provider = "openai") {
        auto &settings = service.settings;
        settings.setValue("ai/enabled", true);
        settings.setValue("ai/binding", ai::profile_identity(settings));
        settings.setValue("ai/mcp", true);
        settings.setValue("ai/cloud", true);
        settings.setValue("ai/provider", provider);
        settings.setValue("ai/model", fixture_model);
        settings.setValue("ai/automatic", automatic);
        settings.setValue("ai/mcp_grants", grants);
        settings.setValue("ai/cloud_grants", grants);
        assistant.reload();
    }

    QJsonObject run(const QString &method, QJsonObject args = {}, QString request_id = {}, bool accept = false) {
        if (!request_id.isEmpty())
            args.insert("requestId", request_id);
        auto result = std::make_shared<QJsonObject>();
        assistant.request(ai::channel::mcp, "foradeck_" + method, args, [result](auto reply) { *result = reply; });
        if (accept)
            for (auto *dialog : window.findChildren<QDialog *>())
                if (dialog->isVisible())
                    dialog->accept();
        if (!QTest::qWaitFor([&] { return !result->isEmpty(); }, 5000))
            return {{"code", "test_timeout"}};
        return *result;
    }

    QString add_fixture() {
        app_record item;
        item.name = "Editor";
        item.path = QCoreApplication::applicationFilePath();
        item.arguments = "--saved";
        item.working_directory = directory.path();
        service.save_application(item);
        if (!QTest::qWaitFor([&] { return !service.saving_catalog() && !service.catalog().applications.isEmpty(); },
                             5000))
            return {};
        const auto id = service.catalog().applications.first().id;
        service.select(id);
        return QString::number(id);
    }
};
}

class AssistantTest final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QCoreApplication::setApplicationVersion("1.1.0"); }

    void defaults_binding_and_model_precedence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("a.ini"), QSettings::IniFormat);
        QVERIFY(!ai::permissions(settings, ai::channel::mcp).enabled);
        settings.setValue("ai/enabled", true);
        settings.setValue("ai/cloud", true);
        settings.setValue("ai/mcp", true);
        settings.setValue("ai/provider", "openai");
        settings.setValue("ai/model", fixture_model);
        settings.setValue(ai::model_key("openai", fixture_model), "automatic");
        QVERIFY(!ai::permissions(settings, ai::channel::cloud).enabled);
        settings.setValue("ai/binding", ai::profile_identity(settings));
        QVERIFY(ai::permissions(settings, ai::channel::cloud).automatic);
        QVERIFY(!ai::permissions(settings, ai::channel::mcp).automatic);
        settings.setValue("ai/provider", "anthropic");
        QVERIFY(!ai::permissions(settings, ai::channel::cloud).automatic);
        settings.setValue("ai/automatic", true);
        settings.setValue(ai::model_key("anthropic", fixture_model), "manual");
        QVERIFY(!ai::permissions(settings, ai::channel::cloud).automatic);
        QVERIFY(ai::permissions(settings, ai::channel::mcp).automatic);
        settings.setValue("ai/model", "unknown");
        QVERIFY(ai::permissions(settings, ai::channel::cloud).automatic);
        QSettings moved(dir.filePath("b.ini"), QSettings::IniFormat);
        for (const auto &key : settings.allKeys())
            moved.setValue(key, settings.value(key));
        QVERIFY(!ai::permissions(moved, ai::channel::mcp).enabled);
        ProfileSecretStore one(settings, ProfileSecretStore::account::openai);
        ProfileSecretStore two(settings, ProfileSecretStore::account::anthropic);
        ProfileSecretStore other(moved, ProfileSecretStore::account::openai);
        QVERIFY(one.credential_key() != two.credential_key());
        QVERIFY(one.credential_key() != other.credential_key());
        QVERIFY(one.credential_key() != GithubTokenStore(settings).credential_key());
        QVERIFY(profile_settings::read(settings.fileName()).isEmpty());
    }

    void every_tool_enforces_grants_and_schema() {
        QSet<QString> seen;
        for (const auto &entry : ai::tools()) {
            QVERIFY(!entry.permissions.isEmpty());
            QVERIFY(!seen.contains(entry.name));
            seen.insert(entry.name);
            QCOMPARE(ai::find_tool(entry.name), &entry);
            ai::policy access{true, true, {}};
            for (const auto &right : entry.permissions)
                access.grants.insert(right);
            QVERIFY(ai::available(entry, access));
            QCOMPARE(ai::validate(entry, {{"unknown", true}}, access), "invalid_input");
            for (const auto &right : entry.permissions) {
                access.grants.remove(right);
                QVERIFY(!ai::available(entry, access));
                QCOMPARE(ai::validate(entry, {}, access), "permission_denied");
                access.grants.insert(right);
            }
            access.enabled = false;
            QVERIFY(!ai::available(entry, access));
        }
        QVERIFY(seen.size() >= 40);
        QVERIFY(!ai::find_tool("foradeck_shell"));
        const ai::policy limited{true, true, {"launch", "apps.edit", "apps.read"}};
        QCOMPARE(ai::validate(*ai::find_tool("foradeck_launch"), {{"id", "1"}, {"arguments", QJsonArray{}}}, limited),
                 "permission_denied");
        QCOMPARE(ai::validate(*ai::find_tool("foradeck_edit_app"),
                              {{"id", "1"}, {"patch", QJsonObject{{"path", "new"}}}}, limited),
                 "permission_denied");
        QCOMPARE(ai::validate(*ai::find_tool("foradeck_launch"), {{"id", 1}}, limited), "invalid_input");
    }

    void granular_reads_catalog_undo_and_replay() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        QCOMPARE(f.run("list_apps").value("code"), "unavailable");
        f.enable({"apps.read", "apps.add", "apps.edit", "apps.restore", "targets.edit", "tags.edit", "filters.edit",
                  "filters.read", "workspaces.edit", "automation.edit"});
        const QJsonObject app{{"name", "Editor"},
                              {"path", QCoreApplication::applicationFilePath()},
                              {"arguments", "--saved"},
                              {"workingDirectory", f.directory.path()}};
        const auto created = f.run("add_app", {{"draft", app}}, "new", true);
        QCOMPARE(created.value("status"), "applied");
        const auto id = created.value("id").toString();
        QVERIFY(!id.isEmpty());
        QCOMPARE(f.run("add_app", {{"draft", app}}, "new"), created);
        QCOMPARE(f.service.catalog().applications.size(), 1);
        const auto add = f.run("assign_tags", tags(id), "tag");
        QCOMPARE(add.value("status"), "applied");
        QCOMPARE(f.run("assign_tags", tags(id), "tag"), add);
        QCOMPARE(f.run("assign_tags", tags(id, "other"), "tag").value("code"), "request_conflict");
        QCOMPARE(f.run("assign_tags", tags(id, "TOOLS"), "again").value("status"), "applied");
        QCOMPARE(f.service.model.find(id.toLongLong())->tags.size(), 1);
        const QJsonObject read{{"id", id}, {"fields", QJsonArray{"tags", "path", "arguments"}}};
        auto visible = f.run("get_app", read);
        QCOMPARE(f.run("list_apps", {{"tag", "Tools"}}).value("code"), "permission_denied");
        QCOMPARE(visible.value("name"), "Editor");
        QVERIFY(!visible.contains("path") && !visible.contains("arguments") && !visible.contains("tags"));
        QCOMPARE(f.run("edit_app", {{"id", id}, {"patch", QJsonObject{{"name", "Edited"}, {"favorite", true}}}}, "edit")
                     .value("status"),
                 "applied");
        QCOMPARE(f.run("remove_app", {{"id", id}}, "remove").value("code"), "permission_denied");
        QCOMPARE(f.service.model.find(id.toLongLong())->name, "Edited");
        f.enable({"apps.read", "tags.read", "apps.remove", "apps.restore"});
        visible = f.run("get_app", read);
        QCOMPARE(visible.value("tags").toArray(), QJsonArray{"Tools"});
        QCOMPARE(f.run("list_apps", {{"tag", "TOOLS"}}).value("items").toArray().size(), 1);
        QCOMPARE(f.run("list_apps", {{"tag", "other"}}).value("items").toArray().size(), 0);
        QVERIFY(!visible.contains("path") && !visible.contains("arguments"));
        QCOMPARE(f.run("remove_app", {{"id", id}}, "remove", true).value("status"), "applied");
        QVERIFY(f.service.catalog().applications.isEmpty());
        QCOMPARE(f.run("undo_removal", {}, "restore", true).value("status"), "applied");
        QCOMPARE(f.service.catalog().applications.size(), 1);
        QVERIFY(QFileInfo::exists(QCoreApplication::applicationFilePath()));
    }

    void bulk_receipts_evict_details_without_replaying() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        QVERIFY(!id.isEmpty());
        f.enable({"apps.read", "tags.edit"});
        const auto result = f.run("assign_tags", tags(id), "first");
        QCOMPARE(result.value("status"), "applied");
        QCOMPARE(result.value("items").toArray().size(), 1);
        for (int i = 0; i < 6; ++i) {
            auto work = std::make_shared<AiService::task>();
            work->origin = ai::channel::mcp;
            work->outcome = {{"status", "applied"}};
            work->targets.fill(1, 50000);
            f.assistant.retain_targets(work);
            QVERIFY(f.assistant.retained_targets <= AiService::target_budget);
        }
        QSignalSpy changes(&f.service, &DesktopService::catalog_changed);
        const auto old = f.run("request_status", {}, "first");
        QCOMPARE(old.value("status"), "applied");
        QCOMPARE(old.value("itemCount"), 1);
        QVERIFY(old.value("itemsExpired").toBool() && !old.contains("items"));
        QCOMPARE(f.run("assign_tags", tags(id), "first"), old);
        QCOMPARE(changes.size(), 0);
    }

    void cancelling_the_monitor_confirmation_releases_the_next_action() {
        std::atomic_int terminations{0};
        const auto install = [&](DesktopService &service) -> DesktopService & {
            const auto path = QCoreApplication::applicationFilePath();
            auto backend = std::make_unique<FakeBackend>(workspace_desktop{});
            backend->windows({{11, 42, 7, path, "Synthetic window", {}}});
            monitor_environment environment;
            environment.sample_system = [path](bool, bool) {
                Heartbeat::system_sample sample;
                sample.available = true;
                sample.processes.append({{42, 7, 0, 1000000}, "Fixture", path});
                return sample;
            };
            environment.can_control = [](quint32, quint64, const QString &) { return true; };
            environment.terminate_one = [&](quint32, quint64, const QString &) {
                ++terminations;
                return false;
            };
            new SystemMonitor(service, std::move(backend), std::move(environment));
            return service;
        };
        fixture f(fixture_environment(), install);
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"processes", "window.terminate"});
        auto &monitor = f.assistant.monitor;
        monitor.refresh(true);
        const auto apps = [&] { return monitor.running(0, 1, true).value("apps").toArray(); };
        QTRY_VERIFY(!apps().isEmpty() && !apps().first().toObject().value("windows").toArray().isEmpty());
        const auto id = apps().first().toObject().value("windows").toArray().first().toObject().value("window_id");
        for (const QString &request : QStringList{"first", "second"}) {
            int replies = 0;
            QJsonObject outcome;
            f.assistant.request(ai::channel::mcp, "foradeck_terminate_window",
                                {{"windowId", id}, {"requestId", request}}, [&](auto response) {
                                    ++replies;
                                    outcome = response;
                                });
            auto *dialog = f.window.findChild<QDialog *>("monitor_confirm_termination");
            QVERIFY(dialog && dialog->isVisible());
            QVERIFY(!monitor.cancel_action(std::make_shared<std::atomic_bool>(true)));
            QCOMPARE(f.run("cancel_request", {}, request).value("status"), "cancelled");
            QCOMPARE(outcome.value("status"), "cancelled");
            QTRY_VERIFY(!f.window.findChild<QDialog *>("monitor_confirm_termination"));
            QCOMPARE(replies, 1);
        }
        QCOMPARE(terminations.load(), 0);
    }

    void history_settings_are_applied_only_after_a_durable_write_data() {
        QTest::addColumn<int>("before");
        QTest::newRow("start") << 0;
        QTest::newRow("stop") << 60;
    }

    void history_settings_are_applied_only_after_a_durable_write() {
        QFETCH(int, before);
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"settings.edit"});
        auto &monitor = f.assistant.monitor;
        QVERIFY(monitor.set_history_minutes(before));
        if (before)
            QTRY_VERIFY(monitor.history(0, 1).value("total").toInt() > 0);
        const auto saved = f.directory.filePath("original.ini");
        const auto path = f.service.settings.fileName();
        QVERIFY(QFile::rename(path, saved));
        QVERIFY(QDir().mkdir(path));
        const QJsonObject args{{"values", QJsonObject{{"historyMinutes", 60 - before}}}};
        QCOMPARE(f.run("set_settings", args, "error").value("code"), "store_error");
        QCOMPARE(monitor.summary().value("history_minutes"), before);
        QCOMPARE(monitor.history(0, 1).value("total").toInt() > 0, before > 0);
        QCOMPARE(f.service.settings.value("monitoring/history_minutes").toInt(), before);
        QVERIFY(QDir().rmdir(path));
        QVERIFY(QFile::rename(saved, path));
        QCOMPARE(f.run("set_settings", args, "retry").value("status"), "applied");
        QCOMPARE(monitor.summary().value("history_minutes"), 60 - before);
    }

    void manual_cancel_revoke_and_settings_boundary() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        QVERIFY(!id.isEmpty());
        f.enable({"apps.read", "apps.edit", "settings.edit"}, false);
        const QJsonObject patch{{"id", id}, {"patch", QJsonObject{{"name", "Replaced"}}}, {"requestId", "hold"}};
        QJsonObject result;
        f.assistant.request(ai::channel::mcp, "foradeck_edit_app", patch, [&](auto reply) { result = reply; });
        QVERIFY(result.isEmpty());
        QCOMPARE(f.run("request_status", {}, "hold").value("status"), "pending");
        auto *dialog = f.window.findChild<QDialog *>();
        QVERIFY(dialog && dialog->property("foradeckPluginProtected").toBool());
        QCOMPARE(f.run("cancel_request", {}, "hold").value("status"), "cancelled");
        QTRY_COMPARE(result.value("status"), "cancelled");
        QCOMPARE(f.service.model.find(id.toLongLong())->name, "Editor");
        f.enable({"settings.edit", "settings.read"});
        QCOMPARE(f.run("set_settings", {{"values", QJsonObject{{"ai/enabled", true}}}}, "escalate").value("code"),
                 "invalid_input");
        QCOMPARE(f.run("set_settings", {{"values", QJsonObject{{"overlayRows", 7}}}}, "prefs").value("status"),
                 "applied");
        QCOMPARE(f.run("get_settings").value("overlayRows").toInt(), 7);
        QVERIFY(!f.run("get_settings").contains("ai"));
        f.enable({"apps.read", "apps.edit"}, false);
        result = {};
        f.assistant.request(ai::channel::mcp, "foradeck_edit_app", patch, [&](auto reply) { result = reply; });
        f.service.settings.setValue("ai/enabled", false);
        f.assistant.reload();
        QTRY_COMPARE(result.value("code"), "revoked");
        QVERIFY(f.assistant.endpoint().isEmpty());
        QCOMPARE(f.service.model.find(id.toLongLong())->name, "Editor");
    }

    void cloud_response_data() {
        QTest::addColumn<QString>("provider");
        QTest::newRow("openai") << QString("openai");
        QTest::newRow("anthropic") << QString("anthropic");
    }

    void cloud_offers_workspaces_for_application_groups() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        QVERIFY(!f.add_fixture().isEmpty());
        f.enable({"apps.read", "automation.edit", "workspaces.edit", "scenarios.edit"});
        auto &cloud = f.assistant.cloud();
        QVERIFY(cloud.prepare("task", "Group the selected applications"));
        QVERIFY(cloud.pending->payload.contains("foradeck_add_workspace"));
        QVERIFY(!cloud.pending->payload.contains("foradeck_add_scenario"));
        cloud.cancel();
        QCOMPARE(ai_review::summary({{"section", "scenarios"}}), QCoreApplication::translate("AiReview", "Workspaces"));
    }

    void automation_proposals_preserve_readiness_and_redact_targets() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        QVERIFY(!id.isEmpty());
        const QJsonObject condition{{"mode", "manual"}, {"timeout_seconds", 60}};
        const QJsonObject client{{"kind", "application"}, {"applicationId", id}, {"condition", condition}};
        const QJsonObject page{
            {"kind", "url"}, {"target", "https://example.invalid/dependent"}, {"requiresReady", true}};
        const QJsonObject draft{{"name", "Morning"}, {"items", QJsonArray{client, page}}};
        const QStringList rights{"apps.read",      "workspaces.read", "workspaces.edit",
                                 "workspaces.run", "automation.read", "reports"};
        f.enable(rights);
        QCOMPARE(f.run("add_workspace", {{"draft", draft}}, "denied").value("code"), "permission_denied");
        f.enable(rights + QStringList{"automation.edit"});
        const auto created = f.run("add_workspace", {{"draft", draft}}, "create", true);
        QCOMPARE(created.value("status"), "applied");
        const auto space = created.value("id").toString();
        QVERIFY(!space.isEmpty());
        const auto read = f.run("get_workspace", {{"id", space}, {"fields", QJsonArray{"items"}}});
        const auto items = read.value("items").toArray();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].toObject().value("condition").toObject(), condition);
        QVERIFY(items[1].toObject().value("requiresReady").toBool());
        QVERIFY(!encoded(read).contains("example.invalid"));
        QVERIFY(!encoded(read).contains(f.profile.toUtf8()));
        QCOMPARE(f.run("run_workspace", {{"id", space}}, "no-launch").value("code"), "permission_denied");
        const auto preflight = f.run("check_workspace", {{"id", space}});
        QCOMPARE(preflight.value("items").toArray().size(), 2);
        QVERIFY(!f.service.workspace_runs().active());
        QVERIFY(!f.service.workspace_runs().run_id());
        QCOMPARE(f.run("list_run_reports").value("reports").toArray().size(), 0);
        const QJsonObject wrong{{"name", "Loop"}, {"items", QJsonArray{page, client}}};
        QCOMPARE(f.run("add_workspace", {{"draft", wrong}}, "cycle").value("code"), "invalid_input");
        const QJsonObject scenario{{"name", "Slow start"},
                                   {"steps", QJsonArray{QJsonObject{{"applicationId", id}, {"delayMs", 300}}}}};
        f.enable({"scenarios.read", "scenarios.edit", "automation.read", "automation.edit", "scenarios.run"});
        const auto saved = f.run("add_scenario", {{"draft", scenario}}, "scenario", true);
        QCOMPARE(saved.value("status"), "applied");
        const auto scenario_id = saved.value("id").toString();
        QVERIFY(!scenario_id.isEmpty());
        const auto steps =
            f.run("get_scenario", {{"id", scenario_id}, {"fields", QJsonArray{"steps"}}}).value("steps").toArray();
        QCOMPARE(steps.size(), 1);
        QVERIFY(!steps.first().toObject().contains("applicationId"));
        QCOMPARE(f.run("run_scenario", {{"id", scenario_id}}, "no-launch").value("code"), "permission_denied");
        PluginCatalog plugin(f.service, &f.window);
        QJsonObject response;
        auto active = std::make_shared<std::atomic_bool>(true);
        plugin.call("workspaces.proposeUpdate",
                    {{"target", space},
                     {"patch", QJsonObject{{"items", QJsonArray{QJsonObject{
                                                         {"kind", "url"}, {"target", "https://example.invalid/"}}}}}}},
                    {"workspaces.read", "workspaces.edit", "workspaces.changeTargets"}, active,
                    [&](auto result) { response = result; });
        QCOMPARE(response.value("error").toObject().value("code"), "permission_denied");
        QVERIFY(f.service.catalog().workspaces.first().items.first().condition);
    }

    void applying_a_paused_or_disconnected_smart_folder_is_unavailable() {
        QTemporaryDir source(QDir::current().filePath("assistant-search-XXXXXX"));
        QVERIFY(source.isValid());
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"filters.read", "navigate"});
        f.service.files->configure(file_search_mode::selected, {source.path()});
        QVERIFY(f.service.files->is_enabled());
        file_collection rule;
        rule.paused = true;
        f.service.save_filter({0, "Local", "ticket", "library", {}, 0, Qt::AscendingOrder, rule});
        QTRY_COMPARE(f.service.catalog().filters.size(), 1);
        // The catalog snapshot can arrive before the operation releases the write guard.
        QTRY_VERIFY(!f.service.saving_catalog());
        auto filter = f.service.catalog().filters.front();
        const QJsonObject target{{"id", QString::number(filter.id)}};
        QCOMPARE(f.run("apply_filter", target, "paused", true).value("code"), "unavailable");
        QCOMPARE(f.service.active_collection(), 0);
        f.service.files->configure(file_search_mode::off);
        filter.collection->paused = false;
        f.service.save_filter(filter);
        QTRY_VERIFY(!f.service.catalog().filters.front().collection->paused);
        QTRY_VERIFY(!f.service.saving_catalog());
        QCOMPARE(f.run("apply_filter", target, "disconnected", true).value("code"), "unavailable");
        QCOMPARE(f.service.active_collection(), 0);
        f.service.files->configure(file_search_mode::selected, {source.path()});
        QCOMPARE(f.run("apply_filter", target, "connected", true).value("status"), "applied");
        QCOMPARE(f.service.active_collection(), filter.id);
    }

    void files_tags_filters_and_activity() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"files.read", "files.edit", "files.remove", "tags.read", "tags.edit", "filters.read", "filters.edit",
                  "usage", "processes", "history", "plugins.read", "plugins.manage"});
        const auto path = f.directory.filePath("note.txt");
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("private contents");
        }
        const auto saved = f.run("save_file", {{"path", path}}, "file", true);
        QCOMPARE(saved.value("status"), "applied");
        const auto id = saved.value("id").toString();
        QVERIFY(!id.isEmpty());
        QCOMPARE(f.run("edit_file", {{"id", id}, {"favorite", true}, {"tags", QJsonArray{"Work", "WORK"}}}, "edit")
                     .value("status"),
                 "applied");
        const auto visible = f.run("list_files", {{"fields", QJsonArray{"tags", "path"}}});
        const auto rows = visible.value("items").toArray();
        QCOMPARE(rows.size(), 1);
        QVERIFY(rows[0].toObject().value("favorite").toBool());
        QCOMPARE(rows[0].toObject().value("tags").toArray(), QJsonArray{"Work"});
        QVERIFY(!rows[0].toObject().contains("path"));
        QVERIFY(!encoded(visible).contains("private contents"));
        QCOMPARE(f.run("remove_file", {{"id", id}}, "remove", true).value("status"), "applied");
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(f.run("list_files").value("items").toArray().size(), 0);
        QCOMPARE(f.run("add_tag", {{"draft", QJsonObject{{"name", "Coding"}}}}, "tag").value("id"), "Coding");
        const QJsonObject filter{{"name", "Code"}, {"tag", "Coding"}, {"section", "library"}};
        const auto created = f.run("add_filter", {{"draft", filter}}, "filter");
        QVERIFY(!created.value("id").toString().isEmpty());
        QCOMPARE(f.run("list_filters").value("items").toArray().size(), 1);
        QCOMPARE(f.run("edit_tag", {{"id", "Coding"}, {"patch", QJsonObject{{"name", "Development"}}}}, "rename")
                     .value("id"),
                 "Development");
        QCOMPARE(f.service.catalog().filters.front().tag, "Development");
        QVERIFY(f.run("get_system_usage").contains("available"));
        QVERIFY(f.run("get_running_apps", {{"titles", true}}).contains("code"));
        QCOMPARE(f.run("get_usage_history").value("samples").toArray().size(), 0);
        QCOMPARE(f.run("list_plugins").value("code"), "unavailable");
        QCOMPARE(f.run("install_plugin", {{"id", "test"}}, "no-market").value("code"), "unavailable");
    }

    void failed_plugin_disable_does_not_claim_success() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"plugins.manage", "plugins.read"});
        PluginManager manager(f.service, f.window);
        foradeck::plugin_package package;
        package.id = "test.package";
        package.kind = foradeck::plugin_kind::native;
        package.name = "Fixture";
        package.digest = "test";
        manager.packages = {package};
        manager.attempted_native.insert(package.id);
        const auto key = manager.setting_key(package, "enabled");
        QVERIFY(
            manager.save_approvals({{key, true}, {manager.setting_key(package, "digest"), package.digest.toHex()}}));
        manager.allow_approval_write = [] { return false; };
        const QJsonObject args{{"id", package.id}, {"enabled", false}};
        const auto failed = f.run("set_plugin", args, "failed", true);
        QCOMPARE(failed.value("code"), "store_error");
        QVERIFY(!failed.contains("status"));
        QCOMPARE(failed.value("saved"), false);
        const auto snapshot = f.directory.filePath("durable.ini");
        QVERIFY(QFile::copy(manager.approvals.fileName(), snapshot));
        QVERIFY(QSettings(snapshot, QSettings::IniFormat).value(key).toBool());
        manager.allow_approval_write = {};
        const auto saved = f.run("set_plugin", args, "retry", true);
        QCOMPARE(saved.value("status"), "restart_required");
        QCOMPARE(saved.value("saved"), true);
    }

    void usage_does_not_disclose_history_or_launches() {
        const QJsonObject expected{{"available", true},   {"timestamp_ms", 42},        {"cpu_percent", 0.1},
                                   {"memory_bytes", 100}, {"total_memory_bytes", 200}, {"process_count", 3},
                                   {"gap", false}};
        auto snapshot = expected;
        snapshot.insert("history_minutes", 60);
        snapshot.insert("launches", QJsonArray{"workspace"});
        QCOMPARE(AiService::usage_summary(snapshot), expected);
    }

    void event_limits_and_gaps() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"usage", "reports"});
        auto &cloud = f.assistant.cloud();
        auto &settings = f.service.settings;
        QVERIFY(!cloud.prepare("failure", {}));
        QVERIFY(!cloud.prepare("high_cpu", {}));
        QVERIFY(!cloud.prepare("new_apps", {}));
        const auto sample = [&](qint64 time, int cpu, bool gap = false) {
            return cloud.high_load_event(
                {{"timestamp_ms", time}, {"available", true}, {"cpu_percent", cpu}, {"gap", gap}});
        };
        int requests = 0;
        for (int i = 1; i <= 10; ++i)
            requests += sample(i * 2500, 90) ? 1 : 0;
        QCOMPARE(requests, 1);
        QVERIFY(!sample(27500, 99));
        QVERIFY(!sample(30000, 45));
        QVERIFY(!sample(32500, 93));
        QVERIFY(!sample(70000, 96, true));
        QVERIFY(!sample(77500, 91));
        QVERIFY(!sample(87500, 99));
        QVERIFY(sample(90000, 90));
        settings.setValue("ai/day", QDate::currentDate().toString(Qt::ISODate));
        settings.setValue("ai/daily_limit", 1);
        settings.setValue("ai/count", 1);
        QVERIFY(!cloud.prepare("test", {}));
        settings.setValue("ai/day", QDate::currentDate().addDays(-1).toString(Qt::ISODate));
        QVERIFY(cloud.prepare("test", {}));
        cloud.cancel();
    }

    void cloud_preflight_reports_why_nothing_was_sent() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        auto &cloud = f.assistant.cloud();
        QSignalSpy finished(&cloud, &AiCloud::finished);
        const auto rejected = [&](const QString &mode, const QString &task, const QString &reason) {
            const auto count = finished.count();
            QVERIFY(!cloud.prepare(mode, task));
            QCOMPARE(finished.count(), count + 1);
            QCOMPARE(finished.last().first().toString(), cloud.summary());
            QVERIFY(cloud.summary().startsWith("Request not sent."));
            QVERIFY2(cloud.status().contains(reason), qPrintable(cloud.status()));
            QVERIFY(!cloud.busy());
            QVERIFY(cloud.last_payload().isEmpty());
            QCOMPARE(f.service.settings.value("ai/count").toInt(), 0);
        };
        f.enable({});
        rejected("tags", {}, "view applications");
        rejected("report", {}, "run reports");
        rejected("usage", {}, "system usage");
        rejected("question", "   ", "Enter a question");
        rejected("question", QString(4000, 'a'), "Shorten");
        rejected("question", "password=do-not-send", "sensitive");
        QVERIFY(!cloud.status().contains("do-not-send"));
        f.enable({"apps.read", "reports"});
        rejected("report", {}, "complete a workspace run");
        rejected("tags", {}, "Select");
        QVERIFY(!f.add_fixture().isEmpty());
        rejected("tags", {}, "manage tags");
        f.service.settings.setValue("ai/model", "bad model");
        rejected("test", {}, "model");
        f.service.settings.setValue("ai/model", fixture_model);
        f.service.settings.setValue("ai/day", QDate::currentDate().toString(Qt::ISODate));
        f.service.settings.setValue("ai/count", 20);
        cloud.ask("test");
        QVERIFY(cloud.summary().contains("Daily request limit reached."));
        QCOMPARE(f.service.settings.value("ai/count").toInt(), 20);
    }

    void cloud_application_names_are_not_credentials() {
        const ai::policy policy{true, false, {"apps.read", "tags.edit"}};
        const auto request = [&](const QString &name) {
            const QJsonObject row{{"id", "42"}, {"name", name}};
            return ai::cloud_payload("openai", fixture_model, "Suggest tags", {{"applications", QJsonArray{row}}},
                                     {tag_tool}, policy);
        };
        for (const auto &name : {"Kaspersky Password Manager", "KeePass Password Safe", "1Password", "Token"})
            QVERIFY2(!request(name).isEmpty(), name);
        for (const auto &name : {"Password Manager --token=do-not-send", "password=do-not-send", "sk-proj-testfixture",
                                 "https://user:pass@example.invalid", "Editor --password do-not-send"})
            QVERIFY2(request(name).isEmpty(), name);
        QVERIFY(ai::contains_secret("password do-not-send"));
        QVERIFY(ai::contains_secret("password=Manager"));
        QVERIFY(ai::contains_secret("--password Manager"));
        QVERIFY(ai::contains_secret(R"({"apiKey":"do-not-send"})"));
    }

    void large_application_lists_survive_both_provider_adapters() {
        const ai::policy policy{true, false, {"apps.read", "tags.edit"}};
        QJsonArray rows;
        for (auto i = 1; i <= 1500; ++i)
            rows.append(
                QJsonObject{{"id", QString::number(i)}, {"name", QString("Password Manager Edition %1").arg(i)}});
        const QJsonObject context{{"applications", rows}};
        QVERIFY(encoded(context).size() > 64 * 1024);
        for (const auto &provider : {"openai", "anthropic"}) {
            const auto payload =
                ai::cloud_payload(provider, fixture_model, "Suggest tags", context, {tag_tool}, policy);
            QVERIFY(!payload.isEmpty());
            const bool openai = QString(provider) == "openai";
            const auto input =
                openai ? payload.value("input") : payload.value("messages").toArray().at(0).toObject().value("content");
            const auto sent = QJsonDocument::fromJson(input.toString().toUtf8()).object();
            QCOMPARE(sent.value("context").toObject(), context);
            QVERIFY(payload.value(openai ? "max_output_tokens" : "max_tokens").toInt() > 2048);
        }
    }

    void bulk_tag_preflight_accounts_for_provider_escaping() {
        const ai::policy policy{true, false, {"apps.read", "tags.edit"}};
        QJsonArray rows, ids;
        const auto preflight = [&](const QString &provider) {
            ai::payload_error error = ai::payload_error::invalid;
            ai::cloud_payload(provider, fixture_model, "Suggest tags", {{"applications", rows}}, {tag_tool}, policy,
                              &error);
            return error;
        };
        const auto answer = [&](const QString &provider) {
            return response(provider, {{"ids", ids}, {"tags", QJsonArray{"Tools"}}});
        };
        constexpr auto max_openai = (plugin_protocol::max_request_size - 4096 - 1) / 11;
        for (int i = 0; i < 50000; ++i) {
            const auto id = QString::number(100000 + i);
            ids.append(id);
            rows.append(QJsonObject{{"id", id}, {"name", "Editor"}});
            if (rows.size() == max_openai) {
                QCOMPARE(preflight("openai"), ai::payload_error::none);
                QVERIFY(ai::parse_answer("openai", answer("openai"), {tag_tool}, policy));
            } else if (rows.size() == max_openai + 1) {
                QCOMPARE(preflight("openai"), ai::payload_error::input_too_large);
            }
        }
        QCOMPARE(preflight("openai"), ai::payload_error::input_too_large);
        QVERIFY(answer("openai").size() > plugin_protocol::max_request_size);
        QCOMPARE(preflight("anthropic"), ai::payload_error::none);
        QVERIFY(ai::parse_answer("anthropic", answer("anthropic"), {tag_tool}, policy));
    }

    void cloud_sends_and_tags_the_entire_selection() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("catalog.db");
        QVector<app_record> apps;
        for (auto i = 1; i <= 201; ++i) {
            app_record app;
            app.name = QString("Editor %1").arg(i);
            app.target_kind = "steam";
            app.path = QString::number(20000 + i);
            apps.append(app);
        }
        QCOMPARE(Database(path).import_records(apps).added, 201);
        DesktopService service(nullptr, checked_fixture_path(directory), path, nullptr, fixture_environment());
        install_fixture_monitor(service);
        QWidget window;
        AiService assistant(service, window);
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("ai/binding", ai::profile_identity(service.settings));
        service.settings.setValue("ai/enabled", true);
        service.settings.setValue("ai/cloud", true);
        service.settings.setValue("ai/provider", "openai");
        service.settings.setValue("ai/model", fixture_model);
        service.settings.setValue("ai/automatic", true);
        service.settings.setValue("ai/cloud_grants", QStringList{"apps.read", "tags.edit"});
        assistant.reload();
        QVector<qint64> selected;
        QJsonArray ids;
        for (const auto &app : service.catalog().applications) {
            selected.append(app.id);
            ids.append(QString::number(app.id));
        }
        QCOMPARE(selected.size(), 201);
        service.select_applications(selected);
        auto &cloud = assistant.cloud();
        for (const auto &kind : {"task", "tags"}) {
            QVERIFY2(cloud.prepare(kind, "Group the applications by purpose"), qPrintable(cloud.summary()));
            QCOMPARE(cloud.pending->context.value("applications").toArray().size(), 201);
            QCOMPARE(cloud.pending->selected.size(), 201);
            cloud.cancel();
        }
        service.settings.setValue("ai/events/new_apps", true);
        cloud.scanned_ids = QSet<qint64>(selected.cbegin(), selected.cend());
        QVERIFY(cloud.prepare("new_apps", {}));
        QCOMPARE(cloud.pending->context.value("applications").toArray().size(), 201);
        cloud.cancel();
        QVERIFY(cloud.prepare("tags", {}));
        const QJsonObject arguments{{"ids", ids}, {"tags", QJsonArray{"Tools"}}};
        cloud.receive(cloud.pending->generation, response("openai", arguments));
        QTRY_VERIFY_WITH_TIMEOUT(!cloud.busy(), 10000);
        for (const auto id : selected)
            QCOMPARE(service.model.find(id)->tags, QStringList{"Tools"});
        auto renamed = *service.model.find(selected.at(78));
        renamed.name = "Editor --token=do-not-send";
        QVERIFY(service.save_application(renamed));
        QTRY_VERIFY(!service.saving_catalog());
        service.select_applications(selected);
        QVERIFY(!cloud.prepare("task", "Group by purpose"));
        QVERIFY(cloud.summary().contains("79"));
        QVERIFY(!cloud.summary().contains("do-not-send"));
        QVERIFY(cloud.last_payload().isEmpty());
    }

    void cloud_rejects_stale_selection() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture().toLongLong();
        QVERIFY(id > 0);
        f.enable({"apps.read", "tags.edit"});
        auto &cloud = f.assistant.cloud();
        f.service.select_applications({id});
        QVERIFY(cloud.prepare("tags", {}));
        QCOMPARE(cloud.pending->selected.size(), 1);
        QCOMPARE(cloud.pending->selected.value(QString::number(id)).id, id);
        QCOMPARE(cloud.pending->context.value("applications").toArray().size(), 1);
        cloud.cancel();
        QVERIFY(cloud.summary().contains("not sent"));
        f.service.select_applications({id, id + 1});
        QVERIFY(!cloud.prepare("tags", {}));
        QVERIFY(cloud.summary().contains("selection"));
        QVERIFY(cloud.last_payload().isEmpty());
    }

    void cloud_feedback_separates_check_and_answer() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({}, false, "anthropic");
        ui_context context;
        context.service = &f.service;
        context.settings = &f.service.settings;
        context.window = &f.window;
        std::unique_ptr<QWidget> dialog(AiService::dialog(context, &f.window));
        dialog->show();
        auto *banner = dialog->findChild<QWidget *>("ai_banner");
        auto *output = dialog->findChild<QTextEdit *>("ai_result");
        QVERIFY(banner && output && output->isVisible());
        QSignalSpy behind(&f.service, &DesktopService::message);
        auto &cloud = f.assistant.cloud();
        QSignalSpy finished(&cloud, &AiCloud::finished);
        const auto reply = encoded(
            {{"stop_reason", "end_turn"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "Hello"}}}}});
        QVERIFY(cloud.prepare("test", {}));
        cloud.send("anthropic", {});
        QVERIFY(cloud.summary().startsWith("Request not sent."));
        QVERIFY(cloud.summary().contains("key"));
        QVERIFY(cloud.prepare("test", {}));
        cloud.receive(cloud.pending->generation, reply);
        QCOMPARE(cloud.summary(), QString("Connection successful."));
        QVERIFY(banner->isVisible());
        const auto labels = banner->findChildren<QLabel *>();
        QVERIFY(std::ranges::any_of(labels, [&](const auto *label) { return label->text() == cloud.summary(); }));
        QCOMPARE(behind.count(), 0);
        QVERIFY(output->toPlainText().isEmpty());
        QVERIFY(cloud.prepare("question", "Hi"));
        cloud.receive(cloud.pending->generation, reply);
        QCOMPARE(cloud.summary(), QString("Answer received."));
        QCOMPARE(cloud.status(), QString("Hello"));
        QCOMPARE(cloud.provider_status(), QString("Connection successful."));
        QCOMPARE(finished.size(), 3);
        QCOMPARE(finished.last().first().toString(), cloud.summary());
        QVERIFY(cloud.prepare("test", {}));
        cloud.receive(cloud.pending->generation, "{}");
        QVERIFY(cloud.summary().contains("Connection check failed."));
        QCOMPARE(cloud.answer(), QString("Hello"));
        QCOMPARE(output->toPlainText(), QString("Hello"));
        QCOMPARE(behind.count(), 0);
        QCOMPARE(finished.size(), 4);
        QVERIFY(!cloud.busy());
        cloud.save_key("anthropic", "invalid key");
        QCOMPARE(finished.size(), 5);
        QVERIFY(cloud.summary().startsWith("Key not saved."));
        QVERIFY(!cloud.summary().contains("invalid key"));
    }

    void cloud_renders_markdown_in_the_answer_only() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.complete_first_run();
        service.complete_onboarding();
        QTRY_VERIFY(!service.saving_catalog());
        auto *assistant = desktop.window->findChild<AiService *>();
        QVERIFY(assistant);
        service.settings.setValue("ai/binding", ai::profile_identity(service.settings));
        service.settings.setValue("ai/enabled", true);
        service.settings.setValue("ai/cloud", true);
        service.settings.setValue("ai/provider", "anthropic");
        service.settings.setValue("ai/model", fixture_model);
        assistant->reload();
        desktop.trigger("ai_settings");
        auto *output = desktop.window->findChild<QTextEdit *>("ai_result");
        QVERIFY(output && output->isVisible() && output->isReadOnly());
        auto &cloud = assistant->cloud();
        const auto respond = [&](const QString &text) {
            QVERIFY(cloud.prepare("question", "Suggest categories"));
            const QJsonObject part{{"type", "text"}, {"text", text}};
            cloud.receive(cloud.pending->generation,
                          encoded({{"stop_reason", "end_turn"}, {"content", QJsonArray{part}}}));
        };
        respond(QStringLiteral("**Группы** и *теги*\n\n> Можно объединить похожие приложения.\n\n"
                               "| Приложение | Тег |\n| --- | --- |\n| Editor | Работа |\n| Steam | Игры |"));
        auto *doc = output->document();
        QVERIFY(doc->find(QStringLiteral("Группы")).charFormat().fontWeight() >= QFont::Bold);
        QVERIFY(doc->find(QStringLiteral("теги")).charFormat().fontItalic());
        QVERIFY(doc->find(QStringLiteral("Можно")).blockFormat().intProperty(QTextFormat::BlockQuoteLevel) > 0);
        auto *table = doc->find("Editor").currentTable();
        QVERIFY(table);
        QCOMPARE(table->columns(), 2);
        QCOMPARE(table->rows(), 3);
        QCOMPARE(table->cellAt(0, 0).firstCursorPosition().block().text(), QStringLiteral("Приложение"));
        QVERIFY(doc->find(QStringLiteral("Приложение")).charFormat().fontWeight() >= QFont::Bold);
        QCoreApplication::processEvents();
        capture_widget(output->window(), "ai-markdown.png");
        respond("![hidden](file:///not-an-image)\n\n<img src='https://example.invalid/image'>\n\n"
                "[link](https://example.invalid)\n\n```text\n**literal**\n```");
        QVERIFY(output->toPlainText().contains("**literal**"));
        for (auto block = output->document()->begin(); block.isValid(); block = block.next())
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                QVERIFY(!it.fragment().charFormat().isImageFormat());
                QVERIFY(!it.fragment().charFormat().isAnchor());
            }
        QVERIFY(!cloud.prepare("question", {}));
        QCOMPARE(output->toPlainText(), cloud.status());
        QVERIFY(output->document()->rootFrame()->childFrames().isEmpty());
    }

    void cloud_response() {
        QFETCH(QString, provider);
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        f.enable({"apps.read", "tags.edit"}, false, provider);
        auto &cloud = f.assistant.cloud();
        QVERIFY(cloud.prepare("tags", {}));
        const auto request = QJsonDocument::fromJson(cloud.pending->payload).object();
        const auto spec = request.value("tools").toArray().first().toObject();
        QCOMPARE(spec.value("name"), tag_tool);
        QVERIFY(spec.contains(provider == "openai" ? "parameters" : "input_schema"));
        if (provider == "openai")
            QCOMPARE(request.value("store"), QJsonValue(false));
        QVERIFY(!cloud.pending->payload.contains("--saved"));
        QVERIFY(!cloud.pending->payload.contains(f.directory.path().toUtf8()));
        const auto first = cloud.pending->generation;
        cloud.receive(first, response(provider, tags(id)));
        auto *dialog = f.window.findChild<QDialog *>("ai_confirm");
        QVERIFY(dialog);
        dialog->accept();
        QTRY_VERIFY(!cloud.busy());
        QCOMPARE(f.service.model.find(id.toLongLong())->tags, QStringList{"Tools"});
        QVERIFY(cloud.prepare("tags", {}));
        const auto second = cloud.pending->generation;
        cloud.receive(first, response(provider, tags(id, "Late")));
        QVERIFY(cloud.busy());
        f.service.settings.setValue("ai/cloud_grants", QStringList{"apps.read"});
        cloud.receive(second, response(provider, tags(id, "Late")));
        QVERIFY(!cloud.busy());
        QCOMPARE(f.service.model.find(id.toLongLong())->tags, QStringList{"Tools"});
        f.enable({"apps.read", "tags.edit"}, true, provider);
        QVERIFY(cloud.prepare("tags", {}));
        cloud.receive(cloud.pending->generation, response(provider, tags("9999", "Wrong")));
        QVERIFY(!cloud.busy());
        QCOMPARE(f.service.model.find(id.toLongLong())->tags, QStringList{"Tools"});
        QVERIFY(cloud.prepare("tags", {}));
        const auto old = cloud.pending->generation;
        cloud.cancel();
        cloud.receive(old, response(provider, tags(id, "Cancelled")));
        QCOMPARE(f.service.model.find(id.toLongLong())->tags, QStringList{"Tools"});
        QVERIFY(cloud.prepare("tags", {}));
        cloud.send(provider, {});
        QVERIFY(!cloud.busy());
        QVERIFY(!cloud.last_payload().size());
    }

    void refuse_incomplete_duplicate_and_unoffered_calls() {
        const ai::policy access{true, true, {"apps.read", "tags.edit", "launch"}};
        const QStringList offered{tag_tool};
        for (const auto &provider : {QString("openai"), QString("anthropic")}) {
            const auto body = response(provider, tags("1"));
            QVERIFY(ai::parse_answer(provider, body, offered, access));
            QVERIFY(!ai::parse_answer(provider, body.chopped(1), offered, access));
            QVERIFY(!ai::parse_answer(provider, body, {}, access));
            QVERIFY(!ai::parse_answer(provider, response(provider, tags("1"), "foradeck_shell"), offered, access));
            const auto outputs = provider == "openai" ? "output" : "content";
            auto invalid = QJsonDocument::fromJson(body).object();
            auto rows = invalid.value(outputs).toArray();
            rows.append(rows.first());
            invalid.insert(outputs, rows);
            QVERIFY(!ai::parse_answer(provider, encoded(invalid), offered, access));
            invalid = QJsonDocument::fromJson(body).object();
            invalid.insert(provider == "openai" ? "status" : "stop_reason", "incomplete");
            QVERIFY(!ai::parse_answer(provider, encoded(invalid), offered, access));
        }
        ai::payload_error error;
        QVERIFY(ai::cloud_payload("other", fixture_model, "hello", {}, {}, access, &error).isEmpty());
        QCOMPARE(error, ai::payload_error::invalid);
        QVERIFY(ai::cloud_payload("openai", fixture_model, "password=do-not-send", {}, {}, access, &error).isEmpty());
        QCOMPARE(error, ai::payload_error::sensitive_input);
        const QJsonObject large{{"name", QString(64 * 1024, 'x')}};
        QVERIFY(ai::cloud_payload("openai", fixture_model, "hello", large, {}, access, &error).isEmpty());
        QCOMPARE(error, ai::payload_error::input_too_large);
        QVERIFY(!ai::cloud_payload("openai", fixture_model, QString(4000, 'x'), {}, {}, access, &error).isEmpty());
        QCOMPARE(error, ai::payload_error::none);
        QVERIFY(!ai::valid_model("model\r\nbogus"));
        QVERIFY(!AiCloud::valid_key("openai", "ghp_fixture"));
        QVERIFY(!AiCloud::valid_key("anthropic", "github_pat_fixture"));
        QVERIFY(!AiCloud::valid_key("openai", "sk-ant-fixture"));
        QVERIFY(!AiCloud::valid_key("anthropic", "sk-proj-fixture"));
        QVERIFY(!AiCloud::valid_key("other", "fixture"));
        QVERIFY(!AiCloud::valid_key("openai", "fixture\r\ninvalid"));
        QVERIFY(AiCloud::valid_key("openai", "sk-proj-fixture"));
        QVERIFY(AiCloud::valid_key("anthropic", "sk-ant-fixture"));
    }

    void settings_keep_trust_for_the_selected_model_after_first_apply() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        ui_context context;
        context.service = &f.service;
        context.settings = &f.service.settings;
        context.window = &f.window;
        std::unique_ptr<QWidget> page(AiService::dialog(context, nullptr));
        auto *model = page->findChild<QLineEdit *>("ai_model");
        auto *global = page->findChild<QComboBox *>("ai_default");
        auto *mode = page->findChild<QComboBox *>("ai_override");
        auto *apply = page->findChild<QPushButton *>("ai_apply");
        auto *direct = page->findChild<QCheckBox *>("ai_cloud");
        auto *master = page->findChild<QCheckBox *>("ai_enabled");
        QVERIFY(model && global && mode && apply && direct && master);
        master->click();
        direct->click();
        model->setText("A");
        global->setCurrentIndex(1);
        mode->setCurrentIndex(1);
        apply->click();
        QVERIFY(!ai::permissions(f.service.settings, ai::channel::cloud).automatic);
        model->setText("B");
        QCOMPARE(mode->currentData().toString(), "inherit");
        model->setText("A");
        QCOMPARE(mode->currentData().toString(), "manual");
        QVERIFY(!apply->isEnabled());
        model->setText("bad model");
        QVERIFY(!apply->isEnabled());
        direct->click();
        QVERIFY(apply->isEnabled());
        apply->click();
        QCOMPARE(f.service.settings.value("ai/model").toString(), "A");
        QVERIFY(!f.service.settings.value("ai/cloud").toBool());
    }

    void scenario_rechecks_targets_and_clears_previous_result() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        QVERIFY(!id.isEmpty());
        f.enable({"scenarios.run", "launch", "reports"});
        const auto request = f.service.save_scenario({0, "Guarded", {{id.toLongLong(), 60000, true, {}}}});
        QVERIFY(request);
        QTRY_VERIFY(!f.service.saving_catalog() && f.service.catalog().scenarios.size() == 1);
        const auto scenario = f.service.catalog().scenarios.first().id;
        const QJsonObject args{{"id", QString::number(scenario)}};
        QCOMPARE(f.run("run_scenario", args, "first").value("status"), "preflight");
        QTRY_COMPARE(f.service.scenario_run_id(), scenario);
        auto entry = *f.service.model.find(id.toLongLong());
        entry.arguments = "--changed";
        f.service.save_application(entry);
        QTRY_VERIFY(!f.service.saving_catalog() && !f.service.is_scenario_active());
        QCOMPARE(f.run("scenario_status").value("outcome").toInt(), static_cast<int>(operation_state::cancelled));
        QCOMPARE(f.service.catalog().applications.front().launch_count, 0);
        f.service.run_scenario(scenario + 100);
        QTRY_VERIFY(!f.service.is_scenario_active());
        const auto result = f.run("scenario_status");
        QCOMPARE(result.value("outcome").toInt(), static_cast<int>(operation_state::error));
        QVERIFY(result.value("steps").toArray().isEmpty());
        f.service.run_scenario(scenario);
        f.service.cancel_scenario();
        QCOMPARE(f.run("scenario_status").value("outcome").toInt(), static_cast<int>(operation_state::cancelled));
    }

    void delayed_scenario_stops_after_plugin_changes_its_target() {
        for (const auto &field : QStringList{"path", "arguments", "defaultLaunchProfile"}) {
            std::atomic_int launches = 0;
            auto environment = fixture_environment();
            environment.launcher = [&](const app_record &, Application::launch_mode) {
                ++launches;
                return qint64{0};
            };
            fixture f(std::move(environment));
            QTRY_VERIFY(f.service.is_ready());
            const auto id = f.add_fixture();
            QVERIFY(!id.isEmpty());
            QVERIFY(f.service.save_scenario({0, "Delayed", {{id.toLongLong(), 60000, true, {}}}}));
            QTRY_VERIFY(!f.service.saving_catalog() && f.service.catalog().scenarios.size() == 1);
            const auto scenario = f.service.catalog().scenarios.first().id;
            f.service.run_scenario(scenario);
            QTRY_COMPARE(f.service.scenario_run_id(), scenario);
            QCOMPARE(f.service.step_states.value(0), "delaying");

            // A changed target must resolve successfully before the editor can commit the new path.
            const auto value = field == "path"        ? QString::fromUtf8(FORADECK_BINARY)
                               : field == "arguments" ? QStringLiteral("--changed")
                                                      : QStringLiteral("configured");
            PluginCatalog plugin(f.service, &f.window);
            const auto result = std::make_shared<QJsonObject>();
            plugin.call(
                "catalog.applications.proposeUpdate", {{"target", id}, {"patch", QJsonObject{{field, value}}}},
                {"catalog.applications.read", "catalog.applications.edit", "catalog.applications.changeTargets"},
                std::make_shared<std::atomic_bool>(true), [result](const auto &data) { *result = data; });
            auto *approval = f.window.findChild<QDialog *>();
            QVERIFY(approval);
            approval->accept();
            QTRY_COMPARE(result->value("result").toObject().value("status"), "applied");
            if (f.service.scenario_timer.isActive())
                f.service.scenario_timer.start(0);
            QTRY_VERIFY(!f.service.is_scenario_active());
            QCOMPARE(launches.load(), 0);
            QCOMPARE(f.service.catalog().applications.first().launch_count, 0);
        }
    }

    void review_distinguishes_names_and_preserves_repeated_urls() {
        const QJsonArray targets{QJsonObject{{"id", "3"}, {"name", "Editor"}},
                                 QJsonObject{{"id", "8"}, {"name", "Editor"}}};
        const auto url = QStringLiteral("https://example.invalid/review");
        const QJsonArray external{QJsonObject{{"urls", QJsonArray{url, url}}}};
        const auto summary = ai_review::summary({{"targets", targets}, {"externalResources", external}});
        QVERIFY(summary.contains("Targets: 4"));
        QVERIFY(summary.contains("Editor · #3") && summary.contains("Editor · #8"));
        QCOMPARE(summary.count(url), 2);
        const QJsonArray hidden{QJsonObject{{"id", "42"}, {"name", QStringLiteral("\u200d")}}};
        const QJsonArray wrapper{QJsonObject{{"applicationId", "42"}, {"urls", QJsonArray{url}}}};
        const auto fallback = ai_review::summary({{"targets", hidden}, {"externalResources", wrapper}});
        QCOMPARE(fallback.count("#42"), 1);
        QVERIFY(fallback.contains("Targets: 2") && fallback.contains(url));
    }

    void browser_set_consent_matches_workspace_launch_data() {
        QTest::addColumn<QString>("card");
        QTest::addColumn<bool>("private_window");
        QTest::addColumn<QString>("profile");
        QTest::newRow("normal set ignores private card") << QString("private") << false << QString{};
        QTest::newRow("private set ignores normal card") << QString("normal") << true << QString{};
        QTest::newRow("explicit set profile") << QString("private") << false << QString("profile:Default");
    }

    void browser_set_consent_matches_workspace_launch() {
        QFETCH(QString, card);
        QFETCH(bool, private_window);
        QFETCH(QString, profile);
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        app_record browser;
        browser.name = "Browser";
#ifdef Q_OS_WIN
        browser.path = f.directory.filePath("chrome.exe");
#else
        browser.path = f.directory.filePath("chrome");
#endif
        browser.default_launch_profile = card;
        // A stored browser card is sufficient. No browser or user profile is opened.
        browser.id = Database(f.database).save_application(browser);
        workspace_item item;
        item.application_id = browser.id;
        item.reuse_existing = false;
        item.launch_profile = profile;
        item.browser_set = workspace_browser_set{private_window, {"https://example.invalid/test"}};
        f.service.save_workspace({0, "Review", {item}});
        QTRY_VERIFY(!f.service.saving_catalog() && f.service.catalog().workspaces.size() == 1);
        const auto space = f.service.catalog().workspaces.first();
        QCOMPARE(f.service.catalog().applications.first().default_launch_profile, card);
        f.enable({"workspaces.run", "launch", "urls.open"});
        QJsonObject outcome;
        f.assistant.request(ai::channel::mcp, "foradeck_run_workspace",
                            {{"id", QString::number(space.id)}, {"requestId", "browser"}},
                            [&](auto reply) { outcome = reply; });
        auto *dialog = f.window.findChild<QDialog *>("ai_confirm");
        QVERIFY(dialog && dialog->isVisible());
        auto *summary = dialog->findChild<QLabel *>("action_summary");
        auto *details = dialog->findChild<QPlainTextEdit *>("review_details");
        auto *toggle = dialog->findChild<QPushButton *>("review_details_toggle");
        QVERIFY(summary && details && toggle);
        QVERIFY(summary->text().contains(private_window ? "Private window" : "Normal window"));
        QVERIFY(summary->text().contains(profile.isEmpty() ? QString("Browser default") : profile));
        QVERIFY(summary->text().contains(item.browser_set->urls.first()));
        toggle->click();
        const auto data = QJsonDocument::fromJson(details->toPlainText().toUtf8()).object();
        const auto target = data.value("targets").toArray().at(0).toObject();
        QCOMPARE(target.value("profile"), workspace_launch_profile(space.items.first(), browser));
        QCOMPARE(target.value("profile"), profile);
        QCOMPARE(target.value("privateWindow"), private_window);
        QCOMPARE(data.value("externalResources").toArray().at(0).toObject().value("privateWindow"), private_window);
        if (profile.isEmpty()) {
            const auto planned = Application::with_workspace_browser_set(browser, target.value("profile").toString(),
                                                                         *space.items.first().browser_set);
            QCOMPARE(planned.arguments.contains("--incognito"), private_window);
        }
        dialog->reject();
        QCOMPARE(outcome.value("status"), "cancelled");
        QVERIFY(!f.service.workspace_runs().active());
    }

    void hidden_profiles_and_external_workspace_consent() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        const auto id = f.add_fixture();
        QVERIFY(!id.isEmpty());
        auto entry = *f.service.model.find(id.toLongLong());
        entry.default_launch_profile = "profile:" + f.directory.filePath("private-profile");
        f.service.save_application(entry);
        QTRY_VERIFY(!f.service.saving_catalog());
        QCOMPARE(f.service.model.find(entry.id)->default_launch_profile, entry.default_launch_profile);
        workspace_item client;
        client.application_id = entry.id;
        client.launch_profile = entry.default_launch_profile;
        workspace_item page;
        page.kind = workspace_item_kind::url;
        page.target = "https://example.invalid/review";
        f.service.save_workspace({0, "Review", {client, page}});
        QTRY_VERIFY(!f.service.saving_catalog() && f.service.catalog().workspaces.size() == 1);
        const auto space = QString::number(f.service.catalog().workspaces.first().id);
        f.enable({"apps.read", "arguments.read"});
        const auto card = f.run("get_app", {{"id", id}, {"fields", QJsonArray{"defaultLaunchProfile"}}});
        QCOMPARE(card.value("name"), "Editor");
        QVERIFY(!card.contains("defaultLaunchProfile"));
        f.enable({"automation.read", "workspaces.read", "workspaces.run", "titles", "arguments.read", "launch",
                  "urls.open"});
        const auto data = f.run("get_workspace", {{"id", space}, {"fields", QJsonArray{"items"}}});
        QCOMPARE(data.value("items").toArray().size(), 2);
        QVERIFY(!encoded(data).contains("private-profile"));
        QVERIFY(!encoded(data).contains("Editor"));
        QVERIFY(!encoded(data).contains("example.invalid"));
        QJsonObject result;
        f.assistant.request(ai::channel::mcp, "foradeck_run_workspace", {{"id", space}, {"requestId", "test"}},
                            [&](auto reply) { result = reply; });
        auto *dialog = f.window.findChild<QDialog *>("ai_confirm");
        QVERIFY(dialog && dialog->isVisible());
        auto *details = dialog->findChild<QPlainTextEdit *>("review_details");
        auto *summary = dialog->findChild<QLabel *>("action_summary");
        auto *toggle = dialog->findChild<QPushButton *>("review_details_toggle");
        QVERIFY(details && summary && toggle && !details->isVisible());
        QVERIFY(details->document()->isEmpty());
        QVERIFY(summary->text().contains(page.target));
        QVERIFY(summary->text().contains("Editor"));
        QVERIFY(!summary->text().contains("executable") && !summary->text().contains("private-profile"));
        QVERIFY(!summary->text().contains("foradeck_") && !summary->text().contains("applicationId"));
        QTest::keyClick(toggle, Qt::Key_Space);
        QVERIFY(details->isVisible() && details->toPlainText().contains(page.target));
        dialog->reject();
        QCOMPARE(result.value("status"), "cancelled");
        QVERIFY(!f.service.workspace_runs().active());
    }

    void discovery_only_reports_committed_new_ids() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Manager worker(directory.filePath("fixture.db"), std::make_shared<std::atomic<quint64>>(0));
        worker.initialize(1);
        QVERIFY(worker.store);
        app_record existing;
        existing.name = "Keep";
        existing.path = QCoreApplication::applicationFilePath();
        const auto keep = worker.store->save_application(existing);
        worker.refresh();
        existing = worker.catalog.applications.first();
        const auto scan = std::make_shared<discovery_control>();
        scan->additions_only = true;
        const inventory_choices choices{{}, {existing}, {existing}};
        auto added = existing;
        added.id = 0;
        added.configuration_id = 0;
        added.target_id = 0;
        added.arguments = "--another";
        added.name = "New";
        QSignalSpy ids(&worker, &Manager::applications_discovered);
        worker.apply_catalog_preview({added}, {}, scan, import_conflict_policy::skip, {}, true, choices);
        QCOMPARE(ids.count(), 1);
        const auto inserted = ids.takeFirst().first().value<QVector<qint64>>();
        QCOMPARE(inserted.size(), 1);
        QVERIFY(inserted.first() != keep);
        QCOMPARE(worker.store->read().applications.size(), 2);
        const auto cancelled = std::make_shared<discovery_control>();
        cancelled->phase.store(discovery_phase::cancelling);
        QVERIFY_THROWS_EXCEPTION(
            DiscoveryCancelled,
            worker.apply_catalog_preview({added}, {}, cancelled, import_conflict_policy::skip, {}, true, choices));
        QCOMPARE(ids.count(), 0);
    }

    void request_preview_is_loaded_only_when_visible() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"apps.read"});
        auto &cloud = f.assistant.cloud();
        cloud.sent = QByteArray(256 * 1024, 'x');
        ++cloud.sent_revision;
        ui_context context;
        context.service = &f.service;
        context.settings = &f.service.settings;
        context.window = &f.window;
        std::unique_ptr<QWidget> page(AiService::dialog(context, nullptr));
        auto *payload = page->findChild<QPlainTextEdit *>("ai_payload");
        auto *toggle = page->findChild<QPushButton *>("ai_show_payload");
        auto *tabs = page->findChild<QTabBar *>("application_options_tabs");
        auto *key = page->findChild<QLineEdit *>("ai_key");
        QVERIFY(payload && toggle && tabs && key);
        QVERIFY(payload->document()->isEmpty());
        tabs->setCurrentIndex(tabs->count() - 1);
        QVERIFY(payload->document()->isEmpty());
        toggle->click();
        QCOMPARE(payload->toPlainText().size(), cloud.sent.size());
        QSignalSpy changes(payload, &QPlainTextEdit::textChanged);
        key->setText("test");
        QCOMPARE(changes.size(), 0);
        tabs->setCurrentIndex(0);
        QVERIFY(payload->document()->isEmpty());
        cloud.sent = "updated";
        ++cloud.sent_revision;
        emit cloud.changed();
        QVERIFY(payload->document()->isEmpty());
        tabs->setCurrentIndex(tabs->count() - 1);
        QCOMPARE(payload->toPlainText(), "updated");
        toggle->click();
        QVERIFY(payload->document()->isEmpty());
    }

    void settings_controls_expose_all_grants() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        ui_context context;
        context.service = &f.service;
        context.settings = &f.service.settings;
        context.window = &f.window;
        std::unique_ptr<QWidget> page(AiService::dialog(context, nullptr));
        auto *controls = page->findChild<QWidget *>("ai_controls");
        QVERIFY(controls && controls->property("foradeckPluginProtected").toBool());
        auto *master = page->findChild<QCheckBox *>("ai_enabled");
        auto *external = page->findChild<QCheckBox *>("ai_mcp");
        auto *apply = page->findChild<QPushButton *>("ai_apply");
        auto *permissions = page->findChild<QTreeWidget *>("ai_permissions");
        auto *key = page->findChild<QLineEdit *>("ai_key");
        QVERIFY(master && external && apply && permissions && key);
        QCOMPARE(key->echoMode(), QLineEdit::Password);
        QVERIFY(!master->isChecked() && !external->isChecked());
        QVERIFY(apply->isHidden());
        QSet<QString> keys;
        for (int i = 0; i < permissions->topLevelItemCount(); ++i) {
            auto *item = permissions->topLevelItem(i);
            const auto grant = item->data(0, Qt::UserRole).toString();
            QVERIFY(!keys.contains(grant));
            keys.insert(grant);
            QCOMPARE(item->checkState(1), Qt::Unchecked);
            QCOMPARE(item->checkState(2), Qt::Unchecked);
            if (grant == "scenarios.edit") {
                QVERIFY(item->data(1, Qt::CheckStateRole).isValid());
                QVERIFY(!item->data(2, Qt::CheckStateRole).isValid());
            }
            if (grant == "reports")
                item->setCheckState(1, Qt::Checked);
        }
        for (const auto &entry : ai::tools())
            for (const auto &grant : entry.permissions)
                QVERIFY2(keys.contains(grant), qPrintable(grant));
        master->click();
        external->click();
        QVERIFY(apply->isEnabled());
        apply->click();
        QVERIFY(!f.assistant.endpoint().isEmpty());
        QVERIFY(apply->isHidden());
        QCOMPARE(ai::permissions(f.service.settings, ai::channel::mcp).grants, QSet<QString>{"reports"});
        QVERIFY(!ai::permissions(f.service.settings, ai::channel::cloud).enabled);
        master->click();
        QVERIFY(f.assistant.endpoint().isEmpty());
        QVERIFY(!f.service.settings.value("ai/enabled").toBool());
    }

    void disabled_access_survives_write_failure_and_retry() {
        fixture f;
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"apps.read"});
        auto &settings = f.service.settings;
        settings.sync();
        QCOMPARE(settings.status(), QSettings::NoError);
        ui_context context;
        context.service = &f.service;
        context.settings = &settings;
        context.window = &f.window;
        std::unique_ptr<QWidget> page(AiService::dialog(context, nullptr));
        auto *master = page->findChild<QCheckBox *>("ai_enabled");
        QVERIFY(master && master->isChecked());
        const auto path = settings.fileName();
        const auto saved = f.directory.filePath("saved.ini");
        QVERIFY(QFile::rename(path, saved));
        QVERIFY(QDir().mkdir(path));
        master->click();
        QVERIFY(f.assistant.endpoint().isEmpty());
        QVERIFY(!ai::permissions(settings, ai::channel::mcp).enabled);
        QVERIFY(!ai::permissions(settings, ai::channel::cloud).enabled);
        QVERIFY(QSettings(saved, QSettings::IniFormat).value("ai/enabled").toBool());
        page.reset(AiService::dialog(context, nullptr));
        master = page->findChild<QCheckBox *>("ai_enabled");
        auto *retry = page->findChild<QPushButton *>("ai_apply");
        auto *warning = page->findChild<QLabel *>("ai_status");
        QVERIFY(master && !master->isChecked());
        QVERIFY(retry && !retry->isHidden() && retry->isEnabled());
        QVERIFY(warning && !warning->isHidden() && warning->text().contains("restart"));
        QVERIFY(QDir().rmdir(path));
        QVERIFY(QFile::rename(saved, path));
        retry->click();
        QVERIFY(retry->isHidden() && warning->isHidden());
        // Open a separate copy to avoid consulting QSettings' shared in-process cache.
        const auto verified = f.directory.filePath("verified.ini");
        QVERIFY(QFile::copy(path, verified));
        QSettings reopened(verified, QSettings::IniFormat);
        QVERIFY(!reopened.value("ai/enabled", true).toBool());
        QCOMPARE(reopened.value("ai/cloud_grants").toStringList(), QStringList{"apps.read"});
    }

    void connected_stdio_launch_is_not_replayed() {
        std::atomic_int launches{0};
        QString received;
        auto desktop = fixture_environment();
        desktop.launcher = [&](const app_record &record, Application::launch_mode) {
            if (launches.load() == 0)
                received = record.arguments;
            ++launches;
            return qint64{123};
        };
        fixture f(std::move(desktop));
        QTRY_VERIFY(f.service.is_ready());
        f.enable({"apps.read", "apps.add", "targets.edit", "tags.edit", "launch", "launch.arguments", "reports"});
        QVERIFY(!f.assistant.endpoint().isEmpty());
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        for (const auto *key : {"HOME", "LOCALAPPDATA", "XDG_DATA_HOME"})
            environment.insert(key, f.profile);
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(f.profile);
        process.start(QString::fromUtf8(FORADECK_BINARY), {"--mcp", "--connect", f.assistant.endpoint()});
        QVERIFY(process.waitForStarted());
        const auto send = [&](const QString &method, QJsonObject params) {
            params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                                               {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
            const auto line = encoded({{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}) + '\n';
            process.write(line);
            process.waitForBytesWritten();
        };
        const auto read = [&]() {
            if (!QTest::qWaitFor([&] { return process.canReadLine(); }, 7000))
                return QJsonObject{};
            return QJsonDocument::fromJson(process.readLine()).object().value("result").toObject();
        };
        const auto call = [&](const QString &name, const QJsonObject &args) {
            send("tools/call", {{"name", "foradeck_" + name}, {"arguments", args}});
            return read().value("structuredContent").toObject();
        };
        send("tools/list", {});
        QTRY_VERIFY(f.window.findChild<QDialog *>("ai_pairing"));
        QVERIFY(!f.assistant.paired());
        f.window.findChild<QDialog *>("ai_pairing")->accept();
        const auto list = encoded(read());
        QVERIFY(list.contains("foradeck_get_run_report"));
        QVERIFY(list.contains("foradeck_launch"));
        QVERIFY(!list.contains("foradeck_remove_app"));
        QCOMPARE(call("remove_app", {{"requestId", "denied"}, {"id", "1"}}).value("code"), "permission_denied");
        QCOMPARE(call("get_run_report", {}).value("code"), "stale_target");
        QTimer approve;
        connect(&approve, &QTimer::timeout, &f.window, [&] {
            for (auto *dialog : f.window.findChildren<QDialog *>())
                if (dialog->isVisible() && dialog->property("foradeckPluginProtected").toBool())
                    dialog->accept();
        });
        approve.start(25);
        const auto wait_for = [&](const QString &name, const QJsonObject &args) {
            auto result = call(name, args);
            for (int i = 0; i < 50 && result.value("status") == "pending"; ++i) {
                QTest::qWait(50);
                result = call("request_status", {{"requestId", args.value("requestId")}});
            }
            return result;
        };
        const QJsonObject app{{"name", "Fixture"},
                              {"path", QCoreApplication::applicationFilePath()},
                              {"arguments", "--saved"},
                              {"workingDirectory", f.profile}};
        const auto added = wait_for("add_app", {{"draft", app}, {"requestId", "add"}});
        QCOMPARE(added.value("status"), "applied");
        const auto id = added.value("id").toString();
        QVERIFY(!id.isEmpty());
        auto change = tags(id);
        change.insert("requestId", "tag");
        QCOMPARE(wait_for("assign_tags", change).value("status"), "applied");
        const QJsonArray arguments{"--assistant-fixture", "Проект с пробелами", "a\"b", "", "trailing\\"};
        const QJsonObject launch{{"requestId", "once"}, {"id", id}, {"arguments", arguments}};
        const auto launched = wait_for("launch", launch);
        QCOMPARE(launched.value("status"), "accepted");
        QVERIFY(launched.value("ready").isNull());
        QCOMPARE(call("launch", launch), launched);
        QCOMPARE(launches.load(), 1);
        const auto expected =
            QStringLiteral("\"--assistant-fixture\" \"Проект с пробелами\" \"a\\\"b\" \"\" \"trailing\\\\\"");
        QCOMPARE(received, expected);
#ifdef Q_OS_LINUX
        QJsonArray parsed;
        for (const auto &part : foradeck::split_launch_arguments(received.toStdString()))
            parsed.append(QString::fromStdString(part));
        QCOMPARE(parsed, arguments);
#endif
        QTRY_COMPARE(f.service.catalog().applications.first().launch_count, 1);
        QCOMPARE(f.service.catalog().applications.first().arguments, "--saved");
        QCOMPARE(f.service.catalog().applications.first().tags, QStringList{"Tools"});
        approve.stop();
        f.service.settings.setValue("ai/enabled", false);
        f.assistant.reload();
        QCOMPARE(call("list_apps", {}).value("code"), "connection_unavailable");
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(4000));
        QCOMPARE(process.exitCode(), 0);
    }
};

QTEST_MAIN(AssistantTest)
#include "assistant_test.moc"
