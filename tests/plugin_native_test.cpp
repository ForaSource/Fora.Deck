#include <algorithm>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "PluginPackage.h"

class PluginNativeTest : public QObject {
    Q_OBJECT
private slots:
    void loads_approved_sample_and_opens_sidebar_page() {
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

        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "enabled", true);
        approvals.sync();
        QCOMPARE(approvals.status(), QSettings::NoError);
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
        window.start();
        service.navigate("plugins");
        QTRY_VERIFY(service.is_ready());
        const auto shows_workspace = [page] {
            for (const auto *label : page->findChildren<QLabel *>())
                if (label->text() == "Plugin fixture workspace")
                    return true;
            return false;
        };
        QTRY_VERIFY(shows_workspace());
    }
};

QTEST_MAIN(PluginNativeTest)
#include "plugin_native_test.moc"
