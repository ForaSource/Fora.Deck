#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include "Database.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "PluginPackage.h"

class PluginJavaScriptTest : public QObject {
    Q_OBJECT
private slots:
    void remembers_external_manifest_when_reopening_profile() {
        QTemporaryDir profile;
        QTemporaryDir external;
        QVERIFY(profile.isValid());
        QVERIFY(external.isValid());
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR));
        const auto manifest = external.filePath("sample manifest.json");
        QVERIFY(QFile::copy(source.filePath("manifest.json"), manifest));
        QVERIFY(QFile::copy(source.filePath("main.js"), external.filePath("main.js")));
        const auto database_path = profile.filePath("foradeck.db");

        const bool native_dialogs_disabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore_dialogs = qScopeGuard([native_dialogs_disabled] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native_dialogs_disabled);
        });
        {
            DesktopService service(nullptr, profile.path(), database_path);
            MainWindow window(service);
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(page);
            auto *list = page->findChild<QListWidget *>("plugin_list");
            auto *add = page->findChild<QPushButton *>("add_plugin_manifest");
            QVERIFY(list);
            QVERIFY(add);
            QCOMPARE(list->count(), 0);

            QTimer::singleShot(0, page, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->selectFile(manifest);
                QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
            });
            QTimer dialog_timeout;
            dialog_timeout.setSingleShot(true);
            connect(&dialog_timeout, &QTimer::timeout, page, [] {
                if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()))
                    dialog->reject();
            });
            dialog_timeout.start(3000);
            add->click();
            dialog_timeout.stop();
            QTRY_COMPARE(list->count(), 1);
            auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled);
            QVERIFY(enabled->isEnabled());
            QVERIFY(!enabled->isChecked());
        }
        {
            DesktopService service(nullptr, profile.path(), database_path);
            MainWindow window(service);
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(page);
            auto *list = page->findChild<QListWidget *>("plugin_list");
            QVERIFY(list);
            QCOMPARE(list->count(), 1);
            auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled);
            QVERIFY(enabled->isEnabled());
            QVERIFY(!enabled->isChecked());
            QVERIFY(QFile::remove(manifest));
            auto *refresh = page->findChild<QPushButton *>("refresh_plugins");
            QVERIFY(refresh);
            refresh->click();
            const auto is_unavailable = [page] {
                const auto *enabled = page->findChild<QCheckBox *>();
                return enabled && !enabled->isEnabled();
            };
            QTRY_VERIFY(is_unavailable());
            auto *remove = page->findChild<QPushButton *>("remove_plugin_manifest");
            QVERIFY(remove);
            remove->click();
            QTRY_COMPARE(list->count(), 0);
        }
    }

    void enables_and_disables_the_sample_from_the_sidebar() {
#ifdef Q_OS_LINUX
        QProcess probe;
        probe.start("/usr/bin/bwrap", {"--unshare-all", "--unshare-user", "--disable-userns", "--as-pid-1", "--uid",
                                       "65534", "--gid", "65534", "--ro-bind", "/", "/", "--", "/usr/bin/true"});
        if (!probe.waitForFinished(3000) || probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
            QSKIP("This environment cannot create the required bubblewrap namespaces");
#endif
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR));
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        const auto &package = packages.front();
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));

        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "grants", QStringList{"workspaces.read"});
        approvals.sync();
        QCOMPARE(approvals.status(), QSettings::NoError);
        {
            Database database(profile.filePath("foradeck.db"));
            workspace_record workspace;
            workspace.name = "JavaScript fixture workspace";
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
        service.settings.setValue("onboarding/completed", true);
        window.start();
        service.navigate("plugins");
        QTRY_VERIFY(service.is_ready());

        const auto enable_control = [page]() -> QCheckBox * {
            for (auto *control : page->findChildren<QCheckBox *>())
                if (control->text() == "Enabled")
                    return control;
            return nullptr;
        };
        const auto shows_workspace = [page] {
            for (const auto *label : page->findChildren<QLabel *>())
                if (label->text() == "JavaScript fixture workspace")
                    return true;
            return false;
        };
        QVERIFY(enable_control());
        QVERIFY(!shows_workspace());
        enable_control()->setChecked(true);
        QTRY_VERIFY(shows_workspace());
        QVERIFY(enable_control());
        enable_control()->setChecked(false);
        QTRY_VERIFY(!shows_workspace());
    }
};

QTEST_MAIN(PluginJavaScriptTest)
#include "plugin_javascript_test.moc"
