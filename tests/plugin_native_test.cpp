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
        QTRY_VERIFY(!toggle()->isChecked());
        QVERIFY(!messages.isEmpty());
        QVERIFY(!settings.value(prefix + "enabled").toBool());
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
        QCOMPARE(presentation->favorite_color(), mode == "built-in" ? QColor{} : QColor("#fed123"));
        QCOMPARE(already_visible, mode != "selected");
    }
};

QTEST_MAIN(PluginNativeTest)
#include "plugin_native_test.moc"
