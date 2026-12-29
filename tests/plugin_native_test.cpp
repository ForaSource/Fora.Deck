#include <algorithm>
#include <QAbstractButton>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPluginLoader>
#include <QScopeGuard>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "NativePluginImage.h"
#include "PluginManager.h"
#include "PluginPackage.h"
#include "PluginPresentation.h"

class PluginNativeTest : public QObject {
    Q_OBJECT
private slots:
    void native_cleanup_retries_only_recorded_inactive_images() {
        const QString staged = "11111111-2222-4333-a444-555555555555";
        const QString active = "33333333-2222-4333-a444-555555555555";
        const QVariantMap old{{"session", "previous"}, {"folder", QByteArray("folder")}, {"file", QByteArray("image")}};
        auto current = old;
        current.insert("session", "current");
        QVariantMap pending{{staged, old}, {active, current}, {"../unexpected", old}};
        QStringList attempts;
        bool busy = true;
        const auto remove = [&](const QString &id, const QByteArray &folder, const QByteArray &file) {
            attempts.append(id);
            return !busy && folder == "folder" && file == "image";
        };
        pending = native_plugin_image::retry_cleanup(pending, "current", remove);
        QCOMPARE(attempts, QStringList{staged});
        QVERIFY(pending.contains(staged) && pending.contains(active));
        busy = false;
        pending = native_plugin_image::retry_cleanup(pending, "current", remove);
        QCOMPARE(attempts, QStringList({staged, staged}));
        QCOMPARE(pending.keys(), QStringList{active});
    }

    void native_cleanup_survives_permission_reset_without_loading_plugins() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        DesktopService service(nullptr, profile.path(), profile.filePath("catalog.db"), nullptr, fixture_environment());
        QWidget owner;
        PluginManager manager(service, owner);
        auto &store = manager.approvals;
        const auto key = native_plugin_image::cleanup_key(store);
        const QString id = "77777777-1111-4333-a444-555555555555";
        const QVariantMap entry{
            {"session", "previous"}, {"folder", QByteArray("folder")}, {"file", QByteArray("image")}};
        store.setValue(key, QVariantMap{{id, entry}});
        store.setValue("packages/test/enabled", true);
        manager.clear_profile_approvals();
        QVERIFY(!store.contains("packages/test/enabled"));
        QVERIFY(store.contains(key));
        int calls = 0;
        const auto cleanup = [&](const QString &target, const QByteArray &folder, const QByteArray &file) {
            ++calls;
            return calls == 2 && target == id && folder == "folder" && file == "image";
        };
        native_plugin_image::retry_pending(store, cleanup);
        QVERIFY(store.contains(key));
        native_plugin_image::retry_pending(store, cleanup);
        QVERIFY(!store.contains(key));
        QCOMPARE(calls, 2);
        QVERIFY(manager.sessions.empty());
    }

    void ignores_original_ui_module() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir application(QCoreApplication::applicationDirPath());
        QVERIFY(QFileInfo::exists(application.filePath(QStringLiteral("plugins/" REMOVED_UI_PLUGIN))));
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        service.settings.setValue("plugins/enabled", QStringList{REMOVED_UI_PLUGIN});
        service.settings.sync();
        MainWindow window(service);
        const auto *page = window.findChild<QWidget *>("plugins_page");
        QVERIFY(page);
        const auto *list = page->findChild<QListWidget *>("plugin_list");
        QVERIFY(list);
        QCOMPARE(list->count(), 0);
        QVERIFY(!qApp->property("removed_ui_plugin_loaded").isValid());
    }

#ifdef Q_OS_LINUX
    void rejects_unprotected_temporary_path() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        QVERIFY(QFile::setPermissions(temporary.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                            QFileDevice::ExeOwner | QFileDevice::WriteOther));
        const auto original_temp = qgetenv("TMPDIR");
        const auto restore = qScopeGuard([&] {
            if (original_temp.isNull())
                qunsetenv("TMPDIR");
            else
                qputenv("TMPDIR", original_temp);
        });
        QVERIFY(qputenv("TMPDIR", QFile::encodeName(temporary.path())));
        QFile sample(QString::fromUtf8(SAMPLE_PLUGIN));
        QVERIFY(sample.open(QIODevice::ReadOnly));
        QString error;
        QVERIFY(!load_native_plugin(sample.readAll(), error));
        QCOMPARE(error, "The temporary folder is unavailable or its permissions are unsuitable for native plugins.");
        QVERIFY(!error.contains(temporary.path()));
    }
#endif

    void activation_can_be_retried_after_a_write_error() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QFileInfo sample(QString::fromUtf8(SAMPLE_PLUGIN));
        QVERIFY(QFile::copy(sample.absoluteFilePath(), target.filePath(sample.fileName())));
        QVERIFY(QFile::copy(sample.dir().filePath("manifest.json"), target.filePath("manifest.json")));
        const auto package = foradeck::read_plugin_package(target.filePath("manifest.json"));
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        const auto prefix = "packages/" + package.id + "/";
        const auto path = profile.filePath("plugin-authorizations.ini");
        const auto previous = profile.filePath("previous.ini");
        QSettings settings(path, QSettings::IniFormat);
        settings.setValue(prefix + "digest", "previous");
        settings.setValue(prefix + "grants", QStringList{"catalog.tags.read"});
        settings.sync();
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        MainWindow window(service);
        QTRY_VERIFY(service.is_ready());
        auto *area = window.findChild<QScrollArea *>("plugin_details");
        QVERIFY(area);
        const auto toggle = [area] { return area->widget()->findChild<QCheckBox *>(); };
        QVERIFY(toggle() && !toggle()->isChecked());
        int confirmations = 0;
        const auto enable = [&] {
            QTimer::singleShot(0, &window, [&] {
                if (auto *dialog = window.findChild<QMessageBox *>()) {
                    ++confirmations;
                    dialog->button(QMessageBox::Yes)->click();
                }
            });
            toggle()->click();
        };
        QSignalSpy messages(&service, &DesktopService::message);
        QVERIFY(QFile::rename(path, previous));
        QVERIFY(QDir().mkdir(path));
        enable();
        QTRY_VERIFY(!toggle()->isChecked());
        QCOMPARE(confirmations, 1);
        QVERIFY(!messages.isEmpty());
        QVERIFY(!settings.contains(prefix + "enabled"));
        QCOMPARE(settings.value(prefix + "digest").toString(), "previous");
        QCOMPARE(settings.value(prefix + "grants").toStringList(), QStringList{"catalog.tags.read"});

        QVERIFY(QDir().rmdir(path));
        QVERIFY(QFile::rename(previous, path));
        enable();
        QCOMPARE(confirmations, 2);
        QTRY_VERIFY(toggle()->isChecked());
        QCOMPARE(settings.value(prefix + "digest").toByteArray(), package.digest.toHex());
        QVERIFY(settings.value(prefix + "enabled").toBool());
        QVERIFY(!settings.contains(prefix + "grants"));
        messages.clear();
        QVERIFY(QFile::rename(path, previous));
        QVERIFY(QDir().mkdir(path));
        toggle()->click();
        QTRY_VERIFY(toggle()->isChecked());
        QVERIFY(!messages.isEmpty());
        QVERIFY(settings.value(prefix + "enabled").toBool());
        QVERIFY(QDir().rmdir(path));
        QVERIFY(QFile::rename(previous, path));
        auto *manager = window.findChild<PluginManager *>();
        QVERIFY(manager);
        manager->allow_approval_write = [] { return false; };
        const auto failure = manager->set_enabled(package.id, false);
        QVERIFY(failure.failed && !failure.saved && !failure.running);
        const auto snapshot = profile.filePath("snapshot.ini");
        QVERIFY(QFile::copy(path, snapshot));
        QVERIFY(QSettings(snapshot, QSettings::IniFormat).value(prefix + "enabled").toBool());
        manager->allow_approval_write = {};
        const auto success = manager->set_enabled(package.id, false);
        QVERIFY(success.saved && !success.failed && !success.running);
        QTRY_VERIFY(!toggle()->isChecked());
        const auto reopened = profile.filePath("reopened.ini");
        QVERIFY(QFile::copy(path, reopened));
        const QSettings durable(reopened, QSettings::IniFormat);
        QVERIFY(durable.contains(prefix + "enabled"));
        QVERIFY(!durable.value(prefix + "enabled").toBool());
    }

    void loads_approved_sample_and_opens_sidebar_page_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"built-in", "selected", "expired"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void loads_approved_sample_and_opens_sidebar_page() {
        QFETCH(QString, mode);
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QFileInfo sample(QString::fromUtf8(SAMPLE_PLUGIN));
        QVERIFY(QFile::copy(sample.absoluteFilePath(), target.filePath(sample.fileName())));
        QVERIFY(QFile::copy(sample.dir().filePath("manifest.json"), target.filePath("manifest.json")));
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        const auto &package = packages.front();
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));

        // A shared profile can contain files at the former native image staging path.
        QFile former_cache(root.filePath(".native-plugin-cache"));
        QVERIFY(former_cache.open(QIODevice::WriteOnly));
        QCOMPARE(former_cache.write("untrusted"), 9);
        former_cache.close();

        {
            DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
            MainWindow window(service);
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(page);
            auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled);
            QVERIFY(!enabled->isChecked());
            QTimer::singleShot(0, &window, [&window] {
                auto *consent = window.findChild<QMessageBox *>();
                if (consent)
                    consent->button(QMessageBox::Yes)->click();
            });
            enabled->click();
        }
        const QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        QCOMPARE(approvals.value(prefix + "digest").toByteArray(), package.digest.toHex());
        QVERIFY(approvals.value(prefix + "enabled").toBool());
        {
            Database database(profile.filePath("foradeck.db"));
            workspace_record workspace;
            workspace.name = QStringLiteral("Plugin fixture workspace \U0001f469\u200d\U0001f4bb");
            workspace_item item;
            item.kind = workspace_item_kind::url;
            item.target = "https://example.invalid/";
            workspace.items.append(item);
            database.save_workspace(workspace);
        }
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        if (mode != "built-in")
            service.settings.setValue("appearance/plugin_theme", package.id);
        MainWindow window(service);
        auto *page = window.findChild<QWidget *>("plugins_page");
        QVERIFY(page);
        const auto *list = page->findChild<QListWidget *>("plugin_list");
        QVERIFY(list);
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->item(0)->text(), package.name);
        const auto details = page->findChild<QWidget *>("plugin_details");
        QVERIFY(details);
        const auto labels = details->findChildren<QLabel *>();
        QVERIFY(std::ranges::any_of(labels,
                                    [](const QLabel *label) { return label->text().contains("C++: no isolation"); }));
        service.settings.setValue("onboarding/completed", true);
        window.start({}, QDeadlineTimer(mode == "expired" ? 0 : 5000, Qt::PreciseTimer));
        service.navigate("plugins");
        QTRY_VERIFY(service.is_ready());
        const auto shows_workspace = [page] {
            for (const auto *label : page->findChildren<QLabel *>())
                if (label->text() == QStringLiteral("Plugin fixture workspace \U0001f469\U0001f4bb"))
                    return true;
            return false;
        };
        QTRY_VERIFY(shows_workspace());
        QCOMPARE(service.catalog().workspaces.first().name,
                 QStringLiteral("Plugin fixture workspace \U0001f469\u200d\U0001f4bb"));

        // The native sample has started normally, after the catalog opened. Publish a palette
        // through its presentation channel, before showing the window or after the deadline.
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(presentation);
        const bool already_visible = window.isVisible();
        const QJsonObject palette{{"background", "#222244"}, {"surface", "#333355"},    {"text", "#ffffff"},
                                  {"accent", "#aabbff"},     {"accentText", "#222244"}, {"favorite", "#fed123"}};
        QVERIFY(presentation->publish(package.id, "ui.themes.publish", {{"theme", QJsonObject{{"palette", palette}}}})
                    .contains("result"));
        QTRY_VERIFY(window.isVisible());
        QCoreApplication::processEvents();
        QCOMPARE(presentation->favorite_color(), mode == "built-in" ? QColor{} : QColor("#fed123"));
        QCOMPARE(already_visible, mode != "selected");
    }
};

QTEST_MAIN(PluginNativeTest)
#include "plugin_native_test.moc"
