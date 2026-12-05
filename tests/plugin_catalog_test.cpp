#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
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
    QString profile = directory.path();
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
    void cancelled_unresolved_target_never_writes();
    void confirmed_edits_recheck_records_and_revocation();
    void tag_rename_preview_includes_saved_filters();
    void application_removal_preview_includes_launch_links();
};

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
