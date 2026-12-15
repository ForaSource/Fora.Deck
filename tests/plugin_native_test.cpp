#include <algorithm>
#include <QAbstractButton>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPluginLoader>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "NativePluginImage.h"
#include "PluginPackage.h"
#include "PluginPresentation.h"

class PluginNativeTest : public QObject {
    Q_OBJECT
private slots:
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
        QCOMPARE(error, "Could not prepare the verified native plugin.");
    }
#endif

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
            workspace.name = "Plugin fixture workspace";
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
                if (label->text() == "Plugin fixture workspace")
                    return true;
            return false;
        };
        QTRY_VERIFY(shows_workspace());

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
        QCOMPARE(presentation->favorite_color(), mode == "selected" ? QColor("#fed123") : QColor{});
        QCOMPARE(already_visible, mode != "selected");
    }
};

QTEST_MAIN(PluginNativeTest)
#include "plugin_native_test.moc"
