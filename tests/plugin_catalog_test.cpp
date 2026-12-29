#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <QVBoxLayout>

#include "ai_review.h"
#include "Database.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "PluginCatalog.h"

namespace {
QString error_code(const QJsonObject &reply) {
    return reply.value("error").toObject().value("code").toString();
}

QString outcome(const QJsonObject &reply) {
    return reply.value("result").toObject().value("status").toString();
}

app_record steam_app(const QString &name, const QString &path) {
    app_record record;
    record.name = name;
    record.path = path;
    record.target_kind = "steam";
    return record;
}

struct fixture {
    QTemporaryDir directory;
    QString profile = checked_fixture_path(directory);
    QString path = directory.filePath("library.db");
    Database db{path};
    QWidget window;
    std::shared_ptr<std::atomic_bool> active = std::make_shared<std::atomic_bool>(true);

    fixture() {
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.sync();
    }

    QDialogButtonBox *buttons() const { return window.findChild<QDialogButtonBox *>(); }
};
}

class PluginCatalogTest : public QObject {
    Q_OBJECT

private slots:
    void read_permission_and_pagination();
    void filter_and_count_visible_names();
    void filtered_application_pages();
    void cancelled_unresolved_target_never_writes();
    void confirmed_edits_recheck_records_and_revocation();
    void tag_rename_preview_includes_saved_filters();
    void changes_to_smart_folder_exclusions_invalidate_a_pending_edit();
    void smart_folder_removal_discloses_exclusions_only_locally();
    void launch_edits_recheck_shortcuts_data();
    void launch_edits_recheck_shortcuts();
    void large_link_details_are_lazy_and_bounded();
    void application_removal_preview_includes_launch_links();
    void replacing_resources_cannot_drop_a_recorded_condition();
};

void PluginCatalogTest::replacing_resources_cannot_drop_a_recorded_condition() {
    fixture test;
    workspace_item client;
    client.application_id = test.db.save_application(steam_app("Fixture", "111"));
    client.condition = workspace_condition{};
    workspace_item link;
    link.kind = workspace_item_kind::url;
    link.target = "https://example.invalid/";
    link.requires_ready = true;
    const auto id = test.db.save_workspace({0, "Client", {client, link}});
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    const QJsonArray replacements{QJsonObject{{"kind", "url"}, {"target", link.target}}};
    QJsonObject response;
    catalog.call("workspaces.proposeUpdate",
                 {{"target", QString::number(id)}, {"patch", QJsonObject{{"items", replacements}}}},
                 {"workspaces.read", "workspaces.edit", "workspaces.changeTargets"}, test.active,
                 [&](const auto &result) { response = result; });
    QCOMPARE(error_code(response), "permission_denied");
    QVERIFY(!test.buttons());
    QVERIFY(service.catalog().workspaces.first().items.first().condition);
    QVERIFY(service.catalog().workspaces.first().items.last().requires_ready);
}

void PluginCatalogTest::read_permission_and_pagination() {
    fixture test;
    test.db.save_application(steam_app("One", "100"));
    QCOMPARE(sqlite3_exec(test.db.get_connection(),
                          "UPDATE sqlite_sequence SET seq=9007199254740992 "
                          "WHERE name='applications';",
                          nullptr, nullptr, nullptr),
             SQLITE_OK);
    QCOMPARE(test.db.save_application(steam_app("Two", "200")), 9007199254740993LL);
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &result) { reply = result; };

    catalog.call("catalog.applications.get", {{"id", "9007199254740993"}}, {}, test.active, complete);
    QCOMPARE(error_code(reply), "permission_denied");
    catalog.call("catalog.applications.get", {{"id", "9007199254740994"}}, {}, test.active, complete);
    QCOMPARE(error_code(reply), "permission_denied");
    for (const auto *id : {"9007199254740993", "9007199254740994"}) {
        catalog.call("catalog.applications.proposeRemove", {{"target", id}}, {"catalog.applications.remove"},
                     test.active, complete);
        QCOMPARE(error_code(reply), "permission_denied");
    }

    catalog.call("catalog.applications.list", {{"options", QJsonObject{{"limit", 1}}}}, {"catalog.applications.read"},
                 test.active, complete);
    auto page = reply.value("result").toObject();
    auto items = page.value("items").toArray();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).toObject().value("id").toString(), "1");
    QVERIFY(!items.at(0).toObject().contains("path"));
    const auto cursor = page.value("nextCursor").toString();
    QVERIFY(!cursor.isEmpty());

    catalog.call("catalog.applications.list", {{"options", QJsonObject{{"limit", 1}, {"cursor", cursor}}}},
                 {"catalog.applications.read", "catalog.applications.readSensitive"}, test.active, complete);
    page = reply.value("result").toObject();
    items = page.value("items").toArray();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).toObject().value("id").toString(), "9007199254740993");
    QCOMPARE(items.at(0).toObject().value("path").toString(), "200");
    QVERIFY(page.value("nextCursor").isNull());
}

void PluginCatalogTest::filter_and_count_visible_names() {
    fixture test;
    auto app = steam_app("My Tool", "948372");
    app.tags = {"Tools"};
    const auto id = test.db.save_application(app);
    test.db.save_filter({0, "Tool filter", "948372", "library", "Tools"});
    test.db.save_scenario({0, "Tool scenario", {{id, 250, true, {}}}});
    workspace_item item;
    item.application_id = id;
    test.db.save_workspace({0, "Tool workspace", {item}});
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    for (const QString &name :
         QStringList{"catalog.applications", "catalog.tags", "catalog.savedFilters", "workspaces", "scenarios"}) {
        QJsonObject reply;
        const auto complete = [&](const QJsonObject &result) { reply = result; };
        catalog.call(name + ".count", {}, {name + ".readSensitive"}, test.active, complete);
        QCOMPARE(error_code(reply), "permission_denied");
        const auto call = [&](const QString &method, const QJsonObject &options) {
            reply = {};
            catalog.call(name + method, {{"options", options}}, {name + ".read"}, test.active, complete);
            return reply.value("result");
        };
        const QJsonObject query{{"query", "  OoL "}};
        QCOMPARE(call(".count", query).toInt(-1), 1);
        QCOMPARE(call(".list", query).toObject().value("items").toArray().size(), 1);
        QCOMPARE(call(".count", {{"query", "948372"}}).toInt(-1), 0);
        QCOMPARE(call(".count", {{"query", QString(128, ' ')}}).toInt(-1), 1);
        for (const QString &method : QStringList{".count", ".list"}) {
            call(method, {{"query", QString(129, ' ')}});
            QCOMPARE(error_code(reply), "invalid_input");
            call(method, {{"query", 42}});
            QCOMPARE(error_code(reply), "invalid_input");
            call(method, {{"favorite", 1}});
            QCOMPARE(error_code(reply), "invalid_input");
            if (name != "catalog.applications") {
                call(method, {{"favorite", false}});
                QCOMPARE(error_code(reply), "invalid_input");
            }
        }
        call(".count", {{"limit", 10}});
        QCOMPARE(error_code(reply), "invalid_input");
        call(".count", {{"cursor", QJsonValue::Null}});
        QCOMPARE(error_code(reply), "invalid_input");
    }
}

void PluginCatalogTest::filtered_application_pages() {
    fixture test;
    test.db.save_application(steam_app("Game one", "100"));
    auto app = steam_app("Two", "200");
    app.aliases = {"My Game"};
    app.favorite = true;
    test.db.save_application(app);
    app = steam_app("Game three", "300");
    app.favorite = true;
    test.db.save_application(app);
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    const auto call = [&](const QString &method, const QJsonObject &options) {
        QJsonObject reply;
        catalog.call("catalog.applications." + method, {{"options", options}}, {"catalog.applications.read"},
                     test.active, [&](const QJsonObject &result) { reply = result; });
        return reply;
    };
    QJsonObject options{{"query", "game"}, {"favorite", true}};
    QCOMPARE(call("count", {}).value("result").toInt(-1), 3);
    QCOMPARE(call("count", {{"favorite", false}}).value("result").toInt(-1), 1);
    QCOMPARE(call("count", options).value("result").toInt(-1), 2);
    options.insert("limit", 1);
    auto page = call("list", options).value("result").toObject();
    QCOMPARE(page.value("items").toArray().at(0).toObject().value("name").toString(), "Two");
    QVERIFY(!page.value("nextCursor").toString().isEmpty());
    options.insert("cursor", page.value("nextCursor"));
    options.insert("limit", 10);
    page = call("list", options).value("result").toObject();
    QCOMPARE(page.value("items").toArray().at(0).toObject().value("name").toString(), "Game three");
    QVERIFY(page.value("nextCursor").isNull());
    options.insert("query", "three");
    QCOMPARE(error_code(call("list", options)), "invalid_input");
    options.insert("query", "game");
    options.remove("favorite");
    QCOMPARE(error_code(call("list", options)), "invalid_input");
}

void PluginCatalogTest::cancelled_unresolved_target_never_writes() {
    fixture test;
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    QJsonObject reply;
    const QJsonObject draft{{"name", "<a href=\"file:///bad\">Example</a>"},
                            {"path", test.directory.filePath("does-not-exist.exe")},
                            {"targetKind", "executable"}};
    const QJsonObject params{{"draft", draft}};
    const QSet<QString> grants{"catalog.applications.read", "catalog.applications.edit",
                               "catalog.applications.changeTargets"};
    int replies = 0;
    catalog.call(
        "catalog.applications.proposeCreate", params, grants, test.active,
        [&](const QJsonObject &result) {
            ++replies;
            reply = result;
        },
        "Test package");
    QTRY_VERIFY(test.buttons());
    QTRY_VERIFY(test.window.findChild<QPlainTextEdit *>());
    QVERIFY(test.window.findChild<QPlainTextEdit *>()->document()->isEmpty());
    QVERIFY(!test.window.findChild<QPlainTextEdit *>()->isVisible());
    auto *toggle = test.window.findChild<QPushButton *>("review_details_toggle");
    QVERIFY(toggle);
    toggle->click();
    QVERIFY(test.window.findChild<QPlainTextEdit *>()->isVisible());
    const auto preview = test.window.findChild<QPlainTextEdit *>()->toPlainText();
    QVERIFY(preview.contains("does-not-exist.exe"));
    QVERIFY(preview.contains("file:///bad"));
    QCOMPARE(replies, 0);
    test.buttons()->button(QDialogButtonBox::Cancel)->click();
    QTRY_COMPARE(replies, 1);
    QCOMPARE(outcome(reply), "cancelled");
    QVERIFY(test.db.read().applications.isEmpty());
}

void PluginCatalogTest::confirmed_edits_recheck_records_and_revocation() {
    fixture test;
    const auto id = test.db.save_application(steam_app("One", "100"));
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &result) { reply = result; };
    const QJsonObject params{{"target", QString::number(id)}, {"patch", QJsonObject{{"name", "Changed"}}}};
    const QSet<QString> grants{"catalog.applications.read", "catalog.applications.edit"};
    const auto update = [&] {
        reply = {};
        catalog.call("catalog.applications.proposeUpdate", params, grants, test.active, complete);
    };

    update();
    QTRY_VERIFY(test.buttons());
    auto current = test.db.read().applications.first();
    current.name = "Concurrent";
    test.db.save_application(current);
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(error_code(reply), "stale_target");
    QCOMPARE(test.db.read().applications.first().name, "Concurrent");
    QTRY_VERIFY(!test.buttons());
    service.save_application(current);
    QTRY_COMPARE(service.catalog().applications.first().name, "Concurrent");

    update();
    QTRY_VERIFY(test.buttons());
    test.active->store(false);
    catalog.cancel_inactive();
    QTRY_COMPARE(outcome(reply), "cancelled");
    QCOMPARE(test.db.read().applications.first().name, "Concurrent");
    QTRY_VERIFY(!test.buttons());

    test.active = std::make_shared<std::atomic_bool>(true);
    update();
    QTRY_VERIFY(test.buttons());
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(outcome(reply), "applied");
    QCOMPARE(test.db.read().applications.first().name, "Changed");
    QVERIFY(!reply.value("result").toObject().contains("path"));
}

void PluginCatalogTest::changes_to_smart_folder_exclusions_invalidate_a_pending_edit() {
    fixture test;
    file_collection rule;
    rule.folder = test.directory.filePath("private-invoices");
    test.db.save_filter({0, "Orders", "452", "library", {}, 0, Qt::AscendingOrder, rule});
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    auto original = service.catalog().filters.front();
    const auto id = QString::number(original.id);
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &value) { reply = value; };
    const QSet<QString> grants{"catalog.savedFilters.read", "catalog.savedFilters.readSensitive",
                               "catalog.savedFilters.edit"};
    catalog.call("catalog.savedFilters.get", {{"id", id}}, grants, test.active, complete);
    QCOMPARE(reply.value("result").toObject().value("query").toString(), "452");
    QVERIFY(!QJsonDocument(reply).toJson().contains("private-invoices"));
    reply = {};
    catalog.call("catalog.savedFilters.proposeUpdate", {{"target", id}, {"patch", QJsonObject{{"name", "New orders"}}}},
                 grants, test.active, complete);
    QTRY_VERIFY(test.buttons());
    original.collection->excluded.insert(test.directory.filePath("private-invoices/client.pdf"));
    original.collection->paused = true;
    test.db.save_filter(original);
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(error_code(reply), "stale_target");
    const auto stored = test.db.read().filters.front();
    QCOMPARE(stored.name, "Orders");
    QVERIFY(stored.collection && stored.collection->paused);
    QCOMPARE(stored.collection->excluded.size(), 1);
}

void PluginCatalogTest::smart_folder_removal_discloses_exclusions_only_locally() {
    fixture test;
    file_collection rule;
    rule.folder = test.directory.filePath("private-invoices");
    rule.excluded = {rule.folder + "/a.pdf", rule.folder + "/b.pdf"};
    rule.paused = true;
    test.db.save_filter({0, "Orders", "452", "library", {}, 0, Qt::AscendingOrder, rule});
    DesktopService service(nullptr, test.profile, test.path, nullptr, fixture_environment());
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    const auto id = QString::number(service.catalog().filters.front().id);
    const QSet<QString> grants{"catalog.savedFilters.read", "catalog.savedFilters.readSensitive",
                               "catalog.savedFilters.remove"};
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &value) { reply = value; };
    catalog.call("catalog.savedFilters.get", {{"id", id}}, grants, test.active, complete);
    QVERIFY(reply.value("result").isObject());
    QVERIFY(!reply.value("result").toObject().contains("smartFolder"));
    QVERIFY(!QJsonDocument(reply).toJson().contains("private-invoices"));
    for (const bool accept : {false, true}) {
        reply = {};
        catalog.call("catalog.savedFilters.proposeRemove", {{"target", id}}, grants, test.active, complete);
        QTRY_VERIFY(test.buttons());
        const auto *summary = test.window.findChild<QLabel *>("action_summary");
        QVERIFY(summary && summary->text().contains("2 exclusions") && summary->text().contains("Paused"));
        QVERIFY(!summary->text().contains("private-invoices"));
        test.buttons()->button(accept ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
        QTRY_COMPARE(outcome(reply), accept ? "applied" : "cancelled");
        QTRY_VERIFY(!test.buttons());
        QCOMPARE(test.db.read(false).filters.size(), accept ? 0 : 1);
        QVERIFY(!QJsonDocument(reply).toJson().contains("private-invoices"));
    }
}

void PluginCatalogTest::launch_edits_recheck_shortcuts_data() {
    QTest::addColumn<bool>("scenario");
    QTest::newRow("application") << false;
    QTest::newRow("scenario") << true;
}

void PluginCatalogTest::launch_edits_recheck_shortcuts() {
    QFETCH(bool, scenario);
    fixture test;
    const auto app = test.db.save_application(steam_app("Launch target", "100"));
    const auto id = scenario ? test.db.save_scenario({0, "Steps", {{app, 250, true, {}}}}) : app;
    test.db.save_target_shortcut(scenario, id, "Ctrl+Alt+J");
    DesktopService service(nullptr, test.profile, test.path, nullptr, fixture_environment());
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    const QString name = scenario ? "scenarios" : "catalog.applications";
    const QJsonObject step{{"applicationId", QString::number(app)}, {"delayMs", 500}};
    const auto patch = scenario ? QJsonObject{{"steps", QJsonArray{step}}} : QJsonObject{{"path", "200"}};
    QJsonObject reply;
    catalog.call(name + ".proposeUpdate", {{"target", QString::number(id)}, {"patch", patch}},
                 {name + ".read", name + ".edit", name + ".changeTargets"}, test.active,
                 [&](const auto &value) { reply = value; });
    QTRY_VERIFY(test.buttons());
    const auto *summary = test.window.findChild<QLabel *>("action_summary");
    QVERIFY(summary && summary->text().contains("Ctrl+Alt+J"));
    test.db.save_target_shortcut(scenario, id, "Ctrl+Alt+K");
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(error_code(reply), "stale_target");
    const auto stored = test.db.read(false);
    QCOMPARE(stored.applications.first().path, "100");
    if (scenario)
        QCOMPARE(stored.scenarios.first().steps.first().delay_ms, 250);
    QCOMPARE(stored.target_shortcuts.first().sequence, "Ctrl+Alt+K");
}

void PluginCatalogTest::large_link_details_are_lazy_and_bounded() {
    QJsonArray links;
    for (int i = 0; i < 1000; ++i)
        links.append(QJsonObject{{"id", i}, {"name", QString(1024, 'x')}});
    const QJsonObject after{{"name", "Proposed value"}};
    QWidget panel;
    QVBoxLayout layout(&panel);
    ai_review::add_summary(&layout, "Review", {{"linkedRecords", links}, {"after", after}}, "Details");
    auto *details = panel.findChild<QPlainTextEdit *>("review_details");
    auto *toggle = panel.findChild<QPushButton *>("review_details_toggle");
    QVERIFY(details && toggle && details->document()->isEmpty());
    toggle->click();
    const auto json = QJsonDocument::fromJson(details->toPlainText().toUtf8()).object();
    const auto visible = json.value("linkedRecords").toArray();
    QVERIFY(!visible.isEmpty() && visible.size() < links.size());
    QCOMPARE(visible.size() + json.value("omittedLinkedRecords").toInteger(), links.size());
    QCOMPARE(visible.first(), links.first());
    QCOMPARE(visible.last(), links.at(visible.size() - 1));
    QCOMPARE(json.value("after").toObject(), after);
}

void PluginCatalogTest::tag_rename_preview_includes_saved_filters() {
    fixture test;
    auto app = steam_app("Tagged application", "100");
    app.tags = {"Work"};
    test.db.save_application(app);
    test.db.save_filter({0, "Work filter", "#Work keep", "library", "Work"});
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    QSignalSpy changed(&catalog, &PluginCatalog::collection_changed);
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &value) { reply = value; };

    catalog.call("catalog.tags.get", {{"id", "work"}}, {"catalog.tags.read"}, test.active, complete);
    const auto tag = reply.value("result").toObject();
    QCOMPARE(tag.value("id").toString(), "Work");
    catalog.call("catalog.tags.proposeUpdate",
                 {{"target", QJsonObject{{"id", "work"}, {"revision", tag.value("revision")}}},
                  {"patch", QJsonObject{{"name", "Office"}}}},
                 {"catalog.tags.read", "catalog.tags.edit"}, test.active, complete);
    QTRY_VERIFY(test.buttons());
    auto *toggle = test.window.findChild<QPushButton *>("review_details_toggle");
    QVERIFY(toggle);
    toggle->click();
    const auto preview = test.window.findChild<QPlainTextEdit *>()->toPlainText();
    QVERIFY(preview.contains("Tagged application"));
    QVERIFY(preview.contains("Work filter"));
    QVERIFY(preview.contains("#Work keep"));
    QVERIFY(preview.contains("#Office keep"));
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(outcome(reply), "applied");
    const auto persisted = test.db.read();
    QCOMPARE(persisted.tags, QStringList{"Office"});
    QCOMPARE(persisted.applications.first().tags, QStringList{"Office"});
    QCOMPARE(persisted.filters.first().query, "#Office keep");
    QCOMPARE(persisted.filters.first().tag, "Office");
    QCOMPARE(changed.size(), 3);
    QCOMPARE(changed.at(0), (QList<QVariant>{"catalog.applications", true}));
    QCOMPARE(changed.at(1), (QList<QVariant>{"catalog.tags", false}));
    QCOMPARE(changed.at(2), (QList<QVariant>{"catalog.savedFilters", true}));
}

void PluginCatalogTest::application_removal_preview_includes_launch_links() {
    fixture test;
    const auto id = test.db.save_application(steam_app("Launch target", "100"));
    const auto text_id = QString::number(id);
    test.db.save_scenario({0, "Launch scenario", {{id, 250, true, {}}}});
    workspace_item item;
    item.application_id = id;
    test.db.save_workspace({0, "Launch workspace", {item}});
    DesktopService service(nullptr, test.profile, test.path);
    QTRY_VERIFY(service.is_ready());
    PluginCatalog catalog(service, &test.window);
    QJsonObject reply;
    const auto complete = [&](const QJsonObject &value) { reply = value; };

    catalog.call("catalog.applications.proposeRemove", {{"target", text_id}},
                 {"catalog.applications.read", "catalog.applications.remove"}, test.active, complete);
    QTRY_VERIFY(test.buttons());
    auto *toggle = test.window.findChild<QPushButton *>("review_details_toggle");
    QVERIFY(toggle);
    toggle->click();
    const auto preview = test.window.findChild<QPlainTextEdit *>()->toPlainText();
    QVERIFY(preview.contains("Launch scenario"));
    QVERIFY(preview.contains("Launch workspace"));
    QVERIFY(preview.contains("\"applicationId\": null"));
    test.buttons()->button(QDialogButtonBox::Ok)->click();
    QTRY_COMPARE(outcome(reply), "applied");
    auto persisted = test.db.read();
    QVERIFY(persisted.applications.isEmpty());
    QVERIFY(persisted.scenarios.first().steps.isEmpty());
    QCOMPARE(persisted.workspaces.first().items.first().application_id, 0);

    QTRY_VERIFY(service.can_undo_removal());
    service.undo_removal();
    QTRY_COMPARE(service.catalog().applications.size(), 1);
    persisted = test.db.read();
    QCOMPARE(persisted.scenarios.first().steps.first().application_id, id);
    QCOMPARE(persisted.workspaces.first().items.first().application_id, id);
}

QTEST_MAIN(PluginCatalogTest)
#include "plugin_catalog_test.moc"
